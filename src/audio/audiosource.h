// Audio sources on the RF clock (plan §4.6, §4.9). v1 has SidecarFileSource
// (a same-clock WAV/FLAC/... read with libsndfile); HiFiStage plugs in later.
#pragma once

#include <QMutex>
#include <QString>
#include <QVector>

#include <list>
#include <memory>

class AudioSource
{
public:
    virtual ~AudioSource() = default;
    virtual QString name() const = 0;
    virtual double sampleRate() const = 0;
    virtual int channels() const = 0;
    virtual qint64 frames() const = 0;
    // Read `count` interleaved frames starting at `frame` (may be negative or
    // past the end: those frames read as silence). Thread-safe.
    virtual void read(qint64 frame, int count, float *out) = 0;
};
using AudioSourcePtr = std::shared_ptr<AudioSource>;

class SidecarFileSource : public AudioSource
{
public:
    static std::shared_ptr<SidecarFileSource> open(const QString &path, QString *error);
    ~SidecarFileSource() override;
    QString name() const override { return m_path; }
    double sampleRate() const override { return m_rate; }
    int channels() const override { return m_channels; }
    qint64 frames() const override { return m_frames; }
    void read(qint64 frame, int count, float *out) override;

private:
    SidecarFileSource() = default;
    struct Block
    {
        qint64 index;
        QVector<float> data;
    };
    const Block &block(qint64 index); // m_mutex held
    QString m_path;
    void *m_file = nullptr; // SNDFILE*
    double m_rate = 0;
    int m_channels = 0;
    qint64 m_frames = 0;
    QMutex m_mutex;
    std::list<Block> m_blocks; // LRU, front = most recent
    static constexpr int kBlockFrames = 1 << 16;
    static constexpr int kMaxBlocks = 96;
};

// Synthetic source for tests: a sine per channel.
class ToneSource : public AudioSource
{
public:
    ToneSource(double rate, int channels, qint64 frames, double freq) : m_rate(rate), m_channels(channels), m_frames(frames), m_freq(freq) {}
    QString name() const override { return QStringLiteral("tone"); }
    double sampleRate() const override { return m_rate; }
    int channels() const override { return m_channels; }
    qint64 frames() const override { return m_frames; }
    void read(qint64 frame, int count, float *out) override;

private:
    double m_rate;
    int m_channels;
    qint64 m_frames;
    double m_freq;
};
