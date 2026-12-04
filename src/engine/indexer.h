// Optional background indexer (plan §4.3): sweeps the whole capture with one
// low-priority decode session to fill the FieldIndex (coverage strip, no-signal
// ranges, quality graph). Opt-in, because a full pass costs a full decode.
// Pauses while exporting.
#pragma once

#include <QObject>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "engine/tdcore.h"

class FieldIndex;

class BackgroundIndexer : public QObject
{
    Q_OBJECT
public:
    explicit BackgroundIndexer(FieldIndex *index, QObject *parent = nullptr);
    ~BackgroundIndexer() override;
    void start(td::SourcePtr source, td::SpecPtr spec, quint64 from = 0);
    void stop();
    void setPaused(bool paused);
    bool isRunning() const { return m_running.load(); }
    quint64 position() const { return m_position.load(); }

signals:
    void progress(double fraction);
    void finished(bool completed);

private:
    void run(td::SourcePtr source, td::SpecPtr spec, quint64 from);
    FieldIndex *m_index;
    std::thread m_thread;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_paused = false;
    std::shared_ptr<td::Cancel> m_cancel;
    std::atomic<bool> m_running{false};
    std::atomic<quint64> m_position{0};
};
