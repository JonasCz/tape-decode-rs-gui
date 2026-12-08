#include "audio/audioengine.h"

#include <QAudioDevice>
#include <QAudioSink>
#include <QMediaDevices>

#include <cmath>
#include <cstring>

AudioEngine::AudioEngine(QObject *parent) : QObject(parent) {}

AudioEngine::~AudioEngine()
{
    stop();
}

bool openTrackSource(AudioTrack &t, bool ntsc, QString *error)
{
    if (t.isHiFi())
        t.source = HiFiSource::open(t.path, t.hifi, ntsc, error);
    else
        t.source = SidecarFileSource::open(t.path, error);
    return bool(t.source);
}

bool AudioEngine::addTrack(const QString &path, QString *error)
{
    AudioTrack t;
    t.path = path;
    return addTrack(t, error);
}

bool AudioEngine::addTrack(AudioTrack t, QString *error)
{
    if (!openTrackSource(t, m_ntsc, error))
        return false;
    if (t.title.isEmpty())
        t.title = t.isHiFi() ? QStringLiteral("HiFi %1").arg(m_tracks.size() + 1) : QStringLiteral("Track %1").arg(m_tracks.size() + 1);
    m_tracks.push_back(t);
    emit tracksChanged();
    return true;
}

bool AudioEngine::reopenTrack(int index, QString *error)
{
    if (index < 0 || index >= m_tracks.size())
        return false;
    AudioTrack t = m_tracks[index];
    if (!openTrackSource(t, m_ntsc, error))
        return false;
    m_tracks[index] = t;
    m_renderer.reset(); // it holds the old source
    m_rendererTrack = -1;
    emit tracksChanged();
    return true;
}

std::function<bool()> AudioEngine::prefetch(quint64 rfSample)
{
    const int track = monitorTrack();
    if (track < 0)
        return {};
    const AudioSourcePtr src = m_tracks[track].source;
    AlignMap map(alignParams(track), src->sampleRate());
    // The waveform's window around the position (4 s by default) and the
    // first 2 s of playback; the part from the position first.
    const qint64 at = qint64(std::floor(map.rfToSource(double(rfSample))));
    const qint64 rate = qint64(src->sampleRate());
    const qint64 from = std::max<qint64>(0, at - 2 * rate - 1024);
    const qint64 mid = std::max<qint64>(from, at - 1024);
    const qint64 to = at + 2 * rate + 1024;
    src->prefetch(from, mid - from);
    src->prefetch(mid, to - mid); // requested last: loaded first
    return [src, from, to] { return src->isReady(from, to - from); };
}

void AudioEngine::ensureRenderer(int track)
{
    if (!m_renderer || m_rendererTrack != track) {
        // Playback runs on the UI thread: never block on a decoding source;
        // what is not decoded yet plays as silence (R9: mute when behind).
        m_renderer = std::make_unique<FieldAudioRenderer>(m_tracks[track].source);
        m_renderer->setNonBlocking(true);
        m_rendererTrack = track;
    }
}

void AudioEngine::removeTrack(int index)
{
    if (index < 0 || index >= m_tracks.size())
        return;
    m_tracks.remove(index);
    m_renderer.reset();
    emit tracksChanged();
}

void AudioEngine::clearTracks()
{
    m_tracks.clear();
    m_renderer.reset();
    emit tracksChanged();
}

int AudioEngine::monitorTrack() const
{
    for (int i = 0; i < m_tracks.size(); ++i)
        if (m_tracks[i].enabled && m_tracks[i].source)
            return i;
    return -1;
}

void AudioEngine::setOffset(int track, double seconds)
{
    if (track < 0 || track >= m_tracks.size())
        return;
    m_tracks[track].offsetSeconds = seconds;
    m_renderer.reset();
    emit tracksChanged();
}

void AudioEngine::setVideo(double rfRate, double fieldRate, double rfPerField, bool ntsc)
{
    m_rfRate = rfRate;
    m_fieldRate = fieldRate > 0 ? fieldRate : 50;
    m_rfPerField = rfPerField > 0 ? rfPerField : rfRate / m_fieldRate;
    if (ntsc == m_ntsc)
        return;
    m_ntsc = ntsc;
    bool changed = false;
    for (int i = 0; i < m_tracks.size(); ++i) {
        AudioTrack &t = m_tracks[i];
        if (!t.isHiFi() || t.hifi.options.contains(QLatin1String("standard")))
            continue;
        QString err;
        if (openTrackSource(t, m_ntsc, &err))
            changed = true;
    }
    if (changed) {
        m_renderer.reset();
        m_rendererTrack = -1;
        emit tracksChanged();
    }
}

AlignParams AudioEngine::alignParams(int track) const
{
    AlignParams p;
    p.rfRate = m_rfRate;
    p.fieldRate = m_fieldRate;
    p.outRate = outRate();
    p.nominalRfPerField = m_rfPerField;
    p.offsetSeconds = (track >= 0 && track < m_tracks.size()) ? m_tracks[track].offsetSeconds : 0;
    return p;
}

bool AudioEngine::start()
{
    stop();
    const int track = monitorTrack();
    if (track < 0)
        return false;
    const QAudioDevice dev = QMediaDevices::defaultAudioOutput();
    if (dev.isNull())
        return false;
    QAudioFormat fmt;
    fmt.setSampleRate(int(outRate()));
    fmt.setChannelCount(2);
    fmt.setSampleFormat(QAudioFormat::Int16);
    if (!dev.isFormatSupported(fmt))
        fmt = dev.preferredFormat();
    m_format = fmt;
    m_sink = new QAudioSink(dev, fmt, this);
    m_sink->setBufferSize(int(fmt.bytesForDuration(400000)));
    m_sink->setVolume(m_userMuted ? 0.0 : m_volume);
    m_device = m_sink->start();
    m_renderer.reset();
    ensureRenderer(track);
    m_outIndex = 0;
    m_pending.clear();
    return m_device != nullptr;
}

void AudioEngine::stop()
{
    if (m_sink) {
        m_sink->stop();
        m_sink->deleteLater();
        m_sink = nullptr;
    }
    m_device = nullptr;
    m_pending.clear();
}

void AudioEngine::setMuted(bool muted)
{
    if (m_muted == muted)
        return;
    m_muted = muted;
    if (muted) {
        // Drop queued audio; resume later with a fresh renderer state.
        m_pending.clear();
        if (m_sink) {
            m_sink->reset();
            m_device = m_sink->start();
        }
        if (m_renderer)
            m_renderer->reset();
    }
}

void AudioEngine::setVolume(double v)
{
    m_volume = v;
    if (m_sink)
        m_sink->setVolume(m_userMuted ? 0.0 : v);
}

void AudioEngine::setUserMuted(bool muted)
{
    m_userMuted = muted;
    if (m_sink)
        m_sink->setVolume(muted ? 0.0 : m_volume);
}

void AudioEngine::pushFrame(const FramePtr &frame)
{
    const int track = monitorTrack();
    if (!frame || track < 0 || !m_sink)
        return;
    ensureRenderer(track);
    AlignMap map(alignParams(track), m_tracks[track].source->sampleRate());
    QVector<quint64> locs{frame->first->fileLoc};
    if (frame->second)
        locs << frame->second->fileLoc;
    const auto spans = map.spans(locs, frame->end, m_outIndex);
    m_outIndex += spans.size();
    QVector<float> audio;
    for (const auto &s : spans)
        m_renderer->render(s, audio);
    if (!m_muted)
        write(audio, m_renderer->channels());
}

void AudioEngine::pushNominal(quint64 rfBegin, quint64 rfEnd)
{
    const int track = monitorTrack();
    if (track < 0 || !m_sink || rfEnd <= rfBegin)
        return;
    ensureRenderer(track);
    AlignMap map(alignParams(track), m_tracks[track].source->sampleRate());
    FieldSpan s;
    s.srcStart = map.rfToSource(double(rfBegin));
    s.srcLen = map.rfToSource(double(rfEnd)) - s.srcStart;
    s.outLen = int(std::llround(double(rfEnd - rfBegin) / m_rfRate * outRate()));
    QVector<float> audio;
    m_renderer->render(s, audio);
    if (!m_muted)
        write(audio, m_renderer->channels());
}

void AudioEngine::write(const QVector<float> &in, int channels)
{
    if (!m_device || channels <= 0)
        return;
    const int frames = in.size() / channels;
    const int outCh = m_format.channelCount();
    QVector<float> peaks(std::min(outCh, 8), 0.f);
    QByteArray bytes(frames * m_format.bytesPerFrame(), Qt::Uninitialized);
    for (int i = 0; i < frames; ++i) {
        for (int c = 0; c < outCh; ++c) {
            const float v = std::clamp(in[i * channels + std::min(c, channels - 1)], -1.f, 1.f);
            if (c < peaks.size())
                peaks[c] = std::max(peaks[c], std::abs(v));
            char *dst = bytes.data() + i * m_format.bytesPerFrame() + c * m_format.bytesPerSample();
            switch (m_format.sampleFormat()) {
            case QAudioFormat::Float:
                memcpy(dst, &v, 4);
                break;
            case QAudioFormat::Int32: {
                const qint32 s = qint32(v * 2147483647.0f);
                memcpy(dst, &s, 4);
                break;
            }
            case QAudioFormat::UInt8:
                *reinterpret_cast<quint8 *>(dst) = quint8(128 + v * 127);
                break;
            default: {
                const qint16 s = qint16(v * 32767.0f);
                memcpy(dst, &s, 2);
            }
            }
        }
    }
    m_peaks = peaks;
    emit levels(peaks);
    m_pending += bytes;
    const qint64 written = m_device->write(m_pending);
    if (written > 0)
        m_pending.remove(0, int(written));
}

double AudioEngine::queuedMs() const
{
    if (!m_sink)
        return 0;
    const qint64 queued = m_sink->bufferSize() - m_sink->bytesFree() + m_pending.size();
    return m_format.durationForBytes(qint32(std::max<qint64>(0, queued))) / 1000.0;
}

qint64 AudioEngine::playedUs() const
{
    return m_sink ? m_sink->processedUSecs() : 0;
}

void AudioEngine::flush()
{
    if (!m_device || m_pending.isEmpty())
        return;
    const qint64 written = m_device->write(m_pending);
    if (written > 0)
        m_pending.remove(0, int(written));
}
