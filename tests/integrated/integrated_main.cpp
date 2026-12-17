/*
 * integrated_main.cpp — test host for the embedded GNOME compat
 * subsystem (Stage 3 regression tests).
 *
 * Mimics DaemonApp's embedding exactly: QCoreApplication + production
 * GnomeCompatBridge (same class DaemonApp uses), SIGTERM/SIGINT via
 * sigwait watcher -> queued quit -> aboutToQuit -> bridge stop.
 * Accepts the standalone harness CLI: --runtime-dir DIR (forwarded
 * via COMPAT_RUNTIME_DIR env, which the C subsystem honors when no
 * config value is set).
 *
 * Bridge events are appended to $COMPAT_BRIDGE_LOG (if set) as
 * "BRIDGE <event> pid=<pid> mainthread=<0|1>" for the test suite.
 * Built only for tests (COMPAT_TESTING); never shipped.
 */
#include "GnomeCompatBridge.h"
#include "gnome/gnome-compat.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusInterface>
#include <QDebug>
#include <QFile>
#include <QMetaObject>
#include <QTextStream>
#include <QThread>

#include <csignal>
#include <cstdio>
#include <pthread.h>
#include <thread>

class BridgeLogger : public QObject {
    Q_OBJECT
public slots:
    void onEvent(const QString &what, qint64 pid, const QString &name)
    {
        bool mainThread = QThread::currentThread() == thread();
        QTextStream(stdout) << "BRIDGE " << what << " pid=" << pid
                            << " mainthread=" << (mainThread ? 1 : 0) << "\n"
                            << Qt::flush;
        if (const char *logPath = getenv("COMPAT_BRIDGE_LOG")) {
            QFile f(QString::fromLocal8Bit(logPath));
            if (f.open(QIODevice::Append | QIODevice::Text)) {
                QTextStream ts(&f);
                ts << "BRIDGE " << what << " name=" << name << " pid=" << pid
                   << " mainthread=" << (mainThread ? 1 : 0) << "\n";
            }
        }
    }
};

// Test override: no SeatManager in the harness — drive the fake
// SDDM Seat on the private bus (logs SWITCH_GREETER for the suite).
class TestBridge : public SDDM::GnomeCompatBridge {
protected:
    bool ensureGreeterDisplay(const QString &seatName, QString *displayPath) override
    {
        QString seatPath = QStringLiteral("/org/freedesktop/DisplayManager/Seat");
        if (seatName.startsWith(QLatin1String("seat")))
            seatPath += seatName.mid(4);
        QDBusInterface seatIface(QStringLiteral("org.freedesktop.DisplayManager"), seatPath,
                                 QStringLiteral("org.freedesktop.DisplayManager.Seat"),
                                 QDBusConnection::systemBus());
        seatIface.call(QStringLiteral("SwitchToGreeter"));
        *displayPath = QStringLiteral("/org/gnome/DisplayManager/Displays/%1_test").arg(seatName);
        return true;
    }
};

int main(int argc, char **argv)
{
    // Parse --runtime-dir like the standalone harness expects.
    for (int i = 1; i + 1 < argc; i++) {
        if (QString::fromLocal8Bit(argv[i]) == QLatin1String("--runtime-dir"))
            setenv("COMPAT_RUNTIME_DIR", argv[i + 1], 1);
    }

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    pthread_sigmask(SIG_BLOCK, &mask, nullptr);

    QCoreApplication app(argc, argv);

    std::thread watcher([&]() {
        int sig = 0;
        sigwait(&mask, &sig);
        QMetaObject::invokeMethod(&app, "quit", Qt::QueuedConnection);
    });
    watcher.detach();

    BridgeLogger logger;
    TestBridge bridge;
    QObject::connect(&bridge, &SDDM::GnomeCompatBridge::channelOpened, &logger,
            [&](qint64 pid) { logger.onEvent(QStringLiteral("channel-opened"), pid, QString()); });
    QObject::connect(&bridge, &SDDM::GnomeCompatBridge::channelClosed, &logger,
            [&](qint64 pid) { logger.onEvent(QStringLiteral("channel-closed"), pid, QString()); });
    QObject::connect(&bridge, &SDDM::GnomeCompatBridge::nameAcquired, &logger,
            [&]() { logger.onEvent(QStringLiteral("name-acquired"), 0, QString()); });
    QObject::connect(&bridge, &SDDM::GnomeCompatBridge::nameLost, &logger,
            [&]() { logger.onEvent(QStringLiteral("name-lost"), 0, QString()); });
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &bridge, &SDDM::GnomeCompatBridge::stop);

    if (!bridge.start()) {
        qWarning() << "integrated test: subsystem failed to start";
        return 2;
    }
    return app.exec();
}

#include "integrated_main.moc"
