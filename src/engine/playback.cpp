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

void PlaybackController::play()
{
    m_previewSeconds = 0;
    if (!m_engine->currentFrame())
        return;
    m_savedReadAhead = m_engine->readAheadFrames();
    if (m_mode == Mode::BufferThenPlay) {
        // Buffer for ~4 s of playback, then play; re-buffer when it runs dry.
        m_needed = preRollFrames(4, m_fps, m_engine->framesPerSecond());
        m_engine->setReadAheadFrames(std::max(m_savedReadAhead, m_needed + 10));
        setState(State::Buffering);
    } else {
        startPlaying();
    }
    m_timer.start();
}

void PlaybackController::previewSeconds(double n)
{
    if (!m_engine->currentFrame())
        return;
    m_previewSeconds = n;
    m_savedReadAhead = m_engine->readAheadFrames();
    const double r = m_engine->framesPerSecond();
    m_needed = preRollFrames(n, m_fps, r);
    m_engine->setReadAheadFrames(std::max(m_savedReadAhead, int(n * m_fps) + 10));
    setState(State::Buffering);
    m_timer.start();
}

void PlaybackController::stop()
{
    m_timer.stop();
    m_wrapping = false;
    if (m_audio)
        m_audio->stop();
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
    m_previewShown = 0;
    // Audio plays in every mode while video keeps up; it mutes while behind.
    if (m_audio && m_engine->currentFrame())
        m_audio->prefetch(m_engine->currentFrame()->begin);
    m_audioOn = m_audio && m_audio->start();
    if (m_audio)
        m_audio->setMuted(false);
    if (auto f = m_engine->currentFrame()) {
        m_rfStart = f->begin;
        m_rfAudioPos = f->begin;
        if (m_audioOn && m_mode != Mode::DropFrames)
            m_audio->pushFrame(f);
    }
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
        // Wait for the frame at the loop start, then play on from there.
        auto cur = m_engine->currentFrame();
        emit bufferingProgress(-1, 0, 1);
        if (!cur || cur->begin == m_wrapFrom)
            return;
        if (m_loopEnd && cur->begin >= m_loopEnd) {
            stop(); // nothing decodable inside the loop range
            return;
        }
        m_wrapping = false;
        if (m_mode == Mode::BufferThenPlay)
            m_needed = preRollFrames(4, m_fps, m_engine->framesPerSecond());
        else
            startPlaying();
        return;
    }
    if (m_state == State::Buffering) {
        const int ahead = m_engine->framesBufferedAhead();
        const double r = m_engine->framesPerSecond();
        if (m_previewSeconds > 0)
            m_needed = preRollFrames(m_previewSeconds, m_fps, r);
        const double left = r > 0 ? std::max(0, m_needed - ahead) / r : -1;
        emit bufferingProgress(left, ahead, m_needed);
        if (ahead >= m_needed || m_engine->atEnd())
            startPlaying();
        return;
    }
    if (m_state != State::Playing)
        return;
    if (m_audio)
        m_audio->flush();

    const double elapsedMs = m_clock.elapsed();
    const qint64 dueFrames = qint64(elapsedMs / 1000.0 * m_fps);

    if (m_previewSeconds > 0 && m_previewShown >= qint64(m_previewSeconds * m_fps)) {
        stop();
        return;
    }

    if (m_mode == Mode::DropFrames) {
        // Real-time clock; audio follows the clock; video shows what is decoded.
        const quint64 rfNow = m_rfStart + quint64(elapsedMs / 1000.0 * m_engine->videoParams().rfSampleRate);
        if (m_audioOn && rfNow > m_rfAudioPos) {
            const quint64 ahead = quint64(0.15 * m_engine->videoParams().rfSampleRate);
            m_audio->pushNominal(m_rfAudioPos, rfNow + ahead);
            m_rfAudioPos = rfNow + ahead;
        }
        auto cur = m_engine->currentFrame();
        if (loopActive() && m_loopEnd && rfNow >= m_loopEnd) {
            wrap();
            return;
        }
        while (cur && cur->end <= rfNow && m_engine->advanceIfReady())
            cur = m_engine->currentFrame();
        m_previewShown += dueFrames - m_framesShown;
        m_framesShown = dueFrames;
        const bool behind = cur && rfNow > cur->end + quint64(m_engine->videoParams().rfSampleRate);
        if (behind != m_behind) {
            m_behind = behind;
            emit behindChanged(behind);
        }
        if (behind) // too far behind: jump decoding to the clock
            m_engine->seek(rfNow);
        if (m_engine->atEnd() && m_engine->framesBufferedAhead() == 0)
            loopActive() ? wrap() : stop();
        return;
    }

    if (m_framesShown >= dueFrames)
        return; // not yet time for the next frame
    if (loopActive() && m_loopEnd) {
        // The frame ending at (or past) the out point was the last one in the loop.
        auto cur = m_engine->currentFrame();
        if (cur && cur->end >= m_loopEnd) {
            wrap();
            return;
        }
    }
    if (m_engine->advanceIfReady()) {
        ++m_framesShown;
        ++m_previewShown;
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
        loopActive() ? wrap() : stop();
        return;
    }
    if (m_mode == Mode::BufferThenPlay) {
        m_needed = preRollFrames(4, m_fps, m_engine->framesPerSecond());
        if (m_audio)
            m_audio->setMuted(true);
        setState(State::Buffering);
        return;
    }
    // Slow motion: the clock waits for decoding; audio mutes while behind.
    if (!m_behind) {
        m_behind = true;
        emit behindChanged(true);
        if (m_audio)
            m_audio->setMuted(true);
    }
    m_clock.restart();
    m_framesShown = 0;
}
