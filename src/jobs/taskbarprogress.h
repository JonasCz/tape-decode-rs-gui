// Progress of the job queue on a window's Windows taskbar button: one bar over
// all jobs of the current run (the finished, the running and the waiting ones),
// each weighted by the duration of its range. A headless runner may be the one
// working on the queue, so all of it is derived from the queue file as the Jobs
// window reads it. Does nothing on other systems.
#pragma once

#include <QVector>

#include "jobs/jobqueue.h"

class QWidget;

struct TaskbarProgress
{
    enum State {
        None,          // nothing running: a plain button
        Indeterminate, // a job runs but has not reported progress yet
        Normal,
        Paused,        // waiting for free disk space
    };
    State state = None;
    double fraction = 0; // of the whole run, 0..1 (Normal, Paused)

    static TaskbarProgress of(const QVector<QueueJob> &jobs);
    // The taskbar forgets this when it recreates the button (window hidden and
    // shown again), so call it on every queue update, changed or not.
    void apply(const QWidget *window) const;
};
