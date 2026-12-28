#include "jobs/jobsinstance.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QLocalSocket>
#include <QObject>
#include <QProcess>
#include <QStandardPaths>
#include <QThread>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

bool JobsInstance::launch(QString *error)
{
    QProcess p;
    p.setProgram(QCoreApplication::applicationFilePath());
    p.setArguments({QStringLiteral("--jobs")});
#ifdef Q_OS_WIN
    // Not the lowered priority of an export running here (runAtPriority).
    p.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *args) { args->flags |= NORMAL_PRIORITY_CLASS; });
#endif
    if (p.startDetached())
        return true;
    if (error)
        *error = QObject::tr("Could not start %1").arg(QDir::toNativeSeparators(p.program()));
    return false;
}

bool JobsInstance::acquire(QString *error)
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir().mkpath(dir);
    const QString lockPath = dir + QStringLiteral("/jobs-window.lock");
    // Pipe names are shared by all users of the computer: one name per user.
    const QString name = QStringLiteral("tape-decode-gui-jobs-")
        + QString::fromLatin1(QCryptographicHash::hash(lockPath.toUtf8(), QCryptographicHash::Sha1).toHex().left(12));
    m_lock = std::make_unique<QLockFile>(lockPath);
    m_lock->setStaleLockTime(0); // held as long as the window is open; a dead owner's is taken over
    // Another process may be just starting (not listening yet) or ending.
    QDeadlineTimer deadline(10000);
    do {
        if (m_lock->tryLock(0)) {
            QLocalServer::removeServer(name); // left by a crash (Unix)
            m_server.setSocketOptions(QLocalServer::UserAccessOption);
            m_server.listen(name);
            return true;
        }
        QLocalSocket s;
        s.connectToServer(name);
        if (s.waitForConnected(500)) {
#ifdef Q_OS_WIN
            AllowSetForegroundWindow(ASFW_ANY); // this process was just started by the user, the other was not
#endif
            s.write("show\n");
            s.waitForBytesWritten(1000);
            s.waitForDisconnected(3000); // the other one has seen it
            return false;
        }
        QThread::msleep(50);
    } while (!deadline.hasExpired());
    if (error)
        *error = QObject::tr("The Jobs window is already open but does not respond.");
    return false;
}

void JobsInstance::onShowRequested(const std::function<void()> &fn)
{
    QObject::connect(&m_server, &QLocalServer::newConnection, &m_server, [this, fn] {
        while (QLocalSocket *s = m_server.nextPendingConnection()) {
            // Wait for the message: the sender may set the foreground right only then.
            s->waitForReadyRead(500);
            s->disconnectFromServer();
            s->deleteLater();
        }
        fn();
    });
}
