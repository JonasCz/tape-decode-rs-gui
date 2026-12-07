// Timeline over the RF file (plan §4.3, R7): ruler in RF time, playhead,
// in/out handles, markers, coverage strip and an optional quality graph.
#pragma once

#include <QElapsedTimer>
#include <QPixmap>
#include <QVector>
#include <QWidget>

#include "engine/fieldindex.h"

class QAction;
class QPainter;

class Timeline : public QWidget
{
    Q_OBJECT
public:
    explicit Timeline(QWidget *parent = nullptr);

    void setIndex(FieldIndex *index);
    void setLength(quint64 samples, double rfHz);
    quint64 length() const { return m_length; }
    double rfHz() const { return m_rfHz; }

    quint64 playhead() const { return m_playhead; }
    void setPlayhead(quint64 sample);           // does not emit seekRequested
    // Span of the displayed frame, drawn as a band under the playhead.
    void setFrameSpan(quint64 begin, quint64 end);

    bool hasIn() const { return m_hasIn; }
    bool hasOut() const { return m_hasOut; }
    quint64 inPoint() const { return m_in; }
    quint64 outPoint() const { return m_out; }
    void setInPoint(quint64 sample);
    void setOutPoint(quint64 sample);
    void clearInOut();
    void clearIn();
    void clearOut();
    void zoomToInOut();
    // Appended to the right-click menu (nullptr = separator), e.g. go to in/out, export.
    void setExtraContextActions(const QList<QAction *> &actions) { m_extraActions = actions; }
    // The window's commands matching the right-click entries: the menu shows
    // their icons and shortcuts (entries acting on the click position) or the
    // actions themselves (clear in/out, zoom). Any may be null.
    struct CommandActions
    {
        QAction *setIn = nullptr, *setOut = nullptr, *clearInOut = nullptr;
        QAction *addMarker = nullptr, *removeMarker = nullptr;
        QAction *zoomToFit = nullptr, *zoomToInOut = nullptr;
    };
    void setCommandActions(const CommandActions &actions) { m_commands = actions; }

    // The coverage strip's look for `kind` (also used by the legend).
    static void paintCoverage(QPainter &p, const QRectF &r, FieldIndex::Coverage kind);
    // A small widget explaining the coverage strip colours.
    static QWidget *createLegend(QWidget *parent = nullptr);

    QVector<quint64> markers() const { return m_markers; }
    void setMarkers(const QVector<quint64> &markers);
    void addMarker(quint64 sample);
    // Remove the marker nearest to `sample` (within 1 % of the view); false if none.
    bool removeMarkerNear(quint64 sample);

    // Nearest marker strictly before / after `sample`; false if none.
    bool previousMarker(quint64 sample, quint64 *out) const;
    bool nextMarker(quint64 sample, quint64 *out) const;

    void setShowQuality(bool show);
    bool showQuality() const { return m_showQuality; }
    // The user is dragging the playhead (scrubbing).
    bool isScrubbing() const { return m_drag == Drag::Playhead; }
    void zoomToFit();
    void zoomBy(double factor, quint64 around);

    static QString formatTime(quint64 sample, double rfHz, bool withMs = true);

signals:
    void seekRequested(quint64 sample);   // emitted while scrubbing (throttled by the receiver) and on release
    void inOutChanged();
    // An in/out handle is being dragged (inOutChanged follows on release).
    void inOutDragged();
    void markersChanged();
    // Context menu "Set in/out point here": the receiver snaps to a frame.
    void setInRequested(quint64 sample);
    void setOutRequested(quint64 sample);
    void addMarkerRequested(quint64 sample);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    QSize sizeHint() const override { return {800, m_showQuality ? 110 : kCompactHeight}; }
    QSize minimumSizeHint() const override { return {200, m_showQuality ? 90 : kCompactHeight}; }

private:
    static constexpr int kCompactHeight = 44; // ruler + coverage strip + marker room
    enum class Drag { None, Playhead, In, Out, Pan };
    double xForSample(quint64 s) const;
    quint64 sampleForX(double x) const;
    void clampView();
    QString hoverText(double x, double y) const;
    void paintBackground(QPainter &p); // ruler, coverage, quality (cached in m_bg)
    void paintOverlay(QPainter &p);    // in/out, markers, playhead

    FieldIndex *m_index = nullptr;
    quint64 m_length = 0;
    double m_rfHz = 40e6;
    quint64 m_viewBegin = 0, m_viewEnd = 1;
    quint64 m_playhead = 0;
    quint64 m_frameBegin = 0, m_frameEnd = 0;
    quint64 m_in = 0, m_out = 0;
    bool m_hasIn = false, m_hasOut = false;
    QVector<quint64> m_markers;
    bool m_showQuality = false;
    Drag m_drag = Drag::None;
    int m_panStartX = 0;
    quint64 m_panStartBegin = 0;
    QList<QAction *> m_extraActions;
    CommandActions m_commands;
    // paintBackground() cache and what it was drawn for.
    QPixmap m_bg;
    quint64 m_bgViewBegin = 0, m_bgViewEnd = 0, m_bgLength = 0;
    double m_bgRfHz = 0;
    bool m_bgQuality = false;
    qint64 m_bgPalette = 0;
    QString m_bgFont;
    bool m_bgIndexDirty = true;
    bool m_bgRefreshQueued = false;
    QElapsedTimer m_bgClock;
};
