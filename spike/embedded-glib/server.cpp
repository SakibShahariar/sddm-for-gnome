// Spike (Stage 2, throwaway): run a GLib GDBusServer (same auth
// observer technique as production sddm-gnome-compat) on a dedicated
// thread with its own GMainContext inside a Qt application, bridging
// events back to the Qt main thread via queued invocation.
// Demonstrates: per-peer expected-identity registry (concurrency-safe),
// clean shutdown (sigwait watcher -> quit -> context wakeup -> server
// stop -> socket unlink -> thread join).
//
// NOTE (spike finding): Qt's `signals` macro breaks GLib headers
// (a struct field named `signals`). GIO headers must come first.
#include <gio/gio.h>
#include <gio/gunixsocketaddress.h>
#include <QCoreApplication>
#include <QObject>
#include <QThread>
#include <QTextStream>
#include <QTimer>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <thread>
#include <unistd.h>

static const char *SOCK_DIR = "/tmp/spike-glib";
static const char *EXPECTED_DIR = "/tmp/spike-glib/expected";
static std::atomic<bool> quitFlag{false};
static GMainContext *mainCtx = nullptr;

static unsigned long long procStarttime(long pid)
{
    char path[64];
    snprintf(path, sizeof(path), "/proc/%ld/stat", pid);
    FILE *f = fopen(path, "r");
    if (!f)
        return 0;
    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    char *closeParen = strrchr(buf, ')');
    if (!closeParen)
        return 0;
    char *save = nullptr;
    char *tok = strtok_r(closeParen + 2, " ", &save);
    for (int i = 0; i < 19 && tok; i++)
        tok = strtok_r(nullptr, " ", &save);
    return tok ? strtoull(tok, nullptr, 10) : 0;
}

// Per-pid registry: client announces "<starttime> <uid>" in
// EXPECTED_DIR/<announced_pid> before connecting. (Production daemon
// captures the identity per-channel via the system bus instead of a
// filesystem registry; the registry only exists to make the spike's
// expected identity concurrency-safe without a system bus.)
static bool lookupExpected(long pid, unsigned long long &start, long &uid)
{
    char path[128];
    snprintf(path, sizeof(path), "%s/%ld", EXPECTED_DIR, pid);
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    int ok = fscanf(f, "%llu %ld", &start, &uid);
    fclose(f);
    return ok == 2;
}

static gboolean authorize(GDBusAuthObserver *, GIOStream *, GCredentials *creds, gpointer)
{
    long pid = (long)g_credentials_get_unix_pid(creds, nullptr);
    long uid = (long)g_credentials_get_unix_user(creds, nullptr);
    unsigned long long start = pid > 0 ? procStarttime(pid) : 0;
    unsigned long long expStart = 0;
    long expUid = -1;
    bool haveExp = pid > 0 && lookupExpected(pid, expStart, expUid);
    bool accept = haveExp && uid == expUid && start == expStart && start != 0;
    printf("SPIKE-GLIB observer pid=%ld uid=%ld start=%llu expected-registered=%d -> %s\n",
           pid, uid, start, (int)haveExp, accept ? "ACCEPT" : "REJECT");
    fflush(stdout);
    return accept ? TRUE : FALSE;
}

static void onMethod(GDBusConnection *, const gchar *, const gchar *,
                     const gchar *, const gchar *method, GVariant *params,
                     GDBusMethodInvocation *invocation, gpointer)
{
    if (g_strcmp0(method, "Ping") == 0) {
        const char *msg = nullptr;
        g_variant_get(params, "(&s)", &msg);
        gchar *reply = g_strdup_printf("echo:%s", msg);
        g_dbus_method_invocation_return_value(invocation,
                                              g_variant_new("(s)", reply));
        g_free(reply);
    }
}

static const char *NODE_XML =
    "<node><interface name=\"org.example.Spike\">"
    "<method name=\"Ping\"><arg type=\"s\" name=\"msg\" direction=\"in\"/>"
    "<arg type=\"s\" name=\"reply\" direction=\"out\"/></method>"
    "</interface></node>";

static gboolean onNewConnection(GDBusServer *, GDBusConnection *conn, gpointer receiver)
{
    static GDBusNodeInfo *node = nullptr;
    if (!node)
        node = g_dbus_node_info_new_for_xml(NODE_XML, nullptr);
    const GDBusInterfaceInfo *iface =
        g_dbus_node_info_lookup_interface(node, "org.example.Spike");
    static const GDBusInterfaceVTable vtable = { onMethod, nullptr, nullptr };
    g_dbus_connection_register_object(conn, "/org/example/Spike",
                                      (GDBusInterfaceInfo *) iface, &vtable,
                                      nullptr, nullptr, nullptr);
    // Production refs the connection into the Channel; keep it alive.
    g_object_ref(conn);
    long peerPid = -1;
    if (GCredentials *cred = g_dbus_connection_get_peer_credentials(conn))
        peerPid = (long)g_credentials_get_unix_pid(cred, nullptr);
    g_signal_connect(conn, "closed",
                     G_CALLBACK(+[](GDBusConnection *c, bool remote, GError *err, gpointer) {
                         printf("SPIKE-GLIB connection closed remote=%d err=%s\n",
                                (int)remote, err ? err->message : "-");
                         fflush(stdout);
                         g_object_unref(c);
                     }), nullptr);
    // Bridge GLib worker thread -> Qt main thread (queued).
    QMetaObject::invokeMethod((QObject *)receiver, "onChannelAccepted",
                              Qt::QueuedConnection,
                              Q_ARG(QString, QStringLiteral("peer-pid=%1").arg(peerPid)));
    return TRUE;
}

class Receiver : public QObject
{
    Q_OBJECT
public slots:
    void onChannelAccepted(const QString &what)
    {
        QTextStream(stdout) << "SPIKE-GLIB Qt-main-thread: " << what << "\n" << Qt::flush;
    }
};

static void threadMain(Receiver *receiver)
{
    GMainContext *ctx = g_main_context_new();
    mainCtx = ctx;
    g_main_context_push_thread_default(ctx);
    g_mkdir_with_parents(EXPECTED_DIR, 0755);

    GDBusAuthObserver *observer = g_dbus_auth_observer_new();
    g_signal_connect(observer, "authorize-authenticated-peer", G_CALLBACK(authorize), nullptr);
    gchar *guid = g_dbus_generate_guid();
    gchar *addr = g_strdup_printf("unix:dir=%s", SOCK_DIR);
    GError *err = nullptr;
    GDBusServer *server = g_dbus_server_new_sync(addr, G_DBUS_SERVER_FLAGS_NONE, guid, observer, nullptr, &err);
    if (!server) {
        printf("SPIKE-GLIB server failed: %s\n", err ? err->message : "?");
        return;
    }
    const char *clientAddr = g_dbus_server_get_client_address(server);
    printf("SPIKE-GLIB listening %s\n", clientAddr);
    fflush(stdout);
    // Capture socket path for shutdown unlink (address string is
    // owned by the server; copy before teardown).
    gchar *sockPath = nullptr;
    if (clientAddr && g_str_has_prefix(clientAddr, "unix:path="))
        sockPath = g_strdup(clientAddr + strlen("unix:path="));
    g_signal_connect(server, "new-connection", G_CALLBACK(onNewConnection), receiver);
    g_dbus_server_start(server);

    while (!quitFlag.load()) {
        // Block until an event or wakeup (aboutToQuit wakes us).
        g_main_context_iteration(ctx, TRUE);
    }
    printf("SPIKE-GLIB loop exited, stopping server\n");
    fflush(stdout);
    g_dbus_server_stop(server);
    g_clear_object(&server);
    if (sockPath) {
        int rc = unlink(sockPath);
        printf("SPIKE-GLIB shutdown unlink %s -> %d\n", sockPath, rc);
        fflush(stdout);
        g_free(sockPath);
    }
    g_main_context_pop_thread_default(ctx);
    g_main_context_unref(ctx);
    mainCtx = nullptr;
    printf("SPIKE-GLIB thread cleanup complete\n");
    fflush(stdout);
}

int main(int argc, char **argv)
{
    // Block SIGTERM/SIGINT before any threads start; a sigwait watcher
    // thread converts them into a queued Qt quit (clean shutdown path).
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    pthread_sigmask(SIG_BLOCK, &mask, nullptr);

    QCoreApplication app(argc, argv);
    Receiver receiver;

    std::thread watcher([&]() {
        int sig = 0;
        sigwait(&mask, &sig);
        QMetaObject::invokeMethod(&app, "quit", Qt::QueuedConnection);
    });
    watcher.detach();

    // std::thread, not QThread: the GLib loop is blocking foreign
    // work. (QThread::started-slot pattern hangs on shutdown because
    // QThread::run() enters its own exec() after the slot returns -
    // found by the spike hardening run.)
    std::thread worker([&]() { threadMain(&receiver); });

    // Heartbeat proves the Qt main thread stays responsive while the
    // GLib thread serves clients.
    QTimer heartbeat;
    heartbeat.setInterval(1000);
    QObject::connect(&heartbeat, &QTimer::timeout, []() {
        QTextStream(stdout) << "SPIKE-GLIB Qt-heartbeat\n" << Qt::flush;
    });
    heartbeat.start();

    QObject::connect(&app, &QCoreApplication::aboutToQuit, [&]() {
        quitFlag.store(true);
        if (mainCtx)
            g_main_context_wakeup(mainCtx);
    });

    int rc = app.exec();
    worker.join();
    QTextStream(stdout) << "SPIKE-GLIB thread joined, exiting rc=" << rc << "\n" << Qt::flush;
    return rc;
}
#include "server.moc"
