#include "widgets/scopes.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QSettings>
#include <QShowEvent>
#include <QSpinBox>
#include <QVBoxLayout>

#include <cmath>

namespace scopes {

void activeLines(const VideoParams &p, int *first, int *last)
{
    const bool is525 = p.fieldHeight < 290;
    *first = is525 ? 40 : 44;
    *last = std::min(is525 ? 525 : 620, p.fieldHeight * 2);
}

double ire(const VideoParams &p, double v)
{
    const double zero = p.blanking16bIre > 0 ? p.blanking16bIre : p.black16bIre;
    const double hundred = p.white16bIre;
    if (hundred <= zero)
        return 0;
    return (v - zero) / (hundred - zero) * 100.0;
}

const quint16 *lineSamples(const ScopeInput &in, int frameLine, bool chroma, const FieldData **fieldOut)
{
    if (!in.frame || !in.params.isValid() || frameLine < 0)
        return nullptr;
    const bool firstIsFirst = in.frame->first && in.frame->first->isFirstField;
    // Even frame lines come from the first field.
    const bool wantFirstField = frameLine % 2 == 0;
    const FieldPtr &f = (wantFirstField == firstIsFirst) ? in.frame->first : in.frame->second;
    if (!f)
        return nullptr;
    const int fieldLine = frameLine / 2;
    if (fieldLine >= in.params.fieldHeight)
        return nullptr;
    const QVector<quint16> &plane = chroma ? f->chroma : f->luma;
    if (plane.size() < in.params.fieldWidth * in.params.fieldHeight)
        return nullptr;
    if (fieldOut)
        *fieldOut = f.get();
    return plane.constData() + size_t(fieldLine) * in.params.fieldWidth;
}

QString emptyText(const ScopeInput &in)
{
    if (!in.params.isValid())
        return QCoreApplication::translate("Scopes", "Open an RF capture to see the scopes");
    if (!in.frame)
        return QCoreApplication::translate("Scopes", "Waiting for the first decoded frame…");
    return {};
}

} // namespace scopes

namespace {

QColor phosphor(double density)
{
    const double d = std::clamp(density, 0.0, 1.0);
    return QColor::fromRgbF(float(0.25 * d), float(0.3 + 0.7 * d), float(0.25 * d));
}

// All scopes: one near-black background, light grey scale text.
const QColor kScopeBg(10, 11, 10);
const QColor kScaleText(205, 205, 205);

// The scale labels' font: a little smaller than the widget's, never tiny.
QFont scaleFont(const QFont &base)
{
    QFont f = base;
    f.setPointSizeF(std::max(7.5, base.pointSizeF() * 0.85));
    return f;
}

// Left margin for the IRE labels and the row above the plot for the unit.
int scaleMargin(const QFont &base)
{
    return QFontMetrics(scaleFont(base)).horizontalAdvance(QStringLiteral("\u221240")) + 8;
}
int scaleTop(const QFont &base)
{
    return int(std::ceil(QFontMetrics(scaleFont(base)).height() * 1.5));
}

// IRE graticule: a line every 10 IRE, labelled every 20 IRE, 0 and 100
// brighter; the unit above the labels.
void drawIreGraticule(QPainter &p, const QRectF &r, double lo, double hi)
{
    p.save();
    const QFont f = scaleFont(p.font());
    p.setFont(f);
    const qreal lh = QFontMetricsF(f).height();
    for (int ire = int(std::ceil(lo / 10)) * 10; ire <= hi; ire += 10) {
        const double y = std::round(r.bottom() - (ire - lo) / (hi - lo) * r.height()) + 0.5;
        const bool key = ire == 0 || ire == 100;
        const bool labelled = ire % 20 == 0;
        p.setPen(QPen(key ? QColor(150, 150, 150) : labelled ? QColor(90, 90, 90) : QColor(64, 64, 64), 1,
                      key || labelled ? Qt::SolidLine : Qt::DotLine));
        p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
        if (labelled) {
            p.setPen(kScaleText);
            const QString text = ire < 0 ? QStringLiteral("\u2212") + QString::number(-ire) : QString::number(ire);
            p.drawText(QRectF(0, y - lh / 2, r.left() - 5, lh), Qt::AlignRight | Qt::AlignVCenter, text);
        }
    }
    p.setPen(kScaleText);
    p.drawText(QRectF(0, 1, r.left() - 5, lh), Qt::AlignRight | Qt::AlignTop, QStringLiteral("IRE"));
    p.restore();
}

// A short message over a scope (empty states), on a dark backdrop so that it
// reads over a trace or the graticule.
void drawScopeMessage(QPainter &p, const QRectF &area, const QString &text, Qt::Alignment where = Qt::AlignCenter)
{
    p.save();
    const QFontMetricsF fm(p.font());
    const QRectF inner = area.adjusted(12, 8, -12, -8);
    QRectF box = fm.boundingRect(inner, Qt::AlignCenter | Qt::TextWordWrap, text).adjusted(-10, -5, 10, 5);
    if (where & Qt::AlignBottom)
        box.moveBottom(inner.bottom());
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0, 0, 0, 200));
    p.drawRoundedRect(box, 4, 4);
    p.setPen(kScaleText);
    p.drawText(box, Qt::AlignCenter | Qt::TextWordWrap, text);
    p.restore();
}

// A controls row above a scope.
QWidget *makeBar(QHBoxLayout **layout)
{
    auto *bar = new QWidget;
    auto *h = new QHBoxLayout(bar);
    h->setContentsMargins(6, 3, 6, 3);
    h->setSpacing(6);
    *layout = h;
    return bar;
}

// Line scope trace colours (also in its legend).
constexpr QRgb kLumaTrace = 0xff78e678, kChromaTrace = 0xffe678e6, kCompositeTrace = 0xfff0f078;

} // namespace

// Runs trace computations on the global thread pool, one at a time; a request
// made while one runs replaces any request still waiting (latest wins).
class AsyncTrace
{
public:
    explicit AsyncTrace(QWidget *owner) : m_owner(owner)
    {
        QObject::connect(&m_watcher, &QFutureWatcher<QImage>::finished, owner, [this] {
            m_image = m_watcher.result();
            m_running = false;
            m_owner->update();
            if (m_pending) {
                auto job = std::move(m_pending);
                m_pending = nullptr;
                start(std::move(job));
            }
        });
    }
    ~AsyncTrace()
    {
        m_pending = nullptr;
        m_watcher.waitForFinished();
    }
    void request(std::function<QImage()> job)
    {
        if (m_running)
            m_pending = std::move(job);
        else
            start(std::move(job));
    }
    const QImage &image() const { return m_image; }
    void wait()
    {
        while (m_running || m_pending) {
            m_watcher.waitForFinished();
            QCoreApplication::processEvents();
        }
    }

private:
    void start(std::function<QImage()> job)
    {
        m_running = true;
        m_watcher.setFuture(QtConcurrent::run(std::move(job)));
    }
    QWidget *m_owner;
    QFutureWatcher<QImage> m_watcher;
    std::function<QImage()> m_pending;
    bool m_running = false;
    QImage m_image;
};

// --- Waveform monitor ---------------------------------------------------------

WaveformScope::WaveformScope(QWidget *parent) : QWidget(parent), m_async(std::make_unique<AsyncTrace>(this))
{
    setMinimumSize(120, 80);
    setAccessibleName(tr("Waveform monitor"));
}

WaveformScope::~WaveformScope() = default;

QRect WaveformScope::plotRect() const
{
    const int left = scaleMargin(font()), top = scaleTop(font());
    return QRect(left, top, std::max(16, width() - left - 6), std::max(16, height() - top - 6));
}

void WaveformScope::setInput(const ScopeInput &in)
{
    m_in = in;
    rebuild();
}

void WaveformScope::setMode(Mode m)
{
    m_mode = m;
    rebuild();
}

void WaveformScope::setFullLine(bool full)
{
    m_fullLine = full;
    rebuild();
}

void WaveformScope::waitForTrace()
{
    m_async->wait();
}

static constexpr double kWfmLo = -45, kWfmHi = 115;

QImage WaveformScope::renderTrace(const QSize &size) const
{
    return renderTrace(m_in, m_mode, m_fullLine, size);
}

QImage WaveformScope::renderTrace(const ScopeInput &m_in, Mode mode, bool fullLine, const QSize &size)
{
    const VideoParams &p = m_in.params;
    if (!m_in.frame || !p.isValid() || size.isEmpty())
        return {};
    const int W = size.width(), H = size.height();
    const int x0 = fullLine ? 0 : p.activeVideoStart;
    const int x1 = fullLine ? p.fieldWidth : p.activeVideoEnd;
    int l0, l1;
    scopes::activeLines(p, &l0, &l1);
    const Mode m_mode = mode;
    const int channels = m_mode == Mode::RgbParade ? 3 : 1;
    QVector<quint32> hist(size_t(W) * H * channels / channels * 1, 0);
    QVector<quint32> histR, histG, histB;
    if (channels == 3) {
        histR.fill(0, W * H);
        histG.fill(0, W * H);
        histB.fill(0, W * H);
    }
    auto yFor = [&](double ire) { return int(std::lround((kWfmHi - ire) / (kWfmHi - kWfmLo) * (H - 1))); };
    if (m_mode == Mode::RgbParade) {
        if (m_in.rgb.isNull())
            return {};
        const int third = W / 3;
        for (int line = l0; line < l1 && line < m_in.rgb.height(); ++line) {
            const uchar *row = m_in.rgb.constScanLine(line);
            for (int x = x0; x < x1 && x < m_in.rgb.width(); ++x) {
                const int col = int(double(x - x0) / (x1 - x0) * third);
                for (int c = 0; c < 3; ++c) {
                    const double ire = row[x * 3 + c] / 255.0 * 100.0;
                    const int y = yFor(ire);
                    if (y >= 0 && y < H) {
                        QVector<quint32> &h = c == 0 ? histR : c == 1 ? histG : histB;
                        h[y * W + std::min(W - 1, col + c * third)]++;
                    }
                }
            }
        }
    } else {
        for (int line = l0; line < l1; ++line) {
            const quint16 *y = scopes::lineSamples(m_in, line, false);
            const quint16 *c = m_mode == Mode::Composite ? scopes::lineSamples(m_in, line, true) : nullptr;
            if (!y)
                continue;
            for (int x = x0; x < x1; ++x) {
                double v = y[x];
                if (c)
                    v += double(c[x]) - 32768.0;
                const int yy = yFor(scopes::ire(p, v));
                const int col = int(double(x - x0) / (x1 - x0) * (W - 1));
                if (yy >= 0 && yy < H)
                    hist[yy * W + col]++;
            }
        }
    }
    QImage img(W, H, QImage::Format_RGB32);
    img.fill(kScopeBg);
    auto maxOf = [](const QVector<quint32> &h) { quint32 m = 1; for (quint32 v : h) m = std::max(m, v); return m; };
    auto paint = [&](const QVector<quint32> &h, int chan) {
        const double norm = std::log1p(double(maxOf(h)) * 0.25);
        for (int i = 0; i < h.size(); ++i) {
            if (!h[i])
                continue;
            const double d = std::log1p(double(h[i])) / norm;
            QRgb &px = reinterpret_cast<QRgb *>(img.bits())[i];
            if (chan < 0)
                px = phosphor(0.25 + d).rgb();
            else {
                int r = qRed(px), g = qGreen(px), b = qBlue(px);
                const int v = std::min(255, int(60 + 195 * d));
                (chan == 0 ? r : chan == 1 ? g : b) = v;
                px = qRgb(r, g, b);
            }
        }
    };
    if (channels == 3) {
        paint(histR, 0);
        paint(histG, 1);
        paint(histB, 2);
    } else {
        paint(hist, -1);
    }
    return img;
}

void WaveformScope::rebuild()
{
    m_async->request([in = m_in, mode = m_mode, full = m_fullLine, size = plotRect().size()] {
        return renderTrace(in, mode, full, size);
    });
}

void WaveformScope::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), kScopeBg);
    const QRectF r = plotRect();
    if (!m_async->image().isNull() && m_in.frame)
        p.drawImage(r, m_async->image());
    drawIreGraticule(p, r, kWfmLo, kWfmHi);
    const QString empty = scopes::emptyText(m_in);
    if (!empty.isEmpty())
        drawScopeMessage(p, r, empty);
}

WaveformPanel::WaveformPanel(QWidget *parent) : QWidget(parent)
{
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    QHBoxLayout *bar;
    v->addWidget(makeBar(&bar));
    auto *mode = new QComboBox;
    mode->addItem(tr("Luma"));
    mode->setItemData(0, tr("Y: the luma samples of the time-base corrected signal"), Qt::ToolTipRole);
    mode->addItem(tr("Composite (Luma + Chroma)"));
    mode->setItemData(1, tr("Y+C: luma plus the chroma samples, the composite video signal"), Qt::ToolTipRole);
    mode->addItem(tr("RGB Parade"));
    mode->setItemData(2, tr("R, G and B of the decoded picture side by side (0–100 on the scale)"), Qt::ToolTipRole);
    mode->setToolTip(tr("The signal the waveform monitor plots against the IRE scale"));
    auto *label = new QLabel(tr("Signal"));
    label->setBuddy(mode);
    auto *full = new QCheckBox(tr("Full line"));
    full->setToolTip(tr("Plot the whole line including sync and colour burst, not only the active picture"));
    bar->addWidget(label);
    bar->addWidget(mode);
    bar->addWidget(full);
    bar->addStretch();
    m_scope = new WaveformScope;
    v->addWidget(m_scope, 1);
    connect(mode, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this](int i) { m_scope->setMode(WaveformScope::Mode(i)); });
    connect(full, &QCheckBox::toggled, m_scope, &WaveformScope::setFullLine);
}

// --- Line scope ---------------------------------------------------------------

LineScope::LineScope(QWidget *parent) : QWidget(parent)
{
    setMinimumSize(120, 80);
    setMouseTracking(true);
    setAccessibleName(tr("Line scope"));
}

void LineScope::setInput(const ScopeInput &in)
{
    m_in = in;
    m_traceDirty = true;
    update();
}

void LineScope::setLine(int frameLine)
{
    if (frameLine == m_line)
        return;
    m_line = frameLine;
    m_traceDirty = true;
    update();
    emit lineChanged(frameLine);
}

void LineScope::setShown(bool *flag, bool on)
{
    *flag = on;
    m_traceDirty = true;
    update();
}

void LineScope::mouseMoveEvent(QMouseEvent *e)
{
    m_hoverX = int(e->position().x());
    update(); // the cached trace is only blitted again
}

static constexpr double kLineLo = -50, kLineHi = 130;

QRectF LineScope::plotRect() const
{
    const int left = scaleMargin(font()), top = scaleTop(font());
    const int labelRow = QFontMetrics(font()).height() + 6;
    return QRectF(left, top, std::max(16, width() - left - 6), std::max(16, height() - top - labelRow));
}

void LineScope::rebuildTrace(const QRectF &r)
{
    m_traceDirty = false;
    m_trace = QImage();
    const VideoParams &vp = m_in.params;
    const quint16 *y = scopes::lineSamples(m_in, m_line, false);
    const quint16 *c = scopes::lineSamples(m_in, m_line, true);
    const int W = vp.fieldWidth;
    const qreal dpr = devicePixelRatioF();
    const int dw = int(std::ceil(r.width() * dpr)), dh = int(std::ceil(r.height() * dpr));
    if (!y || W < 2 || dw < 2 || dh < 2)
        return;
    m_trace = QImage(dw, dh, QImage::Format_ARGB32_Premultiplied);
    m_trace.setDevicePixelRatio(dpr);
    m_trace.fill(Qt::transparent);
    const double cBase = vp.blanking16bIre > 0 ? vp.blanking16bIre : vp.black16bIre;
    std::vector<float> rows(static_cast<size_t>(W));
    // One trace: per device column, a vertical span from the lowest to the
    // highest sample it covers (including the neighbours it connects to), so
    // dense signals such as the chroma subcarrier cost the same as flat ones.
    auto trace = [&](auto value, QRgb color) {
        const double scale = (dh - 1) / (kLineHi - kLineLo);
        for (int x = 0; x < W; ++x)
            rows[size_t(x)] = float((kLineHi - value(x)) * scale);
        const double perCol = double(W - 1) / (dw - 1);
        auto *bits = reinterpret_cast<QRgb *>(m_trace.bits());
        const qsizetype stride = m_trace.bytesPerLine() / 4;
        for (int col = 0; col < dw; ++col) {
            const int s0 = int(std::floor(col * perCol));
            const int s1 = std::min(W - 1, int(std::ceil((col + 1) * perCol)));
            float lo = rows[size_t(s0)], hi = lo;
            for (int s = s0 + 1; s <= s1; ++s) {
                lo = std::min(lo, rows[size_t(s)]);
                hi = std::max(hi, rows[size_t(s)]);
            }
            const int y0 = std::clamp(int(std::floor(lo)), 0, dh - 1);
            const int y1 = std::clamp(int(std::ceil(hi)), 0, dh - 1);
            for (int yy = y0; yy <= y1; ++yy)
                bits[yy * stride + col] = color;
        }
    };
    if (m_showY)
        trace([&](int x) { return scopes::ire(vp, y[x]); }, kLumaTrace);
    if (c && m_showC)
        trace([&](int x) { return scopes::ire(vp, double(c[x]) - 32768.0 + cBase); }, kChromaTrace);
    if (c && m_showComposite)
        trace([&](int x) { return scopes::ire(vp, double(y[x]) + double(c[x]) - 32768.0); }, kCompositeTrace);
}

void LineScope::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), kScopeBg);
    const VideoParams &vp = m_in.params;
    const QRectF r = plotRect();
    const double lo = kLineLo, hi = kLineHi;
    const FieldData *field = nullptr;
    const quint16 *y = scopes::lineSamples(m_in, m_line, false, &field);
    drawIreGraticule(p, r, lo, hi);
    if (!y) {
        const QString empty = scopes::emptyText(m_in);
        drawScopeMessage(p, r, empty.isEmpty() ? tr("Click a line in the picture to inspect it") : empty);
        return;
    }
    const int W = vp.fieldWidth;
    auto xFor = [&](double x) { return r.left() + x / (W - 1) * r.width(); };
    // Burst and active markers.
    p.fillRect(QRectF(xFor(vp.colourBurstStart), r.top(), xFor(vp.colourBurstEnd) - xFor(vp.colourBurstStart), r.height()),
               QColor(255, 200, 80, 35));
    p.setPen(QPen(QColor(80, 200, 255, 160), 1, Qt::DashLine));
    p.drawLine(QPointF(xFor(vp.activeVideoStart), r.top()), QPointF(xFor(vp.activeVideoStart), r.bottom()));
    p.drawLine(QPointF(xFor(vp.activeVideoEnd), r.top()), QPointF(xFor(vp.activeVideoEnd), r.bottom()));
    // Dropouts on this line.
    if (field) {
        const int fieldLine = m_line / 2 + 1;
        for (const DropoutSpan &d : field->dropouts)
            if (d.fieldLine == fieldLine)
                p.fillRect(QRectF(xFor(d.startx), r.bottom() - 6, xFor(d.endx) - xFor(d.startx), 6), QColor(255, 40, 40));
    }
    if (m_traceDirty || m_trace.isNull() || !qFuzzyCompare(m_trace.devicePixelRatio(), devicePixelRatioF())
        || m_trace.size() != QSize(int(std::ceil(r.width() * devicePixelRatioF())), int(std::ceil(r.height() * devicePixelRatioF()))))
        rebuildTrace(r);
    if (!m_trace.isNull())
        p.drawImage(r.topLeft(), m_trace);
    p.setPen(kScaleText);
    QString label = tr("Frame line %1 (field %2, line %3)").arg(m_line + 1).arg(m_line % 2 == 0 ? 1 : 2).arg(m_line / 2 + 1);
    if (m_hoverX >= r.left() && m_hoverX <= r.right()) {
        const int x = int((m_hoverX - r.left()) / r.width() * (W - 1));
        label += tr("   x=%1  Y=%2 IRE").arg(x).arg(scopes::ire(vp, y[x]), 0, 'f', 1);
        p.setPen(QPen(QColor(255, 255, 255, 80)));
        p.drawLine(QPointF(m_hoverX, r.top()), QPointF(m_hoverX, r.bottom()));
        p.setPen(kScaleText);
    }
    p.drawText(QRectF(r.left(), r.bottom(), r.width(), height() - r.bottom()), Qt::AlignLeft | Qt::AlignVCenter, label);
    // Legend of the shown traces, right-aligned in the row above the plot.
    p.setFont(scaleFont(font()));
    const QFontMetricsF fm(p.font());
    const bool c = scopes::lineSamples(m_in, m_line, true) != nullptr;
    double lx = r.right();
    const struct { bool shown; QRgb color; QString name; } legend[] = {
        {m_showComposite && c, kCompositeTrace, tr("Composite")}, {m_showC && c, kChromaTrace, tr("Chroma")},
        {m_showY, kLumaTrace, tr("Luma")}};
    for (const auto &e : legend) {
        if (!e.shown)
            continue;
        const double tw = fm.horizontalAdvance(e.name);
        lx -= tw;
        p.setPen(kScaleText);
        p.drawText(QRectF(lx, 1, tw, fm.height()), Qt::AlignLeft | Qt::AlignTop, e.name);
        lx -= 16;
        p.fillRect(QRectF(lx, 1 + fm.height() / 2 - 1.5, 12, 3), QColor(e.color));
        lx -= 12;
    }
}

LineScopePanel::LineScopePanel(QWidget *parent) : QWidget(parent)
{
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    QHBoxLayout *bar;
    v->addWidget(makeBar(&bar));
    // The line is chosen as field + line in the field (frame line
    // (line - 1) * 2 + field - 1), as the picture's split-fields view shows it.
    m_fieldSpin = new QSpinBox;
    m_fieldSpin->setRange(1, 2);
    m_fieldSpin->setWrapping(true);
    m_fieldSpin->setValue(1);
    m_fieldSpin->setToolTip(tr("Field of the line shown (1 = the first field)"));
    auto *fieldLabel = new QLabel(tr("Field"));
    fieldLabel->setBuddy(m_fieldSpin);
    m_lineSpin = new QSpinBox;
    m_lineSpin->setRange(0, 350);
    m_lineSpin->setSpecialValueText(tr("None"));
    m_lineSpin->setValue(0);
    m_lineSpin->setToolTip(tr("Line in the field shown (1 = the field's first line); click a line in the picture to pick it"));
    auto *label = new QLabel(tr("Line"));
    label->setBuddy(m_lineSpin);
    auto *y = new QCheckBox(tr("Luma"));
    y->setToolTip(tr("Y: the luma samples (green trace)"));
    y->setChecked(true);
    auto *c = new QCheckBox(tr("Chroma"));
    c->setToolTip(tr("C: the chroma samples, around blanking level (magenta trace)"));
    c->setChecked(true);
    auto *comp = new QCheckBox(tr("Composite"));
    comp->setToolTip(tr("Y+C: luma plus chroma, the composite video signal (yellow trace)"));
    bar->addWidget(fieldLabel);
    bar->addWidget(m_fieldSpin);
    bar->addSpacing(4);
    bar->addWidget(label);
    bar->addWidget(m_lineSpin);
    bar->addSpacing(4);
    bar->addWidget(y);
    bar->addWidget(c);
    bar->addWidget(comp);
    bar->addStretch();
    m_scope = new LineScope;
    v->addWidget(m_scope, 1);
    // Spin boxes -> scope -> lineChanged (also to the picture's marker); the
    // spin boxes follow the scope with their signals blocked (no loop).
    auto pick = [this] {
        const int l = m_lineSpin->value();
        m_scope->setLine(l <= 0 ? -1 : (l - 1) * 2 + (m_fieldSpin->value() - 1));
    };
    connect(m_fieldSpin, qOverload<int>(&QSpinBox::valueChanged), this, pick);
    connect(m_lineSpin, qOverload<int>(&QSpinBox::valueChanged), this, pick);
    connect(m_scope, &LineScope::lineChanged, this, [this](int l) { syncSpins(l); });
    connect(y, &QCheckBox::toggled, this, [this](bool on) { m_scope->setShown(&m_scope->m_showY, on); });
    connect(c, &QCheckBox::toggled, this, [this](bool on) { m_scope->setShown(&m_scope->m_showC, on); });
    connect(comp, &QCheckBox::toggled, this, [this](bool on) { m_scope->setShown(&m_scope->m_showComposite, on); });
}

void LineScopePanel::setInput(const ScopeInput &in)
{
    if (in.params.isValid())
        m_lineSpin->setMaximum(in.params.fieldHeight);
    m_scope->setInput(in);
}

void LineScopePanel::setLine(int frameLine)
{
    m_scope->setLine(frameLine);
}

void LineScopePanel::syncSpins(int frameLine)
{
    const QSignalBlocker bf(m_fieldSpin), bl(m_lineSpin);
    if (frameLine < 0) {
        m_lineSpin->setValue(0);
        return;
    }
    m_fieldSpin->setValue(frameLine % 2 + 1);
    m_lineSpin->setValue(frameLine / 2 + 1);
}

// --- Vectorscope --------------------------------------------------------------

Vectorscope::Vectorscope(QWidget *parent) : QWidget(parent), m_async(std::make_unique<AsyncTrace>(this))
{
    setMinimumSize(100, 100);
    setAccessibleName(tr("Vectorscope"));
}

Vectorscope::~Vectorscope() = default;

int Vectorscope::side() const
{
    return std::max(64, std::min(width(), height()) - 8);
}

void Vectorscope::setInput(const ScopeInput &in)
{
    m_in = in;
    rebuild();
}

void Vectorscope::waitForTrace()
{
    m_async->wait();
}

void Vectorscope::rebuild()
{
    m_async->request([in = m_in, gain = m_gain, side = side()] { return renderTrace(in, gain, side); });
    update(); // graticule (gain) now; the trace when computed
}

QImage Vectorscope::renderTrace(const ScopeInput &in, double gain, int side)
{
    if (in.rgb.isNull() || !in.params.isValid())
        return {};
    QVector<quint32> hist(side * side, 0);
    int l0, l1;
    scopes::activeLines(in.params, &l0, &l1);
    const int x0 = in.params.activeVideoStart, x1 = std::min(in.params.activeVideoEnd, in.rgb.width());
    const double scale = side / 2.0 / 0.5 * 0.9 * gain; // |UV| of 0.5 reaches ~90% radius
    const bool rgb888 = in.rgb.format() == QImage::Format_RGB888;
    const QImage rgb = rgb888 ? in.rgb : in.rgb.convertToFormat(QImage::Format_RGB888);
    // U and V are linear in R, G, B: per-channel tables in pixels.
    const double half = side / 2.0;
    // A picture without colour puts (almost) every pixel in the centre.
    const double greyR2 = std::pow(0.03 * scale / gain, 2);
    qint64 pixels = 0, coloured = 0;
    float uR[256], uG[256], uB[256], vR[256], vG[256], vB[256];
    for (int i = 0; i < 256; ++i) {
        const double c = i / 255.0;
        // U = 0.492 (B - Y), V = 0.877 (R - Y), Y = 0.299 R + 0.587 G + 0.114 B
        uR[i] = float(0.492 * -0.299 * c * scale);
        uG[i] = float(0.492 * -0.587 * c * scale);
        uB[i] = float(0.492 * (1 - 0.114) * c * scale);
        vR[i] = float(-0.877 * (1 - 0.299) * c * scale);
        vG[i] = float(-0.877 * -0.587 * c * scale);
        vB[i] = float(-0.877 * -0.114 * c * scale);
    }
    for (int line = l0; line < l1 && line < rgb.height(); ++line) {
        const uchar *row = rgb.constScanLine(line);
        for (int x = x0; x < x1; ++x) {
            const uchar R = row[x * 3], G = row[x * 3 + 1], B = row[x * 3 + 2];
            const double du = double(uR[R] + uG[G] + uB[B]), dv = double(vR[R] + vG[G] + vB[B]);
            ++pixels;
            coloured += du * du + dv * dv > greyR2;
            const int px = int(half + du);
            const int py = int(half + dv);
            if (px >= 0 && px < side && py >= 0 && py < side)
                hist[py * side + px]++;
        }
    }
    quint32 mx = 1;
    for (quint32 v : hist)
        mx = std::max(mx, v);
    const double norm = std::log1p(double(mx) * 0.2);
    QImage trace(side, side, QImage::Format_RGB32);
    trace.fill(kScopeBg);
    QRgb *bits = reinterpret_cast<QRgb *>(trace.bits());
    for (int i = 0; i < hist.size(); ++i)
        if (hist[i])
            bits[i] = phosphor(0.3 + std::log1p(double(hist[i])) / norm).rgb();
    trace.setText(QStringLiteral("colour"), coloured * 1000 >= pixels ? QStringLiteral("1") : QStringLiteral("0"));
    return trace;
}

void Vectorscope::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), kScopeBg);
    const int side = this->side();
    const QRectF r((width() - side) / 2.0, (height() - side) / 2.0, side, side);
    const QImage &trace = m_async->image();
    const bool hasTrace = !trace.isNull() && trace.width() == side && !m_in.rgb.isNull();
    if (hasTrace)
        p.drawImage(r.topLeft(), trace);
    const QPointF c = r.center();
    const double scale = side / 2.0 / 0.5 * 0.9 * m_gain;
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(QColor(110, 110, 110), 1));
    p.drawEllipse(c, side * 0.45, side * 0.45);
    p.drawLine(QPointF(r.left(), c.y()), QPointF(r.right(), c.y()));
    p.drawLine(QPointF(c.x(), r.top()), QPointF(c.x(), r.bottom()));
    // 75% colour-bar targets.
    struct Target { const char *name; double r, g, b; };
    const Target targets[] = {{"R", .75, 0, 0}, {"Mg", .75, 0, .75}, {"B", 0, 0, .75},
                              {"Cy", 0, .75, .75}, {"G", 0, .75, 0}, {"Yl", .75, .75, 0}};
    const QFont normal = p.font();
    p.setFont(scaleFont(normal));
    for (const Target &t : targets) {
        const double Y = 0.299 * t.r + 0.587 * t.g + 0.114 * t.b;
        const double U = 0.492 * (t.b - Y), V = 0.877 * (t.r - Y);
        const QPointF pt(c.x() + U * scale, c.y() - V * scale);
        p.setPen(QPen(QColor(225, 185, 85), 1));
        p.drawRect(QRectF(pt.x() - 5, pt.y() - 5, 10, 10));
        p.drawText(pt + QPointF(7, -6), QString::fromLatin1(t.name));
    }
    // PAL burst / NTSC burst reference angle (U axis at 180°).
    p.setPen(QPen(QColor(200, 200, 200, 110), 1, Qt::DashLine));
    p.drawLine(c, QPointF(c.x() - side * 0.2, c.y()));
    p.setFont(normal);
    QString empty = scopes::emptyText(m_in);
    if (empty.isEmpty() && m_in.rgb.isNull())
        empty = scopes::emptyText(ScopeInput{nullptr, {}, m_in.params});
    if (!empty.isEmpty())
        drawScopeMessage(p, r, empty);
    else if (hasTrace && trace.text(QStringLiteral("colour")) == QLatin1String("0"))
        drawScopeMessage(p, QRectF(rect()), tr("No colour in this picture"), Qt::AlignBottom);
}

VectorscopePanel::VectorscopePanel(QWidget *parent) : QWidget(parent)
{
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    QHBoxLayout *bar;
    m_bar = makeBar(&bar);
    v->addWidget(m_bar);
    auto *gain = new QComboBox;
    gain->addItems({QStringLiteral("1×"), QStringLiteral("2×"), QStringLiteral("5×")});
    gain->setToolTip(tr("Magnify the colour: weak colour is easier to see (the targets move out with it)"));
    auto *label = new QLabel(tr("Gain"));
    label->setBuddy(gain);
    bar->addWidget(label);
    bar->addWidget(gain);
    bar->addStretch();
    m_scope = new Vectorscope;
    v->addWidget(m_scope, 1);
    connect(gain, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this](int i) { m_scope->setGain(i == 0 ? 1 : i == 1 ? 2 : 5); });
}

int VectorscopePanel::controlsHeight() const
{
    return m_bar->sizeHint().height();
}

// --- Scopes dock --------------------------------------------------------------

namespace {
const char *const kViewKeys[ScopesPanel::kViewCount] = {"waveform", "line", "vectorscope", "waveform+vectorscope"};
const char *const kViewSetting = "view/scopes";
} // namespace

ScopesPanel::ScopesPanel(QWidget *parent) : QWidget(parent)
{
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    auto *top = new QHBoxLayout;
    top->setContentsMargins(6, 4, 6, 1);
    m_viewCombo = new QComboBox;
    m_viewCombo->setToolTip(tr("Which scopes to show"));
    m_viewCombo->setAccessibleName(tr("Scope view"));
    m_viewCombo->addItem(tr("Waveform + Vectorscope"), int(View::WaveformAndVectorscope));
    m_viewCombo->addItem(tr("Waveform"), int(View::Waveform));
    m_viewCombo->addItem(tr("Line Scope"), int(View::LineScope));
    m_viewCombo->addItem(tr("Vectorscope"), int(View::Vectorscope));
    top->addWidget(m_viewCombo);
    top->addStretch();
    v->addLayout(top);
    // The panels are placed by layoutScopes(), not by a layout: the
    // vectorscope stays square next to a stretching waveform.
    m_area = new QWidget;
    m_area->setMinimumSize(200, 220);
    m_area->installEventFilter(this);
    m_waveform = new WaveformPanel(m_area);
    m_lineScope = new LineScopePanel(m_area);
    m_vectorscope = new VectorscopePanel(m_area);
    v->addWidget(m_area, 1);

    const QString key = QSettings().value(QLatin1String(kViewSetting)).toString();
    for (int i = 0; i < kViewCount; ++i)
        if (key == QLatin1String(kViewKeys[i]))
            m_view = View(i);
    m_viewCombo->setCurrentIndex(m_viewCombo->findData(int(m_view)));
    layoutScopes();
    // Only a choice made here is remembered (not one made by a script).
    connect(m_viewCombo, &QComboBox::activated, this, [this](int i) {
        setView(View(m_viewCombo->itemData(i).toInt()));
        QSettings().setValue(QLatin1String(kViewSetting), QLatin1String(kViewKeys[int(m_view)]));
    });
}

void ScopesPanel::setView(View v)
{
    if (int(v) < 0 || int(v) >= kViewCount || v == m_view)
        return;
    m_view = v;
    {
        QSignalBlocker b(m_viewCombo);
        m_viewCombo->setCurrentIndex(m_viewCombo->findData(int(v)));
    }
    layoutScopes();
    feedShown();
    emit viewChanged(v);
}

void ScopesPanel::setInput(const ScopeInput &in)
{
    m_in = in;
    m_fed[0] = m_fed[1] = m_fed[2] = false;
    feedShown();
}

void ScopesPanel::showLine(int frameLine)
{
    m_lineScope->setLine(frameLine);
    if (m_view != View::LineScope) {
        setView(View::LineScope);
        QSettings().setValue(QLatin1String(kViewSetting), QLatin1String(kViewKeys[int(m_view)]));
    }
}

void ScopesPanel::feedShown()
{
    if (!isVisible())
        return; // fed when shown
    const bool shown[3] = {m_view == View::Waveform || m_view == View::WaveformAndVectorscope, m_view == View::LineScope,
                           m_view == View::Vectorscope || m_view == View::WaveformAndVectorscope};
    if (shown[0] && !m_fed[0])
        m_waveform->setInput(m_in);
    if (shown[1] && !m_fed[1])
        m_lineScope->setInput(m_in);
    if (shown[2] && !m_fed[2])
        m_vectorscope->setInput(m_in);
    for (int i = 0; i < 3; ++i)
        m_fed[i] = m_fed[i] || shown[i];
}

void ScopesPanel::showEvent(QShowEvent *e)
{
    QWidget::showEvent(e);
    feedShown();
}

bool ScopesPanel::eventFilter(QObject *o, QEvent *e)
{
    if (o == m_area && e->type() == QEvent::Resize)
        layoutScopes();
    return QWidget::eventFilter(o, e);
}

void ScopesPanel::layoutScopes()
{
    const int w = m_area->width(), h = m_area->height();
    m_waveform->setVisible(m_view == View::Waveform || m_view == View::WaveformAndVectorscope);
    m_lineScope->setVisible(m_view == View::LineScope);
    m_vectorscope->setVisible(m_view == View::Vectorscope || m_view == View::WaveformAndVectorscope);
    switch (m_view) {
    case View::Waveform:
        m_waveform->setGeometry(0, 0, w, h);
        break;
    case View::LineScope:
        m_lineScope->setGeometry(0, 0, w, h);
        break;
    case View::Vectorscope:
        m_vectorscope->setGeometry(0, 0, w, h);
        break;
    case View::WaveformAndVectorscope: {
        const int bar = m_vectorscope->controlsHeight();
        if (w > 1.6 * h) {
            // Wide dock: side by side, the vectorscope as wide as it is high.
            const int vw = std::min(std::max(h - bar, 120), w / 2);
            m_waveform->setGeometry(0, 0, w - vw, h);
            m_vectorscope->setGeometry(w - vw, 0, vw, h);
        } else {
            // Stacked: a square vectorscope under the waveform, which keeps
            // at least 45 % of the height.
            const int vh = std::min(w + bar, h * 55 / 100);
            m_waveform->setGeometry(0, 0, w, h - vh);
            m_vectorscope->setGeometry(0, h - vh, w, vh);
        }
        break;
    }
    }
}
