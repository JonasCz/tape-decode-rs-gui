#include "jobs/jobqueue.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QSaveFile>
#include <QSysInfo>
#include <QThread>
#include <QUuid>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#endif

// A virus scanner or indexer that has the queue or lock file open for a moment
// makes Windows deny replacing or recreating it: try again for this long. A lost
// update would abort the export (heartbeat) or leave the job running (finish).
#ifdef Q_OS_WIN
constexpr int kTransientMs = 500;
#else
constexpr int kTransientMs = 0;
#endif

static QString nowIso()
{
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

QJsonObject QueueJob::toJson() const
{
    QJsonObject o{{"id", id}, {"name", name}, {"state", state}, {"created", created}, {"output", output}, {"spec", spec}};
    if (abortRequested)
        o["abort_requested"] = true;
    if (!host.isEmpty() || pid) {
        o["owner"] = QJsonObject{{"host", host}, {"pid", double(pid)}};
        o["started"] = started;
        o["heartbeat"] = heartbeat;
    }
    if (!finished.isEmpty())
        o["finished"] = finished;
    if (progress > 0 || frames > 0)
        o["progress"] = QJsonObject{{"fraction", progress}, {"frames", double(frames)}, {"fps", fps}};
    if (!error.isEmpty())
        o["error"] = error;
    if (!note.isEmpty())
        o["note"] = note;
    return o;
}

QueueJob QueueJob::fromJson(const QJsonObject &o)
{
    QueueJob j;
    j.id = o["id"].toString();
    j.name = o["name"].toString();
    j.state = o["state"].toString(QStringLiteral("waiting"));
    j.abortRequested = o["abort_requested"].toBool();
    j.created = o["created"].toString();
    j.output = o["output"].toString();
    j.spec = o["spec"].toObject();
    const QJsonObject owner = o["owner"].toObject();
    j.host = owner["host"].toString();
    j.pid = qint64(owner["pid"].toDouble());
    j.started = o["started"].toString();
    j.heartbeat = o["heartbeat"].toString();
    j.finished = o["finished"].toString();
    const QJsonObject pr = o["progress"].toObject();
    j.progress = pr["fraction"].toDouble();
    j.frames = qint64(pr["frames"].toDouble());
    j.fps = pr["fps"].toDouble();
    j.error = o["error"].toString();
    j.note = o["note"].toString();
    return j;
}

JobQueue::JobQueue(QString path) : m_path(std::move(path)) {}

QString JobQueue::hostName()
{
    return QSysInfo::machineHostName();
}

bool JobQueue::processAlive(qint64 pid)
{
    if (pid <= 0)
        return false;
#ifdef Q_OS_WIN
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    if (!h)
        return false;
    DWORD code = 0;
    const bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    CloseHandle(h);
    return alive;
#else
    return ::kill(pid_t(pid), 0) == 0 || errno == EPERM;
#endif
}

int JobQueue::resetStale(QVector<QueueJob> &jobs) const
{
    int n = 0;
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const QString me = hostName();
    for (QueueJob &j : jobs) {
        if (j.state != QLatin1String("running"))
            continue;
        bool stale = false;
        if (j.host == me && !processAlive(j.pid))
            stale = true;
        const QDateTime hb = QDateTime::fromString(j.heartbeat, Qt::ISODateWithMs);
        if (!hb.isValid() || hb.secsTo(now) > staleSeconds)
            stale = true;
        if (!stale)
            continue;
        j.state = j.abortRequested ? QStringLiteral("aborted") : QStringLiteral("waiting");
        j.error = QStringLiteral("runner %1:%2 stopped responding (reset %3)").arg(j.host).arg(j.pid).arg(nowIso());
        j.abortRequested = false;
        ++n;
    }
    return n;
}

bool JobQueue::read(QVector<QueueJob> *jobs, QString *error) const
{
    jobs->clear();
    QFile f(m_path);
    if (!f.exists())
        return true; // an empty queue
    if (!f.open(QIODevice::ReadOnly)) {
        if (error)
            *error = f.errorString();
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (!doc.isObject() || doc.object()["tdjobs"].toInt() != 1) {
        if (error)
            *error = pe.error != QJsonParseError::NoError ? pe.errorString() : QStringLiteral("not a .tdjobs file");
        return false;
    }
    for (const QJsonValue &v : doc.object()["jobs"].toArray())
        jobs->push_back(QueueJob::fromJson(v.toObject()));
    return true;
}

bool JobQueue::write(const QVector<QueueJob> &jobs, QString *error) const
{
    QJsonArray arr;
    for (const QueueJob &j : jobs)
        arr.append(j.toJson());
    QSaveFile f(m_path);
    if (!f.open(QIODevice::WriteOnly)) {
        if (error)
            *error = f.errorString();
        return false;
    }
    f.write(QJsonDocument(QJsonObject{{"tdjobs", 1}, {"jobs", arr}}).toJson(QJsonDocument::Indented));
    if (!f.commit()) {
        if (error)
            *error = f.errorString();
        return false;
    }
    return true;
}

bool JobQueue::modify(const std::function<bool(QVector<QueueJob> &)> &fn, QString *error)
{
    QLockFile lock(m_path + QStringLiteral(".lock"));
    lock.setStaleLockTime(30000);
    QDeadlineTimer transient(kTransientMs);
    while (!lock.tryLock(15000)) {
        if (lock.error() == QLockFile::PermissionError && !transient.hasExpired()) {
            QThread::msleep(20);
            continue;
        }
        if (error)
            *error = QStringLiteral("cannot lock %1.lock").arg(m_path);
        return false;
    }
    QVector<QueueJob> jobs;
    if (!read(&jobs, error))
        return false;
    const bool resetAny = resetStale(jobs) > 0;
    const bool changed = fn(jobs);
    if (!changed && !resetAny)
        return true;
    transient.setRemainingTime(kTransientMs);
    while (!write(jobs, error)) {
        if (transient.hasExpired())
            return false;
        QThread::msleep(20);
    }
    if (error)
        error->clear();
    return true;
}

QString JobQueue::add(QueueJob job, QString *error)
{
    if (job.id.isEmpty())
        job.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    job.state = QStringLiteral("waiting");
    if (job.created.isEmpty())
        job.created = nowIso();
    const bool ok = modify([&](QVector<QueueJob> &jobs) {
        jobs.push_back(job);
        return true;
    }, error);
    return ok ? job.id : QString();
}

bool JobQueue::claim(QueueJob *out, QString *error)
{
    bool found = false;
    const bool ok = modify([&](QVector<QueueJob> &jobs) {
        for (const QueueJob &j : jobs)
            if (j.state == QLatin1String("running"))
                return false; // one job at a time
        for (QueueJob &j : jobs) {
            if (j.state != QLatin1String("waiting"))
                continue;
            j.state = QStringLiteral("running");
            j.host = hostName();
            j.pid = QCoreApplication::applicationPid();
            j.started = j.heartbeat = nowIso();
            j.finished.clear();
            j.progress = 0;
            j.frames = 0;
            j.fps = 0;
            j.error.clear();
            j.note.clear();
            *out = j;
            found = true;
            return true;
        }
        return false;
    }, error);
    return ok && found;
}

bool JobQueue::abortAll(QString *error)
{
    return modify([](QVector<QueueJob> &jobs) {
        bool changed = false;
        for (QueueJob &j : jobs) {
            if (j.state == QLatin1String("running") && !j.abortRequested)
                j.abortRequested = true;
            else if (j.state == QLatin1String("waiting"))
                j.state = QStringLiteral("postponed");
            else
                continue;
            changed = true;
        }
        return changed;
    }, error);
}

bool JobQueue::heartbeat(const QString &id, double progress, qint64 frames, double fps, const QString &note)
{
    bool keepGoing = false;
    modify([&](QVector<QueueJob> &jobs) {
        for (QueueJob &j : jobs) {
            if (j.id != id)
                continue;
            if (j.state != QLatin1String("running") || j.pid != QCoreApplication::applicationPid() || j.host != hostName())
                return false; // reset or taken over elsewhere
            j.heartbeat = nowIso();
            j.progress = progress;
            j.frames = frames;
            j.fps = fps;
            j.note = note;
            keepGoing = !j.abortRequested;
            return true;
        }
        return false;
    });
    return keepGoing;
}

bool JobQueue::finish(const QString &id, const QString &state, const QString &error, const QString &output)
{
    return modify([&](QVector<QueueJob> &jobs) {
        for (QueueJob &j : jobs) {
            if (j.id != id)
                continue;
            j.state = state;
            j.error = error;
            j.abortRequested = false;
            j.note.clear();
            j.finished = j.heartbeat = nowIso();
            if (!output.isEmpty())
                j.output = output;
            if (state == QLatin1String("done"))
                j.progress = 1.0;
            return true;
        }
        return false;
    });
}
