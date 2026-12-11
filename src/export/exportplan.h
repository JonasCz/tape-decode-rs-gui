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
// The audio codec an export uses: "flac", "pcm" or "aac" (audio_profile; for
// "auto" the export profile's own), "" when the profile has no audio.
QString exportAudioCodec(const SettingsModel &settings);
// Bit depth of the exported FLAC/PCM audio and of the PCM piped to ffmpeg: 16 or 24.
int exportAudioBits(const SettingsModel &settings);
// The export-profiles.json audio profile used: "flac", "pcm_16", "pcm_24",
// "aac", or "" (the export profile has no audio).
QString exportAudioProfile(const SettingsModel &settings);
// trackEnabled: per track (empty = each track's own enabled flag).
bool prepareExport(const ExportContext &ctx, const ExportRange &range, const QString &outputPath,
                   const QVector<bool> &trackEnabled, ExportSettings *out, QStringList *ffmpegCommand, QString *error);
