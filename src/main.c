/*
 * sddm-gnome-compat — GNOME lock-screen compatibility daemon for SDDM.
 *
 * Implements the slice of GDM's D-Bus protocol that GNOME Shell needs
 * in order to create and use its native lock screen when SDDM is the
 * display manager:
 *
 *   org.gnome.DisplayManager.Manager          (Version gate, Register*,
 *                                              OpenReauthenticationChannel)
 *   org.gnome.DisplayManager.UserVerifier     (PAM broker on a private
 *                                              per-channel D-Bus server)
 *   org.gnome.DisplayManager.LocalDisplayFactory (switch-user)
 *
 * See RESEARCH.md in this repository for the full source-traced
 * design, threat model and protocol specification.
 *
 * The daemon itself never runs PAM. Each conversation forks a worker
 * (--worker, see worker.c) that performs one reauthentication PAM
 * transaction and relays prompts over a socketpair.
 */
#define _GNU_SOURCE
#include "compat.h"

#include <grp.h>
#include <pwd.h>
#include <sys/prctl.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/wait.h>

#define COMPAT_NAME "org.gnome.DisplayManager"
#define MANAGER_PATH "/org/gnome/DisplayManager/Manager"
#define MANAGER_IFACE "org.gnome.DisplayManager.Manager"
#define FACTORY_PATH "/org/gnome/DisplayManager/LocalDisplayFactory"
#define FACTORY_IFACE "org.gnome.DisplayManager.LocalDisplayFactory"
#define SESSION_PATH "/org/gnome/DisplayManager/Session"
#define VERIFIER_IFACE "org.gnome.DisplayManager.UserVerifier"
#define CHOICELIST_IFACE "org.gnome.DisplayManager.UserVerifier.ChoiceList"
#define CUSTOMJSON_IFACE "org.gnome.DisplayManager.UserVerifier.CustomJSON"
#define LOGIN1_NAME "org.freedesktop.login1"
#define LOGIN1_PATH "/org/freedesktop/login1"
#define LOGIN1_MANAGER_IFACE "org.freedesktop.login1.Manager"
#define LOGIN1_SESSION_IFACE "org.freedesktop.login1.Session"
#define SDDM_NAME "org.freedesktop.DisplayManager"
#define SDDM_SEAT_IFACE "org.freedesktop.DisplayManager.Seat"
#define COMPAT_VERSION "3.6.0"

#define CHANNEL_IDLE_TIMEOUT_SEC 180
#define CONVERSATION_TIMEOUT_SEC 150
#define MAX_FAILED_ATTEMPTS 5
#define MAX_CHANNELS 16
#define MAX_CONVERSATIONS_PER_CHANNEL 4
#define RATE_LIMIT_PER_MIN 10

static const char *MANAGER_XML =
    "<node>"
    "  <interface name=\"org.gnome.DisplayManager.Manager\">"
    "    <method name=\"RegisterDisplay\"/>"
    "    <method name=\"RegisterSession\"/>"
    "    <method name=\"OpenSession\">"
    "      <arg name=\"address\" type=\"s\" direction=\"out\"/>"
    "    </method>"
    "    <method name=\"OpenReauthenticationChannel\">"
    "      <arg name=\"username\" type=\"s\" direction=\"in\"/>"
    "      <arg name=\"address\" type=\"s\" direction=\"out\"/>"
    "    </method>"
    "    <property name=\"Version\" type=\"s\" access=\"read\"/>"
    "  </interface>"
    "</node>";

static const char *SESSION_XML =
    "<node>"
    "  <interface name=\"org.gnome.DisplayManager.UserVerifier\">"
    "    <method name=\"EnableExtensions\">"
    "      <arg name=\"extensions\" type=\"as\" direction=\"in\"/>"
    "    </method>"
    "    <method name=\"BeginVerification\">"
    "      <arg name=\"service_name\" type=\"s\" direction=\"in\"/>"
    "    </method>"
    "    <method name=\"BeginVerificationForUser\">"
    "      <arg name=\"service_name\" type=\"s\" direction=\"in\"/>"
    "      <arg name=\"username\" type=\"s\" direction=\"in\"/>"
    "    </method>"
    "    <method name=\"AnswerQuery\">"
    "      <arg name=\"service_name\" type=\"s\" direction=\"in\"/>"
    "      <arg name=\"answer\" type=\"s\" direction=\"in\"/>"
    "    </method>"
    "    <method name=\"Cancel\"/>"
    "    <signal name=\"ConversationStarted\">"
    "      <arg name=\"service_name\" type=\"s\"/>"
    "    </signal>"
    "    <signal name=\"ConversationStopped\">"
    "      <arg name=\"service_name\" type=\"s\"/>"
    "    </signal>"
    "    <signal name=\"ReauthenticationStarted\">"
    "      <arg name=\"pid_of_caller\" type=\"i\"/>"
    "    </signal>"
    "    <signal name=\"Info\">"
    "      <arg name=\"service_name\" type=\"s\"/>"
    "      <arg name=\"info\" type=\"s\"/>"
    "    </signal>"
    "    <signal name=\"Problem\">"
    "      <arg name=\"service_name\" type=\"s\"/>"
    "      <arg name=\"problem\" type=\"s\"/>"
    "    </signal>"
    "    <signal name=\"InfoQuery\">"
    "      <arg name=\"service_name\" type=\"s\"/>"
    "      <arg name=\"query\" type=\"s\"/>"
    "    </signal>"
    "    <signal name=\"SecretInfoQuery\">"
    "      <arg name=\"service_name\" type=\"s\"/>"
    "      <arg name=\"query\" type=\"s\"/>"
    "    </signal>"
    "    <signal name=\"Reset\"/>"
    "    <signal name=\"ServiceUnavailable\">"
    "      <arg name=\"service_name\" type=\"s\"/>"
    "      <arg name=\"message\" type=\"s\"/>"
    "    </signal>"
    "    <signal name=\"VerificationFailed\">"
    "      <arg name=\"service_name\" type=\"s\"/>"
    "    </signal>"
    "    <signal name=\"VerificationComplete\">"
    "      <arg name=\"service_name\" type=\"s\"/>"
    "    </signal>"
    "  </interface>"
    "  <interface name=\"org.gnome.DisplayManager.UserVerifier.ChoiceList\">"
    "    <method name=\"SelectChoice\">"
    "      <arg name=\"service_name\" type=\"s\" direction=\"in\"/>"
    "      <arg name=\"choice\" type=\"s\" direction=\"in\"/>"
    "    </method>"
    "    <signal name=\"ChoiceQuery\">"
    "      <arg name=\"service_name\" type=\"s\"/>"
    "      <arg name=\"prompt_message\" type=\"s\"/>"
    "      <arg name=\"list\" type=\"a{ss}\"/>"
    "    </signal>"
    "  </interface>"
    "  <interface name=\"org.gnome.DisplayManager.UserVerifier.CustomJSON\">"
    "    <method name=\"Reply\">"
    "      <arg name=\"service_name\" type=\"s\" direction=\"in\"/>"
    "      <arg name=\"reply\" type=\"s\" direction=\"in\"/>"
    "    </method>"
    "    <method name=\"ReportError\">"
    "      <arg name=\"service_name\" type=\"s\" direction=\"in\"/>"
    "      <arg name=\"error\" type=\"s\" direction=\"in\"/>"
    "    </method>"
    "    <signal name=\"Request\">"
    "      <arg name=\"service_name\" type=\"s\"/>"
    "      <arg name=\"protocol\" type=\"s\"/>"
    "      <arg name=\"version\" type=\"u\"/>"
    "      <arg name=\"request\" type=\"s\"/>"
    "    </signal>"
    "  </interface>"
    "</node>";

static const char *FACTORY_XML =
    "<node>"
    "  <interface name=\"org.gnome.DisplayManager.LocalDisplayFactory\">"
    "    <method name=\"CreateTransientDisplay\">"
    "      <arg name=\"id\" type=\"o\" direction=\"out\"/>"
    "    </method>"
    "    <method name=\"CreateUserDisplay\">"
    "      <arg name=\"user\" type=\"s\" direction=\"in\"/>"
    "    </method>"
    "    <method name=\"DestroyUserDisplay\">"
    "      <arg name=\"user\" type=\"s\" direction=\"in\"/>"
    "    </method>"
    "  </interface>"
    "</node>";

/* ------------------------------------------------------------------ */
/* Options / globals                                                  */

typedef struct {
    char *runtime_dir;
    char *pam_service_password;
    gint fail_limit;
    gint fail_window_sec;
    gint rate_window_sec;
    gint conversation_timeout_sec;
} Options;

static Options opt;
static GDBusConnection *system_conn = NULL;
static GMainLoop *main_loop = NULL;
static char *self_exe = NULL;
static GHashTable *channels_by_session; /* session_id -> Channel* */
static guint64 next_channel_id = 1;

typedef struct Channel Channel;
typedef struct Conversation Conversation;

struct Conversation {
    Channel *channel;
    char *service;      /* wire name, e.g. "gdm-password" */
    char *pam_service;  /* local PAM service name */
    GPid pid;
    int sock_fd;        /* socketpair end to worker, -1 when closed */
    guint io_source;
    guint child_watch;
    guint deadline_source;
    GString *rxbuf;
    gboolean pending_answer;
    gboolean started;   /* ConversationStarted emitted */
    gboolean done;      /* result handled / being cleaned up */
    gboolean cleaned;   /* conversation_cleanup() already ran */
};

struct Channel {
    guint64 id;
    char *username;
    uid_t uid;
    pid_t pid;
    int pidfd;
    guint64 starttime;
    char *session_id;
    char *session_path;
    char *seat_name;    /* e.g. "seat0" */
    char *tty;          /* may be "" */
    GDBusServer *server;
    GDBusConnection *client_conn; /* accepted private-bus connection */
    guint verifier_reg;
    guint choice_reg;
    guint customjson_reg;
    gboolean accepted;
    GHashTable *conversations; /* service -> Conversation* */
    guint failed_attempts;
    guint idle_source;
    gint64 created_mono;
};

static void channel_close (Channel *ch);
static void conversation_cleanup (Conversation *conv);
static void emit_verifier_signal (Channel *ch, const char *signal_name,
                                  GVariant *params);
static void record_pam_failure (uid_t uid);
static void clear_pam_failures (uid_t uid);

static GQuark service_unavailable_quark (void)
{
    static volatile gsize q = 0;
    if (q == 0) {
        static const GDBusErrorEntry entries[] = {
            { 0, "org.gnome.DisplayManager.SessionWorker.Error.ServiceUnavailable" },
        };
        g_dbus_error_register_error_domain (
            "org.gnome.DisplayManager.SessionWorker.Error.ServiceUnavailable",
            &q, entries, 1);
    }
    return (GQuark) q;
}

/* ------------------------------------------------------------------ */
/* Small helpers                                                      */

static gboolean
sender_is_alive (Channel *ch)
{
    if (ch->pidfd < 0 || compat_pidfd_exited (ch->pidfd))
        return FALSE;
    /* pid reuse / replacement check */
    return compat_proc_starttime (ch->pid) == ch->starttime;
}

static gboolean
get_peer_pid_uid (GDBusConnection *conn, const char *sender,
                  pid_t *out_pid, uid_t *out_uid)
{
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_sync (
        conn, "org.freedesktop.DBus", "/org/freedesktop/DBus",
        "org.freedesktop.DBus", "GetConnectionCredentials",
        g_variant_new ("(s)", sender), G_VARIANT_TYPE ("(a{sv})"),
        G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &error);
    if (reply == NULL) {
        g_warning ("GetConnectionCredentials(%s) failed: %s",
                   sender, error ? error->message : "unknown");
        g_clear_error (&error);
        return FALSE;
    }
    GVariantIter iter;
    g_variant_iter_init (&iter, g_variant_get_child_value (reply, 0));
    gboolean have_pid = FALSE, have_uid = FALSE;
    const char *key;
    GVariant *val;
    while (g_variant_iter_next (&iter, "{&sv}", &key, &val)) {
        guint32 v = 0;
        if (g_variant_is_of_type (val, G_VARIANT_TYPE ("u")))
            g_variant_get (val, "u", &v);
        else
            continue;
        if (g_strcmp0 (key, "ProcessID") == 0) {
            *out_pid = (pid_t) v;
            have_pid = TRUE;
        } else if (g_strcmp0 (key, "UnixUserID") == 0) {
            *out_uid = (uid_t) v;
            have_uid = TRUE;
        }
    }
    g_variant_unref (reply);
    return have_pid && have_uid;
}

static gboolean
lookup_uid_for_username (const char *username, uid_t *out_uid)
{
    struct passwd pwbuf;
    struct passwd *pw = NULL;
    char buf[1024];
    int rc = getpwnam_r (username, &pwbuf, buf, sizeof buf, &pw);
    if (rc != 0 || pw == NULL)
        return FALSE;
    *out_uid = pw->pw_uid;
    return TRUE;
}

static GVariant *
system_call (const char *dest, const char *path, const char *iface,
             const char *method, GVariant *params,
             const GVariantType *reply_type)
{
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_sync (
        system_conn, dest, path, iface, method, params, reply_type,
        G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &error);
    if (reply == NULL) {
        g_debug ("call %s.%s failed: %s", iface, method,
                 error ? error->message : "unknown");
        g_clear_error (&error);
    }
    return reply;
}

/* ------------------------------------------------------------------ */
/* logind session resolution                                          */

typedef struct {
    char *session_id;
    char *session_path;
    char *seat_name;
    char *tty;
    uid_t uid;
} ResolvedSession;

static void
resolved_session_clear (ResolvedSession *r)
{
    g_clear_pointer (&r->session_id, g_free);
    g_clear_pointer (&r->session_path, g_free);
    g_clear_pointer (&r->seat_name, g_free);
    g_clear_pointer (&r->tty, g_free);
    memset (r, 0, sizeof *r);
}

/* Fetch session properties; validate class/type/seat/state and owner. */
static gboolean
check_session_props (const char *path, uid_t expect_uid,
                     ResolvedSession *out)
{
    GVariant *reply = system_call (
        LOGIN1_NAME, path, "org.freedesktop.DBus.Properties", "GetAll",
        g_variant_new ("(s)", LOGIN1_SESSION_IFACE),
        G_VARIANT_TYPE ("(a{sv})"));
    if (reply == NULL)
        return FALSE;

    GVariant *props = g_variant_get_child_value (reply, 0);
    g_variant_unref (reply);

    const char *klass = NULL, *type = NULL, *state = NULL, *tty = NULL;
    const char *seat_name = NULL, *session_id_str = NULL;
    guint32 session_uid = G_MAXUINT32;
    GVariantIter iter;
    const char *key;
    GVariant *val;
    g_variant_iter_init (&iter, props);
    while (g_variant_iter_next (&iter, "{&sv}", &key, &val)) {
        if (g_strcmp0 (key, "Class") == 0)
            g_variant_get (val, "&s", &klass);
        else if (g_strcmp0 (key, "Type") == 0)
            g_variant_get (val, "&s", &type);
        else if (g_strcmp0 (key, "State") == 0)
            g_variant_get (val, "&s", &state);
        else if (g_strcmp0 (key, "TTY") == 0)
            g_variant_get (val, "&s", &tty);
        else if (g_strcmp0 (key, "Id") == 0)
            g_variant_get (val, "&s", &session_id_str);
        else if (g_strcmp0 (key, "Seat") == 0 &&
                 g_variant_is_of_type (val, G_VARIANT_TYPE ("(so)"))) {
            /* logind Seat property is (seat_id, object_path). */
            const char *seat_path = NULL;
            g_variant_get (val, "(&s&o)", &seat_name, &seat_path);
            (void) seat_path;
        }
        else if (g_strcmp0 (key, "User") == 0 &&
                 g_variant_is_of_type (val, G_VARIANT_TYPE ("(uo)"))) {
            /* logind User property is (uid, object_path). */
            const char *user_path = NULL;
            g_variant_get (val, "(u&o)", &session_uid, &user_path);
            (void) user_path;
        }
    }

    gboolean ok = FALSE;
    if (klass != NULL && g_strcmp0 (klass, "user") == 0 &&
        type != NULL && (g_strcmp0 (type, "wayland") == 0 ||
                         g_strcmp0 (type, "x11") == 0) &&
        state != NULL && (g_strcmp0 (state, "online") == 0 ||
                          g_strcmp0 (state, "active") == 0) &&
        seat_name != NULL && seat_name[0] != '\0' &&
        session_id_str != NULL &&
        session_uid == (guint32) expect_uid) {
        out->session_path = g_strdup (path);
        out->session_id = g_strdup (session_id_str);
        out->seat_name = g_strdup (seat_name);
        out->tty = g_strdup (tty ? tty : "");
        out->uid = (uid_t) session_uid;
        ok = TRUE;
    }
    g_variant_unref (props);
    return ok;
}

static gboolean
resolve_session_for_pid (pid_t pid, uid_t uid, ResolvedSession *out)
{
    GVariant *reply = system_call (
        LOGIN1_NAME, LOGIN1_PATH, LOGIN1_MANAGER_IFACE, "GetSessionByPID",
        g_variant_new ("(u)", (guint32) pid), G_VARIANT_TYPE ("(o)"));
    if (reply == NULL)
        return FALSE;
    const char *path = NULL;
    g_variant_get_child (reply, 0, "&o", &path);
    char *path_copy = g_strdup (path);
    g_variant_unref (reply);
    gboolean ok = check_session_props (path_copy, uid, out);
    g_free (path_copy);
    return ok;
}

/* Fallback when the sender pid is in a user service rather than a
 * session scope (the gnome-shell case): exactly one graphical user
 * session for this uid must exist. */
static gboolean
resolve_session_for_uid (uid_t uid, ResolvedSession *out)
{
    GVariant *reply = system_call (
        LOGIN1_NAME, LOGIN1_PATH, LOGIN1_MANAGER_IFACE, "ListSessionsEx",
        NULL, G_VARIANT_TYPE ("(a(sussussbto))"));
    if (reply == NULL)
        return FALSE;

    GVariant *arr = g_variant_get_child_value (reply, 0);
    g_variant_unref (reply);
    GVariantIter iter;
    g_variant_iter_init (&iter, arr);
    GVariant *entry;
    int candidates = 0;
    char *best_path = NULL;
    while ((entry = g_variant_iter_next_value (&iter)) != NULL) {
        const char *sid = NULL, *uname = NULL, *seat_id = NULL;
        const char *klass = NULL, *tty_name = NULL, *spath = NULL;
        guint32 euid = 0, leader = 0;
        gboolean has_seat = TRUE;
        guint64 idle_t = 0;
        /* (s u s s u s s b t o) per login1 ListSessionsEx documentation;
         * type/state are validated by the follow-up property fetch. */
        g_variant_get (entry, "(&su&s&su&s&sbt&o)", &sid, &euid, &uname,
                       &seat_id, &leader, &klass, &tty_name, &has_seat,
                       &idle_t, &spath);
        (void) sid; (void) uname; (void) has_seat; (void) leader; (void) idle_t;
        if (euid == (guint32) uid && klass != NULL &&
            g_strcmp0 (klass, "user") == 0 &&
            seat_id != NULL && seat_id[0] != '\0') {
            candidates++;
            g_free (best_path);
            best_path = g_strdup (spath);
        }
        g_variant_unref (entry);
    }
    g_variant_unref (arr);
    if (candidates != 1) {
        g_free (best_path);
        return FALSE;
    }
    gboolean ok = check_session_props (best_path, uid, out);
    g_free (best_path);
    return ok;
}

static gboolean
resolve_sender_session (pid_t pid, uid_t uid, ResolvedSession *out)
{
    if (resolve_session_for_pid (pid, uid, out))
        return TRUE;
    resolved_session_clear (out);
    return resolve_session_for_uid (uid, out);
}

static void
logind_unlock_cb (GObject *source_object, GAsyncResult *res, gpointer data)
{
    char *session_id = data;
    GDBusConnection *conn = G_DBUS_CONNECTION (source_object);
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_finish (conn, res, &error);
    if (reply == NULL) {
        g_warning ("logind UnlockSession(%s) failed: %s", session_id,
                   error ? error->message : "unknown");
        g_clear_error (&error);
    } else {
        g_variant_unref (reply);
    }
    g_free (session_id);
}

/* Async on purpose: a sync call here would pump a nested main loop
 * inside the worker I/O callback and let other handlers run (and
 * potentially free the channel) re-entrantly mid-callback. */
static void
logind_unlock_session (const char *session_id)
{
    g_dbus_connection_call (system_conn, LOGIN1_NAME, LOGIN1_PATH,
                            LOGIN1_MANAGER_IFACE, "UnlockSession",
                            g_variant_new ("(s)", session_id), NULL,
                            G_DBUS_CALL_FLAGS_NONE, 5000, NULL,
                            logind_unlock_cb, g_strdup (session_id));
}

/* ------------------------------------------------------------------ */
/* Worker management                                                  */

static void
conv_kill_worker (Conversation *conv)
{
    if (conv->pid > 1)
        kill (conv->pid, SIGTERM);
}

static gboolean
conv_deadline_cb (gpointer user_data)
{
    Conversation *conv = user_data;
    Channel *ch = conv->channel;
    g_warning ("conversation %s timed out, killing worker",
               conv->service);
    if (ch->client_conn != NULL) {
        emit_verifier_signal (ch, "VerificationFailed",
                              g_variant_new ("(s)", conv->service));
        emit_verifier_signal (ch, "ConversationStopped",
                              g_variant_new ("(s)", conv->service));
    }
    conv->done = TRUE;
    conversation_cleanup (conv);
    return G_SOURCE_REMOVE;
}

static void
conversation_cleanup (Conversation *conv)
{
    if (conv->cleaned)
        return;
    conv->cleaned = TRUE;
    if (conv->io_source != 0) {
        g_source_remove (conv->io_source);
        conv->io_source = 0;
    }
    if (conv->child_watch != 0) {
        g_source_remove (conv->child_watch);
        conv->child_watch = 0;
    }
    if (conv->deadline_source != 0) {
        g_source_remove (conv->deadline_source);
        conv->deadline_source = 0;
    }
    if (conv->sock_fd >= 0) {
        close (conv->sock_fd);
        conv->sock_fd = -1;
    }
    if (conv->pid > 1) {
        /* Reap avoidance: child watch removed above, so reap manually
         * if it has exited; otherwise SIGTERM then SIGKILL. */
        int status;
        pid_t r = waitpid (conv->pid, &status, WNOHANG);
        if (r == 0) {
            kill (conv->pid, SIGTERM);
            /* brief grace is handled by PDEATHSIG on daemon exit;
             * a zombie here is reaped by SIGCHLD default? No: GLib
             * child watches are removed, so waitpid blocking with
             * timeout loop: */
            for (int i = 0; i < 20; i++) {
                if (waitpid (conv->pid, &status, WNOHANG) == conv->pid)
                    break;
                g_usleep (50 * 1000);
            }
            kill (conv->pid, SIGKILL);
            waitpid (conv->pid, &status, 0);
        }
        conv->pid = -1;
    }
    g_hash_table_remove (conv->channel->conversations, conv->service);
    g_string_free (conv->rxbuf, TRUE);
    g_free (conv->service);
    g_free (conv->pam_service);
    g_free (conv);
}

static void
conv_child_watch (GPid pid, gint status, gpointer data)
{
    Conversation *conv = data;
    (void) pid; (void) status;
    conv->child_watch = 0;
    if (!conv->done) {
        conv->done = TRUE;
        if (conv->channel->client_conn != NULL) {
            emit_verifier_signal (conv->channel, "VerificationFailed",
                                  g_variant_new ("(s)", conv->service));
            emit_verifier_signal (conv->channel, "ConversationStopped",
                                  g_variant_new ("(s)", conv->service));
        }
    }
    conversation_cleanup (conv);
}

static gboolean
conv_io_cb (int fd, GIOCondition condition, gpointer data)
{
    Conversation *conv = data;
    Channel *ch = conv->channel;
    (void) fd;

    /* Data arriving together with HUP (worker wrote a result frame
     * and exited immediately) must be read first: only treat HUP as
     * EOF when no IN is pending, and re-check HUP after draining. */
    if ((condition & (G_IO_HUP | G_IO_ERR)) && !(condition & G_IO_IN)) {
        goto eof;
    }
    if (condition & G_IO_IN) {
        char buf[4096];
        ssize_t n = read (conv->sock_fd, buf, sizeof buf);
        if (n <= 0)
            goto eof;
        g_string_append_len (conv->rxbuf, buf, (gsize) n);
        /* Parse complete frames. */
        while (conv->rxbuf->len >= 8) {
            guint32 type32, len32;
            memcpy (&type32, conv->rxbuf->str, 4);
            memcpy (&len32, conv->rxbuf->str + 4, 4);
            if (conv->rxbuf->len < 8 + (gsize) len32)
                break;
            char ftype = (char) (unsigned char) type32;
            char *payload = g_malloc (len32 + 1);
            memcpy (payload, conv->rxbuf->str + 8, len32);
            payload[len32] = '\0';
            g_string_erase (conv->rxbuf, 0, 8 + len32);

            if (ftype == FRAME_READY) {
                conv->started = TRUE;
                if (ch->client_conn != NULL)
                    emit_verifier_signal (ch, "ConversationStarted",
                                          g_variant_new ("(s)", conv->service));
            } else if (ftype == FRAME_PROMPT_OFF) {
                conv->pending_answer = TRUE;
                if (ch->client_conn != NULL)
                    emit_verifier_signal (ch, "SecretInfoQuery",
                                          g_variant_new ("(ss)", conv->service, payload));
            } else if (ftype == FRAME_PROMPT_ON) {
                conv->pending_answer = TRUE;
                if (ch->client_conn != NULL)
                    emit_verifier_signal (ch, "InfoQuery",
                                          g_variant_new ("(ss)", conv->service, payload));
            } else if (ftype == FRAME_TEXT_INFO) {
                if (ch->client_conn != NULL)
                    emit_verifier_signal (ch, "Info",
                                          g_variant_new ("(ss)", conv->service, payload));
                frame_write (conv->sock_fd, FRAME_ACK, NULL, 0);
            } else if (ftype == FRAME_ERROR_MSG) {
                if (ch->client_conn != NULL)
                    emit_verifier_signal (ch, "Problem",
                                          g_variant_new ("(ss)", conv->service, payload));
                frame_write (conv->sock_fd, FRAME_ACK, NULL, 0);
            } else if (ftype == FRAME_RESULT_OK) {
                conv->done = TRUE;
                if (ch->client_conn != NULL)
                    emit_verifier_signal (ch, "VerificationComplete",
                                          g_variant_new ("(s)", conv->service));
                /* Load-bearing: Shell deactivates on logind Unlock. */
                clear_pam_failures (ch->uid);
                logind_unlock_session (ch->session_id);
                wipe_free (payload, len32 + 1);
                conversation_cleanup (conv);
                channel_close (ch);
                return G_SOURCE_REMOVE;
            } else if (ftype == FRAME_RESULT_FAIL) {
                conv->done = TRUE;
                if (ch->client_conn != NULL) {
                    emit_verifier_signal (ch, "VerificationFailed",
                                          g_variant_new ("(s)", conv->service));
                    emit_verifier_signal (ch, "ConversationStopped",
                                          g_variant_new ("(s)", conv->service));
                }
                ch->failed_attempts++;
                record_pam_failure (ch->uid);
                gboolean close_channel = ch->failed_attempts >= MAX_FAILED_ATTEMPTS;
                wipe_free (payload, len32 + 1);
                conversation_cleanup (conv);
                if (close_channel)
                    channel_close (ch);
                return G_SOURCE_REMOVE;
            } else if (ftype == FRAME_RESULT_UNAVAIL) {
                conv->done = TRUE;
                if (ch->client_conn != NULL) {
                    emit_verifier_signal (ch, "ServiceUnavailable",
                                          g_variant_new ("(ss)", conv->service, payload));
                    emit_verifier_signal (ch, "ConversationStopped",
                                          g_variant_new ("(s)", conv->service));
                }
                wipe_free (payload, len32 + 1);
                conversation_cleanup (conv);
                return G_SOURCE_REMOVE;
            }
            wipe_free (payload, len32 + 1);
            if (conv->done)
                return G_SOURCE_REMOVE;
        }
        /* Drained available data; a HUP alongside it means the worker
         * is gone with no complete frame pending — treat as EOF. */
        if (condition & (G_IO_HUP | G_IO_ERR))
            goto eof;
    }
    return G_SOURCE_CONTINUE;

eof:
    if (!conv->done) {
        conv->done = TRUE;
        if (ch->client_conn != NULL && conv->started) {
            emit_verifier_signal (ch, "VerificationFailed",
                                  g_variant_new ("(s)", conv->service));
            emit_verifier_signal (ch, "ConversationStopped",
                                  g_variant_new ("(s)", conv->service));
        }
    }
    conversation_cleanup (conv);
    return G_SOURCE_REMOVE;
}

static Conversation *
spawn_worker (Channel *ch, const char *wire_service,
              const char *pam_service)
{
    int sv[2];
    if (socketpair (AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0) {
        g_warning ("socketpair failed: %s", g_strerror (errno));
        return NULL;
    }
    pid_t daemon_pid = getpid (); /* captured pre-fork for the child check */
    pid_t pid = fork ();
    if (pid < 0) {
        g_warning ("fork failed: %s", g_strerror (errno));
        close (sv[0]);
        close (sv[1]);
        return NULL;
    }
    if (pid == 0) {
        /* Child: PAM worker. Reset SIGTERM/SIGINT to default (the
         * daemon's GLib unix-signal handlers are inherited across
         * fork and would otherwise be the disposition until exec),
         * then install PDEATHSIG and verify the parent is still the
         * daemon: if the daemon died between fork() and prctl(),
         * getppid() now names the reaper instead, and we must exit
         * before doing anything (the classic PDEATHSIG race). */
        signal (SIGTERM, SIG_DFL);
        signal (SIGINT, SIG_DFL);
        if (prctl (PR_SET_PDEATHSIG, SIGTERM) < 0)
            _exit (1);
        if (getppid () != daemon_pid)
            _exit (1);
        if (sv[1] != WORKER_FD) {
            dup2 (sv[1], WORKER_FD);
        }
        close (sv[0]);
        for (int fd = 4; fd < 1024; fd++)
            close (fd);
        signal (SIGPIPE, SIG_IGN);
        execl (self_exe, self_exe, "--worker", wire_service, pam_service,
               ch->username, ch->tty && ch->tty[0] ? ch->tty : "-", (char *) NULL);
        _exit (127);
    }
    close (sv[1]);

    Conversation *conv = g_new0 (Conversation, 1);
    conv->channel = ch;
    conv->service = g_strdup (wire_service);
    conv->pam_service = g_strdup (pam_service);
    conv->pid = pid;
    conv->sock_fd = sv[0];
    conv->rxbuf = g_string_new (NULL);
    g_hash_table_insert (ch->conversations, conv->service, conv);
    conv->io_source = g_unix_fd_add (conv->sock_fd, G_IO_IN, conv_io_cb, conv);
    conv->child_watch = g_child_watch_add (pid, conv_child_watch, conv);
    conv->deadline_source = g_timeout_add_seconds (
        opt.conversation_timeout_sec > 0 ? opt.conversation_timeout_sec
                                         : CONVERSATION_TIMEOUT_SEC,
        conv_deadline_cb, conv);
    return conv;
}

/* ------------------------------------------------------------------ */
/* Channel lifecycle                                                  */

static void
channel_close (Channel *ch)
{
    if (ch == NULL || ch->session_id == NULL)
        return;
    /* Remove from the by-session map first (ownership of ch is there;
     * channels are not refcounted elsewhere except callbacks during
     * teardown, which are removed below before freeing). */
    g_hash_table_remove (channels_by_session, ch->session_id);

    if (ch->idle_source != 0) {
        g_source_remove (ch->idle_source);
        ch->idle_source = 0;
    }
    /* Copy conversation list: cleanup removes from hash. */
    GList *convs = g_hash_table_get_values (ch->conversations);
    for (GList *l = convs; l != NULL; l = l->next) {
        Conversation *conv = l->data;
        conv_kill_worker (conv);
    }
    g_list_free (convs);
    /* conversation_cleanup removes each from the hash (destroy fn is
     * conversation_cleanup via hash table destroy below would double-
     * free; instead drain manually): */
    while (g_hash_table_size (ch->conversations) > 0) {
        GHashTableIter iter;
        gpointer key, val;
        g_hash_table_iter_init (&iter, ch->conversations);
        g_hash_table_iter_next (&iter, &key, &val);
        Conversation *conv = val;
        /* Prevent hash destroy-fn double cleanup: steal first. */
        g_hash_table_steal (ch->conversations, key);
        conversation_cleanup (conv);
    }

    if (ch->client_conn != NULL) {
        g_signal_handlers_disconnect_by_data (ch->client_conn, ch);
        g_dbus_connection_close_sync (ch->client_conn, NULL, NULL);
        g_clear_object (&ch->client_conn);
    }
    if (ch->server != NULL) {
        g_dbus_server_stop (ch->server);
        const char *addr = g_dbus_server_get_client_address (ch->server);
        if (addr != NULL && g_str_has_prefix (addr, "unix:path="))
            unlink (addr + strlen ("unix:path="));
        g_clear_object (&ch->server);
    }
    if (ch->pidfd >= 0)
        close (ch->pidfd);
    g_hash_table_destroy (ch->conversations);
    g_free (ch->username);
    g_free (ch->session_id);
    g_free (ch->session_path);
    g_free (ch->seat_name);
    g_free (ch->tty);
    g_free (ch);
}

static gboolean
channel_idle_cb (gpointer data)
{
    Channel *ch = data;
    ch->idle_source = 0;
    g_debug ("channel for session %s idle, closing", ch->session_id);
    channel_close (ch);
    return G_SOURCE_REMOVE;
}

static void
emit_verifier_signal (Channel *ch, const char *signal_name, GVariant *params)
{
    if (ch->client_conn == NULL)
        return;
    g_dbus_connection_emit_signal (ch->client_conn, NULL, SESSION_PATH,
                                   VERIFIER_IFACE, signal_name, params,
                                   NULL);
}

/* ------------------------------------------------------------------ */
/* Rate limiting (per-uid channel creation)                           */

static GHashTable *rate_by_uid; /* uid -> GArray of gint64 timestamps */

static void
array_free_wrapper (gpointer p)
{
    g_array_free ((GArray *) p, TRUE);
}

/* Per-UID PAM failure window, persists across channels so opening a
 * fresh reauthentication channel cannot reset the attempt budget.
 * Bounded: at most fail_limit useful entries per uid are kept (older
 * entries are pruned on every access; an emptied entry is removed).
 * In-memory only: a daemon restart clears it (documented residual —
 * restarting the daemon requires root, i.e. already privileged). */
static GHashTable *fail_by_uid; /* uid -> GArray<gint64> monotonic sec */

/* Remove every timestamp at least window_sec old, preserving the
 * relative order of the survivors and removing expired entries
 * wherever they are in the array. Iterating backwards means each
 * g_array_remove_index() only affects indices already examined.
 * (The previous front-of-array loop used remove_index_fast(), which
 * swaps the last — newest — element into slot 0; the loop then saw a
 * recent timestamp at the front, stopped, and left other expired
 * entries counted indefinitely once several had expired.) */
static void
prune_timestamps (GArray *arr, gint64 now, gint window_sec)
{
    for (gint i = (gint) arr->len - 1; i >= 0; i--) {
        gint64 ts = g_array_index (arr, gint64, (guint) i);
        if (now - ts >= window_sec)
            g_array_remove_index (arr, (guint) i);
    }
}

static gint
prune_failures (uid_t uid)
{
    GArray *arr = g_hash_table_lookup (fail_by_uid, GUINT_TO_POINTER (uid));
    if (arr == NULL)
        return 0;
    gint64 now = g_get_monotonic_time () / 1000000;
    gint window = opt.fail_window_sec > 0 ? opt.fail_window_sec : 120;
    prune_timestamps (arr, now, window);
    gint count = (gint) arr->len;
    if (count == 0)
        g_hash_table_remove (fail_by_uid, GUINT_TO_POINTER (uid));
    return count;
}

static gboolean
fail_limit_reached (uid_t uid)
{
    gint limit = opt.fail_limit > 0 ? opt.fail_limit : MAX_FAILED_ATTEMPTS;
    gint count = prune_failures (uid);
    g_debug ("fail check uid=%u count=%d limit=%d window=%d",
             (guint) uid, count, limit, opt.fail_window_sec);
    return count >= limit;
}

static void
record_pam_failure (uid_t uid)
{
    gint64 now = g_get_monotonic_time () / 1000000;
    GArray *arr = g_hash_table_lookup (fail_by_uid, GUINT_TO_POINTER (uid));
    if (arr == NULL) {
        arr = g_array_new (FALSE, FALSE, sizeof (gint64));
        g_hash_table_insert (fail_by_uid, GUINT_TO_POINTER (uid), arr);
    }
    /* Prune first so the array stays bounded by the window length. */
    (void) prune_failures (uid);
    arr = g_hash_table_lookup (fail_by_uid, GUINT_TO_POINTER (uid));
    if (arr == NULL) {
        arr = g_array_new (FALSE, FALSE, sizeof (gint64));
        g_hash_table_insert (fail_by_uid, GUINT_TO_POINTER (uid), arr);
    }
    if (arr->len < 64)
        g_array_append_val (arr, now);
    g_debug ("pam failure recorded uid=%u count=%u",
             (guint) uid, arr->len);
}

static void
clear_pam_failures (uid_t uid)
{
    g_hash_table_remove (fail_by_uid, GUINT_TO_POINTER (uid));
}

static gboolean
rate_limit_ok (uid_t uid)
{
    gint64 now = g_get_monotonic_time () / 1000000;
    gint window = opt.rate_window_sec > 0 ? opt.rate_window_sec : 60;
    GArray *arr = g_hash_table_lookup (rate_by_uid, GUINT_TO_POINTER (uid));
    if (arr != NULL) {
        prune_timestamps (arr, now, window);
        if (arr->len == 0) {
            /* Drop the emptied entry (recreated below if the attempt
             * is admitted) so the table is bounded by UIDs with
             * recent activity, not every UID ever seen. */
            g_hash_table_remove (rate_by_uid, GUINT_TO_POINTER (uid));
            arr = NULL;
        }
    }
    if (arr != NULL && arr->len >= RATE_LIMIT_PER_MIN)
        return FALSE;
    if (arr == NULL) {
        arr = g_array_new (FALSE, FALSE, sizeof (gint64));
        g_hash_table_insert (rate_by_uid, GUINT_TO_POINTER (uid), arr);
    }
    g_array_append_val (arr, now);
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* UserVerifier (private bus)                                         */

static const char *daemon_only_services[] = {
    "gdm-autologin", "gdm-direct-login", "gdm-launch-environment", NULL
};

static gboolean
service_allowed (const char *service)
{
    if (service == NULL || strchr (service, '/') != NULL)
        return FALSE;
    if (g_ascii_strncasecmp (service, "gdm-", 4) != 0)
        return FALSE;
    for (int i = 0; daemon_only_services[i] != NULL; i++) {
        if (g_ascii_strcasecmp (service, daemon_only_services[i]) == 0)
            return FALSE;
    }
    return TRUE;
}

static Conversation *
find_conversation (Channel *ch, const char *service)
{
    return g_hash_table_lookup (ch->conversations, service);
}

static void
verifier_method_call (GDBusConnection *conn, const char *sender,
                      const char *object_path, const char *interface_name,
                      const char *method_name, GVariant *parameters,
                      GDBusMethodInvocation *invocation, gpointer user_data)
{
    Channel *ch = user_data;
    (void) conn; (void) sender; (void) object_path; (void) interface_name;

    if (g_strcmp0 (method_name, "EnableExtensions") == 0) {
        /* Accept any extension list; export optional interfaces on
         * demand. Password mechanism needs neither. */
        GVariant *arr = g_variant_get_child_value (parameters, 0);
        GVariantIter iter;
        g_variant_iter_init (&iter, arr);
        const char *ext;
        while (g_variant_iter_next (&iter, "&s", &ext)) {
            /* Registration happens in the connection handler below via
             * the channel's stored preference list; here we only record
             * that extensions were enabled. Actual export is done when
             * the client connects (see accept logic) — for simplicity
             * and protocol compatibility we accept-and-ignore. */
            (void) ext;
        }
        g_variant_unref (arr);
        g_dbus_method_invocation_return_value (invocation, NULL);
        return;
    }

    if (g_strcmp0 (method_name, "Cancel") == 0) {
        GList *convs = g_hash_table_get_values (ch->conversations);
        for (GList *l = convs; l != NULL; l = l->next) {
            Conversation *conv = l->data;
            /* Mark done first: the worker's subsequent exit/EOF must
             * not emit a spurious VerificationFailed (GDM emits only
             * ConversationStopped on cancel). Cleanup below kills and
             * reaps the worker synchronously and removes the
             * conversation from the hash immediately. */
            if (ch->client_conn != NULL)
                emit_verifier_signal (ch, "ConversationStopped",
                                      g_variant_new ("(s)", conv->service));
            conv->done = TRUE;
            conversation_cleanup (conv);
        }
        g_list_free (convs);
        g_dbus_method_invocation_return_value (invocation, NULL);
        return;
    }

    if (g_strcmp0 (method_name, "AnswerQuery") == 0) {
        const char *service, *answer;
        g_variant_get (parameters, "(&s&s)", &service, &answer);
        Conversation *conv = find_conversation (ch, service);
        if (conv == NULL || !conv->pending_answer || conv->sock_fd < 0) {
            g_dbus_method_invocation_return_error (invocation,
                G_DBUS_ERROR, G_DBUS_ERROR_FAILED, "no pending question");
            return;
        }
        conv->pending_answer = FALSE;
        gsize alen = strlen (answer);
        char *copy = g_malloc (alen + 1);
        memcpy (copy, answer, alen + 1);
        frame_write (conv->sock_fd, FRAME_ANSWER, copy, alen);
        wipe_free (copy, alen + 1);
        g_dbus_method_invocation_return_value (invocation, NULL);
        return;
    }

    if (g_strcmp0 (method_name, "BeginVerification") == 0 ||
        g_strcmp0 (method_name, "BeginVerificationForUser") == 0) {
        const char *service;
        const char *username = ch->username;
        if (g_strcmp0 (method_name, "BeginVerificationForUser") == 0) {
            g_variant_get (parameters, "(&s&s)", &service, &username);
            uid_t uname_uid;
            if (!lookup_uid_for_username (username, &uname_uid) ||
                uname_uid != ch->uid) {
                g_dbus_method_invocation_return_error (invocation,
                    G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED,
                    "username does not match channel owner");
                return;
            }
        } else {
            g_variant_get (parameters, "(&s)", &service);
        }

        if (!sender_is_alive (ch)) {
            g_dbus_method_invocation_return_error (invocation,
                G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED,
                "channel sender is gone");
            return;
        }
        if (!service_allowed (service)) {
            g_dbus_method_invocation_return_error (invocation,
                G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED,
                "Clients may not start service");
            return;
        }
        const char *pam_service = NULL;
        if (g_strcmp0 (service, "gdm-password") == 0) {
            pam_service = opt.pam_service_password;
        } else {
            /* MVP: fingerprint/smartcard/unknown gdm-* mechanisms are
             * reported unavailable so Shell falls back to password. */
            g_dbus_method_invocation_return_error (invocation,
                service_unavailable_quark (), 0,
                "mechanism not available in compat MVP");
            return;
        }
        if (fail_limit_reached (ch->uid)) {
            /* No PAM attempt is made (and none recorded), so the
             * window drains in bounded time and legitimate recovery
             * is always possible after the cooldown. */
            g_dbus_method_invocation_return_error (invocation,
                G_DBUS_ERROR, G_DBUS_ERROR_FAILED,
                "too many failed authentication attempts");
            return;
        }
        if (find_conversation (ch, service) != NULL ||
            g_hash_table_size (ch->conversations) >= MAX_CONVERSATIONS_PER_CHANNEL) {
            g_dbus_method_invocation_return_error (invocation,
                G_DBUS_ERROR, G_DBUS_ERROR_SPAWN_FAILED,
                "Could not create authentication helper process");
            return;
        }
        Conversation *conv = spawn_worker (ch, service, pam_service);
        if (conv == NULL) {
            g_dbus_method_invocation_return_error (invocation,
                G_DBUS_ERROR, G_DBUS_ERROR_SPAWN_FAILED,
                "Could not create authentication helper process");
            return;
        }
        g_dbus_method_invocation_return_value (invocation, NULL);
        return;
    }

    g_dbus_method_invocation_return_error (invocation,
        G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD,
        "no such method");
}

static GVariant *
verifier_get_property (GDBusConnection *conn, const char *sender,
                       const char *object_path, const char *interface_name,
                       const char *property_name,
                       GError **error, gpointer user_data)
{
    (void) conn; (void) sender; (void) object_path; (void) interface_name;
    (void) user_data;
    g_set_error (error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY,
                 "unknown property %s", property_name);
    return NULL;
}

static GDBusInterfaceVTable verifier_vtable = {
    .method_call = verifier_method_call,
    .get_property = verifier_get_property,
};

static void
choice_method_call (GDBusConnection *conn, const char *sender,
                    const char *object_path, const char *interface_name,
                    const char *method_name, GVariant *parameters,
                    GDBusMethodInvocation *invocation, gpointer user_data)
{
    Channel *ch = user_data;
    (void) conn; (void) sender; (void) object_path; (void) interface_name;
    if (g_strcmp0 (method_name, "SelectChoice") == 0) {
        const char *service, *choice;
        g_variant_get (parameters, "(&s&s)", &service, &choice);
        Conversation *conv = find_conversation (ch, service);
        if (conv == NULL || conv->sock_fd < 0) {
            g_dbus_method_invocation_return_error (invocation,
                G_DBUS_ERROR, G_DBUS_ERROR_FAILED, "no pending question");
            return;
        }
        frame_write (conv->sock_fd, FRAME_ANSWER, choice, strlen (choice));
        conv->pending_answer = FALSE;
        g_dbus_method_invocation_return_value (invocation, NULL);
        return;
    }
    g_dbus_method_invocation_return_error (invocation,
        G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD, "no such method");
}

static const GDBusInterfaceVTable choice_vtable = {
    .method_call = choice_method_call,
};

static void
customjson_method_call (GDBusConnection *conn, const char *sender,
                        const char *object_path, const char *interface_name,
                        const char *method_name, GVariant *parameters,
                        GDBusMethodInvocation *invocation, gpointer user_data)
{
    Channel *ch = user_data;
    (void) conn; (void) sender; (void) object_path; (void) interface_name;
    if (g_strcmp0 (method_name, "Reply") == 0) {
        const char *service, *reply;
        g_variant_get (parameters, "(&s&s)", &service, &reply);
        Conversation *conv = find_conversation (ch, service);
        if (conv == NULL || conv->sock_fd < 0) {
            g_dbus_method_invocation_return_error (invocation,
                G_DBUS_ERROR, G_DBUS_ERROR_FAILED, "no pending question");
            return;
        }
        frame_write (conv->sock_fd, FRAME_ANSWER, reply, strlen (reply));
        conv->pending_answer = FALSE;
        g_dbus_method_invocation_return_value (invocation, NULL);
        return;
    }
    if (g_strcmp0 (method_name, "ReportError") == 0) {
        const char *service, *errmsg;
        g_variant_get (parameters, "(&s&s)", &service, &errmsg);
        Conversation *conv = find_conversation (ch, service);
        g_dbus_method_invocation_return_value (invocation, NULL);
        if (conv != NULL) {
            conv_kill_worker (conv);
            if (ch->client_conn != NULL) {
                emit_verifier_signal (ch, "VerificationFailed",
                                      g_variant_new ("(s)", service));
                emit_verifier_signal (ch, "ConversationStopped",
                                      g_variant_new ("(s)", service));
            }
        }
        (void) errmsg;
        return;
    }
    g_dbus_method_invocation_return_error (invocation,
        G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD, "no such method");
}

static const GDBusInterfaceVTable customjson_vtable = {
    .method_call = customjson_method_call,
};

/* Private-bus connection handling ------------------------------------ */

static gboolean
auth_observer_cb (GDBusAuthObserver *observer, GIOStream *stream,
                  GCredentials *credentials, gpointer user_data)
{
    (void) observer; (void) stream;
    Channel *ch = user_data;
    uid_t uid = g_credentials_get_unix_user (credentials, NULL);
    pid_t pid = g_credentials_get_unix_pid (credentials, NULL);
    if (uid != ch->uid || pid != ch->pid)
        return FALSE;
    if (compat_proc_starttime (pid) != ch->starttime)
        return FALSE;
    if (compat_pidfd_exited (ch->pidfd))
        return FALSE;
    return TRUE;
}

static void
client_closed_cb (GDBusConnection *conn, gboolean remote_peer_vanished,
                  GError *error, gpointer user_data)
{
    (void) conn; (void) remote_peer_vanished; (void) error;
    Channel *ch = user_data;
    g_debug ("channel %" G_GUINT64_FORMAT " client disconnected", ch->id);
    channel_close (ch);
}

static gboolean
server_new_connection_cb (GDBusServer *server, GDBusConnection *conn,
                          gpointer user_data)
{
    (void) server;
    Channel *ch = user_data;
    if (ch->accepted) {
        g_dbus_connection_close_sync (conn, NULL, NULL);
        return FALSE;
    }
    ch->accepted = TRUE;
    ch->client_conn = g_object_ref (conn);

    /* Parse once, never unref: registered objects reference the
     * interface infos owned by the node. */
    static GDBusNodeInfo *session_node = NULL;
    if (session_node == NULL)
        session_node = g_dbus_node_info_new_for_xml (SESSION_XML, NULL);
    const GDBusInterfaceInfo *vinfo =
        g_dbus_node_info_lookup_interface (session_node, VERIFIER_IFACE);
    ch->verifier_reg = g_dbus_connection_register_object (
        conn, SESSION_PATH, (GDBusInterfaceInfo *) vinfo,
        &verifier_vtable, ch, NULL, NULL);
    const GDBusInterfaceInfo *cinfo =
        g_dbus_node_info_lookup_interface (session_node, CHOICELIST_IFACE);
    ch->choice_reg = g_dbus_connection_register_object (
        conn, SESSION_PATH, (GDBusInterfaceInfo *) cinfo,
        &choice_vtable, ch, NULL, NULL);
    const GDBusInterfaceInfo *jinfo =
        g_dbus_node_info_lookup_interface (session_node, CUSTOMJSON_IFACE);
    ch->customjson_reg = g_dbus_connection_register_object (
        conn, SESSION_PATH, (GDBusInterfaceInfo *) jinfo,
        &customjson_vtable, ch, NULL, NULL);

    g_signal_connect (conn, "closed", G_CALLBACK (client_closed_cb), ch);
    g_debug ("channel %" G_GUINT64_FORMAT " accepted from pid %d",
             ch->id, (int) ch->pid);
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* Manager (system bus)                                               */

static void
return_access_denied (GDBusMethodInvocation *invocation, const char *msg)
{
    g_dbus_method_invocation_return_error (invocation,
        G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED, "%s", msg);
}

static void
manager_method_call (GDBusConnection *conn, const char *sender,
                     const char *object_path, const char *interface_name,
                     const char *method_name, GVariant *parameters,
                     GDBusMethodInvocation *invocation, gpointer user_data)
{
    (void) conn; (void) object_path; (void) interface_name; (void) user_data;

    if (g_strcmp0 (method_name, "RegisterSession") == 0 ||
        g_strcmp0 (method_name, "RegisterDisplay") == 0) {
        g_dbus_method_invocation_return_value (invocation, NULL);
        return;
    }
    if (g_strcmp0 (method_name, "OpenSession") == 0) {
        return_access_denied (invocation,
                              "OpenSession is not supported by sddm-gnome-compat");
        return;
    }
    if (g_strcmp0 (method_name, "OpenReauthenticationChannel") != 0) {
        g_dbus_method_invocation_return_error (invocation,
            G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD, "no such method");
        return;
    }

    const char *username = NULL;
    g_variant_get (parameters, "(&s)", &username);

    pid_t pid = -1;
    uid_t uid = (uid_t) -1;
    if (!get_peer_pid_uid (system_conn, sender, &pid, &uid)) {
        return_access_denied (invocation, "cannot determine caller credentials");
        return;
    }
    uid_t want_uid;
    if (!lookup_uid_for_username (username, &want_uid) || want_uid != uid) {
        return_access_denied (invocation, "username does not match caller");
        return;
    }
    if (!rate_limit_ok (uid)) {
        g_dbus_method_invocation_return_error (invocation,
            G_DBUS_ERROR, G_DBUS_ERROR_FAILED,
            "too many reauthentication channels");
        return;
    }
    if (g_hash_table_size (channels_by_session) >= MAX_CHANNELS) {
        g_dbus_method_invocation_return_error (invocation,
            G_DBUS_ERROR, G_DBUS_ERROR_FAILED, "too many channels");
        return;
    }

    int pidfd = compat_pidfd_open (pid);
    if (pidfd < 0) {
        return_access_denied (invocation, "cannot open pidfd for caller");
        return;
    }
    guint64 starttime = compat_proc_starttime (pid);

    ResolvedSession rs = { 0 };
    if (!resolve_sender_session (pid, uid, &rs)) {
        close (pidfd);
        return_access_denied (invocation,
                              "no graphical session for caller");
        return;
    }
    if (compat_pidfd_exited (pidfd) ||
        compat_proc_starttime (pid) != starttime) {
        close (pidfd);
        resolved_session_clear (&rs);
        return_access_denied (invocation, "caller exited during validation");
        return;
    }

    /* One active channel per logind session. */
    Channel *existing = g_hash_table_lookup (channels_by_session, rs.session_id);
    if (existing != NULL)
        channel_close (existing);

    Channel *ch = g_new0 (Channel, 1);
    ch->id = next_channel_id++;
    ch->username = g_strdup (username);
    ch->uid = uid;
    ch->pid = pid;
    ch->pidfd = pidfd;
    ch->starttime = starttime;
    ch->session_id = rs.session_id; rs.session_id = NULL;
    ch->session_path = rs.session_path; rs.session_path = NULL;
    ch->seat_name = rs.seat_name; rs.seat_name = NULL;
    ch->tty = rs.tty; rs.tty = NULL;
    ch->conversations = g_hash_table_new_full (g_str_hash, g_str_equal,
                                               NULL, NULL);
    ch->created_mono = g_get_monotonic_time ();

    GError *error = NULL;
    GDBusAuthObserver *observer = g_dbus_auth_observer_new ();
    g_signal_connect (observer, "authorize-authenticated-peer",
                      G_CALLBACK (auth_observer_cb), ch);
    char *server_addr_yaml = g_strdup_printf ("unix:dir=%s", opt.runtime_dir);
    char *guid = g_dbus_generate_guid ();
    ch->server = g_dbus_server_new_sync (server_addr_yaml, G_DBUS_SERVER_FLAGS_NONE,
                                         guid, observer, NULL, &error);
    g_free (guid);
    g_free (server_addr_yaml);
    g_object_unref (observer);
    if (ch->server == NULL) {
        g_warning ("failed to create private server: %s",
                   error ? error->message : "unknown");
        g_clear_error (&error);
        close (pidfd);
        g_hash_table_destroy (ch->conversations);
        g_free (ch->username);
        g_free (ch->session_id);
        g_free (ch->session_path);
        g_free (ch->seat_name);
        g_free (ch->tty);
        g_free (ch);
        resolved_session_clear (&rs);
        g_dbus_method_invocation_return_error (invocation,
            G_DBUS_ERROR, G_DBUS_ERROR_FAILED,
            "could not create reauthentication channel");
        return;
    }
    const char *client_address = g_dbus_server_get_client_address (ch->server);
    {
        /* Narrowest fs permissions compatible with the legitimate
         * client (gnome-shell, running as the channel user): socket
         * owned by that uid, owner-only. GDM uses 0666 + observer
         * checks; chown+0600 adds a filesystem layer underneath the
         * (unchanged) pid/uid/starttime observer checks.
         * Fail closed: both operations are checked, and unless both
         * succeed the channel is torn down (server stopped, socket
         * unlinked) and no address is returned. The server is not
         * started and the address is not handed out until this
         * succeeds, so a failure leaves no usable socket behind. */
        gboolean socket_secured = FALSE;
        gint socket_errno = 0;
        if (client_address != NULL &&
            g_str_has_prefix (client_address, "unix:path=")) {
            const char *sock_path = client_address + strlen ("unix:path=");
            gint chown_rc;
#ifdef COMPAT_TESTING
            const char *perm_fail = g_getenv ("COMPAT_TEST_SOCKET_PERM_FAIL");
            if (perm_fail != NULL && g_strcmp0 (perm_fail, "chown") == 0) {
                errno = EACCES;
                chown_rc = -1;
            } else
#endif
            chown_rc = chown (sock_path, ch->uid, (gid_t) -1);
            gint chmod_rc = -1;
            if (chown_rc == 0) {
#ifdef COMPAT_TESTING
                if (perm_fail != NULL &&
                    g_strcmp0 (perm_fail, "chmod") == 0) {
                    errno = EACCES;
                    chmod_rc = -1;
                } else
#endif
                chmod_rc = g_chmod (sock_path, 0600);
            }
            if (chown_rc == 0 && chmod_rc == 0)
                socket_secured = TRUE;
            else
                socket_errno = errno;
        }
        if (!socket_secured) {
            g_warning ("refusing insecure private socket for uid %u: %s",
                       (guint) ch->uid,
                       socket_errno != 0 ? g_strerror (socket_errno)
                                         : "no socket path");
            channel_close (ch);
            resolved_session_clear (&rs);
            g_dbus_method_invocation_return_error (invocation,
                G_DBUS_ERROR, G_DBUS_ERROR_FAILED,
                "could not secure reauthentication channel");
            return;
        }
    }
    g_signal_connect (ch->server, "new-connection",
                      G_CALLBACK (server_new_connection_cb), ch);
    g_dbus_server_start (ch->server);

    g_hash_table_insert (channels_by_session, ch->session_id, ch);
    ch->idle_source = g_timeout_add_seconds (CHANNEL_IDLE_TIMEOUT_SEC,
                                             channel_idle_cb, ch);

    char *addr_copy = g_strdup (client_address);
    g_dbus_method_invocation_return_value (invocation,
                                           g_variant_new ("(s)", addr_copy));
    g_free (addr_copy);
    g_debug ("channel %" G_GUINT64_FORMAT " opened for user %s session %s",
             ch->id, username, ch->session_id);
}

static GVariant *
manager_get_property (GDBusConnection *conn, const char *sender,
                      const char *object_path, const char *interface_name,
                      const char *property_name,
                      GError **error, gpointer user_data)
{
    (void) conn; (void) sender; (void) object_path; (void) interface_name;
    (void) user_data;
    if (g_strcmp0 (property_name, "Version") == 0)
        return g_variant_new_string (COMPAT_VERSION);
    g_set_error (error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY,
                 "unknown property %s", property_name);
    return NULL;
}

static const GDBusInterfaceVTable manager_vtable = {
    .method_call = manager_method_call,
    .get_property = manager_get_property,
};

/* ------------------------------------------------------------------ */
/* LocalDisplayFactory (system bus)                                   */

static gboolean
sddm_switch_to_greeter (const char *seat_name)
{
    char *path = g_strdup_printf ("/org/freedesktop/DisplayManager/Seat%s",
                                  seat_name + strlen ("seat"));
    GVariant *reply = system_call (SDDM_NAME, path, SDDM_SEAT_IFACE,
                                   "SwitchToGreeter", NULL, NULL);
    g_free (path);
    if (reply == NULL)
        return FALSE;
    g_variant_unref (reply);
    return TRUE;
}

static void
factory_method_call (GDBusConnection *conn, const char *sender,
                     const char *object_path, const char *interface_name,
                     const char *method_name, GVariant *parameters,
                     GDBusMethodInvocation *invocation, gpointer user_data)
{
    (void) object_path; (void) interface_name; (void) user_data;

    pid_t pid = -1;
    uid_t uid = (uid_t) -1;
    if (!get_peer_pid_uid (system_conn, sender, &pid, &uid)) {
        return_access_denied (invocation, "cannot determine caller credentials");
        return;
    }
    if (g_strcmp0 (method_name, "CreateUserDisplay") == 0 ||
        g_strcmp0 (method_name, "DestroyUserDisplay") == 0) {
        const char *user = NULL;
        g_variant_get (parameters, "(&s)", &user);
        uid_t want_uid;
        if (!lookup_uid_for_username (user, &want_uid) || want_uid != uid) {
            return_access_denied (invocation, "user does not match caller");
            return;
        }
        if (g_strcmp0 (method_name, "DestroyUserDisplay") == 0) {
            /* SDDM has no per-user display destroy; switching to the
             * greeter is the closest supported equivalent and is a
             * no-op concern for switch-user flows. */
            g_dbus_method_invocation_return_value (invocation, NULL);
            return;
        }
    }

    ResolvedSession rs = { 0 };
    if (!resolve_sender_session (pid, uid, &rs)) {
        return_access_denied (invocation, "no graphical session for caller");
        (void) conn;
        return;
    }
    gboolean ok = sddm_switch_to_greeter (rs.seat_name);
    resolved_session_clear (&rs);
    if (!ok) {
        g_dbus_method_invocation_return_error (invocation,
            G_DBUS_ERROR, G_DBUS_ERROR_FAILED,
            "failed to switch to greeter via SDDM");
        return;
    }
    if (g_strcmp0 (method_name, "CreateTransientDisplay") == 0) {
        g_dbus_method_invocation_return_value (
            invocation,
            g_variant_new ("(o)", "/org/gnome/DisplayManager/Displays/0"));
    } else {
        g_dbus_method_invocation_return_value (invocation, NULL);
    }
}

static const GDBusInterfaceVTable factory_vtable = {
    .method_call = factory_method_call,
};

/* ------------------------------------------------------------------ */
/* Name ownership / main                                              */

static void
name_acquired_cb (GDBusConnection *conn, const char *name, gpointer data)
{
    (void) conn; (void) name; (void) data;
    g_message ("owning %s", COMPAT_NAME);
}

static void
name_lost_cb (GDBusConnection *conn, const char *name, gpointer data)
{
    (void) conn; (void) name; (void) data;
    g_warning ("lost %s (is GDM running?)", COMPAT_NAME);
    if (main_loop != NULL)
        g_main_loop_quit (main_loop);
}

static gboolean
sig_cb (gpointer data)
{
    (void) data;
    if (main_loop != NULL)
        g_main_loop_quit (main_loop);
    return G_SOURCE_REMOVE;
}

int worker_main (int argc, char **argv);

int
main (int argc, char **argv)
{
    if (argc > 1 && g_strcmp0 (argv[1], "--worker") == 0)
        return worker_main (argc, argv);

    GOptionEntry entries[] = {
        { "pam-service-password", 0, 0, G_OPTION_ARG_STRING,
          &opt.pam_service_password,
          "PAM service for the password mechanism",
          "SERVICE" },
        { "runtime-dir", 0, 0, G_OPTION_ARG_STRING, &opt.runtime_dir,
          "Private D-Bus socket directory", "DIR" },
        { "fail-limit", 0, 0, G_OPTION_ARG_INT, &opt.fail_limit,
          "Failed PAM attempts per UID before cooldown (default 5)", "N" },
        { "fail-window-sec", 0, 0, G_OPTION_ARG_INT, &opt.fail_window_sec,
          "Failure counting window in seconds (default 120)", "SEC" },
        { "rate-window-sec", 0, 0, G_OPTION_ARG_INT, &opt.rate_window_sec,
          "Channel-creation counting window in seconds (default 60)",
          "SEC" },
        { "conversation-timeout-sec", 0, 0, G_OPTION_ARG_INT,
          &opt.conversation_timeout_sec,
          "Conversation deadline in seconds (default 150)", "SEC" },
        { NULL }
    };
    GError *error = NULL;
    GOptionContext *ctx = g_option_context_new ("- sddm-gnome-compat daemon");
    g_option_context_add_main_entries (ctx, entries, NULL);
    if (!g_option_context_parse (ctx, &argc, &argv, &error)) {
        g_printerr ("option parsing failed: %s\n", error->message);
        return 2;
    }
    g_option_context_free (ctx);

    if (opt.runtime_dir == NULL) {
        const char *env = g_getenv ("COMPAT_RUNTIME_DIR");
        opt.runtime_dir = g_strdup (env ? env : "/run/sddm-gnome-compat/reauth");
    }
    if (opt.pam_service_password == NULL) {
        const char *env = g_getenv ("COMPAT_PAM_SERVICE_PASSWORD");
        opt.pam_service_password = g_strdup (env ? env : "sddm-gnome-unlock-password");
    }
    if (opt.fail_limit == 0) {
        const char *env = g_getenv ("COMPAT_FAIL_LIMIT");
        opt.fail_limit = env ? atoi (env) : MAX_FAILED_ATTEMPTS;
    }
    if (opt.fail_window_sec == 0) {
        const char *env = g_getenv ("COMPAT_FAIL_WINDOW_SEC");
        opt.fail_window_sec = env ? atoi (env) : 120;
    }
    if (opt.rate_window_sec == 0) {
        const char *env = g_getenv ("COMPAT_RATE_WINDOW_SEC");
        opt.rate_window_sec = env ? atoi (env) : 60;
    }
    if (opt.conversation_timeout_sec == 0) {
        const char *env = g_getenv ("COMPAT_CONVERSATION_TIMEOUT_SEC");
        opt.conversation_timeout_sec = env ? atoi (env) : CONVERSATION_TIMEOUT_SEC;
    }

    self_exe = g_file_read_link ("/proc/self/exe", &error);
    if (self_exe == NULL) {
        g_printerr ("cannot resolve own executable: %s\n",
                    error ? error->message : "?");
        return 2;
    }

    /* Runtime dir for private sockets: traversable (0711) like GDM's. */
    if (g_mkdir_with_parents (opt.runtime_dir, 0755) < 0) {
        g_printerr ("cannot create runtime dir %s: %s\n",
                    opt.runtime_dir, g_strerror (errno));
        return 2;
    }
    g_chmod (opt.runtime_dir, 0711);

    /* Remove socket files left by a previous (possibly crashed)
     * daemon instance. Only our own naming pattern is touched. */
    {
        GDir *dir = g_dir_open (opt.runtime_dir, 0, NULL);
        if (dir != NULL) {
            const char *name;
            guint removed = 0;
            while ((name = g_dir_read_name (dir)) != NULL) {
                if (!g_str_has_prefix (name, "dbus-"))
                    continue;
                char *path = g_build_filename (opt.runtime_dir, name, NULL);
                if (unlink (path) == 0)
                    removed++;
                g_free (path);
            }
            g_dir_close (dir);
            if (removed > 0)
                g_message ("cleaned %u stale private socket(s)", removed);
        }
    }

    system_conn = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, &error);
    if (system_conn == NULL) {
        g_printerr ("cannot connect to system bus: %s\n",
                    error ? error->message : "?");
        return 2;
    }

    /* Keys are owned by Channel (freed in channel_close), so no key
     * destroy function here. */
    channels_by_session = g_hash_table_new_full (g_str_hash, g_str_equal,
                                                 NULL, NULL);
    rate_by_uid = g_hash_table_new_full (NULL, NULL, NULL,
                                         array_free_wrapper);
    fail_by_uid = g_hash_table_new_full (NULL, NULL, NULL,
                                         array_free_wrapper);

    GDBusNodeInfo *mnode = g_dbus_node_info_new_for_xml (MANAGER_XML, NULL);
    const GDBusInterfaceInfo *minfo =
        g_dbus_node_info_lookup_interface (mnode, MANAGER_IFACE);
    guint mreg = g_dbus_connection_register_object (
        system_conn, MANAGER_PATH, (GDBusInterfaceInfo *) minfo,
        &manager_vtable, NULL, NULL, NULL);
    if (mreg == 0) {
        g_printerr ("failed to register Manager object\n");
        return 2;
    }
    GDBusNodeInfo *fnode = g_dbus_node_info_new_for_xml (FACTORY_XML, NULL);
    const GDBusInterfaceInfo *finfo =
        g_dbus_node_info_lookup_interface (fnode, FACTORY_IFACE);
    guint freg = g_dbus_connection_register_object (
        system_conn, FACTORY_PATH, (GDBusInterfaceInfo *) finfo,
        &factory_vtable, NULL, NULL, NULL);
    if (freg == 0) {
        g_printerr ("failed to register LocalDisplayFactory object\n");
        return 2;
    }

    guint owner_id = g_bus_own_name_on_connection (
        system_conn, COMPAT_NAME, G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE,
        name_acquired_cb, name_lost_cb, NULL, NULL);
    (void) owner_id;

    g_unix_signal_add (SIGINT, sig_cb, NULL);
    g_unix_signal_add (SIGTERM, sig_cb, NULL);

    main_loop = g_main_loop_new (NULL, FALSE);
    g_main_loop_run (main_loop);

    /* Teardown: close all channels (kills workers). */
    GList *chs = g_hash_table_get_values (channels_by_session);
    for (GList *l = chs; l != NULL; l = l->next)
        channel_close (l->data);
    g_list_free (chs);
    g_hash_table_destroy (channels_by_session);
    g_hash_table_destroy (rate_by_uid);
    g_hash_table_destroy (fail_by_uid);
    return 0;
}
