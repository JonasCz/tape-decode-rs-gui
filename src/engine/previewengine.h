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
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

#include "engine/fieldindex.h"
#include "engine/frame.h"
#include "engine/storageinfo.h"
#include "engine/tdcore.h"

class DiskFrameStore;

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
    // readFirst (optional, thread-safe): a decode job this seek starts reads
    // the capture only once it returns true (at most kReadFirstWaitMs): the
    // audio around the position is read first, so a disk the capture shares
    // with it does not seek back and forth between the two.
    void seek(quint64 sample, std::function<bool()> readFirst = {});
    void stepForward();
    void stepBack();
    // Move to the next frame if it is ready now (playback). Returns false if
    // not, and while a seek is pending (the shown frame is not the wanted one).
    bool advanceIfReady();
    // A seek, or a settings change that re-renders the shown frame, has not
    // been delivered yet: the current frame and what is buffered after it are
    // not what will be shown next.
    bool seekPending() const;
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
    // The buffer (Preferences ▸ Buffer before playing), one for paused and
    // playing alike: the decoders keep as many frames decoded and rendered
    // ahead of the shown one as playback needs to play `seconds` without
    // running dry at the measured speed (bufferFrames()), at least ~2 s of
    // frames (when the buffer is that long) for stepping, plus a little
    // slack. Play reuses them as its buffer, so it starts at once when they
    // are ready; nothing is decoded again or dropped when playback starts or
    // stops. 0 = only the slack. Applies immediately.
    void setBufferSeconds(double seconds);
    double bufferSeconds() const;
    // The read-ahead in frames this works out to now (follows the measured
    // speed; lowered only by a margin, so jitter does not trim the buffer).
    int readAheadFrames() const;
    // Frames that must be ready ahead to play `seconds` at R frames/s when
    // frames become ready at r frames/s: PlaybackController::preRollFrames(),
    // at most the full seconds·R (0 for no buffer).
    static int bufferFrames(double seconds, double R, double r);
    // Frames decoded and rendered contiguously after the current one.
    int framesBufferedAhead() const;
    // Decode throughput (frames/s over the last few seconds of work, all
    // decoders together; idle time waiting on the read-ahead does not count),
    // 0 if unknown.
    double framesPerSecond() const { return m_fps.load(); }
    // Frames/s that become ready to show (decoded and rendered): the lower of
    // the decode and render throughput, 0 if unknown. What playback can sustain.
    double readyFramesPerSecond() const;
    // Decoding reached the end of the capture and nothing decodes any more.
    bool decodeFinished() const;
    // The current frame is the last one: decoding finished and no frame after
    // it is or will be decoded.
    bool atLastFrame() const;
    // Stall recovery for playback. Restart decoding right after the frames
    // decoded contiguously after the current one (a gap left by a failed or
    // evicted segment is decoded again).
    void restartDecodeAhead();
    // At a gap that decoding does not fill (no signal): go to the next decoded
    // frame after the current one. Returns false if there is none.
    bool skipGap();
    bool isBusy() const { return m_busy.load(); }
    bool atEnd() const { return m_atEnd.load(); }
    // Pause background decoding (e.g. while exporting). Seeks still work.
    void setPaused(bool paused);

    // The decoded-frame cache (Preferences ▸ Decoded frame cache). The
    // working set (the shown frame, the frames decoded contiguously after it
    // up to the buffer (setBufferSeconds()), segments the helpers decode
    // ahead, a little history) is always in memory and never limited. Beyond
    // it:
    //  - RAM: more decoded frames are kept in memory up to ramLimitBytes
    //    (decoded fields + rendered image), least recently used / farthest
    //    from the playhead evicted first;
    //  - Disk: frames evicted from the working set are written to a session
    //    directory under diskDir (empty = the system temp directory), up to
    //    diskLimitBytes, least recently used deleted first, and read back
    //    instead of decoded again when the playhead returns.
    // Applies immediately; switching the mode or directory drops what the
    // old disk store held (its session directory is deleted).
    struct CacheConfig
    {
        bool disk = false;
        QString diskDir;
        qint64 ramLimitBytes = qint64(2048) << 20;
        qint64 diskLimitBytes = qint64(8192) << 20;
    };
    void setCacheConfig(const CacheConfig &config);
    CacheConfig cacheConfig() const;
    // Bytes of decoded frames held in memory, and on disk (0 in RAM mode).
    qint64 memoryCacheBytes() const;
    qint64 diskCacheBytes() const;
    // The disk store's session directory (empty in RAM mode).
    QString diskCacheDirectory() const;

    // Sequential input read-ahead (Preferences ▸ Sequential input read-ahead):
    // a seek job's sessions (the main run and the segment helpers) take their
    // input from one td::Tap that reads the capture strictly forward from the
    // job's start, as far as the buffer needs (setBufferSeconds()) and at most
    // kTapBudgetBytes ahead of the slowest session, instead of each seeking
    // and reading the file itself: on a spinning disk the head no longer
    // jumps between up to N places. A job that continues where the tap is
    // (playback, the buffer topping up) reuses it without a seek. Auto = on
    // when the capture is on a rotational disk (storageKind()). The converge
    // pass reads on its own (it starts before the tap). Applies from the next
    // decode job.
    enum class SequentialRead { Auto, On, Off };
    void setSequentialRead(SequentialRead mode);
    SequentialRead sequentialRead() const;
    bool sequentialReadActive() const;
    // The drive the current capture is on (detected by setInput()).
    StorageKind inputStorage() const;

    // Synchronously wait (pumping nothing) until the wanted frame is shown or
    // timeoutMs passes. For scripted/self-test mode only.
    bool waitForFrame(int timeoutMs);

signals:
    void frameChanged(FramePtr frame, QImage image);
    // The converge pass replaced frames with differing output (count).
    void converged(int replaced);
    // A stretch without valid fields: [from, to). searching = still looking.
    void noSignal(quint64 from, quint64 to, bool searching);
    // A seek found no field in [from, to) (the playback buffer's length) and
    // stopped looking; nothing is shown until the next seek or settings change.
    void searchGaveUp(quint64 from, quint64 to);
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
        quint64 lastUse = 0; // m_useTick when inserted or last shown (LRU)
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
    // Re-deliver the shown frame (lock held): unless a seek is pending, the
    // want becomes that frame by identity (m_wantExact), so only it is shown
    // again, never a neighbour (see wantedFrameLocked()).
    void rewantCurrentLocked();
    // The frame to deliver for the want, or null if it is not decoded yet.
    FramePtr wantedFrameLocked() const;
    // Whether the renderer + settings need the chroma TBC; switches the
    // decode between the full and the skip_chroma spec (lock held).
    void updateDecodeModeLocked();
    // Drop the cache and decode again from the shown position (lock held).
    void restartDecodeLocked();
    // The spec sessions use: the full one, or its skip_chroma variant.
    td::SpecPtr sessionSpec(const td::SpecPtr &spec, bool lumaOnly);
    bool helperWorkLocked() const;
    // extraFields: fields decoded before the target in addition to the
    // fast-seek warm-up (a retry with the other field pairing).
    void runDecode(quint64 target, quint64 jobGen, int extraFields);
    // Called by the worker (lock held on entry/exit, released while rendering).
    bool serviceWant(std::unique_lock<std::mutex> &lock);
    FramePtr findFrameLocked(quint64 sample, bool allowAfter) const;
    FramePtr nextContiguousLocked(const FramePtr &frame) const;
    FramePtr prevContiguousLocked(const FramePtr &frame) const;
    int aheadLocked() const;          // decoded contiguous frames after current
    // Last frame decoded contiguously from `frame` (itself if none follows).
    FramePtr stretchEndLocked(const FramePtr &frame, int *count = nullptr) const;
    // Whether a decoder (the main run, a pending job or the segment helpers)
    // will go on decoding right after `last`.
    bool decodeContinuesLocked(const FramePtr &last) const;
    void updateMaxCacheLocked();
    // Recompute m_readAhead from the buffer seconds, the frame rate and the
    // measured speed (exact = also lower it by less than the margin).
    void updateReadAheadLocked(bool exact);
    double readyFpsNow() const;
    int readyAheadLocked() const;    // ... of which rendered with the current settings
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
    // countRate: counts towards the decode throughput (not for re-inserts of
    // the same frame and converge-pass frames).
    void insertFrameLocked(const FramePtr &frame, bool countRate = true);
    void evictLocked();
    static qint64 entryBytes(const Entry &e);
    // Disk cache: insert the frames stored contiguously from `target` (up to
    // the read-ahead) before decoding; returns where decoding goes on.
    quint64 restoreFromDisk(quint64 target, quint64 jobGen);
    // A new decode generation (lock held): what the disk store holds is stale.
    void decodeGenChangedLocked();
    void newSegGenLocked();
    void startJobLocked(quint64 target);
    // Whether the input tap holds (or reads on to) a run starting at `start`.
    bool tapCoversLocked(quint64 start) const;
    // Sequential read-ahead (lock held): the tap for a main run starting at
    // `start` (the current one when it holds `start` or is about to reach
    // it, else a new one; the old one is stopped), and the tap's reserve
    // (sessions still to open) and horizon (the buffer's end) updated.
    td::TapPtr acquireTapLocked(quint64 start);
    void updateTapReserveLocked();
    void updateTapHorizonLocked();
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
    int m_jobExtraFields = 0;    // see runDecode()
    std::function<bool()> m_jobReadFirst; // see seek()
    bool m_jobPending = false;
    td::CancelPtr m_cancel;       // cancels the running session
    quint64 m_runId = 0;         // id of the running/last run
    bool m_runActive = false;
    quint64 m_runFrom = 0;       // first frame begin of the active run
    quint64 m_runPos = 0;        // RF position of the active run

    // Want/delivery
    quint64 m_want = 0;
    // m_want is the begin of the frame shown when a settings change (or the
    // converge pass) asked for it again, not a sample to show the frame of:
    // only that frame is delivered (not the frame "containing" m_want, which
    // after a re-decode may be the previous one: a frame inserted early has
    // an estimated end, and a fresh decoder may pair the fields the other
    // way). Kept over several re-deliveries in a row (the position does not
    // creep); cleared by a seek or advancing.
    bool m_wantExact = false;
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
    // Cancels of the segments being decoded: triggered when m_segGen moves
    // on (newSegGenLocked()), so a superseded segment stops reading at once.
    std::vector<td::Cancel *> m_segCancels;

    // Converge pass (two-stage seek)
    int m_convergeFields = 4;
    std::thread m_convThread;
    bool m_convPending = false;
    quint64 m_convFrom = 0, m_convTo = 0, m_convGen = 0;
    bool m_convStop = false;
    td::Cancel *m_convCancel = nullptr; // of the converge pass running

    std::map<quint64, Entry> m_cache;
    // Throughput over the last 3 s of work: a gap longer than kIdleMs (a
    // decoder waiting on the read-ahead) starts a new window, so idle time
    // does not drag the estimate down.
    struct RateMeter
    {
        static constexpr qint64 kIdleMs = 1000;
        std::deque<qint64> times; // ms timestamps
        double rate = 0;          // last estimate (kept across idle gaps)
        void add(qint64 now);
    };
    RateMeter m_decodeMeter, m_renderMeter;
    QElapsedTimer m_clock;
    RenderSettings m_settings;
    double m_bufferSeconds = 10;
    int m_readAhead = 50;   // frames, from m_bufferSeconds (updateReadAheadLocked())
    int m_maxCache = 160;   // working-set frames (never evicted for the limits below)
    CacheConfig m_cacheConfig;
    std::shared_ptr<DiskFrameStore> m_diskStore; // Disk mode only
    quint64 m_useTick = 0;

    // Sequential read-ahead (see setSequentialRead()).
    SequentialRead m_seqMode = SequentialRead::Auto;
    StorageKind m_storage = StorageKind::Unknown;
    bool m_seqRead = false;          // effective for m_source
    td::TapPtr m_tap;                // the current job's tap (sessions hold theirs)
    bool m_tapHoldSet = false;       // a main run will open at m_tapHold
    quint64 m_tapHold = 0;
    std::multiset<quint64> m_tapPending; // starts of helper sessions handed out, not open yet

    std::atomic<double> m_fps{0};
    std::atomic<double> m_renderFps{0};
    std::atomic<bool> m_busy{false};
    std::atomic<bool> m_atEnd{false};
    bool m_paused = false;
};
