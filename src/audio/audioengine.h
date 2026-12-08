// Sidecar audio tracks and live playback (plan §4.6, R3, R9): renders the
// aligned audio of each displayed frame and plays it through QAudioSink.
#pragma once

#include <QAudioFormat>
#include <QObject>
#include <QPointer>
#include <QVector>

#include <functional>
#include <memory>

#include "audio/alignmap.h"
#include "audio/hifisource.h"
#include "engine/frame.h"

class QAudioSink;
class QIODevice;

enum class AudioTrackKind { Sidecar, HiFi };

struct AudioTrack
{
    AudioTrackKind kind = AudioTrackKind::Sidecar;
    QString path;
    QString title;
    QString language;
    bool enabled = true;
    double offsetSeconds = 0; // manual nudge
    HiFiParams hifi;          // kind == HiFi: RF format, rate and decoder options
    AudioSourcePtr source;
    bool isHiFi() const { return kind == AudioTrackKind::HiFi; }
};

// Opens t.source for the track's kind. A HiFi track without a "standard"
// option gets the one of the video system (`ntsc` = 525 lines).
bool openTrackSource(AudioTrack &t, bool ntsc, QString *error);

class AudioEngine : public QObject
{
    Q_OBJECT
public:
    explicit AudioEngine(QObject *parent = nullptr);
    ~AudioEngine() override;

    bool addTrack(const QString &path, QString *error); // sidecar file
    // Adds a track of any kind (opens its source; default title when empty).
    bool addTrack(AudioTrack track, QString *error);
    // Reopens a track's source, e.g. after its HiFi parameters changed.
    bool reopenTrack(int index, QString *error);
    // Have the monitored track's audio around an RF sample loaded in the
    // background (what the waveform shows and playback starts with). Returns
    // a thread-safe check whether it is loaded (null without a track): a seek
    // lets the preview read the RF capture only after it, so a disk shared
    // with the capture serves one reader at a time (PreviewEngine::seek()).
    std::function<bool()> prefetch(quint64 rfSample);
    void removeTrack(int index);
    void clearTracks();
    QVector<AudioTrack> &tracks() { return m_tracks; }
    const QVector<AudioTrack> &tracks() const { return m_tracks; }
    int monitorTrack() const; // first enabled track, -1 if none
    void setOffset(int track, double seconds);

    // Video timing; `ntsc` (525 lines) is the default HiFi standard. HiFi
    // tracks that follow the video system are reopened when it changes.
    void setVideo(double rfRate, double fieldRate, double rfPerField, bool ntsc = false);
    bool videoIsNtsc() const { return m_ntsc; }
    AlignParams alignParams(int track) const;
    double outRate() const { return 48000.0; }

    // Playback
    bool start();           // opens the sink (resets the renderer)
    void stop();
    bool isRunning() const { return m_sink != nullptr; }
    // Internal mute while playback is behind (drops queued audio).
    void setMuted(bool muted);
    bool isMuted() const { return m_muted; }
    void setVolume(double v);
    // The user's Mute: the sink plays silence (volume 0) but keeps running,
    // so it stays the playback clock and the level meters keep moving.
    void setUserMuted(bool muted);
    bool isUserMuted() const { return m_userMuted; }
    // Render the frame's audio (monitor track) and queue it for playback.
    void pushFrame(const FramePtr &frame);
    // Queue audio for a nominal RF span (drop-frames mode: audio from the clock).
    void pushNominal(quint64 rfBegin, quint64 rfEnd);
    // Milliseconds of audio queued but not yet played.
    double queuedMs() const;
    // Write queued bytes the sink did not accept yet; call periodically.
    void flush();
    // Microseconds of audio played since start (master clock).
    qint64 playedUs() const;
    // Peak level (0..1) per channel of the most recently queued audio.
    QVector<float> peaks() const { return m_peaks; }

signals:
    void tracksChanged();
    void levels(QVector<float> peaks);

private:
    void write(const QVector<float> &interleaved, int channels);
    void ensureRenderer(int track);
    QVector<AudioTrack> m_tracks;
    bool m_ntsc = false;
    double m_rfRate = 40e6, m_fieldRate = 50, m_rfPerField = 800000;
    QAudioSink *m_sink = nullptr;
    QPointer<QIODevice> m_device;
    QAudioFormat m_format;
    std::unique_ptr<FieldAudioRenderer> m_renderer;
    int m_rendererTrack = -1;
    qint64 m_outIndex = 0;
    bool m_muted = false;
    double m_volume = 1.0;
    bool m_userMuted = false;
    QByteArray m_pending;
    QVector<float> m_peaks;
};
