// Simple aligned-audio waveform strip with peak meters (plan §4.5 R14).
#pragma once

#include <QTimer>
#include <QWidget>

class AudioEngine;

class AudioWaveform : public QWidget
{
    Q_OBJECT
public:
    explicit AudioWaveform(AudioEngine *audio, QWidget *parent = nullptr);
    void setPosition(quint64 rfSample, quint64 frameBegin, quint64 frameEnd);
    // Horizontal zoom: the seconds shown around the playhead, kWindowDefault
    // by default, halved/doubled between kWindowMin and kWindowMax.
    static constexpr double kWindowDefault = 4.0;
    static constexpr double kWindowMin = 0.25;
    static constexpr double kWindowMax = 64.0;
    double windowSeconds() const { return m_window; }
    void setWindowSeconds(double s); // clamped to [kWindowMin, kWindowMax]
    void zoomInTime() { setWindowSeconds(m_window / 2); }
    void zoomOutTime() { setWindowSeconds(m_window * 2); }
    // Whether a capture is open (the empty text and click differ without one).
    void setHasVideo(bool on) { m_hasVideo = on; update(); }
    void setInOut(bool hasIn, quint64 in, bool hasOut, quint64 out);
    QSize sizeHint() const override { return {600, 80}; }

    // The "top" level (dBFS) that maps to the full waveform height and to the
    // top of the level meters: 0 (default) down to kTopFloorDb in kTopStepDb
    // steps, so weak signals can fill the view. Clipping indication is unaffected.
    static constexpr double kTopStepDb = 6.0;
    static constexpr double kTopFloorDb = -48.0;
    double topDb() const { return m_topDb; }
    void setTopDb(double db); // clamped to [kTopFloorDb, 0]
    void zoomIn() { setTopDb(m_topDb - kTopStepDb); }  // "+": lower the top level
    void zoomOut() { setTopDb(m_topDb + kTopStepDb); } // "-": raise it (max 0 dB)

signals:
    void topDbChanged(double db);
    void windowSecondsChanged(double seconds);
    void seekRequested(quint64 rfSample);
    // Clicked while there is no audio track: offer to add one.
    void addTrackRequested(const QPoint &globalPos);

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    bool event(QEvent *) override; // tooltips: meters, waveform

private:
    AudioEngine *m_audio;
    quint64 m_pos = 0, m_frameBegin = 0, m_frameEnd = 0;
    bool m_hasIn = false, m_hasOut = false;
    quint64 m_in = 0, m_out = 0;
    bool m_hasVideo = false;
    double m_window = kWindowDefault; // seconds shown
    QVector<float> m_frameLevels;
    // Repaints while an on-demand source (HiFi) is still decoding the window:
    // painting never blocks, it shows what is decoded so far.
    QTimer m_poll;
    QVector<float> m_meterPeaks; // last shown on the meters (for the tooltip)
    double m_topDb = 0;
    double rfRate() const;
    // Layout: level meters on the left, a header row (L/R captions, track
    // label) above the waveform lanes.
    int meterWidth() const;
    int headerHeight() const;
    QRect waveArea() const;
};
