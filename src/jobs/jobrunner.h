// Headless queue runner: `tape-decode-gui --run-queue <file.tdjobs>
// [--watch]`. Claims waiting jobs one after the other, exports them, refreshes
// the heartbeat and honours abort requests. A queue runs one job at a time: a
// second runner on the same file gets no job while the first one is busy.
#pragma once

#include <QString>

struct RunnerOptions
{
    QString queuePath;
    bool watch = false;   // keep waiting for new jobs instead of exiting when idle
    int pollMs = 2000;
};

// Runs until the queue has no waiting job (or forever with watch, until
// SIGINT/SIGTERM). Returns 0 if every job this process ran succeeded.
int runJobQueue(const RunnerOptions &options);
