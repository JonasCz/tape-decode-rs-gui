// Transport / playback clock (plan §4.2 "Playback", R9). Play first makes sure
// the "playback buffer" (seconds of video) can be played without running dry,
// then plays at the video frame rate with audio. When decoding cannot keep up
// any more it goes on in slow motion: every frame is shown as it arrives and
// audio is muted until it catches up (no dropped frames, no re-buffering).
#pragma once

#include <algorithm>

#include <QElapsedTimer>
#include <QObject>
#include <QTimer>

class PreviewEngine;
class AudioEngine;

class PlaybackController : public QObject
{
    Q_OBJECT
public:
    enum class State { Stopped, Buffering, Playing };

    PlaybackController(PreviewEngine *engine, AudioEngine *audio, QObject *parent = nullptr);

    State state() const { return m_state; }
    void setFrameRate(double fps) { m_fps = fps > 0 ? fps : 25; }
    double frameRate() const { return m_fps; }
    // Seconds of video that must be available before Play starts (0 = start
    // at once). Applies from the next Play.
    void setBufferSeconds(double seconds) { m_bufferSeconds = std::max(0.0, seconds); }
    double bufferSeconds() const { return m_bufferSeconds; }

    void play();
    void stop();
    void toggle();
    // Loop: playback seeks back to `begin` and continues when it reaches
    // `end` (0 = the end of the capture).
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
    // While buffering: the seconds of smooth playback secured so far (of
    // `targetSeconds`), and the frames buffered / needed for that.
    void bufferingProgress(double seconds, double targetSeconds, int buffered, int needed);
    void behindChanged(bool behind);
    // Looping: jumped back to the loop start.
    void looped(quint64 sample);

private:
    void tick();
    void startBuffering();
    void holdFrames(int needed);
    void startPlaying();
    void setState(State s);
    // Seek back to the loop start; playback resumes once its frame is shown.
    void wrap();
    // Frames that must be decoded ahead before playing (see preRollFrames),
    // and the seconds of playback that stand for (buffer, capped by the loop).
    int neededFrames(double *targetSeconds) const;
    PreviewEngine *m_engine;
    AudioEngine *m_audio;
    QTimer m_timer;
    QElapsedTimer m_clock;
    State m_state = State::Stopped;
    double m_fps = 25;
    double m_bufferSeconds = 15;
    qint64 m_framesShown = 0; // since the clock (re)started
    bool m_behind = false;
    bool m_audioOn = false;
    int m_savedReadAhead = 0;
    bool m_loop = false;
    quint64 m_loopBegin = 0, m_loopEnd = 0;
    bool m_wrapping = false;
    quint64 m_wrapFrom = 0; // begin of the frame shown when the loop wrapped
};
