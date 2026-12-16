// Spike (Stage 2, throwaway): a Qt launcher that spawns the existing
// sddm-gnome-compat binary as a supervised child (the transitional
// option), watching bus-name ownership and restarting the child on
// crash. Demonstrates ordering/supervision without a systemd unit.
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QFile>
#include <QProcess>
#include <QTextStream>
#include <QTimer>

static QTextStream out(stdout);
static bool stopping = false;
static int restarts = 0;

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QStringList args = app.arguments();
    QString bin = args.value(1, QStringLiteral("/usr/libexec/sddm-gnome-compat"));

    QProcess child;
    child.setProcessChannelMode(QProcess::ForwardedChannels);

    auto startChild = [&]() {
        out << "SPIKE-LAUNCHER starting " << bin << "\n" << Qt::flush;
        child.start(bin);
    };
    QObject::connect(&child, &QProcess::finished, &app,
                     [&](int code, QProcess::ExitStatus st) {
        out << "SPIKE-LAUNCHER child finished code=" << code
            << " status=" << (st == QProcess::CrashExit ? "crash" : "normal")
            << " stopping=" << stopping << "\n" << Qt::flush;
        if (!stopping) {
            if (++restarts > 5) {
                out << "SPIKE-LAUNCHER giving up after 5 restarts\n" << Qt::flush;
                app.quit();
                return;
            }
            QTimer::singleShot(500, &app, startChild);
        }
    });
    QObject::connect(&child, &QProcess::started, &app, [&]() {
        out << "SPIKE-LAUNCHER child started pid=" << child.processId() << "\n" << Qt::flush;
        // Record child pid for harness kill -9 test.
        QFile f(QStringLiteral("/tmp/spike-launcher-child.pid"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
            f.write(QByteArray::number(child.processId()));
    });

    QTimer poll;
    bool wasOwned = false;
    QObject::connect(&poll, &QTimer::timeout, &app, [&]() {
        bool owned = QDBusConnection::systemBus().interface()->isServiceRegistered(
            QStringLiteral("org.gnome.DisplayManager"));
        if (owned != wasOwned) {
            out << "SPIKE-LAUNCHER name-owned=" << owned << "\n" << Qt::flush;
            wasOwned = owned;
        }
    });
    poll.start(200);

    QObject::connect(&app, &QCoreApplication::aboutToQuit, [&]() {
        stopping = true;
        if (child.state() != QProcess::NotRunning) {
            child.terminate();
            if (!child.waitForFinished(5000))
                child.kill();
        }
        out << "SPIKE-LAUNCHER stopped, restarts=" << restarts << "\n" << Qt::flush;
    });

    startChild();
    return app.exec();
}
