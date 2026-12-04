#include "widgets/scopes.h"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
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

} // namespace scopes

namespace {

QColor phosphor(double density)
{
    const double d = std::clamp(density, 0.0, 1.0);
    return QColor::fromRgbF(float(0.25 * d), float(0.3 + 0.7 * d), float(0.25 * d));
}

// Draw IRE graticule; returns y for an IRE value.
void drawIreGraticule(QPainter &p, const QRectF &r, double lo, double hi, bool labels)
{
    QFont f = p.font();
    f.setPointSizeF(std::max(6.0, f.pointSizeF() * 0.8));
    p.setFont(f);
    for (int ire = int(std::ceil(lo / 10)) * 10; ire <= hi; ire += 10) {
        const double y = r.bottom() - (ire - lo) / (hi - lo) * r.height();
        const bool major = ire == 0 || ire == 100 || ire == -40 || ire == 50;
        p.setPen(QPen(major ? QColor(150, 150, 150, 160) : QColor(110, 110, 110, 90), 1, major ? Qt::SolidLine : Qt::DotLine));
        p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
        if (labels && (ire % 20 == 0 || major)) {
            p.setPen(QColor(170, 170, 170));
            p.drawText(QPointF(r.left() + 2, y - 2), QString::number(ire));
        }
    }
}

} // namespace

// --- Waveform monitor ---------------------------------------------------------

WaveformScope::WaveformScope(QWidget *parent) : QWidget(parent)
{
    setMinimumSize(240, 160);
}

void WaveformScope::setInput(const ScopeInput &in)
{
    m_in = in;
    rebuild();
    update();
}

void WaveformScope::setMode(Mode m)
{
    m_mode = m;
    rebuild();
    update();
}

void WaveformScope::setFullLine(bool full)
{
    m_fullLine = full;
    rebuild();
    update();
}

static constexpr double kWfmLo = -45, kWfmHi = 115;

QImage WaveformScope::renderTrace(const QSize &size) const
{
    const VideoParams &p = m_in.params;
    if (!m_in.frame || !p.isValid() || size.isEmpty())
        return {};
    const int W = size.width(), H = size.height();
    const int x0 = m_fullLine ? 0 : p.activeVideoStart;
    const int x1 = m_fullLine ? p.fieldWidth : p.activeVideoEnd;
    int l0, l1;
    scopes::activeLines(p, &l0, &l1);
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
    img.fill(QColor(12, 14, 12));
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
    m_trace = renderTrace(QSize(std::max(64, width() - 30), std::max(64, height() - 8)));
}

void WaveformScope::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), QColor(8, 8, 8));
    const QRectF r(28, 4, width() - 30, height() - 8);
    if (!m_trace.isNull())
        p.drawImage(r, m_trace);
    // Without a frame the graticule is only a faint outline.
    p.setOpacity(m_in.frame ? 1.0 : 0.3);
    drawIreGraticule(p, r, kWfmLo, kWfmHi, true);
    p.setOpacity(1.0);
    if (!m_in.frame) {
        p.setPen(Qt::gray);
        p.drawText(rect(), Qt::AlignCenter, tr("No frame"));
    }
}

WaveformPanel::WaveformPanel(QWidget *parent) : QWidget(parent)
{
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(2, 2, 2, 2);
    auto *bar = new QHBoxLayout;
    auto *mode = new QComboBox;
    mode->addItems({tr("Luma (Y TBC)"), tr("Composite (Y+C)"), tr("RGB parade")});
    auto *full = new QCheckBox(tr("Full line"));
    bar->addWidget(new QLabel(tr("Signal:")));
    bar->addWidget(mode);
    bar->addWidget(full);
    bar->addStretch();
    v->addLayout(bar);
    m_scope = new WaveformScope;
    v->addWidget(m_scope, 1);
    connect(mode, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this](int i) { m_scope->setMode(WaveformScope::Mode(i)); });
    connect(full, &QCheckBox::toggled, m_scope, &WaveformScope::setFullLine);
}

// --- Line scope ---------------------------------------------------------------

LineScope::LineScope(QWidget *parent) : QWidget(parent)
{
    setMinimumSize(240, 160);
    setMouseTracking(true);
}

void LineScope::setInput(const ScopeInput &in)
{
    m_in = in;
    update();
}

void LineScope::setLine(int frameLine)
{
    if (frameLine == m_line)
        return;
    m_line = frameLine;
    update();
    emit lineChanged(frameLine);
}

void LineScope::mouseMoveEvent(QMouseEvent *e)
{
    m_hoverX = int(e->position().x());
    update();
}

void LineScope::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), QColor(8, 8, 8));
    const VideoParams &vp = m_in.params;
    const QRectF r(28, 4, width() - 32, height() - 22);
    const double lo = -50, hi = 120;
    const FieldData *field = nullptr;
    const quint16 *y = scopes::lineSamples(m_in, m_line, false, &field);
    const quint16 *c = scopes::lineSamples(m_in, m_line, true);
    p.setOpacity(y ? 1.0 : 0.3);
    drawIreGraticule(p, r, lo, hi, true);
    p.setOpacity(1.0);
    if (!y) {
        p.setPen(Qt::gray);
        p.drawText(rect(), Qt::AlignCenter, tr("No line data"));
        return;
    }
    const int W = vp.fieldWidth;
    auto xFor = [&](double x) { return r.left() + x / (W - 1) * r.width(); };
    auto yFor = [&](double ire) { return r.bottom() - (ire - lo) / (hi - lo) * r.height(); };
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
    auto trace = [&](auto value, const QColor &color) {
        QPainterPath path;
        const int step = std::max(1, int(W / r.width() / 2));
        for (int x = 0; x < W; x += step) {
            const QPointF pt(xFor(x), yFor(value(x)));
            if (x == 0)
                path.moveTo(pt);
            else
                path.lineTo(pt);
        }
        p.setPen(QPen(color, 1));
        p.drawPath(path);
    };
    p.setRenderHint(QPainter::Antialiasing, true);
    if (m_showY)
        trace([&](int x) { return scopes::ire(vp, y[x]); }, QColor(120, 230, 120));
    if (c && m_showC)
        trace([&](int x) { return scopes::ire(vp, double(c[x]) - 32768.0 + (vp.blanking16bIre > 0 ? vp.blanking16bIre : vp.black16bIre)); },
              QColor(230, 120, 230));
    if (c && m_showComposite)
        trace([&](int x) { return scopes::ire(vp, double(y[x]) + double(c[x]) - 32768.0); }, QColor(240, 240, 120));
    p.setRenderHint(QPainter::Antialiasing, false);
    p.setPen(QColor(180, 180, 180));
    QString label = tr("Frame line %1 (field %2, line %3)").arg(m_line + 1).arg(m_line % 2 == 0 ? 1 : 2).arg(m_line / 2 + 1);
    if (m_hoverX >= r.left() && m_hoverX <= r.right()) {
        const int x = int((m_hoverX - r.left()) / r.width() * (W - 1));
        label += tr("   x=%1  Y=%2 IRE").arg(x).arg(scopes::ire(vp, y[x]), 0, 'f', 1);
        p.setPen(QPen(QColor(255, 255, 255, 80)));
        p.drawLine(QPointF(m_hoverX, r.top()), QPointF(m_hoverX, r.bottom()));
        p.setPen(QColor(180, 180, 180));
    }
    p.drawText(QPointF(r.left(), height() - 5), label);
}

LineScopePanel::LineScopePanel(QWidget *parent) : QWidget(parent)
{
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(2, 2, 2, 2);
    auto *bar = new QHBoxLayout;
    m_lineSpin = new QSpinBox;
    m_lineSpin->setRange(1, 700);
    m_lineSpin->setValue(101);
    auto *y = new QCheckBox(tr("Y"));
    y->setChecked(true);
    auto *c = new QCheckBox(tr("C"));
    c->setChecked(true);
    auto *comp = new QCheckBox(tr("Y+C"));
    bar->addWidget(new QLabel(tr("Line:")));
    bar->addWidget(m_lineSpin);
    bar->addWidget(y);
    bar->addWidget(c);
    bar->addWidget(comp);
    bar->addStretch();
    v->addLayout(bar);
    m_scope = new LineScope;
    v->addWidget(m_scope, 1);
    m_scope->m_line = 100;
    connect(m_lineSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int v) { m_scope->setLine(v - 1); });
    connect(m_scope, &LineScope::lineChanged, this, [this](int l) {
        QSignalBlocker b(m_lineSpin);
        m_lineSpin->setValue(l + 1);
    });
    connect(y, &QCheckBox::toggled, this, [this](bool on) { m_scope->m_showY = on; m_scope->update(); });
    connect(c, &QCheckBox::toggled, this, [this](bool on) { m_scope->m_showC = on; m_scope->update(); });
    connect(comp, &QCheckBox::toggled, this, [this](bool on) { m_scope->m_showComposite = on; m_scope->update(); });
}

void LineScopePanel::setInput(const ScopeInput &in)
{
    if (in.params.isValid())
        m_lineSpin->setMaximum(in.params.fieldHeight * 2);
    m_scope->setInput(in);
}

void LineScopePanel::setLine(int frameLine)
{
    m_scope->setLine(frameLine);
}

// --- Vectorscope --------------------------------------------------------------

Vectorscope::Vectorscope(QWidget *parent) : QWidget(parent)
{
    setMinimumSize(200, 200);
}

void Vectorscope::setInput(const ScopeInput &in)
{
    m_in = in;
    rebuild();
    update();
}

void Vectorscope::rebuild()
{
    const int side = std::max(64, std::min(width(), height()) - 8);
    m_trace = QImage();
    if (m_in.rgb.isNull() || !m_in.params.isValid())
        return;
    QVector<quint32> hist(side * side, 0);
    int l0, l1;
    scopes::activeLines(m_in.params, &l0, &l1);
    const int x0 = m_in.params.activeVideoStart, x1 = std::min(m_in.params.activeVideoEnd, m_in.rgb.width());
    const double scale = side / 2.0 / 0.5 * 0.9 * m_gain; // |UV| of 0.5 reaches ~90% radius
    for (int line = l0; line < l1 && line < m_in.rgb.height(); ++line) {
        const uchar *row = m_in.rgb.constScanLine(line);
        for (int x = x0; x < x1; ++x) {
            const double R = row[x * 3] / 255.0, G = row[x * 3 + 1] / 255.0, B = row[x * 3 + 2] / 255.0;
            const double Y = 0.299 * R + 0.587 * G + 0.114 * B;
            const double U = 0.492 * (B - Y), V = 0.877 * (R - Y);
            const int px = int(side / 2.0 + U * scale), py = int(side / 2.0 - V * scale);
            if (px >= 0 && px < side && py >= 0 && py < side)
                hist[py * side + px]++;
        }
    }
    quint32 mx = 1;
    for (quint32 v : hist)
        mx = std::max(mx, v);
    const double norm = std::log1p(double(mx) * 0.2);
    m_trace = QImage(side, side, QImage::Format_RGB32);
    m_trace.fill(QColor(10, 12, 10));
    QRgb *bits = reinterpret_cast<QRgb *>(m_trace.bits());
    for (int i = 0; i < hist.size(); ++i)
        if (hist[i])
            bits[i] = phosphor(0.3 + std::log1p(double(hist[i])) / norm).rgb();
}

void Vectorscope::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), QColor(8, 8, 8));
    const int side = std::max(64, std::min(width(), height()) - 8);
    const QRectF r((width() - side) / 2.0, (height() - side) / 2.0, side, side);
    if (!m_trace.isNull())
        p.drawImage(r.topLeft(), m_trace);
    const QPointF c = r.center();
    const double scale = side / 2.0 / 0.5 * 0.9 * m_gain;
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setOpacity(m_in.rgb.isNull() ? 0.3 : 1.0); // faint without a picture
    p.setPen(QPen(QColor(120, 120, 120, 160), 1));
    p.drawEllipse(c, side * 0.45, side * 0.45);
    p.drawLine(QPointF(r.left(), c.y()), QPointF(r.right(), c.y()));
    p.drawLine(QPointF(c.x(), r.top()), QPointF(c.x(), r.bottom()));
    // 75% colour-bar targets.
    struct Target { const char *name; double r, g, b; };
    const Target targets[] = {{"R", .75, 0, 0}, {"Mg", .75, 0, .75}, {"B", 0, 0, .75},
                              {"Cy", 0, .75, .75}, {"G", 0, .75, 0}, {"Yl", .75, .75, 0}};
    QFont f = p.font();
    f.setPointSizeF(std::max(6.0, f.pointSizeF() * 0.85));
    p.setFont(f);
    for (const Target &t : targets) {
        const double Y = 0.299 * t.r + 0.587 * t.g + 0.114 * t.b;
        const double U = 0.492 * (t.b - Y), V = 0.877 * (t.r - Y);
        const QPointF pt(c.x() + U * scale, c.y() - V * scale);
        p.setPen(QPen(QColor(220, 180, 80, 200), 1));
        p.drawRect(QRectF(pt.x() - 5, pt.y() - 5, 10, 10));
        p.drawText(pt + QPointF(7, -6), QString::fromLatin1(t.name));
    }
    // PAL burst / NTSC burst reference angle (U axis at 180°).
    p.setPen(QPen(QColor(200, 200, 200, 90), 1, Qt::DashLine));
    p.drawLine(c, QPointF(c.x() - side * 0.2, c.y()));
    p.setOpacity(1.0);
    if (m_in.rgb.isNull()) {
        p.setPen(Qt::gray);
        p.drawText(rect(), Qt::AlignCenter, tr("No decoded picture"));
    }
}

VectorscopePanel::VectorscopePanel(QWidget *parent) : QWidget(parent)
{
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(2, 2, 2, 2);
    auto *bar = new QHBoxLayout;
    auto *gain = new QComboBox;
    gain->addItems({QStringLiteral("×1"), QStringLiteral("×2"), QStringLiteral("×5")});
    bar->addWidget(new QLabel(tr("Gain:")));
    bar->addWidget(gain);
    bar->addStretch();
    v->addLayout(bar);
    m_scope = new Vectorscope;
    v->addWidget(m_scope, 1);
    connect(gain, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this](int i) { m_scope->setGain(i == 0 ? 1 : i == 1 ? 2 : 5); });
}
