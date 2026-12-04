// Disk space for exports: a rough output size estimate before an export
// starts, the free space of the output volume, the "Export anyway?" warning,
// and LowSpaceGuard, which pauses a running export while the output volume is
// (nearly) full and resumes it once space is back.
#pragma once

#include <QDateTime>
#include <QElapsedTimer>
#include <QString>
#include <QVector>

#include <functional>

class QWidget;

namespace diskspace {

// Bytes available to this user on the volume holding `dir` (the nearest
// existing parent if `dir` does not exist yet); -1 = unknown.
using FreeSpaceFn = std::function<qint64(const QString &dir)>;
qint64 freeBytes(const QString &dir);
// Mount point (root path) of that volume, for messages ("/media/x").
QString volumeRoot(const QString &dir);

// "38.2 GB", "512 GB", "850 MB" (decimal units, like file managers).
QString formatBytes(double bytes);

struct AudioShape
{
    int channels = 2;
    double rate = 48000;
    int bits = 24;
};

struct EstimateInput
{
    QString videoProfile;     // export-profiles.json video_profiles[].name (ffmpegargs::Result::videoProfile)
    QString audioProfile;     // audio_profiles[].name
    bool lumaOnly = false;
    qint64 frames = 0;
    int width = 0;            // export frame size
    int height = 0;
    double seconds = 0;       // duration (for the audio)
    QVector<AudioShape> audio;
};

// Average output bytes per pixel and frame of a video profile (rough).
double videoBytesPerPixel(const QString &videoProfile, bool lumaOnly);
// Output bytes per second of one audio track (rough).
double audioBytesPerSecond(const QString &audioProfile, const AudioShape &a);
qint64 estimateBytes(const EstimateInput &in);

// Before an export: if `estimateBytes` exceeds the free space of the volume
// of `outputDir`, asks "Export anyway" / "Cancel" (default Cancel). Returns
// true to go on (also when the free space is unknown).
bool confirmSpace(QWidget *parent, qint64 estimateBytes, const QString &outputDir, const QString &what = QString());

} // namespace diskspace

// Pauses an export while the output volume is low on space. The worker calls
// poll() often (it checks the free space at most every checkMs); when the free
// space is <= minFreeBytes, poll() blocks, re-checking every pausedPollMs,
// until it is above minFreeBytes + hysteresisBytes again (resume) or
// `cancelled` returns true (poll() then returns false). Nothing is written
// while blocked, so ffmpeg's input pipes simply idle.
class LowSpaceGuard
{
public:
    struct Options
    {
        QString dir;                 // output directory
        double minFreeBytes = 0;     // <= 0: disabled
        double hysteresisBytes = 1e9;
        int checkMs = 2000;
        int pausedPollMs = 5000;
        diskspace::FreeSpaceFn freeSpace; // null = diskspace::freeBytes
    };
    struct Event
    {
        QDateTime at;
        bool paused = false;         // true = paused, false = resumed
        qint64 freeBytes = 0;
        double pausedSeconds = 0;    // resume: how long this pause lasted
    };

    explicit LowSpaceGuard(Options options);
    bool enabled() const { return m_o.minFreeBytes > 0; }
    bool poll(const std::function<bool()> &cancelled);
    bool isPaused() const { return m_paused; }
    const QVector<Event> &events() const { return m_events; }
    double pausedSeconds() const; // total (including a pause still going on)
    // "Paused: only 9.6 GB free on /media/x (needs 10 GB). Free up space to continue."
    QString pausedMessage(qint64 freeBytes) const;

    // Called on the polling thread on each pause / resume.
    std::function<void(bool paused, qint64 freeBytes, const QString &message)> onChange;

private:
    qint64 query() const;
    Options m_o;
    QElapsedTimer m_clock;
    QString m_root;
    bool m_paused = false;
    bool m_checked = false;
    qint64 m_lastCheckMs = 0;
    qint64 m_pauseStartMs = 0;
    double m_pausedTotal = 0;
    QVector<Event> m_events;
};
