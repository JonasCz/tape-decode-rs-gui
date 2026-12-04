// What a queued export job contains, and turning it back into an export.
// The spec is a project (app/project.h JSON, absolute paths) plus the range
// and the output path, so a job is self-contained and independent of the GUI
// state that created it.
#pragma once

#include <QJsonObject>
#include <memory>

#include "app/project.h"
#include "export/exportplan.h"
#include "settings/settingsmodel.h"

QJsonObject makeJobSpec(const Project &project, const ExportRange &range, const QString &outputPath);

struct JobContext
{
    std::unique_ptr<SettingsModel> settings;
    ExportContext export_;
    QString output;
};

// Opens the capture, builds the decoder spec and loads settings and audio tracks.
bool openJobContext(const QJsonObject &spec, JobContext *ctx, QString *error);
