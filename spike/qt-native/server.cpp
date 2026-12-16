// Spike (Stage 2, throwaway): can a QtDBus QDBusServer validate peer
// pid+uid+starttime at the same strength as the production GDBus
// auth observer, using only public-ish APIs (internalPointer() to the
// underlying libdbus DBusConnection*)?
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusError>
#include <QDBusServer>
#include <QDBusAbstractAdaptor>
#include <QFile>
#include <QTextStream>
#include <dbus/dbus.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdio>

static quint64 procStarttime(long pid)
{
    QFile f(QStringLiteral("/proc/%1/stat").arg(pid));
    if (!f.open(QIODevice::ReadOnly))
        return 0;
    QString s = QString::fromLocal8Bit(f.readAll());
    int idx = s.lastIndexOf(QLatin1Char(')'));
    if (idx < 0)
        return 0;
    QStringList fields = s.mid(idx + 2).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    // fields[0] is field 3 (state); starttime is field 22 -> index 19.
    if (fields.size() <= 19)
        return 0;
    return fields.at(19).toULongLong();
}

class Echo : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.example.Spike")
public Q_SLOTS:
    QString Ping(const QString &msg)
    {
        return QStringLiteral("echo:%1").arg(msg);
    }
};

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QString addr = QStringLiteral("unix:path=/tmp/spike-qt.sock");
    const QString expectedPath = QStringLiteral("/tmp/spike-qt-expected");
    unlink("/tmp/spike-qt.sock");

    QDBusServer server(addr);
    if (!server.isConnected()) {
        QTextStream(stderr) << "server failed: " << server.lastError().message() << "\n";
        return 2;
    }
    QTextStream(stdout) << "SPIKE-SERVER listening " << server.address() << "\n" << Qt::flush;

    QObject::connect(&server, &QDBusServer::newConnection, &app,
                     [&](const QDBusConnection &conn) {
        QTextStream out(stdout);
        out << "SPIKE-SERVER newConnection name=" << conn.name()
            << " connected=" << conn.isConnected() << "\n";

        // Expected peer identity announced by the legitimate client
        // before connecting (mirrors compat daemon capturing caller
        // pid/uid/starttime via the system bus before issuing the
        // private address).
        long expPid = -1; quint64 expStart = 0; long expUid = -1;
        QFile ef(expectedPath);
        if (ef.open(QIODevice::ReadOnly)) {
            QTextStream ts(&ef);
            ts >> expPid >> expStart >> expUid;
        }
        out << "SPIKE-SERVER expected pid=" << expPid << " start=" << expStart
            << " uid=" << expUid << "\n";

        void *ptr = conn.internalPointer();
        out << "SPIKE-SERVER internalPointer=" << ptr << "\n";
        auto *dbus = static_cast<DBusConnection *>(ptr);
        unsigned long peerPid = 0, peerUid = 0;
        bool okPid = dbus && dbus_connection_get_unix_process_id(dbus, &peerPid);
        bool okUid = dbus && dbus_connection_get_unix_user(dbus, &peerUid);
        int fd = -1;
        bool okFd = dbus && dbus_connection_get_unix_fd(dbus, &fd);
        out << "SPIKE-SERVER libdbus peer pid_ok=" << okPid << " pid=" << peerPid
            << " uid_ok=" << okUid << " uid=" << peerUid
            << " fd_ok=" << okFd << " fd=" << fd << "\n";

        // NOTE (spike finding): libdbus get_unix_process_id/user
        // returned FALSE here, but get_unix_fd + SO_PEERCRED gives
        // kernel-authenticated pid/uid - the same underlying source
        // GCredentials uses in production. Use SO_PEERCRED as primary.
        unsigned long credPid = 0, credUid = 0;
        if (fd >= 0) {
            struct ucred cred {};
            socklen_t len = sizeof(cred);
            if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0) {
                credPid = cred.pid; credUid = cred.uid;
            }
        }
        quint64 peerStart = credPid ? procStarttime((long)credPid) : 0;
        out << "SPIKE-SERVER SO_PEERCRED pid=" << credPid << " uid=" << credUid
            << " starttime=" << peerStart << "\n";

        bool accept = fd >= 0 && (long)credPid == expPid
                      && (long)credUid == expUid
                      && peerStart == expStart && peerStart != 0;
        out << (accept ? "SPIKE-SERVER ACCEPT" : "SPIKE-SERVER REJECT") << "\n" << Qt::flush;
        if (accept) {
            static Echo echo;
            QDBusConnection c = conn; // newConnection delivers const&
            c.registerObject(QStringLiteral("/org/example/Spike"), &echo,
                             QDBusConnection::ExportAllSlots);
        } else {
            QDBusConnection::disconnectFromPeer(conn.name());
        }
    });
    return app.exec();
}
#include "server.moc"
