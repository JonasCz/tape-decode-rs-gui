// Timeline over the RF file (plan §4.3, R7): ruler in RF time, playhead,
// in/out handles, markers, coverage strip and an optional quality graph.
#pragma once

#include <QVector>
#include <QWidget>

class FieldIndex;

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

    QVector<quint64> markers() const { return m_markers; }
    void setMarkers(const QVector<quint64> &markers);
    void addMarker(quint64 sample);
    // Remove the marker nearest to `sample` (within 1 % of the view); false if none.
    bool removeMarkerNear(quint64 sample);

    void setShowQuality(bool show);
    void zoomToFit();
    void zoomBy(double factor, quint64 around);

    static QString formatTime(quint64 sample, double rfHz, bool withMs = true);

signals:
    void seekRequested(quint64 sample);   // emitted while scrubbing (throttled by the receiver) and on release
    void inOutChanged();
    void markersChanged();

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    QSize sizeHint() const override { return {800, 110}; }
    QSize minimumSizeHint() const override { return {200, 90}; }

private:
    enum class Drag { None, Playhead, In, Out, Pan };
    double xForSample(quint64 s) const;
    quint64 sampleForX(double x) const;
    void clampView();

    FieldIndex *m_index = nullptr;
    quint64 m_length = 0;
    double m_rfHz = 40e6;
    quint64 m_viewBegin = 0, m_viewEnd = 1;
    quint64 m_playhead = 0;
    quint64 m_frameBegin = 0, m_frameEnd = 0;
    quint64 m_in = 0, m_out = 0;
    bool m_hasIn = false, m_hasOut = false;
    QVector<quint64> m_markers;
    bool m_showQuality = true;
    Drag m_drag = Drag::None;
    int m_panStartX = 0;
    quint64 m_panStartBegin = 0;
};
