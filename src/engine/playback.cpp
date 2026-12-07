#include "engine/playback.h"

#include <cmath>

#include "audio/audioengine.h"
#include "engine/previewengine.h"

PlaybackController::PlaybackController(PreviewEngine *engine, AudioEngine *audio, QObject *parent)
    : QObject(parent), m_engine(engine), m_audio(audio)
{
    m_timer.setInterval(5);
    m_timer.setTimerType(Qt::PreciseTimer);
    connect(&m_timer, &QTimer::timeout, this, &PlaybackController::tick);
}

int PlaybackController::preRollFrames(double seconds, double R, double r)
{
    if (R <= 0)
        return 0;
    // N·R·(1 − r/R) with a 20 % margin on r: the estimate is a moving average
    // and rendering competes with decoding for the same worker.
    const double rr = r * 0.8;
    const double frac = rr > 0 ? std::max(0.0, 1.0 - rr / R) : 1.0;
    return std::max(3, int(std::ceil(seconds * R * frac)) + 2);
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
    double secs = m_bufferSeconds;
    // A loop shorter than the buffer only needs its own length.
    if (m_loop && m_loopEnd) {
        const double spf = m_engine->videoParams().rfSamplesPerField;
        const auto cur = m_engine->currentFrame();
        if (cur && spf > 0 && m_loopEnd > cur->begin)
            secs = std::min(secs, double(m_loopEnd - cur->begin) / (2 * spf) / m_fps);
    }
    *targetSeconds = secs;
    if (secs <= 0)
        return 0;
    // "N seconds available" means N seconds of playback that cannot run dry:
    // what decoding adds while playing counts, so a fast machine buffers less
    // than N·R frames (preRollFrames), never more.
    return std::min(preRollFrames(secs, m_fps, m_engine->framesPerSecond()), int(std::ceil(secs * m_fps)));
}

void PlaybackController::play()
{
    if (!m_engine->currentFrame())
        return;
    m_savedReadAhead = m_engine->readAheadFrames(); // stop() restores it
    startBuffering();
    m_timer.start();
}

void PlaybackController::holdFrames(int needed)
{
    // Read ahead far enough to hold the frames the buffer needs (and keep
    // them while playing). Not the full N·R: a decoded frame takes several MB,
    // and what decoding adds while playing need not be held.
    const int want = std::max(m_savedReadAhead, needed + 10);
    if (want != m_engine->readAheadFrames())
        m_engine->setReadAheadFrames(want);
}

void PlaybackController::startBuffering()
{
    double target = 0;
    const int needed = neededFrames(&target);
    holdFrames(needed);
    if (needed <= 0) {
        startPlaying(); // no buffer: start at once
        return;
    }
    if (m_audio)
        m_audio->setMuted(true);
    setState(State::Buffering);
}

void PlaybackController::stop()
{
    m_timer.stop();
    m_wrapping = false;
    if (m_audio) {
        m_audio->stop();
        m_audio->setMuted(false);
    }
    m_audioOn = false;
    if (m_savedReadAhead > 0)
        m_engine->setReadAheadFrames(m_savedReadAhead);
    m_savedReadAhead = 0;
    if (m_behind) {
        m_behind = false;
        emit behindChanged(false);
    }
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
    m_clock.restart();
    m_framesShown = 0;
    // Audio plays while video keeps up; it mutes while behind.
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
    auto cur = m_engine->currentFrame();
    if (m_audio)
        m_audio->stop();
    m_audioOn = false;
    if (m_behind) {
        m_behind = false;
        emit behindChanged(false);
    }
    m_wrapping = true;
    m_wrapFrom = cur ? cur->begin : 0;
    m_engine->seek(m_loopBegin);
    setState(State::Buffering);
    emit looped(m_loopBegin);
}

void PlaybackController::tick()
{
    if (m_wrapping) {
        // Wait for the frame at the loop start, then buffer and play on from there.
        auto cur = m_engine->currentFrame();
        if (!cur || cur->begin == m_wrapFrom)
            return;
        if (m_loopEnd && cur->begin >= m_loopEnd) {
            stop(); // nothing decodable inside the loop range
            return;
        }
        m_wrapping = false;
        startBuffering();
        return;
    }
    if (m_state == State::Buffering) {
        const int ahead = m_engine->framesBufferedAhead();
        double target = 0;
        const int needed = neededFrames(&target);
        holdFrames(needed); // follows the decode-speed estimate
        const double secured = needed > 0 ? std::min(target, target * ahead / needed) : target;
        emit bufferingProgress(secured, target, ahead, needed);
        if (ahead >= needed || m_engine->atEnd())
            startPlaying();
        return;
    }
    if (m_state != State::Playing)
        return;
    if (m_audio)
        m_audio->flush();

    const qint64 dueFrames = qint64(m_clock.elapsed() / 1000.0 * m_fps);
    if (m_framesShown >= dueFrames)
        return; // not yet time for the next frame
    if (m_loop && m_loopEnd) {
        // The frame ending at (or past) the out point was the last one in the loop.
        auto cur = m_engine->currentFrame();
        if (cur && cur->end >= m_loopEnd) {
            wrap();
            return;
        }
    }
    if (m_engine->advanceIfReady()) {
        ++m_framesShown;
        if (m_behind && m_engine->framesBufferedAhead() >= 3) {
            // Caught up: resume in sync from here.
            m_behind = false;
            emit behindChanged(false);
            m_clock.restart();
            m_framesShown = 0;
            if (m_audio)
                m_audio->setMuted(false);
        }
        if (m_audioOn && !m_behind)
            m_audio->pushFrame(m_engine->currentFrame());
        return;
    }
    // Next frame not decoded yet.
    if (m_engine->atEnd() && m_engine->framesBufferedAhead() == 0) {
        m_loop ? wrap() : stop();
        return;
    }
    // The buffer ran dry: slow motion. The clock waits for decoding; audio
    // mutes while behind.
    if (!m_behind) {
        m_behind = true;
        emit behindChanged(true);
        if (m_audio)
            m_audio->setMuted(true);
    }
    m_clock.restart();
    m_framesShown = 0;
}
