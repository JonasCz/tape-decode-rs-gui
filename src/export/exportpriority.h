// CPU priority of an export (Preferences ▸ Export ▸ Export thread priority):
// its decoder, chroma and audio threads and the ffmpeg process.
//
// Windows has no inheritance of thread priorities, so the priority class of
// the whole process is lowered while the export runs, with the GUI thread
// raised to keep the windows responsive. Linux: the export runs in a thread of
// its own with a higher nice value, which the threads and processes it starts
// inherit. macOS can only undo the background state, not a nice value: Idle
// puts the process in the background state, Low lowers ffmpeg alone.
#pragma once

#include <QString>

#include <functional>

enum class ExportPriority { Normal, Low, Idle };

// "normal", "low" or "idle" (export_thread_priority); anything else is Normal.
ExportPriority exportPriorityFromName(const QString &name);

// Runs `fn` at this priority and returns when it is done.
void runAtPriority(ExportPriority priority, const std::function<void()> &fn);

// Gives a child process this priority (never raises it).
void lowerProcessPriority(qint64 pid, ExportPriority priority);
