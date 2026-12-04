#include "widgets/audiowaveform.h"

#include <QMouseEvent>
#include <QPainter>

#include <cmath>

#include "audio/alignmap.h"
#include "audio/audioengine.h"

AudioWaveform::AudioWaveform(AudioEngine *audio, QWidget *parent) : QWidget(parent), m_audio(audio)
{
    setMinimumHeight(60);
    m_poll.setSingleShot(true);
    m_poll.setInterval(80);
    connect(&m_poll, &QTimer::timeout, this, qOverload<>(&QWidget::update));
    connect(audio, &AudioEngine::tracksChanged, this, qOverload<>(&QWidget::update));
}

double AudioWaveform::rfRate() const
{
    return m_audio->alignParams(-1).rfRate;
}

void AudioWaveform::setPosition(quint64 rfSample, quint64 frameBegin, quint64 frameEnd)
{
    m_pos = rfSample;
    m_frameBegin = frameBegin;
    m_frameEnd = frameEnd;
    update();
}

void AudioWaveform::setInOut(bool hasIn, quint64 in, bool hasOut, quint64 out)
{
    m_hasIn = hasIn;
    m_in = in;
    m_hasOut = hasOut;
    m_out = out;
    update();
}

void AudioWaveform::mousePressEvent(QMouseEvent *e)
{
    if (m_audio->monitorTrack() < 0) {
        if (m_hasVideo)
            emit addTrackRequested(e->globalPosition().toPoint());
        return;
    }
    const double rf = rfRate();
    const double half = m_window / 2 * rf;
    const double x = e->position().x() - 46;
    const double w = width() - 46;
    if (w <= 0)
        return;
    const double s = double(m_pos) - half + x / w * 2 * half;
    emit seekRequested(quint64(std::max(0.0, s)));
}

void AudioWaveform::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), QColor(16, 18, 22));
    const int meterW = 40;
    const QRect area(meterW + 6, 2, width() - meterW - 8, height() - 4);
    const int track = m_audio->monitorTrack();
    if (track < 0) {
        p.setPen(Qt::gray);
        p.drawText(rect(), Qt::AlignCenter | Qt::TextWordWrap,
                   m_hasVideo ? tr("No audio track — click to add a sidecar audio file or a HiFi RF capture, or drop one here")
                              : tr("Audio tracks appear here once an RF capture is open"));
        if (m_hasVideo)
            setCursor(Qt::PointingHandCursor);
        else
            unsetCursor();
        return;
    }
    unsetCursor();
    const AudioTrack &t = m_audio->tracks()[track];
    const AudioSourcePtr src = t.source;
    const AlignParams ap = m_audio->alignParams(track);
    AlignMap map(ap, src->sampleRate());
    const double rf = ap.rfRate;
    const double half = m_window / 2 * rf;
    const double rf0 = double(m_pos) - half;
    const int ch = src->channels();
    const int W = area.width();
    const double s0 = map.rfToSource(rf0);
    const double s1 = map.rfToSource(rf0 + 2 * half);
    const double perPx = (s1 - s0) / W;
    const int laneH = area.height() / std::max(1, ch);

    auto xFor = [&](double rfs) { return area.left() + (rfs - rf0) / (2 * half) * W; };
    // in/out shading
    if (m_hasIn || m_hasOut) {
        const double x0 = m_hasIn ? std::max<double>(area.left(), xFor(m_in)) : area.left();
        const double x1 = m_hasOut ? std::min<double>(area.right(), xFor(m_out)) : area.right();
        if (x1 > x0)
            p.fillRect(QRectF(x0, area.top(), x1 - x0, area.height()), QColor(80, 140, 230, 40));
    }
    // current frame span
    if (m_frameEnd > m_frameBegin)
        p.fillRect(QRectF(xFor(m_frameBegin), area.top(), std::max(1.0, xFor(m_frameEnd) - xFor(m_frameBegin)), area.height()),
                   QColor(255, 255, 255, 25));

    QVector<float> buf;
    const int chunk = std::max(1, int(std::ceil(perPx)));
    buf.resize(chunk * ch);
    QVector<float> frameLevel(ch, 0.f);
    // Never block the UI thread on a decoding source: if the window is not
    // decoded yet, request it (the half from the playhead last, so it is
    // decoded first), draw what is ready and repaint shortly.
    // Frames outside the source are silence and always "ready".
    const qint64 nFrames = src->frames();
    auto clampFrame = [&](qint64 f) { return std::clamp<qint64>(f, 0, nFrames); };
    auto ready = [&](qint64 a, qint64 b) {
        a = clampFrame(a);
        b = clampFrame(b);
        return b <= a || src->isReady(a, b - a);
    };
    const int ovFrames = src->overviewFrames();
    bool allReady = true;
    auto drawColumn = [&](int x, int c, float lo, float hi) {
        const int mid = area.top() + laneH * c + laneH / 2;
        const QColor col = c == 0 ? QColor(90, 200, 140) : QColor(110, 160, 240);
        p.setPen(col);
        p.drawLine(QPointF(area.left() + x, mid - hi * laneH / 2), QPointF(area.left() + x, mid - lo * laneH / 2));
        const double rfx = rf0 + (x + 0.5) / W * 2 * half;
        if (rfx >= double(m_frameBegin) && rfx < double(m_frameEnd))
            frameLevel[c] = std::max(frameLevel[c], std::max(std::abs(lo), std::abs(hi)));
    };
    if (ovFrames > 0 && perPx >= ovFrames && W > 0) {
        // Zoomed out over a decoding source: its overview (kept for every
        // decoded block) converges for any span, unlike the audio caches.
        QVector<float> ov(4 * W);
        const qint64 f0 = qint64(std::floor(s0));
        allReady = src->overview(f0, qint64(std::ceil(s1)) - f0, W, ov.data());
        for (int x = 0; x < W; ++x)
            for (int c = 0; c < std::min(ch, 2); ++c) {
                const float lo = ov[4 * x + 2 * c], hi = ov[4 * x + 2 * c + 1];
                if (!std::isnan(lo) && !std::isnan(hi))
                    drawColumn(x, c, lo, hi);
            }
    } else {
        const qint64 w0 = clampFrame(qint64(std::floor(s0)));
        const qint64 w1 = clampFrame(qint64(std::ceil(s1)) + chunk);
        const qint64 wMid = std::clamp<qint64>(qint64(std::floor(map.rfToSource(double(m_pos)))), w0, w1);
        allReady = ready(w0, w1);
        if (!allReady) {
            if (wMid > w0)
                src->prefetch(w0, wMid - w0);
            if (w1 > wMid)
                src->prefetch(wMid, w1 - wMid);
        }
        for (int x = 0; x < W; ++x) {
            const qint64 a = qint64(std::floor(s0 + x * perPx));
            if (!allReady && !ready(a, a + chunk))
                continue;
            src->tryRead(a, chunk, buf.data());
            for (int c = 0; c < ch; ++c) {
                float lo = 0, hi = 0;
                for (int i = 0; i < chunk; ++i) {
                    const float v = buf[i * ch + c];
                    lo = std::min(lo, v);
                    hi = std::max(hi, v);
                }
                drawColumn(x, c, lo, hi);
            }
        }
    }
    if (!allReady)
        m_poll.start();
    // playhead
    p.setPen(QPen(QColor(240, 70, 70), 1));
    p.drawLine(QPointF(xFor(double(m_pos)), area.top()), QPointF(xFor(double(m_pos)), area.bottom()));
    // meters: playback peaks when running, else the current frame's peak
    const QVector<float> peaks = m_audio->isRunning() ? m_audio->peaks() : frameLevel;
    for (int c = 0; c < std::min<int>(ch, 2); ++c) {
        const QRect m(4 + c * (meterW / 2), area.top(), meterW / 2 - 4, area.height());
        p.fillRect(m, QColor(40, 40, 40));
        const float v = c < peaks.size() ? peaks[c] : 0.f;
        const double db = v > 0 ? 20 * std::log10(v) : -90;
        const double frac = std::clamp((db + 60) / 60, 0.0, 1.0);
        const int h = int(frac * m.height());
        const QColor col = db > -3 ? QColor(230, 60, 60) : db > -12 ? QColor(230, 200, 60) : QColor(80, 200, 90);
        p.fillRect(QRect(m.left(), m.bottom() - h + 1, m.width(), h), col);
    }
    p.setPen(QColor(170, 170, 170));
    p.drawText(area.adjusted(4, 2, -4, -2), Qt::AlignTop | Qt::AlignRight,
               tr("%1%2 · %3 Hz · offset %4 ms%5")
                   .arg(t.isHiFi() ? tr("HiFi · ") : QString(), t.title)
                   .arg(src->sampleRate())
                   .arg(t.offsetSeconds * 1000, 0, 'f', 1)
                   .arg(allReady ? QString() : tr(" · decoding…")));
}
