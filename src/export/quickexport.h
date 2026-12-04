// One-shot export ("Export…", Ctrl+E): the output file was already chosen by
// the caller; this prepares the export from the current settings, runs it in a
// worker thread behind a modal progress dialog (progress, frames · fps · time
// left, Cancel) and reports the outcome. No queue, no options: those live in
// the full Export window ("Queue export…").
#pragma once

#include <QString>

#include <functional>

#include "export/exportjob.h"
#include "export/exportplan.h"

class QWidget;

namespace quickexport {

struct Options
{
    // Show the outcome (success / cancelled / failure) in a message box.
    bool showResult = true;
    // Before starting: warn ("Export anyway" / "Cancel") when the size
    // estimate exceeds the free space of the output volume.
    bool confirmDiskSpace = true;
};

// Runs the export of ctx.range to outputPath (the container extension may be
// changed to the profile's; *finalPath receives the path actually written).
// Track enablement = each track's own enabled flag. onRunning(true) is called
// right before the job starts and onRunning(false) after it ended (pause the
// preview decoding there); it is not called when preparing fails or the user
// declines overwriting a different final path. Blocks (with a local event
// loop) until the export ended.
ExportResult run(QWidget *parent, const ExportContext &ctx, const QString &outputPath,
                 const std::function<void(bool running)> &onRunning, QString *finalPath = nullptr,
                 const Options &options = {});

} // namespace quickexport
