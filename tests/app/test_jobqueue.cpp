// JobQueue: concurrent add/claim, stale-owner reset, abort, postponed jobs, taskbar progress,
// the queue-wide buttons of the Jobs window.
#include <QtTest>

#include <QJsonArray>
#include <QJsonDocument>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>

#include <atomic>

#include "jobs/jobqueue.h"
#include "jobs/jobswindow.h"
#include "jobs/taskbarprogress.h"

class TestJobQueue : public QObject
{
    Q_OBJECT
private slots:
    void concurrentAddAndClaimIsExclusive()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("q.tdjobs");
        // Four threads add 25 jobs each, concurrently.
        QList<QThread *> adders;
        for (int t = 0; t < 4; ++t)
            adders << QThread::create([path, t] {
                JobQueue q(path);
                for (int i = 0; i < 25; ++i) {
                    QueueJob j;
                    j.name = QStringLiteral("t%1-%2").arg(t).arg(i);
                    QVERIFY(!q.add(j).isEmpty());
                }
            });
        for (QThread *t : adders)
            t->start();
        for (QThread *t : adders) {
            t->wait();
            delete t;
        }
        QVector<QueueJob> jobs;
        QVERIFY(JobQueue(path).read(&jobs));
        QCOMPARE(jobs.size(), 100);
        // Four runners claim until all are done: every job exactly once, one at a time.
        std::atomic<int> claimed{0}, active{0}, overlaps{0};
        QMutex m;
        QSet<QString> ids;
        QList<QThread *> runners;
        for (int r = 0; r < 4; ++r)
            runners << QThread::create([&] {
                JobQueue q(path);
                QueueJob j;
                while (claimed < 100) {
                    if (!q.claim(&j)) { // another runner has a job
                        QThread::msleep(50); // as a waiting runner; a busy loop starves the lock
                        continue;
                    }
                    overlaps += ++active > 1;
                    {
                        QMutexLocker l(&m);
                        QVERIFY(!ids.contains(j.id));
                        ids.insert(j.id);
                    }
                    ++claimed;
                    --active;
                    QVERIFY(q.finish(j.id, "done", QString()));
                }
            });
        for (QThread *t : runners)
            t->start();
        for (QThread *t : runners) {
            t->wait();
            delete t;
        }
        QCOMPARE(claimed.load(), 100);
        QCOMPARE(overlaps.load(), 0);
        QVERIFY(JobQueue(path).read(&jobs));
        for (const QueueJob &j : jobs)
            QCOMPARE(j.state, QStringLiteral("done"));
    }
    void oneJobAtATime()
    {
        QTemporaryDir dir;
        JobQueue q(dir.filePath("q.tdjobs"));
        q.add(QueueJob());
        const QString second = q.add(QueueJob());
        QueueJob a, b;
        QVERIFY(q.claim(&a));
        QVERIFY(!q.claim(&b)); // the second runner gets nothing while the first job runs
        QVERIFY(q.finish(a.id, "done", QString()));
        QVERIFY(q.claim(&b));
        QCOMPARE(b.id, second);
    }
    void deadOwnerIsReset()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("q.tdjobs");
        JobQueue q(path);
        QueueJob j;
        j.name = "x";
        q.add(j);
        // Pretend a process that no longer exists owns it.
        q.modify([](QVector<QueueJob> &jobs) {
            jobs[0].state = "running";
            jobs[0].host = JobQueue::hostName();
            jobs[0].pid = 0x3fffffff;
            jobs[0].heartbeat = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
            return true;
        });
        QueueJob c;
        QVERIFY(q.claim(&c)); // reset to waiting, then claimed by us
        QCOMPARE(c.pid, QCoreApplication::applicationPid());
    }
    void oldHeartbeatOnOtherHostIsReset()
    {
        QTemporaryDir dir;
        JobQueue q(dir.filePath("q.tdjobs"));
        q.add(QueueJob());
        q.modify([](QVector<QueueJob> &jobs) {
            jobs[0].state = "running";
            jobs[0].host = "some-other-host";
            jobs[0].pid = 1;
            jobs[0].heartbeat = QDateTime::currentDateTimeUtc().addSecs(-600).toString(Qt::ISODateWithMs);
            return true;
        });
        QueueJob c;
        QVERIFY(q.claim(&c));
    }
    void freshForeignJobIsKept()
    {
        QTemporaryDir dir;
        JobQueue q(dir.filePath("q.tdjobs"));
        q.add(QueueJob());
        q.modify([](QVector<QueueJob> &jobs) {
            jobs[0].state = "running";
            jobs[0].host = "some-other-host";
            jobs[0].pid = 1;
            jobs[0].heartbeat = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
            return true;
        });
        QueueJob c;
        QVERIFY(!q.claim(&c));
    }
    void postponedJobIsSkipped()
    {
        QTemporaryDir dir;
        JobQueue q(dir.filePath("q.tdjobs"));
        const QString first = q.add(QueueJob());
        const QString second = q.add(QueueJob());
        q.modify([](QVector<QueueJob> &jobs) {
            jobs[0].state = "postponed";
            return true;
        });
        QueueJob c;
        QVERIFY(q.claim(&c));
        QCOMPARE(c.id, second); // the postponed first job is passed over
        QVERIFY(q.finish(c.id, "done", QString()));
        QVERIFY(!q.claim(&c));
        q.modify([](QVector<QueueJob> &jobs) {
            jobs[0].state = "waiting"; // resumed
            return true;
        });
        QVERIFY(q.claim(&c));
        QCOMPARE(c.id, first);
    }
    void abortRequestStopsHeartbeat()
    {
        QTemporaryDir dir;
        JobQueue q(dir.filePath("q.tdjobs"));
        q.add(QueueJob());
        QueueJob c;
        QVERIFY(q.claim(&c));
        QVERIFY(q.heartbeat(c.id, 0.5, 10, 5));
        q.modify([](QVector<QueueJob> &jobs) {
            jobs[0].abortRequested = true;
            return true;
        });
        QVERIFY(!q.heartbeat(c.id, 0.6, 12, 5));
        QVERIFY(q.finish(c.id, "aborted", "aborted"));
        QVector<QueueJob> jobs;
        q.read(&jobs);
        QCOMPARE(jobs[0].state, QStringLiteral("aborted"));
        QVERIFY(!jobs[0].abortRequested);
    }
    void abortAllPostponesPendingJobs()
    {
        QTemporaryDir dir;
        JobQueue q(dir.filePath("q.tdjobs"));
        for (int i = 0; i < 4; ++i)
            q.add(QueueJob());
        QueueJob c;
        QVERIFY(q.claim(&c));
        QVERIFY(q.finish(c.id, "done", QString()));
        QVERIFY(q.claim(&c)); // done, running, waiting, waiting
        QVERIFY(q.abortAll());
        QVector<QueueJob> jobs;
        QVERIFY(q.read(&jobs));
        QCOMPARE(jobs[0].state, QStringLiteral("done"));
        QCOMPARE(jobs[1].state, QStringLiteral("running")); // until its runner notices
        QVERIFY(jobs[1].abortRequested);
        QCOMPARE(jobs[2].state, QStringLiteral("postponed"));
        QCOMPARE(jobs[3].state, QStringLiteral("postponed"));
        QVERIFY(!jobs[2].abortRequested && !jobs[3].abortRequested);
        // The runner stops the job and finds no next one.
        QVERIFY(!q.heartbeat(c.id, 0.5, 10, 5));
        QVERIFY(q.finish(c.id, "aborted", "aborted"));
        QVERIFY(!q.claim(&c));
        QVERIFY(q.read(&jobs));
        QCOMPARE(jobs[1].state, QStringLiteral("aborted"));
    }
    void taskbarProgressFollowsRunningJob()
    {
        QVector<QueueJob> jobs(3);
        jobs[0].state = "done";
        jobs[0].progress = 1;
        jobs[1].state = "waiting";
        jobs[2].state = "postponed";
        QCOMPARE(TaskbarProgress::of({}).state, TaskbarProgress::None);
        QCOMPARE(TaskbarProgress::of(jobs).state, TaskbarProgress::None);
        jobs[1].state = "running";
        QCOMPARE(TaskbarProgress::of(jobs).state, TaskbarProgress::Indeterminate);
        jobs[1].progress = 0.25;
        QCOMPARE(TaskbarProgress::of(jobs).state, TaskbarProgress::Normal);
        QCOMPARE(TaskbarProgress::of(jobs).fraction, 0.25); // not the old finished job, nor the postponed one
        jobs[1].note = "Paused: only 9 GB free";
        QCOMPARE(TaskbarProgress::of(jobs).state, TaskbarProgress::Paused);
        jobs[1].state = "aborted";
        QCOMPARE(TaskbarProgress::of(jobs).state, TaskbarProgress::None);
    }
    // One bar over the finished jobs of this run, the running and the waiting
    // ones, weighted by the duration of their ranges.
    void taskbarProgressCoversTheRun()
    {
        auto job = [](const QString &state, double seconds, const QString &started = QString(), const QString &finished = QString()) {
            QueueJob j;
            j.state = state;
            j.started = started;
            j.finished = finished;
            j.spec = QJsonObject{{"project", QJsonObject{{"rf", QJsonObject{{"rate_hz", 1000.0}}}}},
                                 {"range", QJsonObject{{"in", 0}, {"length", seconds * 1000}}}};
            return j;
        };
        QVector<QueueJob> jobs{
            job("done", 5000, "2026-01-01T08:00:00.000Z", "2026-01-01T09:00:00.000Z"), // an earlier run
            job("done", 100, "2026-01-01T10:00:00.000Z", "2026-01-01T10:10:00.000Z"),
            job("failed", 100, "2026-01-01T10:10:00.100Z", "2026-01-01T10:20:00.000Z"),
            job("running", 200, "2026-01-01T10:20:00.100Z"),
            job("waiting", 400),
            job("postponed", 1000),
        };
        QCOMPARE(TaskbarProgress::of(jobs).state, TaskbarProgress::Normal); // though the running job is at 0
        QCOMPARE(TaskbarProgress::of(jobs).fraction, 0.25);
        jobs[3].progress = 0.5;
        QCOMPARE(TaskbarProgress::of(jobs).fraction, 0.375);
        // Unknown duration: an average job (here (100 + 100 + 200) / 3).
        jobs[4].spec = QJsonObject();
        QCOMPARE(TaskbarProgress::of(jobs).fraction, 300 / (400 + 400 / 3.0));
    }
    void windowAbortActsOnTheWholeQueue()
    {
        // Keep the window away from the user's settings and queue.
        QTemporaryDir dir;
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName("tdgui-test");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());

        const QString path = dir.filePath("q.tdjobs");
        JobQueue q(path);
        for (int i = 0; i < 3; ++i)
            q.add(QueueJob());
        JobsWindow w;
        w.setQueuePath(path);
        QVERIFY(w.findChildren<QSpinBox *>().isEmpty()); // no worker count
        QPushButton *abort = nullptr, *start = nullptr;
        for (QPushButton *b : w.findChildren<QPushButton *>()) {
            if (b->text() == "Abort")
                abort = b;
            else if (b->text() == "Start processing")
                start = b;
        }
        QVERIFY(abort && start);
        QVERIFY(start->isEnabled());

        QueueJob c;
        QVERIFY(q.claim(&c));
        q.heartbeat(c.id, 0.5, 10, 5);
        w.refresh();
        QCOMPARE(w.taskbarProgress().fraction, 0.5 / 3); // two more jobs wait
        QVERIFY(!start->isEnabled()); // one runner
        QVERIFY(abort->isEnabled());  // with no row selected
        abort->click();
        QVector<QueueJob> jobs;
        QVERIFY(q.read(&jobs));
        QVERIFY(jobs[0].abortRequested);
        QCOMPARE(jobs[1].state, QStringLiteral("postponed"));
        QCOMPARE(jobs[2].state, QStringLiteral("postponed"));
        QVERIFY(!abort->isEnabled()); // nothing left to abort

        QVERIFY(q.finish(c.id, "aborted", "aborted"));
        w.refresh();
        QCOMPARE(w.taskbarProgress().state, TaskbarProgress::None);
        QVERIFY(!start->isEnabled()); // all postponed
    }
};

QTEST_MAIN(TestJobQueue)
#include "test_jobqueue.moc"
