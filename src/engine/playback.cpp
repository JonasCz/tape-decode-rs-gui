#include "engine/playback.h"

#include <cmath>

#include "audio/audioengine.h"
#include "engine/previewengine.h"

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>
#include <timeapi.h>
#endif

namespace {
// No new frame ready for this long while buffering: decoding is stuck (see tickBuffering()).
constexpr qint64 kStallMs = 2000;
// The smallest buffer to start with, in seconds of frames: absorbs the
// jitter of decoding and rendering even when they are faster than real time.
constexpr double kMinStartSeconds = 0.2;

// How long ago (ns) the compositor's latest refresh was, from DWM's timing
// info (as MarvinCapture's D3D preview paces its frames); false without a
// compositor or with implausible timing. QpcVBlank can be a past or the next
// refresh and goes stale while nothing changes on screen; the period is
// exact, so the grid is extrapolated to now.
bool lastRefreshAgo(qint64 *agoNs, qint64 *periodNs)
{
#ifdef Q_OS_WIN
    DWM_TIMING_INFO info{};
    info.cbSize = sizeof(info);
    if (FAILED(DwmGetCompositionTimingInfo(nullptr, &info)) || info.qpcRefreshPeriod == 0 || info.qpcVBlank == 0)
        return false;
    LARGE_INTEGER freq, now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    const double toNs = 1e9 / double(freq.QuadPart);
    const qint64 period = qint64(double(info.qpcRefreshPeriod) * toNs);
    if (period < 2'000'000 || period > 100'000'000)
        return false;
    const qint64 sinceVBlank = qint64(double(qint64(now.QuadPart) - qint64(info.qpcVBlank)) * toNs);
    qint64 ago = sinceVBlank % period;
    if (ago < 0)
        ago += period;
    *agoNs = ago;
    *periodNs = period;
    return true;
#else
    Q_UNUSED(agoNs);
    Q_UNUSED(periodNs);
    return false;
#endif
}
} // namespace

PlaybackController::PlaybackController(PreviewEngine *engine, AudioEngine *audio, QObject *parent)
    : QObject(parent), m_engine(engine), m_audio(audio)
{
    // Ticks often enough to act within a couple of ms of a display refresh
    // (tick() does little when nothing is due).
    m_timer.setInterval(2);
    m_timer.setTimerType(Qt::PreciseTimer);
    connect(&m_timer, &QTimer::timeout, this, &PlaybackController::tick);
}

double PlaybackController::frameRate() const
{
    const double fieldRate = m_engine->videoParams().fieldRate;
    return fieldRate > 0 ? fieldRate / 2 : m_fps;
}

int PlaybackController::preRollFrames(double seconds, double R, double r)
{
    if (R <= 0)
        return 0;
    // "Can play through": playing for N seconds drains the buffer by
    // (R − r)·N frames while decoding adds r·N, so starting with
    // N·R·(1 − r/R) frames it lasts the N seconds (decoding at or above real
    // time: a small minimum). A 20 % margin on r: the rate is measured over
    // the last few seconds and varies with the picture.
    const double rr = r * 0.8;
    const double frac = rr > 0 ? std::max(0.0, 1.0 - rr / R) : 1.0;
    const int minimum = std::max(3, int(std::ceil(R * kMinStartSeconds)));
    return std::max(minimum, int(std::ceil(seconds * R * frac)) + 2);
}

void PlaybackController::setBufferSeconds(double seconds)
{
    m_bufferSeconds = std::max(0.0, seconds);
    // The same buffer is decoded ahead while paused: Play reuses it.
    m_engine->setBufferSeconds(m_bufferSeconds);
}

void PlaybackController::setState(State s)
{
    if (m_state == s)
        return;
    m_state = s;
    emit stateChanged(s);
}

int PlaybackController::neededFrames(double *targetSeconds) const
{
    const double R = frameRate();
    double secs = m_bufferSeconds;
    // A loop shorter than the buffer only needs its own length.
    if (m_loop && m_loopEnd) {
        const double spf = m_engine->videoParams().rfSamplesPerField;
        const auto cur = m_engine->currentFrame();
        if (cur && spf > 0 && m_loopEnd > cur->begin)
            secs = std::min(secs, double(m_loopEnd - cur->begin) / (2 * spf) / R);
    }
    *targetSeconds = secs;
    if (secs <= 0) {
        // "Start at once"; after an underrun still wait for a few frames, or
        // playback would flip between buffering and playing every frame.
        return m_rebuffering ? std::max(3, int(std::ceil(R * kMinStartSeconds))) : 0;
    }
    // "N seconds available" means N seconds of playback that cannot run dry:
    // the frames that become ready while playing count, so a fast machine
    // buffers less than N·R frames (preRollFrames), never more. The rate is
    // that of ready (decoded and rendered) frames: rendering may be the
    // slower stage.
    // The engine decodes at least this many ahead, paused or not (it works
    // the frame count out the same way: PreviewEngine::setBufferSeconds()),
    // so a buffer filled while paused lets Play start at once.
    return PreviewEngine::bufferFrames(secs, R, m_engine->readyFramesPerSecond());
}

void PlaybackController::play()
{
    if (m_state != State::Stopped || !m_engine->currentFrame())
        return;
    m_rebuffering = false;
    m_wrapping = false;
    setHighTimerResolution(true);
    m_timer.start();
    enterBuffering();
}

void PlaybackController::resetStallWatch()
{
    m_stallClock.restart();
    m_lastAhead = -1;
    m_lastCurrent = ~0ull;
    m_stalls = 0;
}

void PlaybackController::stopAudio()
{
    if (m_audio)
        m_audio->stop();
    m_audioOn = false;
}

void PlaybackController::enterBuffering()
{
    m_bufferedShown = 0;
    stopAudio();
    resetStallWatch();
    double target = 0;
    const int needed = neededFrames(&target);
    if (needed <= 0 && !m_engine->seekPending()) {
        startPlaying(); // no buffer: start at once
        return;
    }
    setState(State::Buffering);
}

void PlaybackController::setHighTimerResolution(bool on)
{
#ifdef Q_OS_WIN
    // Windows timers tick every ~15.6 ms by default, which no QTimer can beat:
    // frames would be shown up to a tick late, unevenly. 1 ms while playing.
    if (on == m_highTimerRes)
        return;
    if (on)
        timeBeginPeriod(1);
    else
        timeEndPeriod(1);
#endif
    m_highTimerRes = on;
}

void PlaybackController::stop()
{
    m_timer.stop();
    setHighTimerResolution(false);
    m_wrapping = false;
    m_rebuffering = false;
    if (m_audio) {
        m_audio->stop();
        m_audio->setMuted(false);
    }
    m_audioOn = false;
    // The frames decoded ahead stay: they are the buffer for the next Play.
    setState(State::Stopped);
}

void PlaybackController::toggle()
{
    if (m_state == State::Stopped)
        play();
    else
        stop();
}

void PlaybackController::startPlaying()
{
    // The current frame is on screen: the next one is due a frame period from now.
    m_clock.restart();
    m_nextDueNs = qint64(1e9 / frameRate());
    // Audio follows the frames shown (pushFrame).
    if (m_audio && m_engine->currentFrame())
        m_audio->prefetch(m_engine->currentFrame()->begin);
    m_audioOn = m_audio && m_audio->start();
    if (m_audio)
        m_audio->setMuted(false);
    if (auto f = m_engine->currentFrame())
        if (m_audioOn)
            m_audio->pushFrame(f);
    setState(State::Playing);
}

void PlaybackController::wrap()
{
    stopAudio();
    m_wrapping = true;
    m_rebuffering = false;
    m_engine->seek(m_loopBegin);
    m_bufferedShown = 0;
    resetStallWatch();
    setState(State::Buffering);
    emit looped(m_loopBegin);
}

void PlaybackController::tickBuffering()
{
    const int ahead = m_engine->framesBufferedAhead();
    double target = 0;
    const int needed = neededFrames(&target);
    // The seconds decoded ahead so far. Not scaled by `needed`: that follows
    // the decode-speed estimate, and the count jumped up and down with it.
    // Never shown going back while this buffering lasts.
    const double R = frameRate();
    const double decoded = R > 0 ? std::min(target, ahead / R) : 0.0;
    m_bufferedShown = std::max(m_bufferedShown, decoded);
    emit bufferingProgress(m_bufferedShown, target, ahead, needed);
    if (ahead >= needed) {
        startPlaying();
        return;
    }
    if (m_engine->decodeFinished()) {
        // Nothing more will be decoded: play what there is, or at the end
        // stop (loop: start over); past a gap that is not decoded, go on
        // after it. Otherwise frames are decoded but not rendered yet: wait.
        if (ahead > 0) {
            startPlaying();
            return;
        }
        if (m_engine->atLastFrame()) {
            m_loop ? wrap() : stop();
            return;
        }
        if (m_engine->skipGap())
            return;
    }
    // Stall watch: no frame became ready for a while although the buffer is
    // short (a gap the decoders moved past: a failed or evicted segment, no
    // signal). First decode again after the buffered frames; if that does
    // not help either, play the frames there are and skip the gap.
    const auto cur = m_engine->currentFrame();
    const quint64 curBegin = cur ? cur->begin : ~0ull;
    if (ahead != m_lastAhead || curBegin != m_lastCurrent) {
        m_lastAhead = ahead;
        m_lastCurrent = curBegin;
        m_stallClock.restart();
        m_stalls = 0;
        return;
    }
    if (m_stallClock.elapsed() < kStallMs)
        return;
    m_stallClock.restart();
    if (++m_stalls % 2 == 1)
        m_engine->restartDecodeAhead();
    else if (ahead > 0)
        startPlaying(); // the gap comes after these frames: play up to it
    else if (!m_engine->skipGap())
        m_engine->restartDecodeAhead();
}

void PlaybackController::tick()
{
    if (m_state == State::Stopped)
        return;
    // A seek (by the user, the loop or skipGap()) or a settings change that
    // re-renders is not shown yet: frames buffered after the old frame are of
    // no use. Wait for it, then buffer from there.
    if (m_engine->seekPending()) {
        if (m_state == State::Playing)
            enterBuffering();
        resetStallWatch(); // waiting for the seek is not a stall
        return;
    }
    if (m_wrapping) {
        m_wrapping = false;
        auto cur = m_engine->currentFrame();
        if (!cur || (m_loopEnd && cur->begin >= m_loopEnd)) {
            stop(); // nothing decodable inside the loop range
            return;
        }
    }
    if (m_state == State::Buffering) {
        tickBuffering();
        return;
    }

    // Playing.
    if (m_audio)
        m_audio->flush();
    const qint64 now = m_clock.nsecsElapsed();
    if (now < m_nextDueNs)
        return; // not yet time for the next frame
    // Show each frame right after the first display refresh at or after its
    // due time, not whenever a tick happens to see it due: it then has a
    // whole refresh to be painted and composed, and every frame lands the
    // same number of refreshes after its due time, so the hold times follow
    // the refresh grid evenly (25 fps at 50 Hz: every frame 2 refreshes)
    // instead of jittering by a refresh.
    qint64 shownAt = now;
    qint64 refreshAgo = 0, refreshPeriod = 0;
    if (lastRefreshAgo(&refreshAgo, &refreshPeriod)) {
        const qint64 lastRefresh = now - refreshAgo;
        if (lastRefresh < m_nextDueNs)
            return; // due before the next refresh: show right after it
        shownAt = lastRefresh;
    }
    if (m_loop && m_loopEnd) {
        // The frame ending at (or past) the out point was the last one in the loop.
        auto cur = m_engine->currentFrame();
        if (cur && cur->end >= m_loopEnd) {
            wrap();
            return;
        }
    }
    if (m_engine->advanceIfReady()) {
        // Real time, never faster: the next frame is due one period after
        // this one was due (the refresh snapping above makes every frame a
        // little late by up to a refresh; that must not accumulate). After a
        // hold-up of more than a period (a busy UI thread) the schedule
        // restarts from now instead of catching up with a burst.
        const qint64 period = qint64(1e9 / frameRate());
        m_nextDueNs = shownAt - m_nextDueNs > period ? shownAt + period : m_nextDueNs + period;
        if (m_audioOn)
            m_audio->pushFrame(m_engine->currentFrame());
        return;
    }
    // Next frame not ready.
    if (m_engine->atLastFrame()) {
        m_loop ? wrap() : stop();
        return;
    }
    // The buffer ran dry: buffer again (until playback can go on without
    // running dry, by the measured rate), then resume by itself.
    emit underrun();
    m_rebuffering = true;
    enterBuffering();
}
