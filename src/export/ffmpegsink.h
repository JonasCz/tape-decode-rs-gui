// ffmpeg subprocess sink (plan §4.8): video as yuv4mpegpipe on stdin, aligned
// PCM audio on a second input (an anonymous pipe as pipe:3 on Linux/macOS, a
// named pipe on Windows).
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

class QProcess;
class QLocalServer;
class QLocalSocket;

QString findFfmpeg(const QString &configured = QString());

class FfmpegSink
{
public:
    FfmpegSink();
    ~FfmpegSink();
    // Placeholder in args for audio input i's URL (replaced by "pipe:<3+i>" or
    // a Windows named pipe). Video is always "pipe:0".
    static QString audioInputPlaceholder(int i) { return QStringLiteral("{AUDIO%1}").arg(i); }
    bool start(const QString &ffmpeg, const QStringList &args, int audioInputs, QString *error);
    // Blocking writes with back-pressure; false once ffmpeg died.
    bool writeVideo(const QByteArray &data);
    bool writeAudio(int input, const QByteArray &data);
    // Close the inputs and wait for ffmpeg to exit. Returns its exit code (or -1).
    int finish(int timeoutMs = -1);
    void kill();
    qint64 processId() const; // 0 when not running
    QString log() const; // ffmpeg's stderr so far
    QStringList commandLine() const { return m_cmd; }

private:
    struct AudioPipe
    {
        int fd = -1;                           // Unix: write end
        std::unique_ptr<QLocalServer> server;  // Windows
        std::thread thread;
        std::mutex mutex;
        std::condition_variable cv;
        std::deque<QByteArray> queue;
        size_t queued = 0;
        bool closed = false;
        bool failed = false;
    };
    void audioWriterLoop(AudioPipe *pipe);
    void closeAudio(bool abort);
    std::unique_ptr<QProcess> m_proc;
    QStringList m_cmd;
    std::vector<std::unique_ptr<AudioPipe>> m_audio;
    mutable std::mutex m_logMutex;
    QByteArray m_log;
};
