// In-process streaming export (plan §4.8, R8, R12):
//   RF -> tape-decode MT (deterministic stitch) -> frame pairing
//      -> dropout corrector -> chroma decoder pool -> y4m -> ffmpeg
//   AlignMap + sidecar(s) -> resampled PCM (trimmed to the exported frames) -> ffmpeg
// No intermediate .tbc is written unless side outputs are requested.
#pragma once

#include <QObject>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <functional>
#include <memory>

#include "audio/audiosource.h"
#include "engine/tdcore.h"
#include "export/diskspace.h"
#include "export/exportpriority.h"
#include "stages/chromastage.h"
#include "stages/dropoutcorrector.h"

struct ExportAudioTrack
{
    AudioSourcePtr source;
    double offsetSeconds = 0;
    QString title;
    QString language;
};

struct ExportSettings
{
    QString outputPath;
    QStringList ffmpegArgs;   // complete args; video = "pipe:0", audio i = "{AUDIO<i>}"
    QString ffmpeg;           // executable
    quint64 inSample = 0;
    quint64 outSample = 0;    // 0 = to the end of the capture
    int decodeThreads = 6;    // td::Stream::open()
    int chromaThreads = 4;
    ExportPriority priority = ExportPriority::Normal; // of the export's threads and ffmpeg
    ChromaOptions chroma;
    QString corrector = QStringLiteral("tbc");
    DropoutCorrectorOptions dropout;
    bool luma4fsc = false;    // raw 4fsc luma: no chroma decode, no dropout correction
    QVector<ExportAudioTrack> audio;
    double audioRate = 48000;
    int audioBits = 24;       // 16, 24 or 32 (signed little-endian PCM)
    // Stretches without fields (no signal) as black frames (with the sidecar
    // audio of that time) instead of skipping them.
    bool fillNoSignal = true;
    // With fillNoSignal: the last good frame instead of black ones (black
    // before the first), also for the frames decoded without any sync.
    bool repeatLastGood = false;
    // Decode with free_run (fields without sync at nominal spacing, also
    // before the decoder first locks) whatever the spec's decoder options say.
    bool freeRun = false;
    bool writeTbcSideOutputs = false; // <output>.tbc / _chroma.tbc / .tbc.json for the range
    // Size estimate of the output, filled by prepareExport().
    qint64 estimatedBytes = 0;
    // Low disk space: pause while the output volume has <= minFreeBytes free
    // (export_min_free_gb; 0 = off), resume above minFreeBytes + hysteresis.
    double minFreeBytes = 0;
    double resumeHysteresisBytes = 1e9;
    int diskCheckMs = 2000;
    int diskPausedPollMs = 5000;
    diskspace::FreeSpaceFn freeSpace; // null = the real volume (tests inject one)
    // Called on the run() thread for every decoded field, before pairing
    // (also the look-ahead fields past outSample). --decode --field-log.
    std::function<void(const FieldData &)> onField;
    // For tests: skip ffmpeg and write the y4m stream / raw PCM to these files.
    QString debugY4mPath;
    QVector<QString> debugPcmPaths;
};

struct ExportResult
{
    bool ok = false;
    bool cancelled = false;
    QString error;
    qint64 frames = 0;
    qint64 fields = 0;
    qint64 audioFrames = 0;   // per track (all equal)
    qint64 blackFrames = 0;   // frames filled in for stretches without signal
    qint64 repeatedFrames = 0; // frames that hold the last good one instead
    qint64 droppedFrames = 0; // incomplete frames (a field missing) left out
    qint64 framesWithDropouts = 0;
    qint64 dropouts = 0;      // dropout spans in the exported fields
    double pausedSeconds = 0; // paused for low disk space
    int pauses = 0;
    quint64 firstFileLoc = 0;
    quint64 lastFileLoc = 0;
    double seconds = 0;
    QString ffmpegLog;
    QStringList commandLine;
};

class ExportJob : public QObject
{
    Q_OBJECT
public:
    ExportJob(td::SourcePtr source, td::SpecPtr spec, ExportSettings settings, QObject *parent = nullptr);
    ~ExportJob() override;
    // Runs synchronously (use a worker thread from the UI). Signals may come from
    // another thread than the calling one (runAtPriority).
    ExportResult run();
    void cancel();

signals:
    // fraction 0..1 of the RF range, frames written, frames/s
    void progress(double fraction, qint64 frames, double fps);
    void message(QString text);
    // Low disk space: paused (with a message for the user) / resumed.
    void pausedChanged(bool paused, QString message);

private:
    ExportResult runExport(LowSpaceGuard &guard);
    td::SourcePtr m_source;
    td::SpecPtr m_spec;
    ExportSettings m_s;
    std::shared_ptr<td::Cancel> m_cancel;
    std::atomic<bool> m_cancelled{false};
};
