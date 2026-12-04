// Turning the settings, capture and range into ExportSettings + an ffmpeg
// command (shared by the Export dialog, the job queue runner and scripts).
#pragma once

#include <QJsonObject>
#include <QStringList>
#include <QVector>

#include "audio/audioengine.h"
#include "engine/tdcore.h"
#include "export/exportjob.h"

class SettingsModel;
class Timeline;

struct ExportRange
{
    quint64 in = 0;
    quint64 out = 0; // 0 = to the end
};

struct ExportContext
{
    td::SourcePtr source;
    td::SpecPtr spec;
    SettingsModel *settings = nullptr;
    QVector<AudioTrack> tracks;
    QVector<quint64> markers;
    ExportRange range;
    QString suggestedBase; // output path without extension
    // Optional: the Queue export window follows its in/out points live
    // (range above is then only the initial value).
    Timeline *timeline = nullptr;
};

QJsonObject exportProfilesJson();
// trackEnabled: per track (empty = each track's own enabled flag).
bool prepareExport(const ExportContext &ctx, const ExportRange &range, const QString &outputPath,
                   const QVector<bool> &trackEnabled, ExportSettings *out, QStringList *ffmpegCommand, QString *error);
