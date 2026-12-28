#include "export/ffmpegsink.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QStandardPaths>
#include <QUuid>

#ifndef Q_OS_WIN
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
#endif

QString findFfmpeg(const QString &configured)
{
    if (!configured.isEmpty() && QFileInfo(configured).isExecutable())
        return configured;
    if (!configured.isEmpty()) {
        const QString inPath = QStandardPaths::findExecutable(configured); // a bare name such as "ffmpeg7"
        if (!inPath.isEmpty())
            return inPath;
    }
    const QString env = qEnvironmentVariable("TDGUI_FFMPEG");
    if (!env.isEmpty() && QFileInfo(env).isExecutable())
        return env;
#ifdef Q_OS_WIN
    const QString exe = QStringLiteral("ffmpeg.exe");
#else
    const QString exe = QStringLiteral("ffmpeg");
#endif
    const QString appDir = QCoreApplication::applicationDirPath();
    for (const QString &c : {appDir + QLatin1Char('/') + exe, appDir + QStringLiteral("/../Resources/bin/") + exe,
                             appDir + QStringLiteral("/../lib/tape-decode-gui/") + exe}) {
        if (QFileInfo(c).isExecutable())
            return QFileInfo(c).canonicalFilePath();
    }
    return QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
}

FfmpegSink::FfmpegSink() = default;

FfmpegSink::~FfmpegSink()
{
    kill();
}

bool FfmpegSink::start(const QString &ffmpeg, const QStringList &argsIn, int audioInputs, QString *error)
{
    QStringList args = argsIn;
    m_proc = std::make_unique<QProcess>();
    m_proc->setProcessChannelMode(QProcess::SeparateChannels);
    for (int i = 0; i < audioInputs; ++i)
        m_audio.push_back(std::make_unique<AudioPipe>());
#ifdef Q_OS_WIN
    for (int i = 0; i < audioInputs; ++i) {
        const QString name = QStringLiteral("tdgui-audio-%1").arg(QUuid::createUuid().toString(QUuid::Id128));
        m_audio[i]->server = std::make_unique<QLocalServer>();
        if (!m_audio[i]->server->listen(name)) {
            if (error)
                *error = m_audio[i]->server->errorString();
            return false;
        }
        args.replaceInStrings(audioInputPlaceholder(i), QStringLiteral("\\\\.\\pipe\\") + name);
    }
#else
    std::vector<int> readFds;
    for (int i = 0; i < audioInputs; ++i) {
        int fds[2] = {-1, -1};
        if (::pipe(fds) != 0) {
            if (error)
                *error = QStringLiteral("pipe() failed");
            return false;
        }
        ::fcntl(fds[1], F_SETFD, FD_CLOEXEC);
        ::fcntl(fds[0], F_SETFD, FD_CLOEXEC); // dup2 in the child clears it on the copy
        readFds.push_back(fds[0]);
        m_audio[i]->fd = fds[1];
        args.replaceInStrings(audioInputPlaceholder(i), QStringLiteral("pipe:%1").arg(3 + i));
    }
    if (audioInputs > 0) {
        // Move the read ends to 3, 4, ... in the child. Go through high fds first
        // so a read end that already sits on a target number is not clobbered.
        m_proc->setChildProcessModifier([readFds] {
            std::vector<int> tmp;
            for (int fd : readFds)
                tmp.push_back(::fcntl(fd, F_DUPFD, 100));
            for (size_t i = 0; i < tmp.size(); ++i)
                ::dup2(tmp[i], int(3 + i));
        });
        ::signal(SIGPIPE, SIG_IGN);
    }
#endif
    m_cmd = QStringList{ffmpeg} + args;
    QObject::connect(m_proc.get(), &QProcess::readyReadStandardError, [this] {
        std::lock_guard<std::mutex> l(m_logMutex);
        m_log += m_proc->readAllStandardError();
        if (m_log.size() > 1 << 20)
            m_log = m_log.right(1 << 19);
    });
    m_proc->start(ffmpeg, args);
    const bool started = m_proc->waitForStarted(10000);
#ifndef Q_OS_WIN
    for (int fd : readFds)
        ::close(fd);
#endif
    if (!started) {
        if (error)
            *error = QStringLiteral("cannot start %1: %2").arg(ffmpeg, m_proc->errorString());
        closeAudio(true);
        return false;
    }
    for (auto &p : m_audio) {
        AudioPipe *raw = p.get();
        p->thread = std::thread([this, raw] { audioWriterLoop(raw); });
    }
    return true;
}

void FfmpegSink::audioWriterLoop(AudioPipe *p)
{
#ifdef Q_OS_WIN
    // ffmpeg connects to the named pipe when it opens that input.
    QLocalSocket *sock = nullptr;
    for (int i = 0; i < 600 && !sock; ++i) {
        if (p->server->waitForNewConnection(100))
            sock = p->server->nextPendingConnection();
        std::lock_guard<std::mutex> l(p->mutex);
        if (p->failed)
            break;
    }
#endif
    for (;;) {
        QByteArray chunk;
        {
            std::unique_lock<std::mutex> l(p->mutex);
            p->cv.wait(l, [p] { return !p->queue.empty() || p->closed; });
            if (p->queue.empty())
                break;
            chunk = std::move(p->queue.front());
            p->queue.pop_front();
            p->queued -= size_t(chunk.size());
        }
        p->cv.notify_all();
        bool ok = true;
#ifdef Q_OS_WIN
        if (!sock)
            ok = false;
        else {
            qint64 off = 0;
            while (ok && off < chunk.size()) {
                const qint64 n = sock->write(chunk.constData() + off, chunk.size() - off);
                ok = n >= 0 && sock->waitForBytesWritten(30000);
                off += std::max<qint64>(0, n);
            }
        }
#else
        qint64 off = 0;
        while (off < chunk.size()) {
            const ssize_t n = ::write(p->fd, chunk.constData() + off, size_t(chunk.size() - off));
            if (n < 0) {
                if (errno == EINTR)
                    continue;
                ok = false;
                break;
            }
            off += n;
        }
#endif
        if (!ok) {
            std::lock_guard<std::mutex> l(p->mutex);
            p->failed = true;
            p->queue.clear();
            p->queued = 0;
            p->cv.notify_all();
            break;
        }
    }
#ifdef Q_OS_WIN
    if (sock) {
        sock->flush();
        sock->disconnectFromServer();
        delete sock;
    }
#else
    if (p->fd >= 0) {
        ::close(p->fd);
        p->fd = -1;
    }
#endif
}

bool FfmpegSink::writeVideo(const QByteArray &data)
{
    if (!m_proc || m_proc->state() != QProcess::Running)
        return false;
    qint64 off = 0;
    while (off < data.size()) {
        const qint64 n = m_proc->write(data.constData() + off, std::min<qint64>(data.size() - off, 1 << 20));
        if (n < 0)
            return false;
        off += n;
        // Back-pressure: keep at most a few MB in Qt's write buffer.
        while (m_proc->bytesToWrite() > (8 << 20)) {
            if (!m_proc->waitForBytesWritten(30000) || m_proc->state() != QProcess::Running)
                return false;
        }
    }
    QCoreApplication::processEvents(); // collect stderr
    return m_proc->state() == QProcess::Running;
}

bool FfmpegSink::writeAudio(int input, const QByteArray &data)
{
    if (input < 0 || input >= int(m_audio.size()))
        return false;
    AudioPipe *p = m_audio[size_t(input)].get();
    std::unique_lock<std::mutex> l(p->mutex);
    // Bound the queue (~4 MB) so audio cannot run away from video.
    p->cv.wait(l, [p] { return p->queued < (4u << 20) || p->failed; });
    if (p->failed)
        return false;
    p->queue.push_back(data);
    p->queued += size_t(data.size());
    l.unlock();
    p->cv.notify_all();
    return true;
}

void FfmpegSink::closeAudio(bool abort)
{
    for (auto &p : m_audio) {
        {
            std::lock_guard<std::mutex> l(p->mutex);
            p->closed = true;
            if (abort) {
                p->failed = true;
                p->queue.clear();
                p->queued = 0;
            }
        }
        p->cv.notify_all();
    }
    for (auto &p : m_audio) {
        if (p->thread.joinable())
            p->thread.join();
#ifndef Q_OS_WIN
        if (p->fd >= 0) {
            ::close(p->fd);
            p->fd = -1;
        }
#endif
    }
}

int FfmpegSink::finish(int timeoutMs)
{
    if (!m_proc)
        return -1;
    while (m_proc->bytesToWrite() > 0 && m_proc->state() == QProcess::Running)
        m_proc->waitForBytesWritten(1000);
    m_proc->closeWriteChannel();
    closeAudio(false);
    if (!m_proc->waitForFinished(timeoutMs)) {
        m_proc->kill();
        m_proc->waitForFinished(5000);
    }
    {
        std::lock_guard<std::mutex> l(m_logMutex);
        m_log += m_proc->readAllStandardError();
    }
    const int code = m_proc->exitStatus() == QProcess::NormalExit ? m_proc->exitCode() : -1;
    m_proc.reset();
    m_audio.clear();
    return code;
}

void FfmpegSink::kill()
{
    if (m_proc) {
        m_proc->kill();
        m_proc->waitForFinished(5000);
    }
    closeAudio(true);
    m_audio.clear();
    m_proc.reset();
}

qint64 FfmpegSink::processId() const
{
    return m_proc ? m_proc->processId() : 0;
}

QString FfmpegSink::log() const
{
    std::lock_guard<std::mutex> l(m_logMutex);
    return QString::fromUtf8(m_log);
}
