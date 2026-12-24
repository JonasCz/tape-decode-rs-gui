// File-based export job queue, VirtualDub style: a .tdjobs JSON file that any
// number of processes (GUI windows, headless runners on this or other hosts
// sharing the file) read and update. Every change is a read-modify-write
// under a lock file (<queue>.lock, QLockFile: stale locks of dead processes
// are taken over) and is written with an atomic rename, so readers never
// see a partial file and jobs can be added while others run.
//
// A queue runs one job at a time: no job can be claimed while another one is
// running, whichever runner process has it.
//
// A running job records its owner (host, pid) and a heartbeat the
// runner refreshes every few seconds. A job whose owner process is gone (same
// host) or whose heartbeat is older than staleSeconds (any host) is put back
// to waiting by whoever looks at the queue next.
#pragma once

#include <QJsonObject>
#include <QString>
#include <QVector>

#include <functional>

struct QueueJob
{
    QString id;           // uuid
    QString name;
    QString state;        // waiting | postponed | running | done | failed | aborted
                          // (postponed: kept from being claimed until set back to waiting)
    bool abortRequested = false;
    QString created;      // ISO 8601
    // Owner while running (and of the last run).
    QString host;
    qint64 pid = 0;
    QString started, heartbeat, finished; // ISO 8601 (UTC)
    double progress = 0;  // 0..1
    qint64 frames = 0;
    double fps = 0;
    QString error;
    QString note;         // runner status while running, e.g. paused for low disk space
    QString output;       // output file (final, with container extension once known)
    QJsonObject spec;     // what to export (see jobs/jobspec.h)

    QJsonObject toJson() const;
    static QueueJob fromJson(const QJsonObject &o);
    bool isFinished() const { return state == QLatin1String("done") || state == QLatin1String("failed") || state == QLatin1String("aborted"); }
    bool isPaused() const { return state == QLatin1String("running") && note.startsWith(QLatin1String("Paused")); }
};

class JobQueue
{
public:
    explicit JobQueue(QString path);
    const QString &path() const { return m_path; }

    // Read without locking (atomic renames make this safe).
    bool read(QVector<QueueJob> *jobs, QString *error = nullptr) const;
    // Locked read-modify-write; `fn` may change the list and returns whether to
    // write it back. Stale running jobs are reset before `fn` runs.
    bool modify(const std::function<bool(QVector<QueueJob> &)> &fn, QString *error = nullptr);

    QString add(QueueJob job, QString *error = nullptr); // returns the new id
    // Claim the first waiting job for this process; false if there is none or
    // another job is running.
    bool claim(QueueJob *job, QString *error = nullptr);
    // Ask the runner to stop the running job and postpone all waiting ones, in
    // one update, so that the runner finds no next job to claim.
    bool abortAll(QString *error = nullptr);
    // Runner updates (also refresh the heartbeat). Returns false if the job
    // was removed or an abort was requested.
    bool heartbeat(const QString &id, double progress, qint64 frames, double fps, const QString &note = QString());
    bool finish(const QString &id, const QString &state, const QString &error, const QString &output = QString());

    int staleSeconds = 120;
    static QString hostName();
    static bool processAlive(qint64 pid);
    // Resets stale running jobs in `jobs`; returns how many.
    int resetStale(QVector<QueueJob> &jobs) const;

private:
    bool write(const QVector<QueueJob> &jobs, QString *error) const;
    QString m_path;
};
