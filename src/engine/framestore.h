// Disk tier of the preview's decoded-frame cache (Preferences ▸ Decoded frame
// cache = Disk). The preview engine keeps its working set (shown frame,
// read-ahead, a little history) in memory; frames it evicts from there are
// written here in the background, LRU-limited to a byte budget, and read
// back instead of decoding them again when the playhead returns.
//
// Each running instance writes to its own session directory
// <base>/tdgui-frame-cache/session-<pid>-<n>, held by a QLockFile and removed
// when the store is destroyed. Session directories whose lock is stale (the
// instance crashed) are removed when the next store is created.
#pragma once

#include <QLockFile>
#include <QString>
#include <QStringList>

#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#include "engine/frame.h"

class DiskFrameStore
{
public:
    // <base>/tdgui-frame-cache; base empty = the system temp directory.
    static QString cacheRoot(const QString &base);
    // Remove session directories under cacheRoot(base) whose instance is no
    // longer running. Returns how many were removed.
    static int removeStaleSessions(const QString &base);

    DiskFrameStore(const QString &base, qint64 limitBytes);
    ~DiskFrameStore(); // stops the writer and deletes the session directory
    DiskFrameStore(const DiskFrameStore &) = delete;
    DiskFrameStore &operator=(const DiskFrameStore &) = delete;

    // False when the session directory could not be created (nothing is stored).
    bool isValid() const { return m_valid; }
    QString directory() const { return m_dir; }
    void setLimit(qint64 bytes);
    qint64 limit() const;

    // Store a frame evicted from memory (asynchronous). `gen` is the engine's
    // decode generation: frames of an older one are dropped.
    void put(const FramePtr &frame, quint64 gen);
    // The stored frame covering `sample` (begin <= sample < end), or else
    // one starting within `tolerance` after it; null if none (or unreadable).
    // Blocks for the file read.
    FramePtr load(quint64 sample, quint64 tolerance, quint64 gen);
    // Drop everything (the decoder spec changed); frames of `gen` are stored next.
    void clear(quint64 gen);
    // Wait until queued writes and deletions are done (tests).
    void flush();

    qint64 bytesUsed() const;
    int frameCount() const;

private:
    struct Item
    {
        quint64 end = 0;
        quint64 runId = 0;
        int indexInRun = 0;
        QString file;
        qint64 bytes = 0;
        quint64 lastUse = 0;
        // The fields last written or loaded: an unchanged frame evicted
        // again is not rewritten.
        std::weak_ptr<const FieldData> first, second;
        bool hasSecond = false;
    };
    struct Pending
    {
        FramePtr frame;
        quint64 gen = 0;
    };

    void writerLoop();
    void evictLocked();
    bool sameFieldsLocked(const Item &item, const FramePtr &frame) const;
    bool writeFile(const QString &path, const FramePtr &frame, qint64 *bytes) const;
    static FramePtr readFile(const QString &path);

    QString m_dir;
    std::unique_ptr<QLockFile> m_lock;
    bool m_valid = false;

    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    std::thread m_thread;
    bool m_stop = false;
    bool m_writing = false;
    std::deque<Pending> m_queue;
    QStringList m_toDelete;
    std::map<quint64, Item> m_items; // by frame begin
    quint64 m_gen = 0;
    qint64 m_bytes = 0;
    qint64 m_limit = 0;
    quint64 m_tick = 0;
    quint64 m_fileNo = 0;
};
