#include "widgets/timeline.h"

#include <QContextMenuEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWheelEvent>

#include <cmath>

#include "engine/fieldindex.h"

namespace {
constexpr int kRulerH = 22;
constexpr int kStripH = 12;
constexpr int kHandleW = 7;
} // namespace

Timeline::Timeline(QWidget *parent) : QWidget(parent)
{
    setMouseTracking(true);
    setShowQuality(false);
    setFocusPolicy(Qt::ClickFocus);
    setAutoFillBackground(false);
}

void Timeline::setIndex(FieldIndex *index)
{
    if (m_index)
        disconnect(m_index, nullptr, this, nullptr);
    m_index = index;
    if (m_index)
        connect(m_index, &FieldIndex::changed, this, qOverload<>(&QWidget::update));
    update();
}

void Timeline::setLength(quint64 samples, double rfHz)
{
    m_length = samples;
    m_rfHz = rfHz > 0 ? rfHz : 40e6;
    m_hasIn = m_hasOut = false;
    m_markers.clear();
    m_playhead = 0;
    zoomToFit();
}

void Timeline::zoomToFit()
{
    m_viewBegin = 0;
    m_viewEnd = std::max<quint64>(m_length, 1);
    update();
}

void Timeline::clampView()
{
    const quint64 len = std::max<quint64>(m_length, 1);
    quint64 span = m_viewEnd > m_viewBegin ? m_viewEnd - m_viewBegin : 1;
    const quint64 minSpan = quint64(std::max(1000.0, m_rfHz * 0.02)); // 20 ms
    span = std::clamp(span, std::min(minSpan, len), len);
    if (m_viewBegin + span > len)
        m_viewBegin = len - span;
    m_viewEnd = m_viewBegin + span;
}

void Timeline::zoomBy(double factor, quint64 around)
{
    const double span = double(m_viewEnd - m_viewBegin);
    const double rel = span > 0 ? (double(around) - double(m_viewBegin)) / span : 0.5;
    const double newSpan = std::max(1.0, span * factor);
    const double b = double(around) - rel * newSpan;
    m_viewBegin = quint64(std::max(0.0, b));
    m_viewEnd = m_viewBegin + quint64(newSpan);
    clampView();
    update();
}

void Timeline::setPlayhead(quint64 sample)
{
    m_playhead = sample;
    // Keep the playhead in view when zoomed in.
    if (m_viewEnd > m_viewBegin && (sample < m_viewBegin || sample > m_viewEnd)) {
        const quint64 span = m_viewEnd - m_viewBegin;
        m_viewBegin = sample > span / 4 ? sample - span / 4 : 0;
        m_viewEnd = m_viewBegin + span;
        clampView();
    }
    update();
}

void Timeline::setFrameSpan(quint64 begin, quint64 end)
{
    m_frameBegin = begin;
    m_frameEnd = end;
    update();
}

void Timeline::setInPoint(quint64 sample)
{
    m_in = sample;
    m_hasIn = true;
    if (m_hasOut && m_out <= m_in)
        m_hasOut = false;
    update();
    emit inOutChanged();
}

void Timeline::setOutPoint(quint64 sample)
{
    m_out = sample;
    m_hasOut = true;
    if (m_hasIn && m_in >= m_out)
        m_hasIn = false;
    update();
    emit inOutChanged();
}

void Timeline::clearInOut()
{
    m_hasIn = m_hasOut = false;
    update();
    emit inOutChanged();
}

void Timeline::clearIn()
{
    m_hasIn = false;
    update();
    emit inOutChanged();
}

void Timeline::clearOut()
{
    m_hasOut = false;
    update();
    emit inOutChanged();
}

void Timeline::zoomToInOut()
{
    if (!m_hasIn && !m_hasOut)
        return zoomToFit();
    const quint64 b = m_hasIn ? m_in : 0, e = m_hasOut ? m_out : m_length;
    const quint64 margin = (e - b) / 20;
    m_viewBegin = b > margin ? b - margin : 0;
    m_viewEnd = e + margin;
    clampView();
    update();
}

void Timeline::setMarkers(const QVector<quint64> &markers)
{
    m_markers = markers;
    std::sort(m_markers.begin(), m_markers.end());
    update();
}

void Timeline::addMarker(quint64 sample)
{
    m_markers.append(sample);
    std::sort(m_markers.begin(), m_markers.end());
    update();
    emit markersChanged();
}

bool Timeline::removeMarkerNear(quint64 sample)
{
    int best = -1;
    quint64 bestDist = std::max<quint64>(1, (m_viewEnd - m_viewBegin) / 100);
    for (int i = 0; i < m_markers.size(); ++i) {
        const quint64 d = m_markers[i] > sample ? m_markers[i] - sample : sample - m_markers[i];
        if (d <= bestDist) {
            bestDist = d;
            best = i;
        }
    }
    if (best < 0)
        return false;
    m_markers.remove(best);
    update();
    emit markersChanged();
    return true;
}

void Timeline::setShowQuality(bool show)
{
    m_showQuality = show;
    // Without the graph only the ruler and the coverage strip remain: give the space back.
    setMaximumHeight(show ? QWIDGETSIZE_MAX : kCompactHeight);
    setSizePolicy(QSizePolicy::Expanding, show ? QSizePolicy::Expanding : QSizePolicy::Fixed);
    updateGeometry();
    update();
}

bool Timeline::previousMarker(quint64 sample, quint64 *out) const
{
    for (int i = m_markers.size() - 1; i >= 0; --i)
        if (m_markers[i] < sample) {
            *out = m_markers[i];
            return true;
        }
    return false;
}

bool Timeline::nextMarker(quint64 sample, quint64 *out) const
{
    for (quint64 m : m_markers)
        if (m > sample) {
            *out = m;
            return true;
        }
    return false;
}

void Timeline::contextMenuEvent(QContextMenuEvent *event)
{
    if (m_length == 0)
        return;
    const quint64 at = sampleForX(event->pos().x());
    QMenu menu(this);
    menu.addAction(tr("Go here (%1)").arg(formatTime(at, m_rfHz)), this, [this, at] {
        m_playhead = at;
        update();
        emit seekRequested(at);
    });
    menu.addSeparator();
    // The keys of the matching commands for the current frame, for reference.
    auto key = [](QAction *a, const QKeySequence &k) {
        a->setShortcut(k);
        a->setShortcutVisibleInContextMenu(true);
        return a;
    };
    key(menu.addAction(tr("Set in point here"), this, [this, at] { emit setInRequested(at); }), Qt::Key_I);
    key(menu.addAction(tr("Set out point here"), this, [this, at] { emit setOutRequested(at); }), Qt::Key_O);
    QAction *clear = key(menu.addAction(tr("Clear in/out"), this, &Timeline::clearInOut), Qt::ALT | Qt::Key_X);
    clear->setEnabled(m_hasIn || m_hasOut);
    menu.addSeparator();
    key(menu.addAction(tr("Add marker here"), this, [this, at] { emit addMarkerRequested(at); }), Qt::Key_M);
    // A marker within a few pixels of the click.
    const quint64 near = quint64(std::max(1.0, 6.0 * double(m_viewEnd - m_viewBegin) / std::max(1, width())));
    int hit = -1;
    for (int i = 0; i < m_markers.size(); ++i)
        if ((m_markers[i] > at ? m_markers[i] - at : at - m_markers[i]) <= near)
            hit = i;
    QAction *remove = menu.addAction(tr("Remove this marker"), this, [this, hit] {
        if (hit >= 0 && hit < m_markers.size()) {
            m_markers.remove(hit);
            update();
            emit markersChanged();
        }
    });
    remove->setEnabled(hit >= 0);
    QAction *removeAll = menu.addAction(tr("Remove all markers"), this, [this] {
        m_markers.clear();
        update();
        emit markersChanged();
    });
    removeAll->setEnabled(!m_markers.isEmpty());
    menu.addSeparator();
    key(menu.addAction(tr("Zoom to fit"), this, &Timeline::zoomToFit), Qt::SHIFT | Qt::Key_Z);
    QAction *zoomIo = key(menu.addAction(tr("Zoom to in/out"), this, &Timeline::zoomToInOut), Qt::SHIFT | Qt::ALT | Qt::Key_Z);
    zoomIo->setEnabled(m_hasIn || m_hasOut);
    if (!m_extraActions.isEmpty()) {
        menu.addSeparator();
        for (QAction *a : std::as_const(m_extraActions)) {
            if (a)
                menu.addAction(a);
            else
                menu.addSeparator();
        }
    }
    menu.exec(event->globalPos());
}

QString Timeline::formatTime(quint64 sample, double rfHz, bool withMs)
{
    const double secs = rfHz > 0 ? double(sample) / rfHz : 0;
    const qint64 ms = qint64(std::floor(secs * 1000.0 + 1e-6));
    const qint64 h = ms / 3600000, m = (ms / 60000) % 60, s = (ms / 1000) % 60;
    if (withMs)
        return QStringLiteral("%1:%2:%3.%4").arg(h, 2, 10, QLatin1Char('0')).arg(m, 2, 10, QLatin1Char('0'))
            .arg(s, 2, 10, QLatin1Char('0')).arg(ms % 1000, 3, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2:%3").arg(h, 2, 10, QLatin1Char('0')).arg(m, 2, 10, QLatin1Char('0'))
        .arg(s, 2, 10, QLatin1Char('0'));
}

double Timeline::xForSample(quint64 s) const
{
    const double span = double(m_viewEnd - m_viewBegin);
    if (span <= 0)
        return 0;
    return (double(s) - double(m_viewBegin)) / span * width();
}

quint64 Timeline::sampleForX(double x) const
{
    const double span = double(m_viewEnd - m_viewBegin);
    const double s = double(m_viewBegin) + std::clamp(x, 0.0, double(width())) / std::max(1, width()) * span;
    return quint64(std::clamp(s, 0.0, double(m_length > 0 ? m_length - 1 : 0)));
}

void Timeline::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    const QPalette pal = palette();
    const int w = width(), h = height();
    p.fillRect(rect(), pal.color(QPalette::Base));

    const int stripY = kRulerH;
    const int graphY = stripY + kStripH + 2;
    const int graphH = h - graphY - 2;

    // Ruler
    p.fillRect(0, 0, w, kRulerH, pal.color(QPalette::Window));
    if (m_length > 0) {
        const double spanSecs = double(m_viewEnd - m_viewBegin) / m_rfHz;
        static const double steps[] = {0.001, 0.002, 0.005, 0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10, 15, 30, 60,
                                       120, 300, 600, 900, 1800, 3600};
        double step = steps[0];
        for (double st : steps) {
            step = st;
            if (spanSecs / st <= std::max(2, w / 90))
                break;
        }
        const qint64 i0 = qint64(std::ceil(double(m_viewBegin) / m_rfHz / step));
        const double t0 = double(i0) * step;
        p.setPen(pal.color(QPalette::WindowText));
        QFont f = font();
        f.setPointSizeF(f.pointSizeF() * 0.85);
        p.setFont(f);
        for (qint64 i = i0; double(i) * step * m_rfHz <= double(m_viewEnd); ++i) {
            const double t = double(i) * step;
            const double x = xForSample(quint64(std::llround(t * m_rfHz)));
            p.drawLine(QPointF(x, kRulerH - 6), QPointF(x, kRulerH));
            p.drawText(QPointF(x + 3, kRulerH - 8), formatTime(quint64(std::llround(t * m_rfHz)), m_rfHz, step < 1));
        }
        // minor ticks
        p.setPen(pal.color(QPalette::Mid));
        for (qint64 i = (i0 - 1) * 5; double(i) * step / 5 * m_rfHz <= double(m_viewEnd); ++i) {
            const double t = double(i) * step / 5;
            if (t < 0)
                continue;
            const double x = xForSample(quint64(std::llround(t * m_rfHz)));
            p.drawLine(QPointF(x, kRulerH - 3), QPointF(x, kRulerH));
        }
    }

    // Coverage strip
    p.fillRect(0, stripY, w, kStripH, QColor(70, 70, 70));
    if (m_index) {
        const auto spans = m_index->coverage(m_viewBegin, m_viewEnd);
        for (const auto &s : spans) {
            const double x0 = xForSample(s.begin), x1 = std::max(xForSample(s.end), x0 + 1);
            QRectF r(x0, stripY, x1 - x0, kStripH);
            switch (s.kind) {
            case FieldIndex::Coverage::Decoded:
                p.fillRect(r, QColor(60, 170, 90));
                break;
            case FieldIndex::Coverage::Faulty:
                p.fillRect(r, QColor(230, 160, 40));
                break;
            case FieldIndex::Coverage::NoSignal:
                p.fillRect(r, QBrush(QColor(200, 60, 60), Qt::BDiagPattern));
                p.fillRect(r, QColor(200, 60, 60, 70));
                break;
            default:
                break;
            }
        }
        // Quality graph (bPSNR)
        if (m_showQuality && graphH > 10) {
            const auto q = m_index->quality(m_viewBegin, m_viewEnd, std::max(1, w / 2));
            if (q.size() > 1) {
                float lo = 1e9f, hi = -1e9f;
                for (const auto &v : q) {
                    lo = std::min(lo, v.second);
                    hi = std::max(hi, v.second);
                }
                lo = std::min(lo, 20.f);
                hi = std::max(hi, 50.f);
                QPainterPath path;
                const double gap = 4 * std::max(1.0, m_index->rfSamplesPerField())
                    + double(m_viewEnd - m_viewBegin) / std::max(1, w / 2);
                for (int i = 0; i < q.size(); ++i) {
                    const QPointF pt(xForSample(q[i].first),
                                     graphY + graphH - (q[i].second - lo) / (hi - lo) * graphH);
                    if (i == 0 || double(q[i].first - q[i - 1].first) > gap)
                        path.moveTo(pt);
                    else
                        path.lineTo(pt);
                }
                p.setPen(QPen(QColor(80, 140, 230), 1));
                p.drawPath(path);
                p.setPen(pal.color(QPalette::Mid));
                p.drawText(QPointF(4, graphY + 11), tr("bPSNR %1–%2 dB").arg(lo, 0, 'f', 0).arg(hi, 0, 'f', 0));
            }
        }
    }

    // In/out region
    if (m_hasIn || m_hasOut) {
        const double x0 = m_hasIn ? xForSample(m_in) : 0;
        const double x1 = m_hasOut ? xForSample(m_out) : w;
        p.fillRect(QRectF(x0, kRulerH, x1 - x0, h - kRulerH), QColor(80, 140, 230, 45));
        p.setPen(QPen(QColor(80, 140, 230), 2));
        if (m_hasIn) {
            p.drawLine(QPointF(x0, 0), QPointF(x0, h));
            p.fillRect(QRectF(x0, 0, kHandleW, kRulerH), QColor(80, 140, 230));
        }
        if (m_hasOut) {
            p.drawLine(QPointF(x1, 0), QPointF(x1, h));
            p.fillRect(QRectF(x1 - kHandleW, 0, kHandleW, kRulerH), QColor(80, 140, 230));
        }
    }

    // Markers
    p.setPen(QPen(QColor(220, 200, 60), 1));
    for (quint64 m : m_markers) {
        const double x = xForSample(m);
        if (x < -5 || x > w + 5)
            continue;
        p.drawLine(QPointF(x, kRulerH), QPointF(x, h));
        QPolygonF tri({QPointF(x - 4, kRulerH), QPointF(x + 4, kRulerH), QPointF(x, kRulerH + 6)});
        p.setBrush(QColor(220, 200, 60));
        p.drawPolygon(tri);
    }

    // Current frame span + playhead
    if (m_frameEnd > m_frameBegin) {
        const double x0 = xForSample(m_frameBegin), x1 = std::max(x0 + 2, xForSample(m_frameEnd));
        p.fillRect(QRectF(x0, stripY - 3, x1 - x0, 3), QColor(255, 255, 255, 200));
    }
    const double px = xForSample(m_playhead);
    p.setPen(QPen(QColor(240, 70, 70), 2));
    p.drawLine(QPointF(px, 0), QPointF(px, h));
    p.setBrush(QColor(240, 70, 70));
    p.drawPolygon(QPolygonF({QPointF(px - 6, 0), QPointF(px + 6, 0), QPointF(px, 8)}));

    p.setPen(pal.color(QPalette::Mid));
    p.setBrush(Qt::NoBrush);
    p.drawRect(rect().adjusted(0, 0, -1, -1));
}

void Timeline::mousePressEvent(QMouseEvent *event)
{
    if (m_length == 0)
        return;
    const double x = event->position().x();
    if (event->button() == Qt::MiddleButton || (event->button() == Qt::LeftButton && event->modifiers() & Qt::ShiftModifier)) {
        m_drag = Drag::Pan;
        m_panStartX = int(x);
        m_panStartBegin = m_viewBegin;
        return;
    }
    if (event->button() != Qt::LeftButton)
        return;
    if (m_hasIn && std::abs(x - xForSample(m_in)) <= kHandleW && event->position().y() < kRulerH + 4)
        m_drag = Drag::In;
    else if (m_hasOut && std::abs(x - xForSample(m_out)) <= kHandleW && event->position().y() < kRulerH + 4)
        m_drag = Drag::Out;
    else {
        m_drag = Drag::Playhead;
        m_playhead = sampleForX(x);
        update();
        emit seekRequested(m_playhead);
    }
}

void Timeline::mouseMoveEvent(QMouseEvent *event)
{
    const double x = event->position().x();
    switch (m_drag) {
    case Drag::Playhead:
        m_playhead = sampleForX(x);
        update();
        emit seekRequested(m_playhead);
        break;
    case Drag::In:
        m_in = sampleForX(x);
        if (m_hasOut && m_in >= m_out)
            m_in = m_out > 0 ? m_out - 1 : 0;
        update();
        break;
    case Drag::Out:
        m_out = sampleForX(x);
        if (m_hasIn && m_out <= m_in)
            m_out = m_in + 1;
        update();
        break;
    case Drag::Pan: {
        const double span = double(m_viewEnd - m_viewBegin);
        const double delta = (m_panStartX - x) / std::max(1, width()) * span;
        m_viewBegin = quint64(std::max(0.0, double(m_panStartBegin) + delta));
        m_viewEnd = m_viewBegin + quint64(span);
        clampView();
        update();
        break;
    }
    case Drag::None: {
        QString tip = formatTime(sampleForX(x), m_rfHz);
        tip += QStringLiteral("  (sample %1)").arg(sampleForX(x));
        setToolTip(tip);
        break;
    }
    }
}

void Timeline::mouseReleaseEvent(QMouseEvent *)
{
    if (m_drag == Drag::In || m_drag == Drag::Out)
        emit inOutChanged();
    if (m_drag == Drag::Playhead)
        emit seekRequested(m_playhead);
    m_drag = Drag::None;
}

void Timeline::wheelEvent(QWheelEvent *event)
{
    const double steps = event->angleDelta().y() / 120.0;
    if (event->modifiers() & Qt::ShiftModifier) {
        const double span = double(m_viewEnd - m_viewBegin);
        const double b = double(m_viewBegin) - steps * span * 0.1;
        m_viewBegin = quint64(std::max(0.0, b));
        m_viewEnd = m_viewBegin + quint64(span);
        clampView();
        update();
    } else {
        zoomBy(std::pow(0.8, steps), sampleForX(event->position().x()));
    }
    event->accept();
}
