#include "jobs/jobrunner.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QTextStream>
#include <QThread>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <mutex>
#include <thread>

#include "export/diskspace.h"
#include "export/exportjob.h"
#include "export/exportplan.h"
#include "jobs/jobqueue.h"
#include "jobs/jobspec.h"

namespace {

std::atomic<bool> g_stop{false};

void onSignal(int)
{
    g_stop = true;
}

bool stopRequested(const RunnerOptions &o)
{
    return o.stop ? o.stop->load() : g_stop.load();
}

std::mutex g_outMutex;
void print(const QString &line)
{
    std::lock_guard<std::mutex> l(g_outMutex);
    QTextStream(stdout) << QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss ")) << line << "\n" << Qt::flush;
}

// Runs one claimed job; returns true on success (or when interrupted and
// handed back to the queue).
bool runOne(const RunnerOptions &o, JobQueue &queue, const QueueJob &job)
{
    auto say = [&o](const QString &line) {
        if (!o.stop)
            print(line);
    };
    const QString tag = job.name.isEmpty() ? job.id : job.name;
    JobContext ctx;
    QString err;
    if (!openJobContext(job.spec, &ctx, &err)) {
        say(tag + QStringLiteral(": failed: ") + err);
        queue.finish(job.id, QStringLiteral("failed"), err);
        return false;
    }
    ExportSettings es;
    QStringList cmd;
    if (!prepareExport(ctx.export_, ctx.export_.range, ctx.output, {}, &es, &cmd, &err)) {
        say(tag + QStringLiteral(": failed: ") + err);
        queue.finish(job.id, QStringLiteral("failed"), err);
        return false;
    }
    if (o.priority)
        es.priority = exportPriorityFromName(o.priority());
    say(tag + QStringLiteral(": exporting to ") + es.outputPath);
    {
        // Headless: no question; warn, and rely on the low-space pause.
        const QString dir = QFileInfo(es.outputPath).absolutePath();
        const qint64 free = diskspace::freeBytes(dir);
        const qint64 need = es.estimatedBytes;
        if (free >= 0 && need > free)
            say(tag + QStringLiteral(": warning: needs about %1, only %2 free on %3")
                          .arg(diskspace::formatBytes(double(need)), diskspace::formatBytes(double(free)), diskspace::volumeRoot(dir)));
    }
    ExportJob exportJob(ctx.export_.source, ctx.export_.spec, es);

    // Heartbeat thread: keeps the claim alive (also while ffmpeg finishes) and
    // picks up abort requests from the queue file.
    std::atomic<double> fraction{0};
    std::atomic<qint64> frames{0};
    std::atomic<double> fps{0};
    std::atomic<bool> running{true};
    std::atomic<bool> abortedByQueue{false};
    std::mutex m;
    std::condition_variable cv;
    QString note; // guarded by m
    QObject::connect(&exportJob, &ExportJob::pausedChanged, [&](bool paused, const QString &msg) {
        say(tag + QStringLiteral(": ") + msg);
        {
            std::lock_guard<std::mutex> l(m);
            note = paused ? msg : QString();
        }
        cv.notify_all(); // publish the state now
    });
    QObject::connect(&exportJob, &ExportJob::progress, [&](double f, qint64 n, double r) {
        fraction = f;
        frames = n;
        fps = r;
    });
    std::thread beat([&] {
        using Clock = std::chrono::steady_clock;
        std::unique_lock<std::mutex> l(m);
        Clock::time_point last = Clock::now();
        bool stopping = false;
        while (running) {
            // A stop request takes effect at once, the queue file is updated every 3 s.
            const bool timeout = cv.wait_for(l, std::chrono::milliseconds(200)) == std::cv_status::timeout;
            if (!running)
                break;
            const bool stopNow = !stopping && stopRequested(o);
            if (timeout && !stopNow && Clock::now() - last < std::chrono::seconds(3))
                continue;
            last = Clock::now();
            stopping |= stopNow;
            const QString n = note;
            l.unlock();
            const bool keepGoing = queue.heartbeat(job.id, fraction, frames, fps, n);
            if (!keepGoing || stopping) {
                abortedByQueue = !keepGoing;
                exportJob.cancel();
            }
            l.lock();
        }
    });
    const ExportResult r = exportJob.run();
    {
        std::lock_guard<std::mutex> l(m);
        running = false;
    }
    cv.notify_all();
    beat.join();

    if (r.pausedSeconds > 0)
        say(tag + QStringLiteral(": paused %1 time(s) for low disk space, %2 s in total").arg(r.pauses).arg(r.pausedSeconds, 0, 'f', 0));
    if (r.ok) {
        say(tag + QStringLiteral(": done, %1 frames in %2 s").arg(r.frames).arg(r.seconds, 0, 'f', 1));
        queue.finish(job.id, QStringLiteral("done"), QString(), es.outputPath);
        return true;
    }
    if (r.cancelled && stopRequested(o) && !abortedByQueue) {
        // Interrupted runner: give the job back to the queue.
        say(tag + QStringLiteral(": interrupted, back to waiting"));
        queue.finish(job.id, QStringLiteral("waiting"), QStringLiteral("runner interrupted"));
        return true;
    }
    if (r.cancelled) {
        say(tag + QStringLiteral(": aborted"));
        queue.finish(job.id, QStringLiteral("aborted"), QStringLiteral("aborted"));
        return false;
    }
    say(tag + QStringLiteral(": failed: ") + r.error);
    queue.finish(job.id, QStringLiteral("failed"), r.error + (r.ffmpegLog.isEmpty() ? QString() : QStringLiteral("\n") + r.ffmpegLog.right(2000)));
    return false;
}

} // namespace

int runJobQueue(const RunnerOptions &o)
{
    auto say = [&o](const QString &line) {
        if (!o.stop)
            print(line);
    };
    if (!o.stop) {
        std::signal(SIGINT, onSignal);
        std::signal(SIGTERM, onSignal);
    }
    int failures = 0;
    say(QStringLiteral("queue %1: pid %2 on %3%4")
            .arg(o.queuePath)
            .arg(QCoreApplication::applicationPid())
            .arg(JobQueue::hostName(), o.watch ? QStringLiteral(", watching") : QString()));
    JobQueue queue(o.queuePath);
    while (!stopRequested(o)) {
        QueueJob job;
        QString err;
        if (queue.claim(&job, &err)) {
            if (!runOne(o, queue, job))
                ++failures;
            continue;
        }
        if (!err.isEmpty()) {
            say(QStringLiteral("queue error: ") + err);
            if (o.queueError)
                *o.queueError = err;
        }
        if (!o.watch)
            break;
        for (int i = 0; i < o.pollMs / 100 && !stopRequested(o); ++i)
            QThread::msleep(100);
    }
    say(QStringLiteral("queue runner finished (%1 failed)").arg(failures));
    return failures > 0 ? 1 : 0;
}
