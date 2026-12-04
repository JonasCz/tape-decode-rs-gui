// Transport / playback clock (plan §4.2 "Playback", R9). Plays the preview at
// the video frame rate when decoding keeps up; otherwise in one of three
// modes. "Preview N seconds" buffers adaptively so playback then runs N
// seconds without underrun.
#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QTimer>

class PreviewEngine;
class AudioEngine;

class PlaybackController : public QObject
{
    Q_OBJECT
public:
    enum class Mode { SlowMotion, DropFrames, BufferThenPlay };
    enum class State { Stopped, Buffering, Playing };

    PlaybackController(PreviewEngine *engine, AudioEngine *audio, QObject *parent = nullptr);

    void setMode(Mode m) { m_mode = m; }
    Mode mode() const { return m_mode; }
    State state() const { return m_state; }
    void setFrameRate(double fps) { m_fps = fps > 0 ? fps : 25; }
    double frameRate() const { return m_fps; }

    void play();                    // open-ended play
    void previewSeconds(double n);  // buffer adaptively, then play N seconds
    void stop();
    void toggle();
    // Loop: Play (not Preview) seeks back to `begin` and continues when it
    // reaches `end` (0 = the end of the capture).
    void setLoop(bool on) { m_loop = on; }
    bool loop() const { return m_loop; }
    void setLoopRange(quint64 begin, quint64 end)
    {
        m_loopBegin = begin;
        m_loopEnd = end;
    }
    // Frames that must be buffered before playing N seconds at rate R when
    // decoding runs at r frames/s: N·R·(1 − r/R), at least a few frames.
    static int preRollFrames(double seconds, double R, double r);

signals:
    void stateChanged(State state);
    // Seconds until playback starts (buffering), or -1 when unknown.
    void bufferingProgress(double secondsLeft, int buffered, int needed);
    void behindChanged(bool behind);
    // Looping: jumped back to the loop start.
    void looped(quint64 sample);

private:
    void tick();
    void startPlaying();
    void setState(State s);
    bool loopActive() const { return m_loop && m_previewSeconds <= 0; }
    // Seek back to the loop start; playback resumes once its frame is shown.
    void wrap();
    PreviewEngine *m_engine;
    AudioEngine *m_audio;
    QTimer m_timer;
    QElapsedTimer m_clock;
    Mode m_mode = Mode::SlowMotion;
    State m_state = State::Stopped;
    double m_fps = 25;
    double m_previewSeconds = 0; // 0 = open-ended
    int m_needed = 0;
    qint64 m_framesShown = 0;  // since the clock (re)started
    qint64 m_previewShown = 0; // in this preview
    qint64 m_startFrameTimeMs = 0;
    bool m_behind = false;
    bool m_audioOn = false;
    quint64 m_rfStart = 0;
    quint64 m_rfAudioPos = 0;
    int m_savedReadAhead = 0;
    bool m_loop = false;
    quint64 m_loopBegin = 0, m_loopEnd = 0;
    bool m_wrapping = false;
    quint64 m_wrapFrom = 0; // begin of the frame shown when the loop wrapped
};
