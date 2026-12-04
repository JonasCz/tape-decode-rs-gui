// Seekable preview decoding (plan §4.2): one worker thread runs fresh
// tape-decode sessions started just before the wanted RF sample, pairs fields
// into frames, renders them and keeps decoding ahead into a frame cache.
#pragma once

#include <QImage>
#include <QObject>

#include <atomic>
#include <condition_variable>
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
    // frame cache and re-seeks the current position.
    void setSpec(td::SpecPtr spec);
    void setRenderer(std::shared_ptr<FrameRenderer> renderer);
    void setRenderSettings(const RenderSettings &settings);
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
    };

    void workerLoop();
    void runDecode(quint64 target, quint64 jobGen);
    // Called by the worker (lock held on entry/exit, released while rendering).
    bool serviceWant(std::unique_lock<std::mutex> &lock);
    FramePtr findFrameLocked(quint64 sample, bool allowAfter) const;
    FramePtr nextContiguousLocked(const FramePtr &frame) const;
    FramePtr prevContiguousLocked(const FramePtr &frame) const;
    int aheadLocked() const;          // decoded contiguous frames after current
    int readyAheadLocked() const;     // ... of which rendered with the current settings
    // Render up to maxCount not-yet-rendered frames ahead of the current one.
    bool renderAheadLocked(std::unique_lock<std::mutex> &lock, int maxCount);
    QImage renderLocked(std::unique_lock<std::mutex> &lock, const FramePtr &frame);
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

    std::map<quint64, Entry> m_cache;
    RenderSettings m_settings;
    int m_readAhead = 50;
    int m_maxCache = 160;

    std::atomic<double> m_fps{0};
    std::atomic<bool> m_busy{false};
    std::atomic<bool> m_atEnd{false};
    bool m_paused = false;
};
