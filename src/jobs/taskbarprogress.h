// Progress of the job queue on a window's Windows taskbar button. The exports
// run in a separate runner process, so the state is derived from the queue
// file as the Jobs window reads it. Does nothing on other systems.
#pragma once

#include <QMetaType>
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
    double fraction = 0; // of the running job, 0..1 (Normal, Paused)

    static TaskbarProgress of(const QVector<QueueJob> &jobs);
    // The taskbar forgets this when it recreates the button (window hidden and
    // shown again), so call it on every queue update, changed or not.
    void apply(const QWidget *window) const;
};
Q_DECLARE_METATYPE(TaskbarProgress)
