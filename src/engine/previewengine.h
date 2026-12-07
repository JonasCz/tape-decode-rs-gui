// Seekable preview decoding (plan §4.2): one worker thread runs fresh
// tape-decode sessions started just before the wanted RF sample, pairs fields
// into frames, renders them and keeps decoding ahead into a frame cache.
#pragma once

#include <QImage>
#include <QObject>

#include <atomic>
#include <QElapsedTimer>

#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#include "engine/fieldindex.h"
#include "engine/frame.h"
#include "engine/tdcore.h"

class PreviewEngine : public QObject
{
    Q_OBJECT
public:
    explicit PreviewEngine(QObject *parent = nullptr);
    ~PreviewEngine() override;

    // Replaces the input; clears cache and index. spec may be null (no decode).
    void setInput(td::SourcePtr source, td::SpecPtr spec);
    // New decoder spec for the same input (decoder option changed): clears the
    // frame cache and re-seeks the current position. Does not wait for the
    // decode threads: sessions of the old spec are cancelled or dropped in
    // the background and their output is discarded.
    void setSpec(td::SpecPtr spec);
    // Renderer / view settings. Both bump the render version: renders of
    // older versions are abandoned (RenderSettings::superseded()) and the
    // current frame is rendered again, newest settings first. When the new
    // renderer + settings need no chroma TBC (FrameRenderer::needsChroma())
    // the preview decodes with skip_chroma (faster) and switches back, with a
    // re-decode of the cached frames, once chroma is needed again.
    void setRenderer(std::shared_ptr<FrameRenderer> renderer);
    void setRenderSettings(const RenderSettings &settings);
    // Whether the preview currently decodes without chroma output.
    bool decodingLumaOnly() const;
    RenderSettings renderSettings() const;

    td::SourcePtr source() const { return m_source; }
    td::SpecPtr spec() const { return m_spec; }
    FieldIndex *index() { return &m_index; }
    VideoParams videoParams() const;

    // Show the frame containing RF sample `sample` (or the first one after it).
    void seek(quint64 sample);
    void stepForward();
    void stepBack();
    // Move to the next frame if it is ready now (playback). Returns false if not.
    bool advanceIfReady();
    FramePtr currentFrame() const;
    QImage currentImage() const;
    quint64 wantedSample() const;

    // Decode threads for the preview: 1 = one serial session; N > 1 adds N-1
    // helper sessions that decode staggered segments ahead of the playhead
    // (as the CLI's multithreaded mode, without exact stitching; plan §4.2),
    // and N-1 render threads that render (chroma decode) frames ahead of the
    // playhead in parallel with the worker. Takes effect immediately: decoding
    // resumes after the frames already buffered with the new thread count.
    void setDecodeThreads(int threads);
    // Two-stage seek: a seek is shown from a decoder started 2 fields before
    // the target; then a "converge" decoder started this many fields earlier
    // re-decodes those first frames and replaces the ones whose output
    // differs (0 = off). tape-decode keeps little state between fields, so the
    // first pass is usually already exact.
    void setConvergeFields(int fields);
    int convergeFields() const { return m_convergeFields; }
    int decodeThreads() const { return m_threads; }
    int readAheadFrames() const { return m_readAhead; }
    void setReadAheadFrames(int frames);
    // Frames decoded and rendered contiguously after the current one.
    int framesBufferedAhead() const;
    // Exponential moving average of decode throughput (frames/s), 0 if unknown.
    double framesPerSecond() const { return m_fps.load(); }
    bool isBusy() const { return m_busy.load(); }
    bool atEnd() const { return m_atEnd.load(); }
    // Pause background decoding (e.g. while exporting). Seeks still work.
    void setPaused(bool paused);

    // Synchronously wait (pumping nothing) until the wanted frame is shown or
    // timeoutMs passes. For scripted/self-test mode only.
    bool waitForFrame(int timeoutMs);

signals:
    void frameChanged(FramePtr frame, QImage image);
    // The converge pass replaced frames with differing output (count).
    void converged(int replaced);
    // A stretch without valid fields: [from, to). searching = still looking.
    void noSignal(quint64 from, quint64 to, bool searching);
    void signalFound();
    void busyChanged(bool busy);
    void errorOccurred(QString message);
    void bufferChanged(int framesAhead);
    void endReached();

private:
    struct Entry
    {
        FramePtr frame;
        QImage image;
        int renderVersion = -1;
        // A render of this entry in progress (0 = none) and the settings
        // version it renders with: other threads skip or wait for it.
        quint64 renderToken = 0;
        int renderingVersion = -1;
    };
    // A render prepared under m_mutex and run without it.
    struct RenderJob
    {
        FramePtr frame;
        QVector<FramePtr> window;
        int target = 0;
        std::shared_ptr<FrameRenderer> renderer;
        RenderSettings settings;
        VideoParams params;
        quint64 token = 0; // 0 when the frame has no cache entry
    };

    void workerLoop();
    void convergeLoop();
    void convergeRange(quint64 from, quint64 to, quint64 gen);
    // Insert a frame from the converge pass: replaces a cached frame at the
    // same position only when its pictures differ.
    void mergeConvergedLocked(const FramePtr &frame);
    void decodeSegment(quint64 segStart, quint64 segEnd, quint64 segGen);
    void helperLoop(quint64 poolGen);
    void renderLoop(quint64 poolGen);
    void startHelpers();
    void stopHelpers();
    // Retire the running helper/render threads without waiting for them
    // (they exit after their current segment/render) and join those done.
    void retireHelpers();
    // Settings version bump (lock held): cancels renders in flight and
    // re-delivers the current frame.
    void bumpVersionLocked();
    // Whether the renderer + settings need the chroma TBC; switches the
    // decode between the full and the skip_chroma spec (lock held).
    void updateDecodeModeLocked();
    // Drop the cache and decode again from the shown position (lock held).
    void restartDecodeLocked();
    // The spec sessions use: the full one, or its skip_chroma variant.
    td::SpecPtr sessionSpec(const td::SpecPtr &spec, bool lumaOnly);
    bool helperWorkLocked() const;
    void runDecode(quint64 target, quint64 jobGen);
    // Called by the worker (lock held on entry/exit, released while rendering).
    bool serviceWant(std::unique_lock<std::mutex> &lock);
    FramePtr findFrameLocked(quint64 sample, bool allowAfter) const;
    FramePtr nextContiguousLocked(const FramePtr &frame) const;
    FramePtr prevContiguousLocked(const FramePtr &frame) const;
    int aheadLocked() const;          // decoded contiguous frames after current
    int readyAheadLocked() const;     // ... of which rendered with the current settings
    // Render up to maxCount not-yet-rendered frames ahead of the current one
    // (skipping frames another thread is rendering).
    bool renderAheadLocked(std::unique_lock<std::mutex> &lock, int maxCount);
    // First frame ahead of the current one that needs rendering and is not
    // being rendered, or null.
    FramePtr nextToRenderLocked() const;
    // Render a frame (waits for another thread's render of it instead of
    // rendering it twice).
    QImage renderLocked(std::unique_lock<std::mutex> &lock, const FramePtr &frame);
    void prepareRenderLocked(const FramePtr &frame, RenderJob &job);
    QImage runRenderLocked(std::unique_lock<std::mutex> &lock, const RenderJob &job);
    void insertFrameLocked(const FramePtr &frame);
    void evictLocked();
    void startJobLocked(quint64 target);
    void deliverLocked(const FramePtr &frame, const QImage &image);
    void stopWorker();
    void startWorker();

    td::SourcePtr m_source;
    td::SpecPtr m_spec;
    std::shared_ptr<FrameRenderer> m_renderer;
    FieldIndex m_index;

    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    std::thread m_thread;
    bool m_stop = false;

    // Job control
    quint64 m_jobGen = 0;        // bumped per new decode run request
    quint64 m_jobTarget = 0;
    bool m_jobPending = false;
    td::CancelPtr m_cancel;       // cancels the running session
    quint64 m_runId = 0;         // id of the running/last run
    bool m_runActive = false;
    quint64 m_runFrom = 0;       // first frame begin of the active run
    quint64 m_runPos = 0;        // RF position of the active run

    // Want/delivery
    quint64 m_want = 0;
    quint64 m_wantSerial = 0;
    quint64 m_deliveredSerial = 0;
    FramePtr m_current;
    QImage m_currentImage;

    // Decode generation: bumped when the decoder spec or decode mode changes;
    // frames of sessions started under an older one are dropped.
    quint64 m_decodeGen = 0;
    std::atomic<quint64> m_decodeGenNow{0}; // m_decodeGen for lock-free checks
    bool m_lumaDecode = false;              // sessions use the skip_chroma spec
    std::mutex m_lumaSpecMutex;             // guards the two below
    td::SpecPtr m_lumaSpecFor, m_lumaSpec;  // skip_chroma variant of m_lumaSpecFor
    std::shared_ptr<std::atomic<int>> m_liveVersion = std::make_shared<std::atomic<int>>(0);

    // Segment helpers and render threads (m_threads - 1 of each)
    int m_threads = 1;
    std::vector<std::thread> m_helpers;
    quint64 m_poolGen = 0; // helper/render threads of an older pool exit
    struct Retired
    {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::vector<Retired> m_retired;
    std::vector<std::shared_ptr<std::atomic<bool>>> m_helperDone; // parallel to m_helpers
    quint64 m_renderTokenNext = 0;
    bool m_helpersStop = false;
    quint64 m_segGen = 0;        // bumped per seek job: older segments are dropped
    quint64 m_segBoundary = 0;   // the main run stops at frames starting here
    quint64 m_segNext = 0;       // next segment to hand out
    quint64 m_segRunId = 1ull << 62;
    int m_segActive = 0;

    // Converge pass (two-stage seek)
    int m_convergeFields = 4;
    std::thread m_convThread;
    bool m_convPending = false;
    quint64 m_convFrom = 0, m_convTo = 0, m_convGen = 0;
    bool m_convStop = false;

    std::map<quint64, Entry> m_cache;
    std::deque<qint64> m_insertTimes; // ms timestamps of recent frame insertions (throughput)
    QElapsedTimer m_clock;
    RenderSettings m_settings;
    int m_readAhead = 50;
    int m_maxCache = 160;

    std::atomic<double> m_fps{0};
    std::atomic<bool> m_busy{false};
    std::atomic<bool> m_atEnd{false};
    bool m_paused = false;
};
