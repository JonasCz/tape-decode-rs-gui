// Sidecar audio tracks and live playback (plan §4.6, R3, R9): renders the
// aligned audio of each displayed frame and plays it through QAudioSink.
#pragma once

#include <QAudioFormat>
#include <QObject>
#include <QPointer>
#include <QVector>

#include <memory>

#include "audio/alignmap.h"
#include "engine/frame.h"

class QAudioSink;
class QIODevice;

struct AudioTrack
{
    QString path;
    QString title;
    QString language;
    bool enabled = true;
    double offsetSeconds = 0; // manual nudge
    AudioSourcePtr source;
};

class AudioEngine : public QObject
{
    Q_OBJECT
public:
    explicit AudioEngine(QObject *parent = nullptr);
    ~AudioEngine() override;

    bool addTrack(const QString &path, QString *error);
    void removeTrack(int index);
    void clearTracks();
    QVector<AudioTrack> &tracks() { return m_tracks; }
    const QVector<AudioTrack> &tracks() const { return m_tracks; }
    int monitorTrack() const; // first enabled track, -1 if none
    void setOffset(int track, double seconds);

    void setVideo(double rfRate, double fieldRate, double rfPerField);
    AlignParams alignParams(int track) const;
    double outRate() const { return 48000.0; }

    // Playback
    bool start();           // opens the sink (resets the renderer)
    void stop();
    bool isRunning() const { return m_sink != nullptr; }
    void setMuted(bool muted);
    bool isMuted() const { return m_muted; }
    void setVolume(double v);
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
    QVector<AudioTrack> m_tracks;
    double m_rfRate = 40e6, m_fieldRate = 50, m_rfPerField = 800000;
    QAudioSink *m_sink = nullptr;
    QPointer<QIODevice> m_device;
    QAudioFormat m_format;
    std::unique_ptr<FieldAudioRenderer> m_renderer;
    int m_rendererTrack = -1;
    qint64 m_outIndex = 0;
    bool m_muted = false;
    double m_volume = 1.0;
    QByteArray m_pending;
    QVector<float> m_peaks;
};
