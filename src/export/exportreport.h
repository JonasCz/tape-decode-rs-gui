// Export report (setting export_report): <output>.report.json plus a short
// human-readable <output>.report.txt, written next to the output after every
// export (quick, queued, job runner), also when it was cancelled or failed.
// ExportJob::run() fills and writes it; prepareExport() fills the static part
// (ExportReportInfo).
#pragma once

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>

#include "export/diskspace.h"

// What is known before the export starts.
struct ExportReportInfo
{
    QString appVersion;
    QString coreVersion;          // tdgui-core (tape-decode-rs)
    QString sourcePath;
    qint64 sourceBytes = -1;
    QString sourceFormat;         // u8, s16le, flac, ...
    double rfHz = 0;
    QString tapeProfile;          // decoder profile, e.g. PAL_VHS
    QString videoSystem;          // PAL / NTSC / ...
    QJsonArray audioTracks;       // {path, kind, title, language, offset_s, enabled}
    QJsonObject changedSettings;  // every non-default setting
    QString exportProfile;
    QString videoProfile;
    QString audioProfile;
    quint64 inSample = 0;
    quint64 outSample = 0;        // resolved (end of the capture when the range is open)
    double frameRate = 0;
    int width = 0;
    int height = 0;
    qint64 estimatedFrames = 0;
    qint64 estimatedBytes = 0;
    double minFreeBytes = 0;      // export_min_free_gb (0 = off)
};

struct ExportReport
{
    ExportReportInfo info;
    QString outputPath;
    QString ffmpeg;               // executable
    QString ffmpegVersion;
    QStringList commandLine;
    QDateTime started;
    QDateTime finished;
    double wallSeconds = 0;
    double pausedSeconds = 0;
    QVector<LowSpaceGuard::Event> pauses;

    QString result;               // ok | cancelled | error
    QString message;
    qint64 frames = 0;
    qint64 fields = 0;
    qint64 blackFrames = 0;       // filled in for stretches without signal
    qint64 droppedFrames = 0;     // incomplete frames (a field missing) left out
    qint64 framesWithDropouts = 0;
    qint64 dropouts = 0;          // dropout spans in the exported fields
    qint64 audioFrames = 0;       // per track

    qint64 outputBytes = -1;      // -1 = no output file
    QString sha256;
    QString sha256Note;           // why there is no checksum

    double averageFps() const;    // frames / (wall time - paused time)
    QJsonObject toJson() const;
    QString toText() const;
    static QString jsonPath(const QString &outputPath) { return outputPath + QStringLiteral(".report.json"); }
    static QString textPath(const QString &outputPath) { return outputPath + QStringLiteral(".report.txt"); }
    // Writes both files next to outputPath.
    bool write(QString *error = nullptr) const;
};

// Streaming SHA-256 (hex) of a file; empty on error or when `cancelled`
// returns true (checked between 4 MiB blocks).
QString sha256OfFile(const QString &path, const std::function<bool()> &cancelled = {}, QString *error = nullptr);
// First line of `ffmpeg -version` (cached per executable; empty if it fails).
QString ffmpegVersionString(const QString &ffmpeg);
// h:mm:ss.mmm of an RF sample position.
QString reportTimecode(quint64 sample, double rfHz);
