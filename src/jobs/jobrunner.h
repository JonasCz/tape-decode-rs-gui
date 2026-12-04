// Headless queue runner: `tape-decode-gui --run-queue <file.tdjobs>
// [--workers N] [--watch]`. Claims waiting jobs one at a time per worker,
// exports them, refreshes the heartbeat and honours abort requests. Several
// runner processes (also on other hosts sharing the file) can serve one queue.
#pragma once

#include <QString>

struct RunnerOptions
{
    QString queuePath;
    int workers = 1;
    bool watch = false;   // keep waiting for new jobs instead of exiting when idle
    int pollMs = 2000;
};

// Runs until the queue has no waiting job (or forever with watch, until
// SIGINT/SIGTERM). Returns 0 if every job this process ran succeeded.
int runJobQueue(const RunnerOptions &options);
