#include "widgets/audiowaveform.h"

#include <QCoreApplication>
#include <QHelpEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QToolButton>
#include <QToolTip>

#include <cmath>

#include "audio/alignmap.h"
#include "audio/audioengine.h"
#include "widgets/icons.h"

AudioWaveform::AudioWaveform(AudioEngine *audio, QWidget *parent) : QWidget(parent), m_audio(audio)
{
    setMinimumHeight(60);
    m_poll.setSingleShot(true);
    m_poll.setInterval(80);
    connect(&m_poll, &QTimer::timeout, this, qOverload<>(&QWidget::update));
    connect(audio, &AudioEngine::tracksChanged, this, qOverload<>(&QWidget::update));

    // Zoom buttons under the meters: "+" lowers the top level, "-" raises it, reset -> 0 dB.
    auto make = [this](const QString &text, const QIcon &icon) {
        auto *b = new QToolButton(this);
        b->setAutoRaise(true);
        b->setFocusPolicy(Qt::TabFocus);
        b->setFixedSize(kBtn, kBtn);
        b->setIconSize(QSize(kBtn - 4, kBtn - 4));
        if (icon.isNull()) {
            QFont f = b->font();
            f.setBold(true);
            b->setFont(f);
            b->setText(text);
        } else {
            b->setIcon(icon);
        }
        return b;
    };
    m_zoomOutBtn = make(QStringLiteral("−"), QIcon());
    m_zoomInBtn = make(QStringLiteral("+"), QIcon());
    m_resetBtn = make(QString(), icons::revert());
    m_zoomOutBtn->setAccessibleName(tr("Zoom out audio level"));
    m_zoomInBtn->setAccessibleName(tr("Zoom in audio level"));
    m_resetBtn->setAccessibleName(tr("Reset audio level zoom"));
    connect(m_zoomOutBtn, &QToolButton::clicked, this, [this] { zoomOut(); });
    connect(m_zoomInBtn, &QToolButton::clicked, this, [this] { zoomIn(); });
    connect(m_resetBtn, &QToolButton::clicked, this, [this] { setTopDb(0); });
    updateTopButtons();
}

void AudioWaveform::setTopDb(double db)
{
    db = std::clamp(std::round(db / kTopStepDb) * kTopStepDb, kTopFloorDb, 0.0);
    if (db == m_topDb)
        return;
    m_topDb = db;
    updateTopButtons();
    update();
    emit topDbChanged(m_topDb);
}

void AudioWaveform::updateTopButtons()
{
    const QString now = tr("Top level: %1 dBFS").arg(m_topDb, 0, 'f', 0);
    m_zoomOutBtn->setEnabled(m_topDb < 0);
    m_zoomInBtn->setEnabled(m_topDb > kTopFloorDb);
    m_resetBtn->setEnabled(m_topDb < 0);
    m_zoomOutBtn->setToolTip(m_topDb < 0 ? tr("Zoom out: raise the top level by %1 dB\n%2").arg(kTopStepDb, 0, 'f', 0).arg(now)
                                         : tr("Zoom out (the top level is already 0 dBFS)"));
    m_zoomInBtn->setToolTip(m_topDb > kTopFloorDb
                                ? tr("Zoom in: lower the top level by %1 dB, so weak audio fills the waveform and meters\n%2")
                                      .arg(kTopStepDb, 0, 'f', 0).arg(now)
                                : tr("Zoom in (the top level is at its limit, %1 dBFS)").arg(kTopFloorDb, 0, 'f', 0));
    m_resetBtn->setToolTip(tr("Reset the waveform and meters to a 0 dBFS top level\n%1").arg(now));
}

int AudioWaveform::footerHeight() const
{
    return kBtn + 1;
}

void AudioWaveform::resizeEvent(QResizeEvent *)
{
    const int total = 3 * kBtn;
    const int x0 = std::max(0, (meterWidth() + 3 - total) / 2);
    const int y = height() - kBtn - 1;
    m_zoomOutBtn->move(x0, y);
    m_zoomInBtn->move(x0 + kBtn, y);
    m_resetBtn->move(x0 + 2 * kBtn, y);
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

namespace {
// Meter scale (dBFS) and its labelled ticks, as offsets from the top level.
constexpr int kMeterTicks[] = {0, -12, -24, -48};
constexpr int kBarW = 7;
constexpr int kMeterSpanDb = 60; // meter range below the top level

QFont smallFont(const QFont &base)
{
    QFont f = base;
    f.setPointSizeF(std::max(7.0, base.pointSizeF() * 0.8));
    return f;
}

QString dbText(int db)
{
    return db < 0 ? QStringLiteral("\u2212%1").arg(-db) : QString::number(db);
}

QString sampleRateText(int hz)
{
    return hz % 1000 == 0 ? QCoreApplication::translate("AudioWaveform", "%1 kHz").arg(hz / 1000)
                          : QCoreApplication::translate("AudioWaveform", "%1 kHz").arg(hz / 1000.0, 0, 'f', 1);
}
} // namespace

int AudioWaveform::meterWidth() const
{
    const int labels = int(QFontMetricsF(smallFont(font())).horizontalAdvance(dbText(-96))) + 6 + 2 * kBarW + 3 + 4;
    return std::max(labels, 3 * kBtn + 3);
}

int AudioWaveform::headerHeight() const
{
    return QFontMetrics(smallFont(font())).height() + 3;
}

QRect AudioWaveform::waveArea() const
{
    const int left = meterWidth() + 6, top = headerHeight();
    return QRect(left, top, std::max(1, width() - left - 2), std::max(1, height() - top - 2));
}

bool AudioWaveform::event(QEvent *e)
{
    if (e->type() == QEvent::ToolTip) {
        auto *he = static_cast<QHelpEvent *>(e);
        QString tip;
        if (m_audio->monitorTrack() >= 0) {
            if (he->pos().x() < meterWidth() + 3) {
                QStringList levels;
                const QStringList names = m_meterPeaks.size() == 1 ? QStringList{tr("Mono")} : QStringList{tr("L"), tr("R")};
                for (int c = 0; c < std::min<int>(m_meterPeaks.size(), 2); ++c) {
                    const float v = m_meterPeaks[c];
                    levels << (v > 0 ? tr("%1 %2 dB").arg(names.value(c)).arg(20 * std::log10(v), 0, 'f', 1)
                                     : tr("%1 silent").arg(names.value(c)));
                }
                tip = tr("Peak level (dBFS) of the current frame, or of the audio playing.\n"
                         "Green up to \u221212 dB, amber up to \u22123 dB, red above: near clipping.\n"
                         "Top of the meters: %1 dBFS (zoom buttons below).").arg(m_topDb, 0, 'f', 0);
                if (!levels.isEmpty())
                    tip += QLatin1Char('\n') + levels.join(QStringLiteral(" · "));
            } else {
                tip = tr("Audio around the playhead (%1 s). Click to go there.").arg(m_window, 0, 'f', 0);
                if (m_topDb < 0)
                    tip += tr("\nFull height = %1 dBFS; red where the audio exceeds it.").arg(m_topDb, 0, 'f', 0);
            }
        }
        if (tip.isEmpty())
            QToolTip::hideText();
        else
            QToolTip::showText(he->globalPos(), tip, this);
        return true;
    }
    return QWidget::event(e);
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
    const QRect area = waveArea();
    const double x = e->position().x() - area.left();
    const double w = area.width();
    if (w <= 0 || x < 0)
        return;
    const double s = double(m_pos) - half + x / w * 2 * half;
    emit seekRequested(quint64(std::max(0.0, s)));
}

void AudioWaveform::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    // The application palette, as the timeline below: base colour behind
    // the waveform, window colour behind the meters.
    const QPalette pal = palette();
    const bool dark = pal.color(QPalette::Base).lightness() < 128;
    p.fillRect(rect(), pal.color(QPalette::Base));
    const int meterW = meterWidth();
    const QRect area = waveArea();
    const int track = m_audio->monitorTrack();
    if (track < 0) {
        m_meterPeaks.clear();
        p.setPen(pal.color(QPalette::PlaceholderText));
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
    p.fillRect(QRect(0, 0, meterW + 3, height()), pal.color(QPalette::Window));
    // Lane centre lines and separators.
    {
        QColor mid = pal.color(QPalette::Text);
        mid.setAlpha(28);
        for (int c = 0; c < ch; ++c)
            p.fillRect(QRect(area.left(), area.top() + laneH * c + laneH / 2, area.width(), 1), mid);
        mid.setAlpha(60);
        for (int c = 1; c < ch; ++c)
            p.fillRect(QRect(area.left(), area.top() + laneH * c, area.width(), 1), mid);
    }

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
    // The top level maps to the full lane height; beyond it the column is
    // limited and drawn red.
    const float gain = float(std::pow(10.0, -m_topDb / 20));
    const QColor overCol(225, 60, 55);
    auto drawColumn = [&](int x, int c, float lo, float hi) {
        const int mid = area.top() + laneH * c + laneH / 2;
        QColor col = c == 0 ? (dark ? QColor(90, 200, 140) : QColor(30, 140, 80))
                            : (dark ? QColor(110, 160, 240) : QColor(40, 90, 200));
        const float slo = lo * gain, shi = hi * gain;
        if (m_topDb < 0 && (shi > 1.0001f || slo < -1.0001f))
            col = overCol;
        p.setPen(col);
        p.drawLine(QPointF(area.left() + x, mid - std::clamp(shi, -1.f, 1.f) * laneH / 2),
                   QPointF(area.left() + x, mid - std::clamp(slo, -1.f, 1.f) * laneH / 2));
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
    // Meters: playback peaks when running, else the current frame's peak.
    // Segmented bars on a dB scale with labelled ticks and L/R captions, so
    // the level reads from the height and the scale, not only the colour.
    const QVector<float> peaks = m_audio->isRunning() ? m_audio->peaks() : frameLevel;
    m_meterPeaks = peaks.mid(0, std::min<int>(ch, 2));
    const QFont normalFont = p.font();
    p.setFont(smallFont(normalFont));
    const QFontMetricsF fm(p.font());
    const int bars = std::min(ch, 2);
    const int barsLeft = meterW - 2 - bars * kBarW - (bars - 1) * 3;
    const QRect meter(barsLeft, area.top(), bars * kBarW + (bars - 1) * 3, std::max(8, area.height() - footerHeight()));
    // The meter spans kMeterSpanDb below the top level (0 dBFS by default).
    const double floorDb = m_topDb - kMeterSpanDb;
    auto yForDb = [&](double db) { return meter.bottom() + 1 - (db - floorDb) / kMeterSpanDb * meter.height(); };
    const QColor text = pal.color(QPalette::WindowText);
    QColor tick = text;
    tick.setAlpha(110);
    double lastLabelY = -1e9;
    for (int off : kMeterTicks) {
        const int db = int(m_topDb) + off;
        const double y = std::round(yForDb(db));
        p.fillRect(QRectF(barsLeft - 4, y, 3, 1), tick);
        if (y - lastLabelY >= fm.height() * 0.9 || lastLabelY < -1e8) {
            p.setPen(text);
            p.drawText(QRectF(0, y - fm.height() / 2, barsLeft - 5, fm.height()), Qt::AlignRight | Qt::AlignVCenter,
                       dbText(db));
            lastLabelY = y;
        }
    }
    const QColor trough = dark ? QColor(42, 44, 48) : QColor(208, 210, 214);
    for (int c = 0; c < bars; ++c) {
        const QRect m(barsLeft + c * (kBarW + 3), meter.top(), kBarW, meter.height());
        p.fillRect(m, trough);
        const float v = c < peaks.size() ? peaks[c] : 0.f;
        const double db = v > 0 ? 20 * std::log10(v) : -200;
        // 2 px segments with 1 px gaps, coloured by the zone they are in.
        for (int y = m.bottom(); y - 1 >= m.top(); y -= 3) {
            const double segDb = floorDb + double(m.bottom() + 1 - (y - 1)) / m.height() * kMeterSpanDb;
            if (segDb > db + 0.5)
                break;
            const QColor col = segDb > -3 ? QColor(225, 60, 55) : segDb > -12 ? QColor(225, 180, 40) : QColor(60, 185, 85);
            p.fillRect(QRect(m.left(), y - 1, m.width(), 2), col);
        }
        // Real clipping (0 dBFS), whatever the zoom: a red cap above the bar.
        if (db >= -0.1)
            p.fillRect(QRect(m.left(), m.top() - 3, m.width(), 2), QColor(225, 60, 55));
        p.setPen(text);
        p.drawText(QRectF(m.left() - 3, 0, m.width() + 6, area.top()), Qt::AlignCenter,
                   bars == 1 ? tr("M") : c == 0 ? tr("L") : tr("R"));
    }
    // Track label in the header row, never over the waveform.
    QStringList parts;
    parts << (t.isHiFi() ? tr("HiFi · %1").arg(t.title) : t.title) << sampleRateText(src->sampleRate());
    if (std::abs(t.offsetSeconds) >= 0.00005)
        parts << tr("offset %1%2 ms").arg(t.offsetSeconds > 0 ? QStringLiteral("+") : QString()).arg(t.offsetSeconds * 1000, 0, 'f', 1);
    if (!allReady)
        parts << tr("decoding…");
    QColor labelColor = text;
    p.setPen(labelColor);
    const QRectF header(area.left() + 2, 0, area.width() - 4, area.top());
    p.drawText(header, Qt::AlignLeft | Qt::AlignVCenter,
               fm.elidedText(parts.join(QStringLiteral(" · ")), Qt::ElideMiddle, header.width()));
    p.setFont(normalFont);
}
