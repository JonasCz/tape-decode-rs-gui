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
    void setWindowSeconds(double s) { m_window = s; update(); }
    // Whether a capture is open (the empty text and click differ without one).
    void setHasVideo(bool on) { m_hasVideo = on; update(); }
    void setInOut(bool hasIn, quint64 in, bool hasOut, quint64 out);
    QSize sizeHint() const override { return {600, 80}; }

signals:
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
    double m_window = 4.0; // seconds shown
    QVector<float> m_frameLevels;
    // Repaints while an on-demand source (HiFi) is still decoding the window:
    // painting never blocks, it shows what is decoded so far.
    QTimer m_poll;
    QVector<float> m_meterPeaks; // last shown on the meters (for the tooltip)
    double rfRate() const;
    // Layout: level meters on the left, a header row (L/R captions, track
    // label) above the waveform lanes.
    int meterWidth() const;
    int headerHeight() const;
    QRect waveArea() const;
};
