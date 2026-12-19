#include "widgets/timeline.h"

#include <QContextMenuEvent>
#include <QGridLayout>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTimer>
#include <QWheelEvent>

#include <cmath>
#include <iterator>

#include "engine/fieldindex.h"

namespace {
constexpr int kRulerH = 22;
constexpr int kStripH = 12;
constexpr int kHandleW = 7;

// Ruler steps (seconds) and how many minor ticks divide each.
struct RulerStep
{
    double secs;
    int minor;
};
constexpr RulerStep kRulerSteps[] = {{0.001, 5}, {0.002, 4}, {0.005, 5}, {0.01, 5}, {0.02, 4}, {0.05, 5}, {0.1, 5},
                                     {0.2, 4},   {0.5, 5},   {1, 5},     {2, 4},    {5, 5},    {10, 5},   {15, 3},
                                     {30, 3},    {60, 6},    {120, 4},   {300, 5},  {600, 5},  {900, 3},  {1800, 3},
                                     {3600, 4},  {7200, 4},  {14400, 4}};

// A short ruler label: "0:05", "1:02.5", "1:00:00"; `decimals` for the step.
QString rulerLabel(double secs, int decimals, bool hours)
{
    const qint64 scale = decimals == 0 ? 1 : decimals == 1 ? 10 : decimals == 2 ? 100 : 1000;
    const qint64 units = qint64(std::llround(secs * double(scale)));
    const qint64 whole = units / scale, frac = units % scale;
    const qint64 h = whole / 3600, m = (whole / 60) % 60, sec = whole % 60;
    QString text = hours ? QStringLiteral("%1:%2:%3").arg(h).arg(m, 2, 10, QLatin1Char('0')).arg(sec, 2, 10, QLatin1Char('0'))
                         : QStringLiteral("%1:%2").arg(whole / 60).arg(sec, 2, 10, QLatin1Char('0'));
    if (decimals > 0)
        text += QLatin1Char('.') + QStringLiteral("%1").arg(frac, decimals, 10, QLatin1Char('0'));
    return text;
}

int decimalsFor(double step)
{
    return step >= 1 ? 0 : step >= 0.1 ? 1 : step >= 0.01 ? 2 : 3;
}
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
        connect(m_index, &FieldIndex::changed, this, [this] {
            m_bgIndexDirty = true;
            update();
        });
    m_bgIndexDirty = true;
    update();
}

void Timeline::setLength(quint64 samples, double rfHz)
{
    m_length = samples;
    m_rfHz = rfHz > 0 ? rfHz : 40e6;
    m_hasIn = m_hasOut = false;
    m_markers.clear();
    m_playhead = 0;
    update();
}

void Timeline::setPlayhead(quint64 sample)
{
    m_playhead = sample;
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
    quint64 bestDist = std::max<quint64>(1, span() / 100);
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
    // Entries for the click position look like the window's matching commands
    // (icon, and their key for the current frame, for reference).
    auto like = [](QAction *a, QAction *command) {
        if (command) {
            a->setIcon(command->icon());
            a->setShortcut(command->shortcut());
            a->setShortcutVisibleInContextMenu(true);
        }
        return a;
    };
    like(menu.addAction(tr("Set in point here"), this, [this, at] { emit setInRequested(at); }), m_commands.setIn);
    like(menu.addAction(tr("Set out point here"), this, [this, at] { emit setOutRequested(at); }), m_commands.setOut);
    QAction *clear = like(menu.addAction(tr("Clear in/out"), this, &Timeline::clearInOut), m_commands.clearInOut);
    clear->setEnabled(m_hasIn || m_hasOut);
    menu.addSeparator();
    // Markers are hidden for now (re-enable together with the actions in MainWindow::buildMenus()).
    // like(menu.addAction(tr("Add marker here"), this, [this, at] { emit addMarkerRequested(at); }), m_commands.addMarker);
    // // A marker within a few pixels of the click.
    // const quint64 near = quint64(std::max(1.0, 6.0 * double(span()) / std::max(1, width())));
    // int hit = -1;
    // for (int i = 0; i < m_markers.size(); ++i)
    //     if ((m_markers[i] > at ? m_markers[i] - at : at - m_markers[i]) <= near)
    //         hit = i;
    // QAction *remove = menu.addAction(tr("Remove this marker"), this, [this, hit] {
    //     if (hit >= 0 && hit < m_markers.size()) {
    //         m_markers.remove(hit);
    //         update();
    //         emit markersChanged();
    //     }
    // });
    // remove->setEnabled(hit >= 0);
    // if (m_commands.removeMarker)
    //     remove->setIcon(m_commands.removeMarker->icon());
    // QAction *removeAll = menu.addAction(tr("Remove all markers"), this, [this] {
    //     m_markers.clear();
    //     update();
    //     emit markersChanged();
    // });
    // removeAll->setEnabled(!m_markers.isEmpty());
    // menu.addSeparator();
    if (!m_extraActions.isEmpty()) {
        menu.addSeparator();
        for (QAction *a : std::as_const(m_extraActions)) {
            if (a) {
                a->setShortcutVisibleInContextMenu(true);
                menu.addAction(a);
            } else
                menu.addSeparator();
        }
    }
    menu.exec(event->globalPos());
}

void Timeline::paintCoverage(QPainter &p, const QRectF &r, FieldIndex::Coverage kind, const QPalette &pal)
{
    // Told apart by brightness and texture too, not only by hue: solid mid
    // green, bright dotted amber, blue with a forward hatch, dark red with a
    // backward hatch, flat dark grey.
    switch (kind) {
    case FieldIndex::Coverage::Decoded:
        p.fillRect(r, QColor(60, 170, 90));
        break;
    case FieldIndex::Coverage::Faulty:
        p.fillRect(r, QColor(245, 180, 50));
        p.fillRect(r, QBrush(QColor(90, 50, 0), Qt::Dense6Pattern));
        break;
    case FieldIndex::Coverage::FreeRun:
        p.fillRect(r, QColor(50, 100, 180));
        p.fillRect(r, QBrush(QColor(170, 205, 250), Qt::FDiagPattern));
        break;
    case FieldIndex::Coverage::NoSignal:
        p.fillRect(r, QColor(105, 25, 25));
        p.fillRect(r, QBrush(QColor(240, 90, 90), Qt::BDiagPattern));
        break;
    default: {
        // A quarter of the way from the base colour to the text colour.
        const QColor base = pal.color(QPalette::Base), text = pal.color(QPalette::Text);
        p.fillRect(r, QColor((base.red() * 3 + text.red()) / 4, (base.green() * 3 + text.green()) / 4,
                             (base.blue() * 3 + text.blue()) / 4));
        break;
    }
    }
}

QWidget *Timeline::createLegend(QWidget *parent)
{
    auto *w = new QWidget(parent);
    auto *g = new QGridLayout(w);
    g->setContentsMargins(10, 8, 10, 8);
    g->setHorizontalSpacing(8);
    auto *title = new QLabel(tr("<b>Coverage strip</b> (fills in as the capture is decoded)"));
    g->addWidget(title, 0, 0, 1, 2);
    const struct
    {
        FieldIndex::Coverage kind;
        QString text;
    } rows[] = {
        {FieldIndex::Coverage::Decoded, tr("Decoded fields (solid green)")},
        {FieldIndex::Coverage::Faulty, tr("Decoded with a field order fault (dotted amber)")},
        {FieldIndex::Coverage::FreeRun, tr("Free-running: no vertical sync, fields placed at the nominal spacing (striped blue)")},
        {FieldIndex::Coverage::NoSignal, tr("No valid fields found: no signal (hatched dark red)")},
        {FieldIndex::Coverage::Unknown, tr("Not decoded yet (flat grey)")},
    };
    int row = 1;
    for (const auto &r : rows) {
        const qreal dpr = w->devicePixelRatioF();
        QPixmap pm(QSize(36, kStripH) * dpr);
        pm.setDevicePixelRatio(dpr);
        pm.fill(Qt::transparent);
        {
            QPainter p(&pm);
            paintCoverage(p, QRectF(0, 0, 36, kStripH), r.kind);
            p.setPen(QColor(0, 0, 0, 120));
            p.drawRect(QRectF(0, 0, 35, kStripH - 1));
        }
        auto *swatch = new QLabel;
        swatch->setPixmap(pm);
        g->addWidget(swatch, row, 0);
        g->addWidget(new QLabel(r.text), row, 1);
        ++row;
    }
    auto *more = new QLabel(tr("Blue band: in/out range · red line: playhead\n"
                               "Hover the timeline for the state and quality of the nearest field."));
    more->setForegroundRole(QPalette::PlaceholderText);
    g->addWidget(more, row, 0, 1, 2);
    return w;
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
    return double(s) / double(span()) * width();
}

quint64 Timeline::sampleForX(double x) const
{
    const double s = std::clamp(x, 0.0, double(width())) / std::max(1, width()) * double(span());
    return quint64(std::clamp(s, 0.0, double(m_length > 0 ? m_length - 1 : 0)));
}

void Timeline::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    // Ruler, coverage strip and quality graph (a walk over the field index)
    // come from a cached pixmap: rebuilt when the length, size or look change,
    // and at most every 250 ms for index growth. Playhead moves, window
    // activation and hover only repaint the overlays.
    const qreal dpr = devicePixelRatioF();
    const QSize devSize = size() * dpr;
    const bool keyChanged = m_bg.size() != devSize || !qFuzzyCompare(m_bg.devicePixelRatio(), dpr)
        || m_bgLength != m_length || m_bgRfHz != m_rfHz
        || m_bgQuality != m_showQuality || m_bgPalette != palette().cacheKey() || m_bgFont != font().key();
    if (keyChanged || (m_bgIndexDirty && (!m_bgClock.isValid() || m_bgClock.elapsed() >= 250))) {
        m_bg = QPixmap(devSize);
        m_bg.setDevicePixelRatio(dpr);
        {
            QPainter bp(&m_bg);
            paintBackground(bp);
        }
        m_bgLength = m_length;
        m_bgRfHz = m_rfHz;
        m_bgQuality = m_showQuality;
        m_bgPalette = palette().cacheKey();
        m_bgFont = font().key();
        m_bgIndexDirty = false;
        m_bgClock.start();
    } else if (m_bgIndexDirty && !m_bgRefreshQueued) {
        m_bgRefreshQueued = true;
        QTimer::singleShot(std::max<qint64>(1, 250 - m_bgClock.elapsed()), this, [this] {
            m_bgRefreshQueued = false;
            update();
        });
    }
    p.drawPixmap(0, 0, m_bg);
    paintOverlay(p);
}

void Timeline::paintBackground(QPainter &p)
{
    // One look in light and dark mode: the ruler on the window colour (like
    // the dock around it), the strip, and the base colour below it (as the
    // audio strip above the ruler).
    const QPalette pal = palette();
    const int w = width(), h = height();
    if (m_length == 0) {
        p.fillRect(rect(), pal.color(QPalette::Window)); // no capture: nothing (no ruler, no playhead)
        return;
    }
    p.fillRect(rect(), pal.color(QPalette::Base));

    const int stripY = kRulerH;
    const int graphY = stripY + kStripH + 2;
    const int graphH = h - graphY - 2;

    // Ruler: labelled major ticks far enough apart for their labels.
    p.fillRect(0, 0, w, kRulerH, pal.color(QPalette::Window));
    {
        const double spanSecs = double(span()) / m_rfHz;
        const bool hours = spanSecs >= 3600;
        QFont f = font();
        f.setPointSizeF(std::max(7.5, f.pointSizeF() * 0.85));
        p.setFont(f);
        const QFontMetricsF fm(f);
        RulerStep step = kRulerSteps[std::size(kRulerSteps) - 1];
        for (const RulerStep &st : kRulerSteps) {
            // Labels at least ~2 label widths apart (and 90 px): a calm ruler.
            const double labelW = std::max(90.0, 1.8 * fm.horizontalAdvance(rulerLabel(spanSecs, decimalsFor(st.secs), hours)));
            if (st.secs / spanSecs * w >= labelW) {
                step = st;
                break;
            }
        }
        const int decimals = decimalsFor(step.secs);
        QColor minorColor = pal.color(QPalette::WindowText);
        minorColor.setAlpha(90);
        p.setPen(minorColor);
        const double minorStep = step.secs / step.minor;
        for (qint64 i = 1; double(i) * minorStep < spanSecs; ++i) {
            if (i % step.minor == 0)
                continue;
            const double x = std::round(double(i) * minorStep / spanSecs * w) + 0.5;
            p.drawLine(QPointF(x, kRulerH - 3), QPointF(x, kRulerH));
        }
        p.setPen(pal.color(QPalette::WindowText));
        for (qint64 i = 0; double(i) * step.secs <= spanSecs; ++i) {
            const double t = double(i) * step.secs;
            const double x = std::round(t / spanSecs * w) + 0.5;
            p.drawLine(QPointF(x, kRulerH - 7), QPointF(x, kRulerH));
            const QString label = rulerLabel(t, decimals, hours);
            if (x + 3 + fm.horizontalAdvance(label) <= w - 2)
                p.drawText(QPointF(x + 3, kRulerH - 8), label);
        }
        QColor line = pal.color(QPalette::WindowText);
        line.setAlpha(60);
        p.fillRect(QRectF(0, kRulerH - 1, w, 1), line);
    }

    // Coverage strip
    paintCoverage(p, QRectF(0, stripY, w, kStripH), FieldIndex::Coverage::Unknown, pal);
    if (m_index) {
        const auto spans = m_index->coverage(0, span());
        for (const auto &s : spans) {
            const double x0 = xForSample(s.begin), x1 = std::max(xForSample(s.end), x0 + 1);
            paintCoverage(p, QRectF(x0, stripY, x1 - x0, kStripH), s.kind, pal);
        }
        // Quality graph (bPSNR)
        if (m_showQuality && graphH > 10) {
            const auto q = m_index->quality(0, span(), std::max(1, w / 2));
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
                    + double(span()) / std::max(1, w / 2);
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
                p.setPen(pal.color(QPalette::PlaceholderText));
                p.drawText(QPointF(4, graphY + 11), tr("bPSNR %1–%2 dB").arg(lo, 0, 'f', 0).arg(hi, 0, 'f', 0));
            }
        }
    }

}

void Timeline::paintOverlay(QPainter &p)
{
    const QPalette pal = palette();
    const int w = width(), h = height();
    const int stripY = kRulerH;
    if (m_length == 0)
        return;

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

    // Markers (hidden for now)
    // p.setPen(QPen(QColor(220, 200, 60), 1));
    // for (quint64 m : m_markers) {
    //     const double x = xForSample(m);
    //     if (x < -5 || x > w + 5)
    //         continue;
    //     p.drawLine(QPointF(x, kRulerH), QPointF(x, h));
    //     QPolygonF tri({QPointF(x - 4, kRulerH), QPointF(x + 4, kRulerH), QPointF(x, kRulerH + 6)});
    //     p.setBrush(QColor(220, 200, 60));
    //     p.drawPolygon(tri);
    // }

    // Current frame span + playhead
    if (m_frameEnd > m_frameBegin) {
        const double x0 = xForSample(m_frameBegin), x1 = std::max(x0 + 2, xForSample(m_frameEnd));
        QColor band = pal.color(QPalette::Text);
        band.setAlpha(170);
        p.fillRect(QRectF(x0, stripY - 3, x1 - x0, 3), band);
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
        emit inOutDragged();
        break;
    case Drag::Out:
        m_out = sampleForX(x);
        if (m_hasIn && m_out <= m_in)
            m_out = m_in + 1;
        update();
        emit inOutDragged();
        break;
    case Drag::None:
        setToolTip(m_length ? hoverText(x, event->position().y()) : QString());
        break;
    }
}

QString Timeline::hoverText(double x, double y) const
{
    const quint64 at = sampleForX(x);
    QString tip = tr("%1  (sample %2)").arg(formatTime(at, m_rfHz)).arg(at);
    if (m_index) {
        FieldIndex::Coverage kind = FieldIndex::Coverage::Unknown;
        const auto spans = m_index->coverage(at, at + 1);
        if (!spans.isEmpty())
            kind = spans.first().kind;
        switch (kind) {
        case FieldIndex::Coverage::Decoded:
            tip += QLatin1Char('\n') + tr("Decoded");
            break;
        case FieldIndex::Coverage::Faulty:
            tip += QLatin1Char('\n') + tr("Decoded with a field order fault");
            break;
        case FieldIndex::Coverage::FreeRun:
            tip += QLatin1Char('\n') + tr("Free-running (no vertical sync: line positions estimated)");
            break;
        case FieldIndex::Coverage::NoSignal:
            tip += QLatin1Char('\n') + tr("No signal (no valid fields found)");
            break;
        default:
            tip += QLatin1Char('\n') + tr("Not decoded yet");
            break;
        }
        // The nearest indexed field, if it is close (a few fields away).
        FieldSummary before, after, nearest;
        const bool hasBefore = m_index->fieldBefore(at + 1, &before);
        const bool hasAfter = m_index->fieldAtOrAfter(at, &after);
        const bool found = hasBefore || hasAfter;
        if (hasBefore && hasAfter)
            nearest = (at - before.fileLoc) <= (after.fileLoc - at) ? before : after;
        else if (found)
            nearest = hasBefore ? before : after;
        const double spf = std::max(1.0, m_index->rfSamplesPerField());
        const quint64 dist = found ? (nearest.fileLoc > at ? nearest.fileLoc - at : at - nearest.fileLoc) : 0;
        if (found && double(dist) <= 4 * spf) {
            QStringList parts;
            parts << tr("nearest field %1").arg(formatTime(nearest.fileLoc, m_rfHz));
            if (!std::isnan(nearest.bPsnr) && nearest.bPsnr > 0)
                parts << tr("bPSNR %1 dB").arg(nearest.bPsnr, 0, 'f', 1);
            parts << tr("%n dropout(s)", nullptr, nearest.dropoutCount);
            parts << (nearest.estimatedSync ? tr("no sync") : tr("sync OK"));
            tip += QLatin1Char('\n') + parts.join(QStringLiteral(" · "));
        }
    }
    if (y >= kRulerH && y < kRulerH + kStripH)
        tip += QLatin1Char('\n') + tr("Strip: green decoded · dotted amber faulty · striped blue free-running · hatched red no signal · grey not decoded");
    return tip;
}

void Timeline::mouseReleaseEvent(QMouseEvent *)
{
    if (m_drag == Drag::In || m_drag == Drag::Out)
        emit inOutChanged();
    if (m_drag == Drag::Playhead)
        emit seekRequested(m_playhead);
    m_drag = Drag::None;
}
