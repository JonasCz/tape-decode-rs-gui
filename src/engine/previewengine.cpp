#include "engine/previewengine.h"

#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QThread>

#include <chrono>
#include <cmath>

namespace {
// Fields of RF decoded before the wanted sample so the decoder has locked on.
constexpr double kWarmupFields = 3.0;
// Fields before the target the first (fast) seek pass starts at: a fresh
// decoder emits from the first first-field after it locks on (0.15-1.9
// fields after its start), so 2 fields usually catch the frame at the target.
constexpr double kFastWarmupFields = 2.0;
// Fields before a seek point the converge pass also decodes (step back).
constexpr double kBackFields = 8.0;
// Fields' worth of RF without output before reporting "no valid fields".
constexpr double kNoSignalFields = 8.0;
// Fields the main run decodes after a seek before segment helpers take over,
// and the length of one helper segment.
constexpr double kMainFields = 12.0;
constexpr double kSegmentFields = 40.0;
} // namespace

PreviewEngine::PreviewEngine(QObject *parent) : QObject(parent)
{
    m_renderer = std::make_shared<RawRenderer>();
    m_settings.liveVersion = m_liveVersion;
    qRegisterMetaType<FramePtr>("FramePtr");
}

PreviewEngine::~PreviewEngine()
{
    stopWorker();
}

void PreviewEngine::stopHelpers()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_helpersStop = true;
        ++m_segGen;
    }
    m_cv.notify_all();
    for (auto &t : m_helpers)
        if (t.joinable())
            t.join();
    m_helpers.clear();
    m_helperDone.clear();
    for (Retired &r : m_retired)
        if (r.thread.joinable())
            r.thread.join();
    m_retired.clear();
    std::lock_guard<std::mutex> lock(m_mutex);
    m_helpersStop = false;
}

void PreviewEngine::startHelpers()
{
    quint64 gen;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        gen = m_poolGen;
    }
    for (int i = 1; i < m_threads; ++i) {
        for (int kind = 0; kind < 2; ++kind) {
            auto done = std::make_shared<std::atomic<bool>>(false);
            m_helpers.emplace_back([this, gen, kind, done] {
                if (kind == 0)
                    helperLoop(gen);
                else
                    renderLoop(gen);
                done->store(true);
            });
            m_helperDone.push_back(done);
        }
    }
}

void PreviewEngine::retireHelpers()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_poolGen;
    }
    m_cv.notify_all();
    for (size_t i = 0; i < m_helpers.size(); ++i)
        m_retired.push_back({std::move(m_helpers[i]), m_helperDone[i]});
    m_helpers.clear();
    m_helperDone.clear();
    // Join the retired threads that have exited already (never blocks long:
    // a done thread is past its loop).
    for (auto it = m_retired.begin(); it != m_retired.end();) {
        if (it->done->load()) {
            it->thread.join();
            it = m_retired.erase(it);
        } else {
            ++it;
        }
    }
}

void PreviewEngine::setDecodeThreads(int threads)
{
    threads = std::clamp(threads, 1, 64);
    if (threads == m_threads)
        return;
    // The old helpers are retired without waiting for them (they abandon
    // their unfinished segments via m_segGen), and the main run may have
    // handed over to them already: restart decoding right after the frames
    // already buffered, so the new thread count takes effect now and no gap
    // is left behind.
    retireHelpers();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_threads = threads;
        if (m_source && m_spec && (m_current || m_runActive || m_jobPending)) {
            quint64 resume = m_want; // a seek not shown yet: decode it again
            if (m_current && m_deliveredSerial == m_wantSerial) {
                FramePtr last = m_current;
                for (FramePtr n = nextContiguousLocked(last); n; n = nextContiguousLocked(last))
                    last = n;
                resume = last->begin;
            }
            if (!(m_atEnd && m_current && !m_runActive))
                startJobLocked(resume);
        }
    }
    m_cv.notify_all();
    if (m_source && m_spec && m_thread.joinable())
        startHelpers();
}

void PreviewEngine::stopWorker()
{
    stopHelpers();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stop = true;
        if (m_cancel)
            m_cancel->trigger();
    }
    m_cv.notify_all();
    if (m_thread.joinable())
        m_thread.join();
    if (m_convThread.joinable())
        m_convThread.join();
    m_convPending = false;
    m_stop = false;
}

void PreviewEngine::startWorker()
{
    m_thread = std::thread([this] { workerLoop(); });
    m_convThread = std::thread([this] { convergeLoop(); });
    startHelpers();
}

void PreviewEngine::setConvergeFields(int fields)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_convergeFields = std::clamp(fields, 0, 200);
}

void PreviewEngine::setInput(td::SourcePtr source, td::SpecPtr spec)
{
    stopWorker();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_source = std::move(source);
        m_spec = std::move(spec);
        ++m_decodeGen;
        m_decodeGenNow = m_decodeGen;
        m_lumaDecode = m_renderer && m_spec && m_spec->videoParams().hasChroma && !m_renderer->needsChroma(m_settings);
        m_cache.clear();
        m_current.reset();
        m_currentImage = QImage();
        m_jobPending = false;
        m_runActive = false;
        m_want = 0;
        m_wantSerial = m_deliveredSerial = 0;
        m_atEnd = false;
    }
    const VideoParams p = videoParams();
    m_index.clear(m_source ? m_source->lengthSamples() : 0, p.rfSamplesPerField);
    if (m_source && m_spec)
        startWorker();
}

void PreviewEngine::setSpec(td::SpecPtr spec)
{
    if (!m_thread.joinable()) {
        // Nothing decoding yet (no input or no spec before).
        quint64 pos;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            pos = m_current ? m_current->begin : m_want;
        }
        setInput(m_source, std::move(spec));
        seek(pos);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_spec = std::move(spec);
        m_lumaDecode = m_spec && m_spec->videoParams().hasChroma && m_renderer && !m_renderer->needsChroma(m_settings);
        restartDecodeLocked();
    }
    // Field positions may differ with the new settings.
    const VideoParams p = videoParams();
    m_index.clear(m_source ? m_source->lengthSamples() : 0, p.rfSamplesPerField);
    m_cv.notify_all();
}

void PreviewEngine::restartDecodeLocked()
{
    ++m_decodeGen;
    m_decodeGenNow = m_decodeGen;
    const quint64 pos = m_current ? m_current->begin : m_want;
    m_cache.clear();
    m_convPending = false;
    m_want = pos;
    ++m_wantSerial;
    m_atEnd = false;
    bumpVersionLocked(); // renders of the old decode are of no use
    if (m_source && m_spec)
        startJobLocked(pos);
}

void PreviewEngine::bumpVersionLocked()
{
    ++m_settings.version;
    m_settings.liveVersion = m_liveVersion;
    m_liveVersion->store(m_settings.version);
    ++m_wantSerial; // re-render and re-deliver the current frame
}

void PreviewEngine::updateDecodeModeLocked()
{
    const bool luma = m_spec && m_spec->videoParams().hasChroma && m_renderer && !m_renderer->needsChroma(m_settings);
    if (luma == m_lumaDecode)
        return;
    m_lumaDecode = luma;
    // Frames decoded without chroma must not be rendered in colour (and the
    // other way round there is nothing to gain from keeping them): decode
    // again with the other spec.
    if (m_thread.joinable())
        restartDecodeLocked();
}

bool PreviewEngine::decodingLumaOnly() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_lumaDecode;
}

td::SpecPtr PreviewEngine::sessionSpec(const td::SpecPtr &spec, bool lumaOnly)
{
    if (!lumaOnly || !spec)
        return spec;
    std::lock_guard<std::mutex> lock(m_lumaSpecMutex);
    if (m_lumaSpecFor != spec) {
        QJsonObject o = QJsonDocument::fromJson(spec->optionsJson()).object();
        o.insert(QStringLiteral("skip_chroma"), true);
        QString err;
        m_lumaSpec = td::Spec::create(m_source, spec->profile(), QJsonDocument(o).toJson(QJsonDocument::Compact), &err);
        m_lumaSpecFor = spec;
        if (!m_lumaSpec)
            qWarning("preview: no luma-only decoder spec (%s); decoding chroma too", qPrintable(err));
    }
    return m_lumaSpec ? m_lumaSpec : spec;
}

void PreviewEngine::setRenderer(std::shared_ptr<FrameRenderer> renderer)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_renderer = std::move(renderer);
        bumpVersionLocked();
        m_deliveredSerial = 0; // force re-delivery of the current frame
        updateDecodeModeLocked();
    }
    m_cv.notify_all();
}

void PreviewEngine::setRenderSettings(const RenderSettings &settings)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const int version = m_settings.version;
        m_settings = settings;
        m_settings.version = version;
        bumpVersionLocked();
        updateDecodeModeLocked();
    }
    m_cv.notify_all();
}

RenderSettings PreviewEngine::renderSettings() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_settings;
}

VideoParams PreviewEngine::videoParams() const
{
    return m_spec ? m_spec->videoParams() : VideoParams{};
}

void PreviewEngine::setPaused(bool paused)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_paused = paused;
    }
    m_cv.notify_all();
}

void PreviewEngine::setReadAheadFrames(int frames)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_readAhead = std::max(2, frames);
        // Follows the read-ahead down again (the playback buffer raises it while
        // playing); at most 100 frames of history: a frame takes several MB.
        m_maxCache = std::max(160, m_readAhead + std::min(m_readAhead, 100) + 20);
    }
    m_cv.notify_all();
}

FramePtr PreviewEngine::currentFrame() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_current;
}

QImage PreviewEngine::currentImage() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_currentImage;
}

quint64 PreviewEngine::wantedSample() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_want;
}

int PreviewEngine::framesBufferedAhead() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return readyAheadLocked();
}

int PreviewEngine::readyAheadLocked() const
{
    int n = 0;
    FramePtr f = m_current;
    while (n < 10000) {
        f = nextContiguousLocked(f);
        if (!f)
            break;
        auto it = m_cache.find(f->begin);
        if (it == m_cache.end() || it->second.renderVersion != m_settings.version || it->second.image.isNull())
            break;
        ++n;
    }
    return n;
}

FramePtr PreviewEngine::nextToRenderLocked() const
{
    if (!m_current)
        return nullptr;
    const int lookAhead = m_renderer ? m_renderer->lookAheadFrames() : 0;
    FramePtr f = m_current;
    for (int index = 0; index < m_readAhead; ++index) {
        f = nextContiguousLocked(f);
        if (!f)
            break;
        auto it = m_cache.find(f->begin);
        if (it == m_cache.end())
            break;
        const Entry &e = it->second;
        if (e.renderVersion == m_settings.version && !e.image.isNull())
            continue;
        if (e.renderToken != 0 && e.renderingVersion == m_settings.version)
            continue; // another thread renders it
        // A 3D decoder needs its look-ahead frames decoded first (unless at the end).
        FramePtr probe = f;
        bool haveAhead = true;
        for (int i = 0; i < lookAhead && haveAhead; ++i) {
            probe = nextContiguousLocked(probe);
            haveAhead = probe != nullptr;
        }
        if (!haveAhead && m_runActive)
            break;
        return f;
    }
    return nullptr;
}

bool PreviewEngine::renderAheadLocked(std::unique_lock<std::mutex> &lock, int maxCount)
{
    int rendered = 0;
    while (rendered < maxCount) {
        const FramePtr f = nextToRenderLocked();
        if (!f)
            break;
        const quint64 serial = m_wantSerial;
        RenderJob job;
        prepareRenderLocked(f, job);
        runRenderLocked(lock, job);
        ++rendered;
        if (serial != m_wantSerial || m_jobPending)
            break; // the user moved: serve that first
    }
    if (rendered > 0) {
        const int ahead = readyAheadLocked();
        QMetaObject::invokeMethod(this, [this, ahead] { emit bufferChanged(ahead); }, Qt::QueuedConnection);
    }
    return rendered > 0;
}

// --- cache helpers (m_mutex held) ------------------------------------------

FramePtr PreviewEngine::findFrameLocked(quint64 sample, bool allowAfter) const
{
    auto it = m_cache.upper_bound(sample);
    if (it != m_cache.begin()) {
        auto prev = std::prev(it);
        if (prev->second.frame->end > sample)
            return prev->second.frame;
    }
    if (allowAfter && it != m_cache.end() && m_runActive && it->second.frame->runId == m_runId
        && m_runFrom <= sample)
        return it->second.frame;
    return nullptr;
}

FramePtr PreviewEngine::nextContiguousLocked(const FramePtr &frame) const
{
    if (!frame)
        return nullptr;
    auto it = m_cache.find(frame->end);
    if (it != m_cache.end())
        return it->second.frame;
    // Tolerate frames from another run that start within a quarter field.
    const double spf = videoParams().rfSamplesPerField;
    const quint64 tol = quint64(std::max(1.0, spf / 4));
    it = m_cache.lower_bound(frame->end > tol ? frame->end - tol : 0);
    if (it != m_cache.end() && it->first <= frame->end + tol && it->first > frame->begin)
        return it->second.frame;
    // Another run (a segment helper) may pair the fields the other way round
    // when its fresh decoder disagrees on the field order: its frames then
    // start one field later. Continue there (one field skipped) rather than
    // stall the read-ahead and playback at the segment boundary.
    if (it != m_cache.end() && it->second.frame->runId != frame->runId) {
        const quint64 skip = frame->end + quint64(spf);
        if (it->first + tol >= skip && it->first <= skip + tol)
            return it->second.frame;
    }
    return nullptr;
}

FramePtr PreviewEngine::prevContiguousLocked(const FramePtr &frame) const
{
    if (!frame)
        return nullptr;
    auto it = m_cache.lower_bound(frame->begin);
    if (it == m_cache.begin())
        return nullptr;
    --it;
    const double spf = videoParams().rfSamplesPerField;
    const quint64 tol = quint64(std::max(1.0, spf / 4));
    const FramePtr &prev = it->second.frame;
    if (prev->end + tol >= frame->begin && prev->end <= frame->begin + tol)
        return prev;
    // One field apart across runs with opposite field pairing (see nextContiguousLocked()).
    const quint64 prevEnd = prev->end + quint64(spf);
    if (prev->runId != frame->runId && prevEnd + tol >= frame->begin && prevEnd <= frame->begin + tol)
        return prev;
    return nullptr;
}

int PreviewEngine::aheadLocked() const
{
    int n = 0;
    FramePtr f = m_current;
    while (n < 10000) {
        f = nextContiguousLocked(f);
        if (!f)
            break;
        ++n;
    }
    return n;
}

void PreviewEngine::insertFrameLocked(const FramePtr &frame)
{
    static const bool debug = qEnvironmentVariableIsSet("TDGUI_DEBUG_ENGINE");
    if (debug)
        qDebug("frame run %llu #%d [%llu, %llu) first=%d second=%d", frame->runId, frame->indexInRun, frame->begin,
               frame->end, frame->first ? int(frame->first->isFirstField) : -1, frame->second ? int(frame->second->isFirstField) : -1);
    // Throughput over the last 3 s, all decoders together (main run + helpers).
    if (!m_clock.isValid())
        m_clock.start();
    const qint64 now = m_clock.elapsed();
    m_insertTimes.push_back(now);
    while (!m_insertTimes.empty() && m_insertTimes.front() < now - 3000)
        m_insertTimes.pop_front();
    if (m_insertTimes.size() >= 4) {
        const double span = std::max<qint64>(500, now - m_insertTimes.front());
        m_fps = (m_insertTimes.size() - 1) * 1000.0 / span;
    }
    Entry &e = m_cache[frame->begin];
    const bool samePictures = e.frame && e.frame->first == frame->first && e.frame->second == frame->second;
    if (samePictures && m_current == e.frame)
        m_current = frame; // the same frame with a refined end
    e.frame = frame;
    if (!samePictures) {
        e.image = QImage();
        e.renderVersion = -1;
        e.renderToken = 0; // a render of the old pictures is discarded on completion
        e.renderingVersion = -1;
    }
    evictLocked();
    m_cv.notify_all(); // render threads pick it up
}

void PreviewEngine::evictLocked()
{
    while (int(m_cache.size()) > m_maxCache) {
        const quint64 cur = m_current ? m_current->begin : m_want;
        // Evict whichever end is farthest from the current position, but keep
        // a little history behind the current frame for stepping back.
        auto first = m_cache.begin();
        auto last = std::prev(m_cache.end());
        const quint64 dFirst = cur > first->first ? cur - first->first : first->first - cur;
        const quint64 dLast = last->first > cur ? last->first - cur : cur - last->first;
        if (dFirst >= dLast / 3)
            m_cache.erase(first);
        else
            m_cache.erase(last);
    }
}

static bool samePictures(const FramePtr &a, const FramePtr &b)
{
    return a && b && a->first == b->first && a->second == b->second;
}

QImage PreviewEngine::renderLocked(std::unique_lock<std::mutex> &lock, const FramePtr &frame)
{
    for (;;) {
        auto it = m_cache.find(frame->begin);
        if (it == m_cache.end())
            break;
        const Entry &e = it->second;
        if (e.renderVersion == m_settings.version && !e.image.isNull())
            return e.image;
        // Another thread is rendering these pictures with the current
        // settings: wait for it (renders always finish; render threads clear
        // the token and notify before they can exit).
        if (e.renderToken == 0 || e.renderingVersion != m_settings.version || !samePictures(e.frame, frame))
            break;
        m_cv.wait(lock);
    }
    RenderJob job;
    prepareRenderLocked(frame, job);
    return runRenderLocked(lock, job);
}

void PreviewEngine::prepareRenderLocked(const FramePtr &frame, RenderJob &job)
{
    job.frame = frame;
    job.renderer = m_renderer;
    job.settings = m_settings;
    job.params = videoParams();
    const int behind = job.renderer->lookBehindFrames();
    const int ahead = job.renderer->lookAheadFrames();
    QVector<FramePtr> before;
    FramePtr f = frame;
    for (int i = 0; i < behind; ++i) {
        f = prevContiguousLocked(f);
        before.prepend(f);
        if (!f)
            break;
    }
    while (before.size() < behind)
        before.prepend(nullptr);
    job.window = before;
    job.window.append(frame);
    f = frame;
    for (int i = 0; i < ahead; ++i) {
        f = f ? nextContiguousLocked(f) : nullptr;
        job.window.append(f);
    }
    job.target = behind;
    auto it = m_cache.find(frame->begin);
    if (it != m_cache.end() && samePictures(it->second.frame, frame)) {
        job.token = ++m_renderTokenNext;
        it->second.renderToken = job.token;
        it->second.renderingVersion = job.settings.version;
    }
}

QImage PreviewEngine::runRenderLocked(std::unique_lock<std::mutex> &lock, const RenderJob &job)
{
    lock.unlock();
    QElapsedTimer rt;
    rt.start();
    QImage img = job.renderer->render(job.window, job.target, job.params, job.settings);
    static const bool debugTiming = qEnvironmentVariableIsSet("TDGUI_DEBUG_ENGINE");
    if (debugTiming)
        qDebug("render %llu: %lld ms", job.frame->begin, rt.elapsed());
    lock.lock();
    auto it = m_cache.find(job.frame->begin);
    if (it != m_cache.end() && samePictures(it->second.frame, job.frame)) {
        if (job.settings.version == m_settings.version) {
            it->second.image = img;
            it->second.renderVersion = job.settings.version;
        }
        if (job.token != 0 && it->second.renderToken == job.token) {
            it->second.renderToken = 0;
            it->second.renderingVersion = -1;
        }
    }
    m_cv.notify_all(); // a thread may wait for this render
    return img;
}

void PreviewEngine::deliverLocked(const FramePtr &frame, const QImage &image)
{
    m_current = frame;
    m_currentImage = image;
    m_deliveredSerial = m_wantSerial;
    m_cv.notify_all(); // helpers decode relative to the current frame
    QMetaObject::invokeMethod(
        this, [this, frame, image] { emit frameChanged(frame, image); }, Qt::QueuedConnection);
}

void PreviewEngine::startJobLocked(quint64 target)
{
    ++m_jobGen;
    m_jobTarget = target;
    m_jobPending = true;
    ++m_segGen;
    const double spf = std::max(1000.0, videoParams().rfSamplesPerField);
    m_segBoundary = target + quint64(kMainFields * spf);
    m_segNext = m_segBoundary;
    if (m_cancel)
        m_cancel->trigger();
}

// --- UI-thread API ---------------------------------------------------------

void PreviewEngine::seek(quint64 sample)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_source || !m_spec)
            return;
        const quint64 len = m_source->lengthSamples();
        if (len && sample >= len)
            sample = len - 1;
        m_want = sample;
        ++m_wantSerial;
        m_atEnd = false;
        FramePtr hit = findFrameLocked(sample, false);
        if (hit) {
            // Cached: the worker only has to render/deliver it; keep the run
            // going if it is decoding contiguously from here.
            const bool runCovers = m_runActive && m_runFrom <= sample && sample <= m_runPos;
            if (!runCovers && aheadLocked() < 2) {
                // Restart decoding right after the cached stretch.
                FramePtr last = hit;
                for (FramePtr n = nextContiguousLocked(last); n; n = nextContiguousLocked(last))
                    last = n;
                startJobLocked(last->end > 0 ? last->begin : sample);
            }
        } else {
            const bool runWillReach = m_runActive && m_runFrom <= sample
                && sample <= m_runPos + quint64(4 * videoParams().rfSamplesPerField);
            if (!runWillReach)
                startJobLocked(sample);
        }
    }
    m_cv.notify_all();
}

void PreviewEngine::stepForward()
{
    quint64 target;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_current)
            return;
        target = m_current->end;
    }
    seek(target);
}

void PreviewEngine::stepBack()
{
    quint64 target;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_current)
            return;
        FramePtr prev = prevContiguousLocked(m_current);
        if (prev)
            target = prev->begin;
        else {
            const double spf = videoParams().rfSamplesPerField;
            target = m_current->begin > quint64(spf) ? m_current->begin - quint64(spf) : 0;
        }
    }
    seek(target);
}

bool PreviewEngine::advanceIfReady()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    if (!m_current)
        return false;
    FramePtr next = nextContiguousLocked(m_current);
    if (!next)
        return false;
    auto it = m_cache.find(next->begin);
    if (it == m_cache.end() || it->second.renderVersion != m_settings.version || it->second.image.isNull())
        return false;
    m_want = next->begin;
    ++m_wantSerial;
    m_current = next;
    m_currentImage = it->second.image;
    m_deliveredSerial = m_wantSerial;
    const QImage img = m_currentImage;
    lock.unlock();
    m_cv.notify_all();
    emit frameChanged(next, img);
    return true;
}

bool PreviewEngine::waitForFrame(int timeoutMs)
{
    QElapsedTimer t;
    t.start();
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_deliveredSerial == m_wantSerial && m_current)
                return true;
        }
        if (t.elapsed() >= timeoutMs)
            return false;
        QThread::msleep(10);
    }
}

// --- worker ------------------------------------------------------------------

bool PreviewEngine::serviceWant(std::unique_lock<std::mutex> &lock)
{
    if (m_deliveredSerial == m_wantSerial)
        return false;
    const quint64 serial = m_wantSerial;
    FramePtr frame = findFrameLocked(m_want, true);
    if (!frame)
        return false;
    QImage img = renderLocked(lock, frame);
    if (serial != m_wantSerial)
        return true; // superseded while rendering; caller loops again
    deliverLocked(frame, img);
    return true;
}

void PreviewEngine::workerLoop()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    while (!m_stop) {
        if (m_jobPending) {
            m_jobPending = false;
            const quint64 target = m_jobTarget;
            const quint64 gen = m_jobGen;
            lock.unlock();
            runDecode(target, gen);
            lock.lock();
            continue;
        }
        if (serviceWant(lock))
            continue;
        if (!m_paused && renderAheadLocked(lock, 1))
            continue;
        m_cv.wait(lock);
    }
}

void PreviewEngine::runDecode(quint64 target, quint64 jobGen)
{
    td::SourcePtr source;
    td::SpecPtr spec;
    td::CancelPtr cancel = std::make_shared<td::Cancel>();
    quint64 runId;
    quint64 decodeGen;
    bool lumaOnly;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (jobGen != m_jobGen || m_stop)
            return;
        source = m_source;
        spec = m_spec;
        decodeGen = m_decodeGen;
        lumaOnly = m_lumaDecode;
        m_cancel = cancel;
        runId = ++m_runId;
        m_runActive = true;
        m_runFrom = target;
        m_runPos = target;
    }
    m_busy = true;
    QMetaObject::invokeMethod(this, [this] { emit busyChanged(true); }, Qt::QueuedConnection);

    const VideoParams params = spec->videoParams();
    const double spf = std::max(1000.0, params.rfSamplesPerField);
    const quint64 start = target > quint64(kFastWarmupFields * spf) ? target - quint64(kFastWarmupFields * spf) : 0;

    QString error;
    QElapsedTimer openTimer;
    openTimer.start();
    std::unique_ptr<td::Session> session = td::Session::open(source, sessionSpec(spec, lumaOnly), start, &error);
    static const bool debugTiming = qEnvironmentVariableIsSet("TDGUI_DEBUG_ENGINE");
    if (debugTiming)
        qDebug("run %llu: open at %llu (target %llu) took %lld ms", runId, start, target, openTimer.elapsed());
    if (!session) {
        QMetaObject::invokeMethod(this, [this, error] { emit errorOccurred(error); }, Qt::QueuedConnection);
    }

    FieldPtr pendingFirst;   // first field waiting for its second
    std::shared_ptr<Frame> openFrame; // complete fields, waiting for `end`
    int frameIndex = 0;
    bool firstFrameSeen = false;
    bool reachedBoundary = false;
    quint64 lastProgress = start;  // RF position of the last field (for no-signal)
    bool reportedNoSignal = false;
    quint64 noSignalFrom = 0;
    QElapsedTimer clock;
    clock.start();
    int framesSinceClock = 0;

    auto finalize = [&](quint64 end) {
        if (!openFrame)
            return;
        openFrame->end = std::max(end, openFrame->begin + 1);
        openFrame->runId = runId;
        openFrame->indexInRun = frameIndex++;
        FramePtr done = openFrame;
        openFrame.reset();
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_decodeGen != decodeGen)
            return; // decoded with an older spec / decode mode
        if (!firstFrameSeen && m_jobGen == jobGen) {
            // No signal before the first frame: hand over to the helpers only
            // a few fields after the first frame actually found.
            const quint64 b = done->begin + quint64(kMainFields * spf);
            if (b > m_segBoundary) {
                m_segBoundary = b;
                m_segNext = std::max(m_segNext, b);
            }
        }
        if (m_threads > 1 && m_jobGen == jobGen && done->begin >= m_segBoundary) {
            reachedBoundary = true; // segment helpers decode from here on
            return;
        }
        insertFrameLocked(done);
        if (!firstFrameSeen) {
            firstFrameSeen = true;
            m_runFrom = std::min(m_runFrom, done->begin);
            if (m_jobGen == jobGen) {
                // Frames decoded before this run had m_convergeFields fields of
                // history get a second, converged decode; the same pass also
                // fills a few frames before the seek point so stepping back is
                // instant.
                const quint64 back = quint64((m_convergeFields + kBackFields) * spf);
                m_convFrom = start > back ? start - back : 0;
                m_convTo = std::max(start + quint64((m_convergeFields + 1) * spf), done->begin + quint64(2 * spf));
                m_convGen = jobGen;
                m_convPending = true;
                m_cv.notify_all();
            }
        }
        ++framesSinceClock;
    };
    auto makeFrame = [&](const FieldPtr &a, const FieldPtr &b) {
        auto f = std::make_shared<Frame>();
        f->first = a;
        f->second = b;
        f->begin = a->fileLoc;
        return f;
    };

    bool eof = false;
    while (session) {
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            if (m_stop || m_jobGen != jobGen)
                break;
            serviceWant(lock);
            renderAheadLocked(lock, 1);
            // Read-ahead limit: wait while enough is buffered after the current frame.
            while (!m_stop && m_jobGen == jobGen && m_current && m_deliveredSerial == m_wantSerial
                   && (aheadLocked() >= m_readAhead || m_paused)) {
                if (serviceWant(lock) || (!m_paused && renderAheadLocked(lock, 1)))
                    continue;
                m_busy = false;
                QMetaObject::invokeMethod(this, [this] { emit busyChanged(false); }, Qt::QueuedConnection);
                m_cv.wait(lock);
                serviceWant(lock);
                clock.restart();
                framesSinceClock = 0;
            }
            if (m_stop || m_jobGen != jobGen)
                break;
            if (!m_busy.exchange(true))
                QMetaObject::invokeMethod(this, [this] { emit busyChanged(true); }, Qt::QueuedConnection);
        }

        QElapsedTimer chunkTimer;
        chunkTimer.start();
        bool delivered;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            delivered = m_deliveredSerial == m_wantSerial;
        }
        td::DecodeChunk chunk = session->next(delivered ? 4 : 1, quint64(kNoSignalFields * spf), cancel.get());
        if (debugTiming)
            qDebug("run %llu: next -> %d fields in %lld ms (first %llu)", runId, int(chunk.fields.size()), chunkTimer.elapsed(),
                   chunk.fields.isEmpty() ? 0ull : chunk.fields.first()->fileLoc);
        if (chunk.error) {
            const QString msg = chunk.errorText;
            QMetaObject::invokeMethod(this, [this, msg] { emit errorOccurred(msg); }, Qt::QueuedConnection);
            break;
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_runPos = chunk.position;
        }
        if (chunk.fields.isEmpty()) {
            if (chunk.position >= lastProgress + quint64(kNoSignalFields * spf) || (chunk.eof && !firstFrameSeen)) {
                if (!reportedNoSignal) {
                    reportedNoSignal = true;
                    noSignalFrom = firstFrameSeen || openFrame || pendingFirst ? lastProgress + quint64(spf) : start;
                    // Close the frame before the gap; it must not span it.
                    if (pendingFirst) {
                        finalize(pendingFirst->fileLoc);
                        openFrame = makeFrame(pendingFirst, nullptr);
                        pendingFirst.reset();
                    }
                    finalize(noSignalFrom);
                }
                m_index.addNoSignal(noSignalFrom, chunk.position);
                const quint64 from = noSignalFrom, to = chunk.position;
                QMetaObject::invokeMethod(
                    this, [this, from, to] { emit noSignal(from, to, true); }, Qt::QueuedConnection);
                // If the wanted sample lies in this stretch, nothing can be shown yet.
            }
        }
        for (const FieldPtr &field : chunk.fields) {
            if (reportedNoSignal) {
                reportedNoSignal = false;
                m_index.addNoSignal(noSignalFrom, field->fileLoc);
                const quint64 from = noSignalFrom, to = field->fileLoc;
                QMetaObject::invokeMethod(
                    this, [this, from, to] { emit noSignal(from, to, false); }, Qt::QueuedConnection);
            }
            lastProgress = field->fileLoc;
            if (m_decodeGenNow != decodeGen)
                break; // an older spec's output: dropped (the loop ends at the next check)
            FieldSummary s;
            s.fileLoc = field->fileLoc;
            s.isFirstField = field->isFirstField;
            s.syncConf = field->syncConf;
            s.decodeFaults = field->decodeFaults;
            s.dropoutCount = field->dropouts.size();
            s.bPsnr = float(field->bPsnr);
            m_index.addField(s);

            // Pair fields into frames: a first field and the second after it.
            if (pendingFirst) {
                if (!field->isFirstField) {
                    finalize(pendingFirst->fileLoc);
                    openFrame = makeFrame(pendingFirst, field);
                    pendingFirst.reset();
                    // Show a seek result as soon as its two fields exist: insert
                    // it now with an estimated end (refined by finalize()).
                    std::lock_guard<std::mutex> lock(m_mutex);
                    if (m_deliveredSerial != m_wantSerial && m_jobGen == jobGen && m_decodeGen == decodeGen && !reachedBoundary) {
                        auto early = std::make_shared<Frame>(*openFrame);
                        early->end = field->fileLoc + (field->fileLoc - early->begin);
                        early->runId = runId;
                        insertFrameLocked(early);
                        m_cv.notify_all();
                    }
                    continue;
                }
                finalize(pendingFirst->fileLoc);
                openFrame = makeFrame(pendingFirst, nullptr); // lone first field
                pendingFirst.reset();
            }
            if (field->isFirstField) {
                finalize(field->fileLoc);
                pendingFirst = field;
            } else if (openFrame || firstFrameSeen) {
                finalize(field->fileLoc);
                openFrame = makeFrame(field, nullptr); // lone second field mid-run
            } // a second field at the very start of a run is dropped
        }
        if (framesSinceClock > 0 && clock.elapsed() > 250) {
            clock.restart();
            framesSinceClock = 0;
            std::lock_guard<std::mutex> lock(m_mutex);
            const int ahead = readyAheadLocked();
            QMetaObject::invokeMethod(this, [this, ahead] { emit bufferChanged(ahead); }, Qt::QueuedConnection);
        }
        if (reachedBoundary)
            break;
        if (chunk.eof) {
            eof = true;
            if (pendingFirst) {
                finalize(pendingFirst->fileLoc);
                openFrame = makeFrame(pendingFirst, nullptr);
                pendingFirst.reset();
            }
            if (openFrame) {
                const quint64 last = openFrame->second ? openFrame->second->fileLoc : openFrame->first->fileLoc;
                finalize(last + quint64(spf));
            }
            break;
        }
    }

    std::unique_lock<std::mutex> lock(m_mutex);
    if (m_runId == runId) {
        m_runActive = false;
        if (m_cancel == cancel)
            m_cancel.reset();
    }
    if (eof && m_jobGen == jobGen) {
        m_atEnd = true;
        // Wanted sample past the last frame: show the last frame we have.
        if (m_deliveredSerial != m_wantSerial && !m_cache.empty()) {
            FramePtr frame = findFrameLocked(m_want, false);
            if (!frame) {
                auto it = m_cache.upper_bound(m_want);
                frame = it == m_cache.begin() ? m_cache.begin()->second.frame : std::prev(it)->second.frame;
            }
            QImage img = renderLocked(lock, frame);
            deliverLocked(frame, img);
        }
        QMetaObject::invokeMethod(this, [this] { emit endReached(); }, Qt::QueuedConnection);
    }
    m_busy = false;
    QMetaObject::invokeMethod(this, [this] { emit busyChanged(false); }, Qt::QueuedConnection);
}

// --- segment helpers ----------------------------------------------------------

bool PreviewEngine::helperWorkLocked() const
{
    if (m_stop || m_helpersStop || m_paused || !m_source || !m_spec || !m_current)
        return false;
    const double spf = std::max(1000.0, videoParams().rfSamplesPerField);
    const quint64 len = m_source->lengthSamples();
    if (len && m_segNext >= len)
        return false;
    // Keep segments within the read-ahead window after the current frame.
    const quint64 horizon = m_current->end + quint64(double(m_readAhead) * 2.0 * spf);
    return m_segNext < horizon && aheadLocked() < m_readAhead;
}

void PreviewEngine::helperLoop(quint64 poolGen)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    for (;;) {
        m_cv.wait(lock, [this, poolGen] { return m_helpersStop || m_stop || m_poolGen != poolGen || helperWorkLocked(); });
        if (m_helpersStop || m_stop || m_poolGen != poolGen)
            return;
        const double spf = std::max(1000.0, videoParams().rfSamplesPerField);
        const quint64 segStart = m_segNext;
        const quint64 segEnd = segStart + quint64(kSegmentFields * spf);
        m_segNext = segEnd;
        const quint64 gen = m_segGen;
        ++m_segActive;
        lock.unlock();
        decodeSegment(segStart, segEnd, gen);
        lock.lock();
        --m_segActive;
        m_cv.notify_all();
    }
}

void PreviewEngine::renderLoop(quint64 poolGen)
{
    // Renders frames ahead of the playhead in parallel with the worker. Waits
    // while a seek/settings change is not delivered yet: the worker renders
    // the wanted frame first (serviceWant), and frames after the old current
    // one are probably not wanted any more.
    std::unique_lock<std::mutex> lock(m_mutex);
    while (!m_stop && !m_helpersStop && m_poolGen == poolGen) {
        if (!m_paused && m_deliveredSerial == m_wantSerial && renderAheadLocked(lock, 1))
            continue;
        m_cv.wait(lock);
    }
}

void PreviewEngine::decodeSegment(quint64 segStart, quint64 segEnd, quint64 segGen)
{
    td::SourcePtr source;
    td::SpecPtr spec;
    quint64 runId;
    bool lumaOnly;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (segGen != m_segGen)
            return;
        source = m_source;
        spec = m_spec;
        lumaOnly = m_lumaDecode;
        runId = ++m_segRunId;
    }
    if (!source || !spec)
        return;
    const double spf = std::max(1000.0, spec->videoParams().rfSamplesPerField);
    const quint64 start = segStart > quint64(kWarmupFields * spf) ? segStart - quint64(kWarmupFields * spf) : 0;
    QString error;
    std::unique_ptr<td::Session> session = td::Session::open(source, sessionSpec(spec, lumaOnly), start, &error);
    if (!session)
        return;
    td::Cancel cancel;
    FieldPtr pendingFirst;
    std::shared_ptr<Frame> openFrame;
    int index = 0;
    bool done = false;
    auto finalize = [&](quint64 end) {
        if (!openFrame)
            return;
        openFrame->end = std::max(end, openFrame->begin + 1);
        openFrame->runId = runId;
        openFrame->indexInRun = index++;
        FramePtr f = openFrame;
        openFrame.reset();
        if (f->begin < segStart)
            return; // warm-up
        if (f->begin >= segEnd) {
            done = true; // belongs to the next segment
            return;
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (segGen == m_segGen)
                insertFrameLocked(f);
        }
        m_cv.notify_all(); // render threads render it, waiting players re-check
    };
    auto makeFrame = [](const FieldPtr &a, const FieldPtr &b) {
        auto f = std::make_shared<Frame>();
        f->first = a;
        f->second = b;
        f->begin = a->fileLoc;
        return f;
    };
    bool seenFirst = false;
    while (!done) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (segGen != m_segGen || m_stop || m_helpersStop)
                return;
        }
        td::DecodeChunk chunk = session->next(4, quint64(kNoSignalFields * spf), &cancel);
        if (chunk.error)
            return;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (segGen != m_segGen)
                return; // superseded (seek, spec change): drop the chunk
        }
        for (const FieldPtr &field : chunk.fields) {
            FieldSummary s;
            s.fileLoc = field->fileLoc;
            s.isFirstField = field->isFirstField;
            s.syncConf = field->syncConf;
            s.decodeFaults = field->decodeFaults;
            s.dropoutCount = field->dropouts.size();
            s.bPsnr = float(field->bPsnr);
            m_index.addField(s);
            if (pendingFirst) {
                if (!field->isFirstField) {
                    finalize(pendingFirst->fileLoc);
                    openFrame = makeFrame(pendingFirst, field);
                    pendingFirst.reset();
                    continue;
                }
                finalize(pendingFirst->fileLoc);
                openFrame = makeFrame(pendingFirst, nullptr);
                pendingFirst.reset();
            }
            if (field->isFirstField) {
                finalize(field->fileLoc);
                pendingFirst = field;
                seenFirst = true;
            } else if (seenFirst) {
                finalize(field->fileLoc);
                openFrame = makeFrame(field, nullptr);
            }
        }
        if (chunk.eof) {
            if (pendingFirst) {
                finalize(pendingFirst->fileLoc);
                openFrame = makeFrame(pendingFirst, nullptr);
            }
            if (openFrame)
                finalize((openFrame->second ? openFrame->second->fileLoc : openFrame->first->fileLoc) + quint64(spf));
            break;
        }
        if (chunk.fields.isEmpty() && chunk.position >= segEnd)
            break; // no signal through the rest of the segment
    }
    m_cv.notify_all();
}

// --- converge pass (two-stage seek) -------------------------------------------

static bool samePlanes(const FieldPtr &a, const FieldPtr &b)
{
    if (!a || !b)
        return a == b;
    return a->luma == b->luma && a->chroma == b->chroma;
}

void PreviewEngine::mergeConvergedLocked(const FramePtr &frame)
{
    const double spf = std::max(1000.0, videoParams().rfSamplesPerField);
    const quint64 tol = quint64(spf / 4);
    auto it = m_cache.lower_bound(frame->begin > tol ? frame->begin - tol : 0);
    if (it != m_cache.end() && it->first <= frame->begin + tol) {
        const FramePtr old = it->second.frame;
        if (samePlanes(old->first, frame->first) && samePlanes(old->second, frame->second))
            return; // the fast pass was already exact
        const bool wasCurrent = m_current == old;
        m_cache.erase(it);
        insertFrameLocked(frame);
        if (wasCurrent) {
            m_current = frame;
            ++m_wantSerial; // re-render and re-deliver the converged picture
        }
        static const bool debug = qEnvironmentVariableIsSet("TDGUI_DEBUG_ENGINE");
        if (debug)
            qDebug("converge: replaced frame %llu%s", frame->begin, wasCurrent ? " (current)" : "");
        QMetaObject::invokeMethod(this, [this] { emit converged(1); }, Qt::QueuedConnection);
        return;
    }
    insertFrameLocked(frame); // new frame before the fast pass's start (step back)
}

void PreviewEngine::convergeLoop()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    for (;;) {
        m_cv.wait(lock, [this] { return m_stop || m_convPending; });
        if (m_stop)
            return;
        m_convPending = false;
        const quint64 from = m_convFrom, to = m_convTo, gen = m_convGen;
        lock.unlock();
        convergeRange(from, to, gen);
        lock.lock();
        m_cv.notify_all();
    }
}

void PreviewEngine::convergeRange(quint64 from, quint64 to, quint64 gen)
{
    td::SourcePtr source;
    td::SpecPtr spec;
    quint64 runId;
    bool lumaOnly;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (gen != m_jobGen || m_stop)
            return;
        source = m_source;
        spec = m_spec;
        lumaOnly = m_lumaDecode;
        runId = ++m_segRunId;
    }
    if (!source || !spec)
        return;
    const double spf = std::max(1000.0, spec->videoParams().rfSamplesPerField);
    QString error;
    std::unique_ptr<td::Session> session = td::Session::open(source, sessionSpec(spec, lumaOnly), from, &error);
    if (!session)
        return;
    td::Cancel cancel;
    FieldPtr pendingFirst;
    std::shared_ptr<Frame> openFrame;
    bool done = false;
    // Its own first fields lack history too: keep frames from
    // max(2, converge) fields in.
    int convergeFields;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        convergeFields = m_convergeFields;
    }
    const quint64 keepFrom = from + quint64(std::max(2, convergeFields) * spf);
    auto finalize = [&](quint64 end) {
        if (!openFrame)
            return;
        openFrame->end = std::max(end, openFrame->begin + 1);
        openFrame->runId = runId;
        FramePtr f = openFrame;
        openFrame.reset();
        if (f->begin >= to) {
            done = true;
            return;
        }
        if (f->begin < keepFrom)
            return;
        std::lock_guard<std::mutex> lock(m_mutex);
        if (gen == m_jobGen)
            mergeConvergedLocked(f);
        m_cv.notify_all();
    };
    while (!done) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (gen != m_jobGen || m_stop)
                return; // cancelled by a newer seek
        }
        td::DecodeChunk chunk = session->next(2, quint64(kNoSignalFields * spf), &cancel);
        if (chunk.error || (chunk.fields.isEmpty() && (chunk.eof || chunk.position >= to)))
            break;
        for (const FieldPtr &field : chunk.fields) {
            if (pendingFirst) {
                finalize(pendingFirst->fileLoc);
                auto f = std::make_shared<Frame>();
                f->first = pendingFirst;
                f->begin = pendingFirst->fileLoc;
                if (!field->isFirstField) {
                    f->second = field;
                    openFrame = f;
                    pendingFirst.reset();
                    continue;
                }
                openFrame = f;
                pendingFirst.reset();
            }
            if (field->isFirstField) {
                finalize(field->fileLoc);
                pendingFirst = field;
            }
        }
        if (chunk.eof)
            break;
    }
}
