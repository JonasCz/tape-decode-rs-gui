// Queue runner: works through a queue file in the calling thread. Used by the
// Jobs window (Start processing, in a worker thread) and headless by
// `tape-decode-gui --run-queue <file.tdjobs> [--watch]`. Claims waiting jobs one after the other, exports them, refreshes
// the heartbeat and honours abort requests. A queue runs one job at a time: a
// second runner on the same file gets no job while the first one is busy.
#pragma once

#include <QString>

#include <atomic>
#include <functional>

struct RunnerOptions
{
    QString queuePath;
    bool watch = false;   // keep waiting for new jobs instead of exiting when idle
    int pollMs = 2000;
    // Set to stop: the running job goes back to waiting. Null = headless:
    // SIGINT/SIGTERM do that, and progress is printed to stdout.
    std::atomic<bool> *stop = nullptr;
    // Asked before each job for its export_thread_priority; null = the job's own.
    std::function<QString()> priority;
    QString *queueError = nullptr; // receives the last error reading or locking the queue
};

// Runs until the queue has no waiting job (or forever with watch, until
// stopped). Returns 0 if every job this process ran succeeded.
int runJobQueue(const RunnerOptions &options);
