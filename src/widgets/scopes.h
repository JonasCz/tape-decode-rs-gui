// Scope panels (plan §4.5, R6): waveform monitor, line scope and vectorscope.
// They are drawn from the current frame's raw TBC planes (Y and C) and the
// rendered RGB picture, so no TbcSource is needed.
//
// Cost: the traces are computed once per input (frame) and size into cached
// images, never in paintEvent(), so repaints (window activation, hover) only
// blit them. The waveform and vectorscope histograms run on a worker thread
// (AsyncTrace: one computation at a time, the newest input wins), so frames
// arriving faster than they can be computed are skipped, not queued.
//
// ScopesPanel is the Scopes dock's content: a view selector (Waveform +
// Vectorscope, Waveform, Line Scope, Vectorscope) over the panels, feeding
// only the scopes that are shown.
#pragma once

#include <QImage>
#include <QWidget>

#include <functional>
#include <memory>

#include "engine/frame.h"

class QComboBox;
class QSpinBox;
class QCheckBox;
class QShowEvent;

struct ScopeInput
{
    FramePtr frame;
    QImage rgb;          // rendered woven full 4fsc frame (may be null)
    VideoParams params;
};

// Helpers shared by the scopes.
class AsyncTrace;

namespace scopes {
// IRE of a 16-bit TBC sample using the capture's levels.
double ire(const VideoParams &p, double v);
// Samples of one frame line (0-based in the woven frame) of the luma / chroma TBC.
const quint16 *lineSamples(const ScopeInput &in, int frameLine, bool chroma, const FieldData **field = nullptr);
void activeLines(const VideoParams &p, int *first, int *last);
// What a scope shows instead of a trace when it has no data for `in` (empty
// when it has a frame): no capture open, or no decoded frame yet.
QString emptyText(const ScopeInput &in);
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
    QImage renderTrace(const QSize &size) const; // synchronous, for tests / screenshots
    static QImage renderTrace(const ScopeInput &in, Mode mode, bool fullLine, const QSize &size);
    // Wait until the background computation for the latest input is shown (tests).
    void waitForTrace();
    ~WaveformScope() override;

protected:
    void paintEvent(QPaintEvent *) override;

private:
    QRect plotRect() const;
    ScopeInput m_in;
    Mode m_mode = Mode::Luma;
    bool m_fullLine = false;
    std::unique_ptr<AsyncTrace> m_async;
    void rebuild();
    void resizeEvent(QResizeEvent *) override { rebuild(); }
};

class LineScope : public QWidget
{
    Q_OBJECT
public:
    explicit LineScope(QWidget *parent = nullptr);
    void setInput(const ScopeInput &in);
    // 0-based frame line; -1: none chosen yet (the scope says how to pick one).
    void setLine(int frameLine);
    int line() const { return m_line; }

signals:
    void lineChanged(int frameLine);

protected:
    void paintEvent(QPaintEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void resizeEvent(QResizeEvent *) override { m_traceDirty = true; }

private:
    QRectF plotRect() const;
    // The Y/C/Y+C traces of the current line rasterised at device resolution
    // (per pixel column: the span of the samples it covers); rebuilt only
    // when the input, line, size or shown traces change.
    void rebuildTrace(const QRectF &r);
    void setShown(bool *flag, bool on);
    ScopeInput m_in;
    int m_line = -1;
    bool m_showY = true, m_showC = true, m_showComposite = false;
    int m_hoverX = -1;
    QImage m_trace;
    bool m_traceDirty = true;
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
    void syncSpins(int frameLine); // show the scope's line in the spin boxes (no signals)
    LineScope *m_scope;
    QSpinBox *m_fieldSpin; // 1 or 2
    QSpinBox *m_lineSpin;  // line in the field, 1-based; 0 = none
};

class Vectorscope : public QWidget
{
    Q_OBJECT
public:
    explicit Vectorscope(QWidget *parent = nullptr);
    ~Vectorscope() override;
    void setInput(const ScopeInput &in);
    void setGain(double g) { m_gain = g; rebuild(); }
    // The trace's text "colour" is "0" when the picture has (almost) no colour.
    static QImage renderTrace(const ScopeInput &in, double gain, int side);
    void waitForTrace(); // tests

protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override { rebuild(); }

private:
    void rebuild();
    int side() const;
    ScopeInput m_in;
    double m_gain = 1.0;
    std::unique_ptr<AsyncTrace> m_async;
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
    // Height of the controls row above the scope (for a square scope below it).
    int controlsHeight() const;

private:
    Vectorscope *m_scope;
    QWidget *m_bar;
};

// The Scopes dock: view selector + the scope panels, laid out for the view.
// "Waveform + Vectorscope" stacks the waveform (stretching) over a square
// vectorscope, or puts them side by side when the dock is wide.
class ScopesPanel : public QWidget
{
    Q_OBJECT
public:
    // The values are the --scope indices (scripted mode) and stay stable.
    enum class View { Waveform = 0, LineScope = 1, Vectorscope = 2, WaveformAndVectorscope = 3 };
    static constexpr int kViewCount = 4;

    // Restores the last view from QSettings (default: Waveform + Vectorscope).
    explicit ScopesPanel(QWidget *parent = nullptr);
    View view() const { return m_view; }
    // Also remembered in QSettings.
    void setView(View v);
    // Feeds the shown scopes now and the others when they are shown.
    void setInput(const ScopeInput &in);
    // Show `frameLine` in the line scope (switching to it).
    void showLine(int frameLine);

    WaveformPanel *waveform() const { return m_waveform; }
    LineScopePanel *lineScope() const { return m_lineScope; }
    VectorscopePanel *vectorscope() const { return m_vectorscope; }

signals:
    void viewChanged(ScopesPanel::View view);

protected:
    void showEvent(QShowEvent *) override;
    bool eventFilter(QObject *o, QEvent *e) override;

private:
    void layoutScopes();
    void feedShown();
    QWidget *m_area;
    QComboBox *m_viewCombo;
    WaveformPanel *m_waveform;
    LineScopePanel *m_lineScope;
    VectorscopePanel *m_vectorscope;
    View m_view = View::WaveformAndVectorscope;
    ScopeInput m_in;
    bool m_fed[3] = {true, true, true}; // waveform, line scope, vectorscope have m_in
};
