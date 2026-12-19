// Transport / playback clock (plan §4.2 "Playback", R9). Play first buffers
// until playback can run without running dry (see neededFrames(); the engine
// decodes that buffer ahead while paused too, so it is often full already and
// Play starts at once), then plays
// at the format's frame rate with audio, never faster than real time. When
// the buffer runs dry it buffers again and resumes by itself; a seek while
// playing (or a settings change that re-renders) buffers from the new frame.
// A buffer that stops filling (a gap the decoders left behind, no signal) is
// recovered by restarting decoding after it, then by skipping it: playback
// never gets stuck.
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
    ~PlaybackController() override { setHighTimerResolution(false); }

    State state() const { return m_state; }
    // Fallback frame rate; the decoder spec's (the tape format's: 25 for PAL,
    // 29.97 for NTSC) wins when there is one.
    void setFrameRate(double fps) { m_fps = fps > 0 ? fps : 25; }
    double frameRate() const;
    // Seconds of video that must be able to play without running dry before
    // Play starts (0 = start at once). Also sets the engine's buffer
    // (PreviewEngine::setBufferSeconds()): the same frames are decoded ahead
    // while paused and reused when Play starts. Applies from the next
    // (re)buffering.
    void setBufferSeconds(double seconds);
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
    // frames become ready at r frames/s: N·R·(1 − r/R) (with a margin on r),
    // at least ~0.2 s of frames.
    static int preRollFrames(double seconds, double R, double r);

signals:
    void stateChanged(State state);
    // While buffering: the seconds decoded ahead so far (of `targetSeconds`;
    // only rising while one buffering lasts; playback may start before the
    // target when decoding is fast enough to fill the rest while playing),
    // and the frames buffered / needed to start.
    void bufferingProgress(double seconds, double targetSeconds, int buffered, int needed);
    // The buffer ran dry while playing: playback buffers again.
    void underrun();
    // Looping: jumped back to the loop start.
    void looped(quint64 sample);

private:
    void tick();
    void tickBuffering();
    // (Re)buffer before playing; starts at once when no buffer is needed.
    void enterBuffering();
    void startPlaying();
    void stopAudio();
    void setState(State s);
    // Seek back to the loop start; playback buffers and resumes from there.
    void wrap();
    // Frames that must be ready ahead before playing (see preRollFrames), and
    // the seconds of playback they stand for (buffer, capped by the loop).
    int neededFrames(double *targetSeconds) const;
    void resetStallWatch();
    // Windows: 1 ms timer resolution while playing (timeBeginPeriod).
    void setHighTimerResolution(bool on);
    bool m_highTimerRes = false;
    PreviewEngine *m_engine;
    AudioEngine *m_audio;
    QTimer m_timer;
    QElapsedTimer m_clock;    // since playing (re)started
    qint64 m_nextDueNs = 0;   // m_clock time the next frame is due
    State m_state = State::Stopped;
    double m_fps = 25;
    double m_bufferSeconds = 10;
    double m_bufferedShown = 0; // seconds shown while buffering (never going back)
    bool m_rebuffering = false; // buffering after an underrun (not the initial Play)
    bool m_audioOn = false;
    bool m_loop = false;
    quint64 m_loopBegin = 0, m_loopEnd = 0;
    bool m_wrapping = false;
    // Stall watch while buffering: no new frame ready for a while.
    QElapsedTimer m_stallClock;
    int m_lastAhead = -1;
    quint64 m_lastCurrent = ~0ull;
    int m_stalls = 0;
};
