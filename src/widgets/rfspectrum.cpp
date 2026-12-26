#include "widgets/rfspectrum.h"

#include "engine/previewengine.h"
#include "app/profiles.h"
#include "settings/settingsmodel.h"
#include "settings/stageoptions.h"
#include "widgets/videoview.h"

#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QShortcut>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <cmath>
#include <functional>

namespace {
enum Trace { Raw, Luma, Burst, LumaFilter, BurstFilter, Count };
const QColor colors[Count] = {0xe3e9f1, 0x94ef57, 0xffd453, 0x49baff, 0xff686d};

double db(float a)
{
    return 20.0 * std::log10(std::max(1e-8, std::abs(double(a))));
}
}

// Both views use identical geometry. Moving the wipe changes only the
// original view's clip, including its dropout and guide overlays.
class RfVideo : public VideoView
{
public:
    explicit RfVideo(const SettingsModel &settings)
    {
        for (auto *view : {static_cast<VideoView *>(this), &original}) {
            view->applyPreviewLook(settings);
            view->setLineMarkerVisible(false);
            view->setPlaying(true);
        }
        original.setAttribute(Qt::WA_TransparentForMouseEvents);
        original.setFocusPolicy(Qt::NoFocus);
        original.hide();
        divider.setObjectName("rfDivider");
        divider.setAttribute(Qt::WA_TransparentForMouseEvents);
        divider.setStyleSheet("background: white; border: 1px solid #222");
        divider.hide();
    }

    void compare(const PreviewEngine::Picture &picture, const VideoParams &params, bool split)
    {
        const bool wipe = picture.frame && split;
        const auto key = picture.image.cacheKey();
        if (key == shownKey && wipe == !divider.isHidden())
            return;
        if (key != shownKey) {
            shownKey = key;
            const auto &shown = picture.frame;
            if (shown)
                original.setFrame(shown, picture.image, params);
            else
                original.clearFrame();
        }
        if (!wipe) {
            dragging = false;
            unsetCursor();
            original.clearMask();
        }
        divider.setVisible(wipe);
        positionDivider();
        original.setVisible(bool(picture.frame));
    }

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        VideoView::resizeEvent(event);
        original.setGeometry(rect());
        positionDivider();
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (!divider.isHidden() && event->button() == Qt::LeftButton && pictureRect().contains(event->position())) {
            dragging = true;
            mouseMoveEvent(event);
            return;
        }
        VideoView::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (!divider.isHidden()) {
            const QRectF r = pictureRect();
            if (dragging && r.width() > 0) {
                fraction = std::clamp((event->position().x() - r.left()) / r.width(), 0.0, 1.0);
                positionDivider();
            }
            setCursor(dragging || r.contains(event->position()) ? Qt::SplitHCursor : Qt::ArrowCursor);
            return;
        }
        VideoView::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (dragging && event->button() == Qt::LeftButton) {
            mouseMoveEvent(event);
            dragging = false;
            return;
        }
        VideoView::mouseReleaseEvent(event);
    }

private:
    void positionDivider()
    {
        if (divider.isHidden())
            return;
        const QRectF r = pictureRect();
        const int x = qRound(r.left() + fraction * r.width());
        original.setMask(QRegion(0, 0, std::max(1, x), height()));
        divider.setGeometry(x - 1, qRound(r.top()), 3, qRound(r.height()));
    }

    VideoView original{this};
    QWidget divider{this};
    qint64 shownKey = 0;
    double fraction = 0.5;
    bool dragging = false;
};

static bool aligned(const FramePtr &a, const FramePtr &b, double samplesPerField)
{
    if (!a || !b || bool(a->second) != bool(b->second))
        return false;
    // Allow small sync shifts, never a different field or a different pairing.
    auto near = [samplesPerField](quint64 x, quint64 y) {
        return (x > y ? x - y : y - x) <= samplesPerField / 4;
    };
    return a->first->isFirstField == b->first->isFirstField && near(a->begin, b->begin)
        && near(a->end, b->end) && (!a->second || (a->second->isFirstField == b->second->isFirstField
                                                  && near(a->second->fileLoc, b->second->fileLoc)));
}

class RfPlot : public QWidget
{
public:
    explicit RfPlot(SettingsModel *settings) : model(settings)
    {
        setMinimumSize(380, 240);
        setMouseTracking(true);
        setObjectName("rfPlot");
        setFocusPolicy(Qt::ClickFocus);
    }

    QCheckBox *toggle[Count] = {};
    QCheckBox *showOriginal = nullptr;
    QVector<float> openingLuma, openingBurst;
    td::RfSpectrum data;
    double nyquist = 0, low = 0, high = 0;
    QPoint cursorPos{-1, -1};
    int wheelTarget = -1;
    int orderDelta = 0;

    // Each handle edits the same MHz control as the numeric panel. Keep the
    // configured cutoff on the x axis even if another stage masks its knee.
    struct Handle {
        QString label;
        Trace trace;
        QDoubleSpinBox *freq;
        QDoubleSpinBox *other = nullptr;
        QDoubleSpinBox *gain = nullptr;
        bool lower = false;
        QDoubleSpinBox *bandwidth = nullptr;
        QDoubleSpinBox *order = nullptr;
    };
    QVector<Handle> handles;
    struct Drag {
        int index = -1;
        QPointF last;
        double freq = 0, gain = 0, width = 0, y = 0;
        bool linked = false;
        QJsonObject original;
    } drag;
    SettingsModel *model;
    std::function<void(QJsonObject)> dragFinished;
    bool dragging() const { return drag.index >= 0; }

    void addHandles(const QHash<QString, QDoubleSpinBox *> &fields)
    {
        auto pair = [&](Trace t, const QString &lo, const QString &hi, const QString &a, const QString &b,
                        const QString &lowOrder, const QString &highOrder) {
            handles.append({a, t, fields.value(lo), fields.value(hi), nullptr, true, nullptr, fields.value(lowOrder)});
            handles.append({b, t, fields.value(hi), fields.value(lo), nullptr, false, nullptr, fields.value(highOrder)});
        };
        pair(LumaFilter, "video_hpf_extra", "video_lpf_extra", tr("RF high-pass"), tr("RF low-pass"),
             "video_hpf_extra_order", "video_lpf_extra_order");
        pair(LumaFilter, "video_bpf_low", "video_bpf_high", tr("Luma bandpass low"), tr("Luma bandpass high"),
             "video_bpf_order", "video_bpf_order");
        pair(BurstFilter, "chroma_bpf_lower", "chroma_bpf_upper", tr("Chroma low"), tr("Chroma high"),
             "chroma_bpf_order", "chroma_bpf_order");
        handles.append({tr("Chroma notch"), BurstFilter, fields.value("chroma_audio_notch_freq")});
        handles.append({tr("RF peak"), LumaFilter, fields.value("video_rf_peak_freq"), nullptr,
                        fields.value("video_rf_peak_gain"), false, fields.value("video_rf_peak_bandwidth")});
        connect(model, &SettingsModel::stateChanged, this, qOverload<>(&QWidget::update));
        connect(model, &SettingsModel::valueChanged, this, qOverload<>(&QWidget::update));
    }

    struct Marker {
        int index;
        QPointF anchor, center;
    };

    QVector<Marker> markers() const
    {
        QVector<Marker> result;
        if (data.raw.isEmpty() || high <= low)
            return result;
        const QRect r = area();
        for (int i = 0; i < handles.size(); ++i) {
            const auto &h = handles[i];
            const auto &curve = h.trace == LumaFilter ? data.lumaGain : data.burstGain;
            if (!h.freq || (!h.freq->isEnabled() && drag.index != i) || !toggle[h.trace]->isChecked() || curve.isEmpty())
                continue;
            const double f = h.freq->value();
            if (f <= 0 || f < low || f > high)
                continue;
            const double x = r.left() + (f - low) / (high - low) * (r.width() - 1);
            const int bin = qRound(f / nyquist * (curve.size() - 1));
            const double level = std::clamp(db(curve[bin]), -110.0, 10.0);
            const double y = r.top() + (10 - level) * (r.height() - 1) / 120;
            // Stack nearby targets vertically, keeping a leader to the curve.
            const double top = r.top() + 8, bottom = r.bottom() - 8;
            // Keep the grabbed point under the pointer while a recalculated
            // curve is in flight, especially on very steep roll-offs.
            if (i == drag.index) {
                result.append({i, {x, y}, {x, std::clamp(drag.y, top, bottom)}});
                continue;
            }
            QPointF center(x, std::clamp(y, top, bottom));
            for (int n = 1; n <= 2 * handles.size() && std::any_of(result.begin(), result.end(), [&](const Marker &m) {
                     return QLineF(center, m.center).length() < 18;
                 }); ++n) {
                const double offset = ((n + 1) / 2) * (n % 2 ? 19 : -19);
                center.setY(std::clamp(y + offset, top, bottom));
            }
            result.append({i, {x, y}, center});
        }
        return result;
    }

    int hit(QPointF pos) const
    {
        int index = -1;
        double distance = 11;
        for (const auto &m : markers()) {
            const double d = QLineF(m.center, pos).length();
            if (d < distance) {
                index = m.index;
                distance = d;
            }
        }
        return index;
    }

    // The luma trace combines several stages. Assign the curve segment nearest
    // the peak to it, but always give an actual handle priority.
    int hoverTarget(QPoint pos) const
    {
        if (dragging())
            return drag.index;
        // Keep a wheel gesture on its handle even when the response moves
        // away from a stationary pointer (including gain crossing zero).
        if (wheelTarget >= 0 && pos == cursorPos && toggle[handles[wheelTarget].trace]->isChecked())
            return wheelTarget;
        const int direct = hit(pos);
        if (direct >= 0 || !area().contains(pos) || data.lumaGain.isEmpty() || high <= low)
            return direct;
        const auto r = area();
        const double f = low + (pos.x() - r.left()) * (high - low) / (r.width() - 1);
        const int bin = qRound(f / nyquist * (data.lumaGain.size() - 1));
        const double level = db(data.lumaGain[bin]);
        if (level < -110 || level > 10 || std::abs(pos.y() - r.top() - (10 - level) * (r.height() - 1) / 120) > 7)
            return -1;
        double distance = r.width();
        int nearest = -1;
        for (const auto &m : markers()) {
            const double dx = std::abs(m.anchor.x() - pos.x());
            if (handles[m.index].trace == LumaFilter && dx < distance) {
                distance = dx;
                nearest = m.index;
            }
        }
        return nearest >= 0 && handles[nearest].bandwidth ? nearest : -1;
    }

    // Mirror tape-decode's peaking() design: width is normalized to Nyquist.
    double peakQ(double width) const
    {
        return 0.5 / std::sinh(std::log(2.0) * width / (2 * nyquist));
    }

    void mousePressEvent(QMouseEvent *e) override
    {
        if (e->button() != Qt::LeftButton || dragging())
            return;
        wheelTarget = -1;
        const int i = hit(e->position());
        if (i < 0)
            return;
        const auto &h = handles[i];
        cursorPos = e->pos();
        for (const auto &m : markers())
            if (m.index == i)
                drag.y = m.center.y();
        drag.index = i;
        drag.last = e->position();
        drag.freq = h.freq->value();
        drag.gain = h.gain ? h.gain->value() : 0;
        drag.linked = h.other && h.other->isEnabled() && e->modifiers().testFlag(Qt::ControlModifier);
        drag.width = drag.linked ? h.other->value() - drag.freq : 0;
        for (auto *spin : {h.freq, h.gain, h.bandwidth, h.order, drag.linked ? h.other : nullptr}) {
            if (spin) {
                const auto key = spin->property("settingKey").toString();
                drag.original.insert(key, model->value(key));
            }
        }
        setFocus(Qt::MouseFocusReason);
        setCursor(Qt::ClosedHandCursor);
        update();
    }

    void moveHandle(QMouseEvent *event)
    {
        const auto &h = handles[drag.index];
        const double fine = event->modifiers().testFlag(Qt::ShiftModifier) ? 0.1 : 1;
        const QPointF delta = (event->position() - drag.last) * fine;
        drag.last = event->position();
        // One Hz inside the legal digital-filter range; never reverse a pair.
        const double min = 1e-6;
        const double max = std::min(h.freq->maximum(), (std::ceil(nyquist * 1e6) - 1) / 1e6);
        double lo = std::max({low, min, min - drag.width});
        double hi = std::min({high, max, max - drag.width});
        if (h.other && !drag.linked) {
            if (h.lower)
                hi = std::min(hi, h.other->value() - min);
            else
                lo = std::max(lo, h.other->value() + min);
        }
        if (lo > hi)
            return;
        drag.freq = std::clamp(drag.freq + delta.x() * (high - low) / (area().width() - 1), lo, hi);
        if (delta.isNull())
            return;
        h.freq->setValue(drag.freq);
        if (drag.linked)
            h.other->setValue(drag.freq + drag.width);
        if (h.gain && delta.y() != 0) {
            const double lastGain = drag.gain;
            drag.gain = std::clamp(drag.gain - delta.y() * 120 / area().height(),
                                   h.gain->minimum(), h.gain->maximum());
            drag.y += (lastGain - drag.gain) * area().height() / 120;
            h.gain->setValue(drag.gain);
        }
    }

    void mouseMoveEvent(QMouseEvent *e) override
    {
        if (cursorPos != e->pos())
            wheelTarget = -1;
        cursorPos = e->pos();
        if (dragging())
            moveHandle(e);
        else if (hit(e->position()) >= 0)
            setCursor(Qt::OpenHandCursor);
        else
            unsetCursor();
        update();
    }

    void endDrag()
    {
        drag = {};
        unsetCursor();
        update();
    }

    void mouseReleaseEvent(QMouseEvent *e) override
    {
        if (dragging() && e->button() == Qt::LeftButton) {
            cursorPos = e->pos();
            moveHandle(e);
            dragFinished(drag.original);
            endDrag();
        }
    }

    void keyPressEvent(QKeyEvent *e) override
    {
        if (dragging() && (e->key() == Qt::Key_Escape || e->matches(QKeySequence::Undo))) {
            cancelDrag();
            return;
        }
        QWidget::keyPressEvent(e);
    }

    void cancelDrag()
    {
        const auto values = drag.original;
        endDrag();
        model->setValues(values);
    }

    void drawMarkers(QPainter &p, int active)
    {
        p.setClipping(false);
        p.setRenderHint(QPainter::Antialiasing);
        for (const auto &m : markers()) {
            const auto &h = handles[m.index];
            const QColor color = colors[h.trace];
            const bool hot = m.index == active;
            const QPointF c = m.center;
            p.setPen(QPen(color, 1, Qt::DotLine));
            p.drawLine(m.anchor, c);
            if (hot || (dragging() && drag.linked && h.freq == handles[drag.index].other))
                p.drawLine(QPointF(c.x(), area().top()), QPointF(c.x(), area().bottom()));
            p.setPen(QPen(hot ? QColor(Qt::white) : color, 2));
            p.setBrush(hot ? color : QColor(0x0b121a));
            const int radius = hot ? 7 : 6;
            p.drawEllipse(c, radius, radius);
            p.setPen(Qt::NoPen);
            p.setBrush(hot ? QColor(0x0b121a) : color);
            p.drawEllipse(c, 2, 2);
        }
        if (active < 0)
            return;
        const auto &h = handles[active];
        QString text = tr("%1   %2 MHz").arg(h.label).arg(h.freq->value(), 0, 'f', 6);
        if (h.gain)
            text += tr("   %1 dB").arg(h.gain->value(), 0, 'f', 2);
        if (h.order)
            text += tr("   Order %1").arg(h.order->value(), 0, 'f', 0);
        if (h.bandwidth && h.bandwidth->value() > 0)
            text += tr("   Q %1   Width %2 MHz").arg(peakQ(h.bandwidth->value()), 0, 'g', 5)
                        .arg(h.bandwidth->value(), 0, 'f', 4);
        if (dragging() && drag.linked)
            text += tr("   ·   %1 MHz span").arg(std::abs(drag.width), 0, 'f', 4);
        const QRect r = area();
        QRect label = r;
        label.setHeight(fontMetrics().height() + 10);
        if (cursorPos.y() < r.center().y())
            label.moveBottom(r.bottom());
        p.fillRect(label, QColor(0x101d29));
        p.setPen(colors[h.trace]);
        p.drawText(label, Qt::AlignCenter, text);
    }

    void resetRange()
    {
        wheelTarget = -1;
        low = 0;
        high = nyquist;
        update();
    }

    QRect area() const { return rect().adjusted(48, 25, -24, -31); }

    void wheelEvent(QWheelEvent *event) override
    {
        const int delta = event->angleDelta().y();
        if (!nyquist || !delta || (!dragging() && !area().contains(event->position().toPoint())))
            return;
        const int index = hoverTarget(event->position().toPoint());
        cursorPos = event->position().toPoint();
        if (index < 0 || index != wheelTarget)
            orderDelta = 0;
        wheelTarget = -1;
        if (index >= 0 && handles[index].order) {
            wheelTarget = index;
            auto *order = handles[index].order;
            // High-resolution wheels can deliver a notch in several events.
            orderDelta += delta;
            const int steps = orderDelta / 120;
            orderDelta %= 120;
            if (steps && order->isEnabled())
                order->setValue(std::max(1.0, order->value() + steps));
            update();
            return;
        }
        if (index >= 0 && handles[index].bandwidth) {
            if (!dragging())
                wheelTarget = index;
            const auto &h = handles[index];
            const double steps = delta / 120.0 * (event->modifiers().testFlag(Qt::ShiftModifier) ? 0.1 : 1.0);
            if (event->modifiers().testFlag(Qt::ControlModifier)) {
                const double previous = h.gain->value();
                h.gain->setValue(previous + steps * 0.5);
                if (dragging()) {
                    drag.gain = h.gain->value();
                    drag.y -= (drag.gain - previous) * area().height() / 120;
                }
            } else if (h.bandwidth->isEnabled() && h.bandwidth->value() > 0) {
                const double q = peakQ(h.bandwidth->value()) * std::exp2(steps / 12.0);
                const double width = 2 * nyquist * std::asinh(0.5 / q) / std::log(2.0);
                h.bandwidth->setValue(std::max(1e-6, width));
            }
            update();
            return;
        }
        if (dragging())
            return;
        const double ratio = (event->position().x() - area().left()) / area().width();
        const double span = std::clamp((high - low) * (event->angleDelta().y() > 0 ? 0.75 : 4.0 / 3),
                                       nyquist / 512, nyquist);
        low = std::clamp(low + ratio * (high - low - span), 0.0, nyquist - span);
        high = low + span;
        update();
    }

    void mouseDoubleClickEvent(QMouseEvent *e) override
    {
        if (hit(e->position()) < 0)
            resetRange();
        else
            mousePressEvent(e);
    }
    void leaveEvent(QEvent *) override { wheelTarget = -1; cursorPos = {-1, -1}; update(); }

    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), QColor(0x0b121a));
        p.setPen(Qt::white);
        if (data.raw.isEmpty()) {
            p.drawText(rect(), Qt::AlignCenter, tr("Waiting for RF samples"));
            return;
        }
        const QRect r = area();
        auto y = [&](double level) { return r.top() + (10 - level) * r.height() / 120; };
        for (int level = -110; level <= 10; level += 10) {
            const int py = qRound(y(level));
            p.setPen(QColor(level ? 0x283642 : 0x556676));
            p.drawLine(r.left(), py, r.right(), py);
            p.setPen(QColor(0xa7baca));
            p.drawText(0, py - 10, r.left() - 7, 20, Qt::AlignRight | Qt::AlignVCenter, QString::number(level));
        }
        // Use 1, 2 or 5 times a power of ten for readable frequency divisions.
        const double spacing = (high - low) * 55 / r.width();
        const double base = std::pow(10.0, std::floor(std::log10(spacing)));
        const double step = base * (spacing <= base ? 1 : spacing <= 2 * base ? 2 : spacing <= 5 * base ? 5 : 10);
        const int decimals = std::max(0, -int(std::floor(std::log10(step))));
        for (int i = int(std::ceil(low / step)); i * step <= high; ++i) {
            const int px = r.left() + qRound((i * step - low) * (r.width() - 1) / (high - low));
            p.setPen(QColor(0x283642));
            p.drawLine(px, r.top(), px, r.bottom());
            p.setPen(QColor(0xa7baca));
            p.drawText(px - 34, r.bottom() + 4, 68, 20, Qt::AlignCenter,
                       QString::number(i * step, 'f', decimals));
        }
        p.drawText(9, 17, tr("RF · dBFS     Gain · dB     Frequency · MHz"));
        p.setClipRect(r);
        const int last = int(data.raw.size()) - 1;
        auto bin = [&](int x) { return (low + (high - low) * x / r.width()) * last / nyquist; };
        auto amplitude = [&](int t, int i, const QVector<float> *reference) {
            if (reference)
                return reference->at(i);
            switch (t) {
            case Luma: return data.raw[i] * data.lumaGain[i];
            case Burst: return data.raw[i] * data.burstGain[i];
            case LumaFilter: return data.lumaGain[i];
            case BurstFilter: return data.burstGain[i];
            default: return data.raw[i];
            }
        };
        // Keep both extrema per column so narrow carriers and notches survive zooming out.
        auto drawTrace = [&](int t, const QVector<float> *reference = nullptr) {
            if (!toggle[t]->isChecked() || ((t == Burst || t == BurstFilter) && data.burstGain.isEmpty())
                || (reference && reference->size() != data.raw.size()))
                return;
            QPainterPath path;
            for (int x = 0; x < r.width(); ++x) {
                const int first = std::min(last, int(bin(x)));
                const int end = std::min(last + 1, int(bin(x + 1)) + (x + 1 == r.width()));
                float a = amplitude(t, first, reference), b = a;
                for (int i = first + 1; i < end; ++i) {
                    const float v = amplitude(t, i, reference);
                    a = std::min(a, v);
                    b = std::max(b, v);
                }
                const int px = r.left() + x;
                if (x == 0)
                    path.moveTo(px, y(db(a)));
                else
                    path.lineTo(px, y(db(a)));
                if (a != b)
                    path.lineTo(px, y(db(b)));
            }
            p.setRenderHint(QPainter::Antialiasing, t >= LumaFilter);
            p.setPen(reference ? QPen(colors[t], 1.0, Qt::DashLine)
                               : QPen(colors[t], t >= LumaFilter ? 1.8 : 1.0));
            p.drawPath(path);
        };
        for (int t = Raw; t < LumaFilter; ++t)
            drawTrace(t);
        if (showOriginal->isChecked()) {
            // Avoid darkening the antialiased edges of coincident curves.
            if (openingLuma != data.lumaGain)
                drawTrace(LumaFilter, &openingLuma);
            if (openingBurst != data.burstGain)
                drawTrace(BurstFilter, &openingBurst);
        }
        drawTrace(LumaFilter);
        drawTrace(BurstFilter);
        const int active = hoverTarget(cursorPos);
        if (active < 0 && r.contains(cursorPos)) {
            p.setPen(QPen(QColor(0xa7baca), 1, Qt::DashLine));
            p.drawLine(cursorPos.x(), r.top(), cursorPos.x(), r.bottom());
            p.drawLine(r.left(), cursorPos.y(), r.right(), cursorPos.y());
            const int i = qRound(bin(cursorPos.x() - r.left()));
            const QString readout = tr("%1 MHz    Raw %2 dBFS    Luma gain %3 dB")
                .arg(nyquist * i / last, 0, 'f', 4).arg(db(data.raw[i]), 0, 'f', 1)
                .arg(db(data.lumaGain[i]), 0, 'f', 1);
            QRect label(r.left(), r.top(), r.width(), 23);
            p.fillRect(label, QColor(0x101d29));
            p.setPen(Qt::white);
            p.drawText(label, Qt::AlignCenter, readout);
        }
        drawMarkers(p, active);
    }
};

struct RfSpectrumWindow::RfGroup {
    QString title;
    QList<QPair<QString, QString>> entries;
};

QList<RfSpectrumWindow::RfGroup> RfSpectrumWindow::rfGroups()
{
    return {
        {tr("Luma bandpass"), {{"video_bpf_low", tr("Low")}, {"video_bpf_high", tr("High")},
                               {"video_bpf_order", tr("Order")}}},
        {tr("RF cutoffs"), {{"video_hpf_extra", tr("High-pass")}, {"video_hpf_extra_order", tr("Order")},
                             {"video_lpf_extra", tr("Low-pass")}, {"video_lpf_extra_order", tr("Order")}}},
        {tr("RF peaking"), {{"video_rf_peak_freq", tr("Centre")}, {"video_rf_peak_gain", tr("Gain")},
                             {"video_rf_peak_bandwidth", tr("Width")}}},
        {tr("Chroma bandpass"), {{"chroma_bpf_lower", tr("Low")}, {"chroma_bpf_upper", tr("High")},
                               {"chroma_bpf_order", tr("Order")}, {"chroma_audio_notch_freq", tr("Notch")}}},
    };
}

QStringList RfSpectrumWindow::filterKeys()
{
    QStringList keys;
    for (const auto &group : rfGroups())
        for (const auto &entry : group.entries)
            keys << entry.first;
    return keys;
}

RfSpectrumWindow::RfSpectrumWindow(PreviewEngine *engine, SettingsModel *settings, QWidget *parent, QAction *play)
    : QDialog(parent, Qt::Window), m_engine(engine), m_settings(settings),
      m_openingSource(engine->source()), m_openingSpec(engine->spec())
{
    setWindowTitle(tr("RF Filter Tuning"));
    setObjectName("rfSpectrumWindow");
    resize(1190, 670);
    auto *outer = new QVBoxLayout(this);
    auto *split = new QSplitter;
    outer->addWidget(split, 1);
    auto *preview = new QWidget;
    auto *column = new QVBoxLayout(preview);
    column->setContentsMargins(0, 0, 0, 0);
    m_video = new RfVideo(*settings);
    m_video->setMinimumSize(250, 200);
    m_video->installEventFilter(this);
    column->addWidget(m_video, 1);
    auto *controls = new QHBoxLayout;
    column->addLayout(controls);
    m_hold = new QPushButton(tr("Show original"));
    m_hold->setObjectName("rfHold");
    m_hold->setAutoDefault(false);
    m_hold->installEventFilter(this);
    controls->addWidget(m_hold);
    m_split = new QPushButton(tr("A/B"));
    m_split->setObjectName("rfCompare");
    m_split->setAutoDefault(false);
    m_split->setCheckable(true);
    controls->addWidget(m_split);
    m_version = new QLabel;
    m_version->setObjectName("rfVersion");
    m_version->setWordWrap(true);
    controls->addWidget(m_version, 1);
    split->addWidget(preview);
    connect(m_hold, &QPushButton::pressed, this, [this] { m_holding = true; updateVideo(); });
    connect(m_hold, &QPushButton::released, this, [this] { m_holding = false; updateVideo(); });
    connect(m_split, &QPushButton::toggled, this, &RfSpectrumWindow::updateVideo);
    connect(&m_comparison, &QFutureWatcher<PreviewEngine::Picture>::finished, this, [this] {
        auto result = m_comparison.future().takeResult();
        const auto current = m_engine->currentPicture();
        if (!m_cancel->isTriggered() && !current.pending && samePictures(current.frame, m_requested)) {
            if (!result.pending && !result.image.isNull() && result.image.size() == current.image.size()
                && result.neighbours == current.neighbours
                && aligned(result.frame, current.frame, m_engine->videoParams().rfSamplesPerField))
                m_original = std::move(result);
            else
                m_unavailable = current.frame;
        }
        m_cancel.reset();
        m_requested.reset();
        updateVideo();
    });
    auto *tabs = new QTabWidget;
    auto *page = new QWidget;
    tabs->addTab(page, tr("RF Spectrum"));
    auto *help = new QToolButton;
    help->setText("?");
    help->setAccessibleName(tr("RF spectrum shortcuts"));
    help->setToolTip(help->accessibleName());
    tabs->setCornerWidget(help);
    connect(help, &QToolButton::clicked, this, [this] {
        auto *guide = new QMessageBox(QMessageBox::NoIcon, tr("RF spectrum shortcuts"),
            tr("<b>Tune filters</b><br>"
               "Drag a point sideways to change frequency. Drag a peak up or down for gain.<br>"
               "<b>Ctrl + drag</b> either band edge to move both edges together.<br>"
               "<b>Shift + drag</b> for finer control. <b>Esc</b> cancels a drag."
               "<p><b>Mouse wheel</b><br>"
               "On a cutoff, change filter order. On a peak, change Q (higher means narrower).<br>"
               "<b>Ctrl + wheel</b> on a peak adjusts gain. Hold <b>Shift</b> for finer peak adjustments.<br>"
               "Away from points, scroll to zoom or double-click to fit the full spectrum.</p>"
               "<p><b>Review edits</b><br>"
               "<b>Ctrl+Z / Ctrl+Y</b> undo or redo a filter edit.<br>"
               "<b>Left / Right</b> step back or forward one frame.<br>"
               "Hold <b>Space</b> with the video or plot focused to see the original.<br>"
               "Turn on <b>A/B</b> and drag the divider to compare both versions.<br>"
               "<b>Original response</b> shows the opening filter curves as dashed lines.</p>"),
            QMessageBox::Close, this);
        guide->setAttribute(Qt::WA_DeleteOnClose);
        guide->open();
    });
    split->addWidget(tabs);
    split->setSizes({490, 670});
    auto *layout = new QVBoxLayout(page);
    m_plot = new RfPlot(settings);
    m_plot->installEventFilter(this);
    m_plot->dragFinished = [this](const QJsonObject &before) { recordUndo(before); };
    layout->addWidget(m_plot, 1);
    auto *legend = new QHBoxLayout;
    layout->addLayout(legend);
    const QStringList names{tr("Raw RF"), tr("Luma RF"), tr("Chroma RF"), tr("Luma filter"), tr("Chroma filter")};
    for (int i = 0; i < Count; ++i) {
        auto *check = new QCheckBox(names[i]);
        if (i == LumaFilter)
            check->setObjectName("rfLumaFilter");
        QPixmap swatch(14, 5);
        swatch.fill(colors[i]);
        check->setIcon(QIcon(swatch));
        check->setChecked(true);
        m_plot->toggle[i] = check;
        connect(check, &QCheckBox::toggled, m_plot, qOverload<>(&QWidget::update));
        legend->addWidget(check);
    }
    m_plot->showOriginal = new QCheckBox(tr("Original response"));
    m_plot->showOriginal->setObjectName("rfOriginalResponse");
    m_plot->showOriginal->setToolTip(tr("Show opening filter gains as dashed lines"));
    legend->addWidget(m_plot->showOriginal);
    connect(m_plot->showOriginal, &QCheckBox::toggled, m_plot, qOverload<>(&QWidget::update));

    auto *groups = new QHBoxLayout;
    outer->addLayout(groups);

    m_changeCount = new QLabel;
    m_changeCount->setObjectName("rfChangeCount");
    QHash<QString, QDoubleSpinBox *> fields;
    for (const auto &[title, entries] : rfGroups()) {
        auto *box = new QGroupBox(title);
        groups->addWidget(box);
        auto *form = new QFormLayout(box);
        for (const auto &entry : entries) {
            const QString key = entry.first;
            const auto *def = settings->def(key);
            if (!def)
                continue;

            const double scale = def->unit == "Hz" ? 1e6 : 1;
            auto *spin = new QDoubleSpinBox;
            spin->setObjectName("rf_" + key);
            spin->setProperty("settingKey", key);
            fields.insert(key, spin);
            spin->setKeyboardTracking(false);
            spin->installEventFilter(this);
            spin->setDecimals(def->type == "int" ? 0 : scale == 1 ? 2 : 6);
            spin->setRange(def->min / scale, def->max / scale);
            spin->setSingleStep(def->step > 0 ? def->step / scale : 1);
            if (!def->unit.isEmpty())
                spin->setSuffix(scale == 1 ? " " + def->unit : " MHz");
            auto *revert = new QPushButton(tr("↺"));
            revert->setToolTip(tr("Restore profile value"));
            revert->setAccessibleName(tr("Reset %1").arg(def->label));
            revert->setFixedWidth(30);
            revert->setAutoDefault(false);
            auto *row = new QHBoxLayout;
            row->addWidget(spin, 1);
            row->addWidget(revert);
            const QString title = entry.second;
            auto *label = new QLabel(title);
            label->setObjectName("rfLabel_" + key);
            label->setBuddy(spin);
            form->addRow(label, row);
            const auto opening = settings->value(key);
            const auto original = opening.isDouble() ? opening : settings->profileDefault(key);
            auto sync = [=, this] {
                QSignalBlocker block(spin);
                const auto stored = settings->value(key);
                const auto value = stored.isDouble() ? stored : settings->profileDefault(key);
                const bool changed = stored != opening;
                if (changed)
                    m_changedKeys.insert(key);
                else
                    m_changedKeys.remove(key);
                m_changeCount->setText(tr("%1 changed").arg(m_changedKeys.size()));
                label->setText(changed ? title + " *" : title);
                const bool dark = palette().color(QPalette::Window).lightness() < 128;
                label->setStyleSheet(changed ? QString("font-weight: bold; color: %1")
                                                   .arg(dark ? "#ffc04a" : "#915200") : QString());

                auto number = [spin](double v) {
                    return spin->locale().toString(v, 'f', spin->decimals()) + spin->suffix();
                };
                auto describe = [&](QJsonValue raw, QJsonValue resolved) {
                    if (!resolved.isDouble())
                        return tr("Auto");
                    const auto text = number(resolved.toDouble() / scale);
                    return raw.isDouble() ? text : tr("Auto (%1)").arg(text);
                };
                QString tip = def->help + tr("\nOriginal: %1\nCurrent: %2")
                                              .arg(describe(opening, original), describe(stored, value));
                if (original.isDouble() && value.isDouble()) {
                    const double delta = (value.toDouble() - original.toDouble()) / scale;
                    tip += tr("\nDifference: %1%2").arg(delta >= 0 ? "+" : "", number(delta));
                }
                spin->setToolTip(tip);
                label->setToolTip(tip);
                spin->setValue(value.toDouble() / scale);
                spin->setEnabled(settings->isEnabled(key) && settings->isVisible(key));
                revert->setEnabled(!settings->isDefault(key));
            };
            connect(settings, &SettingsModel::stateChanged, spin, sync);
            connect(settings, &SettingsModel::valueChanged, spin, [=](const QString &k) {
                if (k == key)
                    sync();
            });
            // Returning to the displayed starting value should keep an inherited
            // setting on Auto, even when the spin box rounded the profile value.
            sync();
            const bool startedAuto = settings->isDefault(key) && settings->profileDefault(key).isDouble();
            const double initial = spin->value();
            connect(spin, &QDoubleSpinBox::valueChanged, this, [=](double v) {
                const auto before = settings->value(key);
                if (startedAuto && v == initial)
                    settings->reset(key);
                else
                    settings->setValue(key, scale == 1 ? v : std::round(v * scale));
                if (!m_plot->dragging())
                    recordUndo({{key, before}});
            });
            connect(revert, &QPushButton::clicked, this, [=] {
                const auto before = settings->value(key);
                settings->reset(key);
                recordUndo({{key, before}});
            });
        }
    }
    m_plot->addHandles(fields);
    auto *bar = new QHBoxLayout;
    outer->addLayout(bar);
    auto button = [&](const QString &text) {
        auto *b = new QPushButton(text);
        b->setAutoDefault(false);
        bar->addWidget(b);
        return b;
    };
    auto *previous = button(tr("Previous frame"));
    previous->setToolTip(tr("Previous frame (Left arrow)"));
    connect(previous, &QPushButton::clicked, this, &RfSpectrumWindow::pauseRequested);
    connect(previous, &QPushButton::clicked, engine, &PreviewEngine::stepBack);
    new QShortcut(QKeySequence(Qt::Key_Left), this, [previous] { previous->click(); });
    if (play) {
        auto *transport = new QToolButton;
        transport->setDefaultAction(play);
        transport->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        bar->addWidget(transport);
    }
    auto *next = button(tr("Next frame"));
    next->setObjectName("rfNext");
    next->setToolTip(tr("Next frame (Right arrow)"));
    connect(next, &QPushButton::clicked, this, &RfSpectrumWindow::pauseRequested);
    connect(next, &QPushButton::clicked, engine, &PreviewEngine::stepForward);
    new QShortcut(QKeySequence(Qt::Key_Right), this, [next] { next->click(); });
    m_status = new QLabel;
    m_status->setWordWrap(true);
    m_status->setTextFormat(Qt::PlainText);
    bar->addWidget(m_status, 1);
    m_undo = button(tr("Undo"));
    m_undo->setObjectName("rfUndo");
    m_undo->setEnabled(false);
    m_undo->setToolTip(tr("Undo the last filter edit (Ctrl+Z)"));
    connect(m_undo, &QPushButton::clicked, this, &RfSpectrumWindow::undo);
    new QShortcut(QKeySequence::Undo, this, [this] { undo(); });
    m_redo = button(tr("Redo"));
    m_redo->setObjectName("rfRedo");
    m_redo->setEnabled(false);
    m_redo->setToolTip(tr("Redo the last undone filter edit (Ctrl+Y)"));
    connect(m_redo, &QPushButton::clicked, this, &RfSpectrumWindow::redo);
    new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Y), this, [this] { redo(); });
    auto *reset = button(tr("Reset RF filters"));
    reset->setObjectName("rfReset");
    connect(reset, &QPushButton::clicked, this, [=] {
        QJsonObject before;
        for (const auto &key : filterKeys()) {
            before.insert(key, settings->value(key));
            settings->reset(key);
        }
        recordUndo(before);
    });
    auto *exportRf = button(tr("Export RF profile…"));
    exportRf->setObjectName("rfExportProfile");
    exportRf->setToolTip(tr("Save these filter edits and other Profile settings as tape-decode JSON"));
    connect(exportRf, &QPushButton::clicked, this, [this] {
        if (const auto spec = m_engine->spec())
            profiles::exportRfProfile(this, spec->profile(), *m_settings, m_engine->source()->rfHz());
    });
    auto *cancel = button(tr("Cancel"));
    cancel->setObjectName("rfCancel");
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    bar->addWidget(m_changeCount);
    m_apply = button(tr("Apply && Close"));
    m_apply->setObjectName("rfApply");
    connect(m_apply, &QPushButton::clicked, this, [this] {
        m_acceptRequested = true;
        m_apply->setEnabled(false);
        m_redecode.stop();
        updateFilters();
    });

    m_redecode.setSingleShot(true);
    m_redecode.setInterval(350);
    connect(&m_redecode, &QTimer::timeout, this, &RfSpectrumWindow::updateFilters);
    connect(&m_builder, &QFutureWatcher<Design>::finished, this, [this] {
        m_building = false;
        if (!isVisible())
            return;
        m_design = m_builder.result();
        updateFilters();
        if (isVisible())
            refresh();
    });

    connect(engine, &PreviewEngine::frameChanged, this, &RfSpectrumWindow::updateVideo);
    connect(previous, &QPushButton::clicked, this, &RfSpectrumWindow::updateVideo);
    connect(next, &QPushButton::clicked, this, &RfSpectrumWindow::updateVideo);
    connect(&m_timer, &QTimer::timeout, this, &RfSpectrumWindow::refresh);
    // Keep a single worker, even during a fast sweep. Let it pick up the
    // newest controls on the next tick without queuing a job for every pixel.
    connect(settings, &SettingsModel::valueChanged, this, [this](const QString &key) {
        emit pauseRequested();
        m_acceptRequested = false;
        m_apply->setEnabled(true);
        m_redecode.start();
        updateVideo();
        if (!m_plot->dragging() && (key.endsWith("_order") || key == "video_rf_peak_bandwidth" || key == "video_rf_peak_gain"))
            updateFilters();
        if (m_plot->dragging() && m_timer.interval() != 50)
            m_timer.start(50);
    });
    connect(&m_worker, &QFutureWatcher<td::RfSpectrum>::finished, this, [this] {
        m_pending = false;
        if (!isVisible() || m_source != m_engine->source() || !m_spec)
            return;
        m_plot->data = m_worker.result();
        // The first analysis uses the opening spec. Retain only its gain
        // arrays, shared with the plot until the tuned data replaces them.
        if (m_spec == m_openingSpec && m_plot->openingLuma.isEmpty()) {
            m_plot->openingLuma = m_plot->data.lumaGain;
            m_plot->openingBurst = m_plot->data.burstGain;
        }
        m_status->setText(m_plot->data.error.isEmpty()
                              ? tr("%1 MS/s · RF sample %2").arg(m_source->rfHz() / 1e6).arg(m_start)
                              : m_plot->data.error);
        for (int t : {Burst, BurstFilter})
            m_plot->toggle[t]->setEnabled(!m_plot->data.burstGain.isEmpty());
        m_plot->update();
        if (m_plot->data.error.isEmpty())
            emit spectrumReady(m_start);
    });
}

void RfSpectrumWindow::recordUndo(QJsonObject before)
{
    for (auto it = before.begin(); it != before.end();) {
        if (it.value() == m_settings->value(it.key()))
            it = before.erase(it);
        else
            ++it;
    }
    if (before.isEmpty())
        return;
    if (m_history.size() >= 100)
        m_history.removeFirst();
    m_redoHistory.clear();
    m_redo->setEnabled(false);
    m_history.append(before);
    m_undo->setEnabled(true);
}

void RfSpectrumWindow::undo()
{
    if (m_plot->dragging()) {
        m_plot->cancelDrag();
    } else {
        restoreEdit(m_history, m_redoHistory);
    }
}

void RfSpectrumWindow::redo()
{
    if (!m_plot->dragging())
        restoreEdit(m_redoHistory, m_history);
}

void RfSpectrumWindow::restoreEdit(QList<QJsonObject> &from, QList<QJsonObject> &to)
{
    if (from.isEmpty())
        return;
    const auto edit = from.takeLast();
    QJsonObject inverse;
    for (auto it = edit.begin(); it != edit.end(); ++it)
        inverse.insert(it.key(), m_settings->value(it.key()));
    to.append(inverse);
    m_settings->setValues(edit);
    m_undo->setEnabled(!m_history.isEmpty());
    m_redo->setEnabled(!m_redoHistory.isEmpty());
}

bool RfSpectrumWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::FocusOut && m_holding
        && (watched == m_video || watched == m_plot || watched == m_hold)) {
        m_holding = false;
        updateVideo();
    }
    if ((event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease)
        && (watched == m_video || watched == m_plot)) {
        const auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Space && (key->modifiers() == Qt::NoModifier || m_holding)) {
            if (!key->isAutoRepeat()) {
                m_holding = event->type() == QEvent::KeyPress && m_hold->isEnabled();
                updateVideo();
            }
            return true;
        }
    }
    // Keep native text history while typing, then use the filter history.
    if (event->type() == QEvent::KeyPress && qobject_cast<QDoubleSpinBox *>(watched)) {
        const auto *key = static_cast<QKeyEvent *>(event);
        const bool forward = key->keyCombination() == (Qt::CTRL | Qt::Key_Y);
        if (forward ? m_redoHistory.isEmpty() : (!key->matches(QKeySequence::Undo) || m_history.isEmpty()))
            return false;
        auto *editor = watched->findChild<QLineEdit *>();
        if (editor && (forward ? editor->isRedoAvailable() : editor->isModified() && editor->isUndoAvailable()))
            return false;
        if (forward)
            redo();
        else
            undo();
        return true;
    }
    return QDialog::eventFilter(watched, event);
}

void RfSpectrumWindow::updateFilters()
{
    const auto source = m_engine->source();
    const auto current = m_engine->spec();
    if (!isVisible() || !source || !current)
        return;
    const auto options = QJsonDocument(m_settings->changedValues("decoder")).toJson(QJsonDocument::Compact);
    if (current->optionsJson() == options) {
        m_design = {options, current, {}};
    } else if (m_design.options != options) {
        if (!m_building) {
            m_building = true;
            m_status->setText(tr("Checking filter settings…"));
            m_builder.setFuture(QtConcurrent::run([source, current, options] {
                Design result;
                result.options = options;
                result.spec = td::Spec::create(source, current->profile(), options, &result.error);
                return result;
            }));
        }
        return;
    }
    if (!m_design.spec) {
        m_status->setText(m_design.error);
        m_apply->setEnabled(true);
        m_acceptRequested = false;
        return;
    }
    // While dragging, draw the new response over the cached raw samples.
    // Only restart the preview after a pause or an explicit Apply.
    if (m_acceptRequested)
        accept();
    else if (!m_redecode.isActive() && current != m_design.spec)
        m_engine->setSpec(m_design.spec);
}

void RfSpectrumWindow::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    m_video->setFocus(Qt::OtherFocusReason);
    m_plot->showOriginal->setChecked(false);
    m_timer.start(200);
    refresh();
}

void RfSpectrumWindow::hideEvent(QHideEvent *event)
{
    m_timer.stop();
    m_redecode.stop();
    m_plot->endDrag();
    m_plot->wheelTarget = -1;
    if (m_cancel)
        m_cancel->trigger();
    m_holding = false;
    m_video->compare({}, {}, false);
    m_video->clearFrame();
    m_displayed.reset();
    m_displayKey = 0;
    m_disabledReason = QString();
    m_original = {};
    m_unavailable.reset();
    m_reader.reset();
    m_source.reset();
    m_spec.reset();
    m_plot->data = {};
    QDialog::hideEvent(event);
}

void RfSpectrumWindow::setPlaying(bool playing)
{
    if (m_playing == playing)
        return;
    m_playing = playing;
    m_disabledReason = QString();
    updateVideo();
}

void RfSpectrumWindow::updateVideo()
{
    if (!isVisible())
        return;
    const auto current = m_engine->currentPicture();
    const auto &frame = current.frame;
    const auto spec = m_engine->spec();
    // A converge pass can replace the fields before the corresponding
    // image is ready. Keep the last complete pair while rendering.
    if (!current.pending && (current.image.cacheKey() != m_displayKey || frame != m_displayed)) {
        if (!samePictures(frame, m_displayed))
            m_unavailable.reset();
        m_displayed = frame;
        m_displayKey = current.image.cacheKey();
        if (frame) {
            m_video->setMessage({});
            m_video->setFrame(frame, current.image, stageoptions::previewParams(*m_settings, m_engine->videoParams()));
        } else {
            m_video->clearFrame();
            m_video->setMessage(m_engine->source() ? tr("Waiting for decoded picture")
                                                   : tr("Open an RF capture in the main window"));
        }
    }

    if (m_playing && !m_disabledReason.isNull())
        return;

    QString reason = QStringLiteral("");
    if (m_playing)
        reason = tr("Pause playback to compare");
    else if (!m_openingSpec || !spec || m_engine->source() != m_openingSource)
        reason = tr("No opening decoder available");
    else if (m_building || m_redecode.isActive() || m_plot->dragging())
        reason = tr("Waiting for filter changes");
    else if (!m_design.error.isEmpty())
        reason = tr("Correct the filter settings to compare");
    else if (!frame || current.pending || current.image.isNull())
        reason = tr("Waiting for the paused frame");
    else if (samePictures(frame, m_unavailable))
        reason = tr("Original frame unavailable or misaligned");

    const bool ready = reason.isEmpty();
    if (!ready)
        m_holding = false;
    if (m_disabledReason.isNull() || m_disabledReason != reason) {
        m_disabledReason = reason;
        m_hold->setEnabled(ready);
        m_split->setEnabled(ready);
        m_hold->setToolTip(ready ? tr("Hold here or press Space over the video or plot") : reason);
        m_split->setToolTip(ready ? tr("Drag the divider between original and tuned video") : reason);
    }

    // The tuning engine starts with the opening spec and keeps its renderer,
    // crop and display settings for this dialog's lifetime.
    if (ready && spec->optionsJson() == m_openingSpec->optionsJson())
        m_original = current;
    const bool compare = ready && (m_holding || m_split->isChecked());
    if (m_cancel && (!compare || !samePictures(frame, m_requested)))
        m_cancel->trigger();
    if (compare && aligned(frame, m_original.frame, m_engine->videoParams().rfSamplesPerField)
        && current.neighbours == m_original.neighbours && current.image.size() == m_original.image.size()) {
        m_video->compare(m_original, stageoptions::previewParams(*m_settings, m_engine->videoParams()), !m_holding);
        m_version->setText(m_holding ? tr("Original") : tr("Original  |  Tuned"));
        return;
    }

    m_video->compare({}, {}, false);
    if (compare && !m_cancel) {
        m_cancel = std::make_shared<td::Cancel>();
        m_requested = frame;
        m_comparison.setFuture(QtConcurrent::run(m_engine->comparisonJob(m_openingSpec, frame->begin, m_cancel)));
    }
    if (compare)
        m_version->setText(tr("Tuned · Loading original…"));
    else if (!ready && (m_split->isChecked() || samePictures(frame, m_unavailable)))
        m_version->setText(tr("Tuned · %1").arg(reason));
    else
        m_version->setText(tr("Tuned"));
}

void RfSpectrumWindow::refresh()
{
    const auto source = m_engine->source();
    if (m_plot->dragging() && !m_building)
        updateFilters();
    const auto spec = m_design.spec && source == m_source ? m_design.spec : m_engine->spec();
    const auto frame = m_engine->currentFrame();
    updateVideo();
    if (source != m_source || !spec) {
        m_plot->endDrag();
        m_design = {};
        m_plot->data = {};
        m_plot->nyquist = source ? source->rfHz() / 2e6 : 0;
        m_plot->resetRange();
    }
    if (!source || !spec) {
        m_reader.reset();
        m_source.reset();
        m_spec.reset();
        m_status->setText(source ? tr("Waiting for a valid decoder profile") : tr("No capture open"));
        return;
    }
    const quint64 start = frame ? frame->begin : m_engine->wantedSample();
    // At most one background read. Coalesce playback frames and reuse the raw
    // analysis when a new spec is applied at the same RF position.
    if (!m_plot->dragging() && m_timer.interval() != 200)
        m_timer.setInterval(200);
    if (!m_pending && (source != m_source || spec != m_spec || start != m_start)) {
        const bool reuse = source == m_source && start == m_start;
        if (source != m_source)
            m_reader = std::make_shared<td::RfReader>(source);
        m_source = source;
        m_spec = spec;
        m_start = start;
        m_pending = true;
        // The worker retains the session if the dialog closes during a read.
        m_worker.setFuture(QtConcurrent::run([reader = m_reader, spec, start,
                                              raw = reuse ? m_plot->data.raw : QVector<float>{}] {
            return reader->spectrum(spec, start, raw);
        }));
    }
    if (m_building || m_redecode.isActive())
        m_status->setText(tr("Previewing filter changes…"));
    else if (!m_design.error.isEmpty())
        m_status->setText(m_design.error);
    else if (!m_plot->data.error.isEmpty())
        m_status->setText(m_plot->data.error);
    else if (m_pending)
        m_status->setText(tr("Analyzing RF sample %1…").arg(m_start));
    else
        m_status->setText(tr("Preview only · %1 MS/s · RF sample %2").arg(source->rfHz() / 1e6).arg(m_start));
}
