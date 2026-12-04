// Scope panels (plan §4.5, R6): waveform monitor, line scope and vectorscope.
// They are drawn from the current frame's raw TBC planes (Y and C) and the
// rendered RGB picture, so no TbcSource is needed.
#pragma once

#include <QImage>
#include <QWidget>

#include "engine/frame.h"

class QComboBox;
class QSpinBox;
class QCheckBox;

struct ScopeInput
{
    FramePtr frame;
    QImage rgb;          // rendered woven full 4fsc frame (may be null)
    VideoParams params;
};

// Helpers shared by the scopes.
namespace scopes {
// IRE of a 16-bit TBC sample using the capture's levels.
double ire(const VideoParams &p, double v);
// Samples of one frame line (0-based in the woven frame) of the luma / chroma TBC.
const quint16 *lineSamples(const ScopeInput &in, int frameLine, bool chroma, const FieldData **field = nullptr);
void activeLines(const VideoParams &p, int *first, int *last);
} // namespace scopes

class WaveformScope : public QWidget
{
    Q_OBJECT
public:
    enum class Mode { Luma, Composite, RgbParade };
    explicit WaveformScope(QWidget *parent = nullptr);
    void setInput(const ScopeInput &in);
    void setMode(Mode m);
    void setFullLine(bool full);
    QImage renderTrace(const QSize &size) const; // for tests / screenshots

protected:
    void paintEvent(QPaintEvent *) override;

private:
    ScopeInput m_in;
    Mode m_mode = Mode::Luma;
    bool m_fullLine = false;
    QImage m_trace;
    void rebuild();
    void resizeEvent(QResizeEvent *) override { rebuild(); }
};

class LineScope : public QWidget
{
    Q_OBJECT
public:
    explicit LineScope(QWidget *parent = nullptr);
    void setInput(const ScopeInput &in);
    void setLine(int frameLine);
    int line() const { return m_line; }

signals:
    void lineChanged(int frameLine);

protected:
    void paintEvent(QPaintEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;

private:
    ScopeInput m_in;
    int m_line = 100;
    bool m_showY = true, m_showC = true, m_showComposite = false;
    int m_hoverX = -1;
    friend class LineScopePanel;
};

class LineScopePanel : public QWidget
{
    Q_OBJECT
public:
    explicit LineScopePanel(QWidget *parent = nullptr);
    LineScope *scope() const { return m_scope; }
    void setInput(const ScopeInput &in);
    void setLine(int frameLine);

private:
    LineScope *m_scope;
    QSpinBox *m_lineSpin;
};

class Vectorscope : public QWidget
{
    Q_OBJECT
public:
    explicit Vectorscope(QWidget *parent = nullptr);
    void setInput(const ScopeInput &in);
    void setGain(double g) { m_gain = g; rebuild(); update(); }

protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override { rebuild(); }

private:
    void rebuild();
    ScopeInput m_in;
    QImage m_trace;
    double m_gain = 1.0;
};

class WaveformPanel : public QWidget
{
    Q_OBJECT
public:
    explicit WaveformPanel(QWidget *parent = nullptr);
    WaveformScope *scope() const { return m_scope; }
    void setInput(const ScopeInput &in) { m_scope->setInput(in); }

private:
    WaveformScope *m_scope;
};

class VectorscopePanel : public QWidget
{
    Q_OBJECT
public:
    explicit VectorscopePanel(QWidget *parent = nullptr);
    Vectorscope *scope() const { return m_scope; }
    void setInput(const ScopeInput &in) { m_scope->setInput(in); }

private:
    Vectorscope *m_scope;
};
