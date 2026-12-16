// Spike client: announces expected pid/starttime/uid, connects
// peer-to-peer, calls Ping. --wrong announces a bogus pid (attacker
// simulation: a same-uid different-pid process).
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusReply>
#include <QFile>
#include <QTextStream>
#include <time.h>
#include <unistd.h>

static quint64 procStarttime()
{
    qlonglong pid = (qlonglong)getpid();
    QFile f(QStringLiteral("/proc/%1/stat").arg(pid));
    if (!f.open(QIODevice::ReadOnly))
        return 0;
    QString s = QString::fromLocal8Bit(f.readAll());
    int idx = s.lastIndexOf(QLatin1Char(')'));
    QStringList fields = s.mid(idx + 2).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    return fields.size() > 19 ? fields.at(19).toULongLong() : 0;
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    bool wrong = app.arguments().contains(QStringLiteral("--wrong"));
    qlonglong pid = (qlonglong)getpid();
    quint64 start = procStarttime();
    long announcePid = wrong ? pid + 999999 : pid;

    QFile ef(QStringLiteral("/tmp/spike-qt-expected"));
    if (!ef.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QTextStream(stderr) << "cannot write expected file\n";
        return 2;
    }
    QTextStream(&ef) << announcePid << " " << start << " " << (long)getuid() << "\n";
    ef.close();

    QDBusConnection conn = QDBusConnection::connectToPeer(
        QStringLiteral("unix:path=/tmp/spike-qt.sock"),
        QStringLiteral("spike-client"));
    QTextStream out(stdout);
    out << "SPIKE-CLIENT pid=" << pid << " start=" << start
        << " wrong=" << wrong << " connected=" << conn.isConnected()
        << " name=" << conn.name() << "\n" << Qt::flush;
    if (!conn.isConnected())
        return 3;

    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString(), QStringLiteral("/org/example/Spike"),
        QStringLiteral("org.example.Spike"), QStringLiteral("Ping"));
    msg << QStringLiteral("hello");
    // Server registers the object from its newConnection handler;
    // that can lag the client's first call - retry briefly.
    QDBusReply<QString> reply;
    for (int attempt = 0; attempt < 20; attempt++) {
        reply = conn.call(msg, QDBus::Block, 500);
        if (reply.isValid() || attempt == 19)
            break;
        app.processEvents();
        struct timespec ts {0, 100 * 1000 * 1000};
        nanosleep(&ts, nullptr);
    }
    if (reply.isValid())
        out << "SPIKE-CLIENT REPLY " << reply.value() << "\n";
    else
        out << "SPIKE-CLIENT ERROR " << reply.error().name() << ": "
            << reply.error().message() << "\n";
    return reply.isValid() ? 0 : 4;
}
