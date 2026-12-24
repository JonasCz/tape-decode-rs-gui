#include "jobs/jobswindow.h"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTableWidget>
#include <QUrl>
#include <QVBoxLayout>

namespace {
enum Col { ColName, ColState, ColProgress, ColFps, ColRunner, ColOutput, ColTime, ColCount };
}

QString JobsWindow::defaultQueuePath()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir().mkpath(dir);
    return dir + QStringLiteral("/queue.tdjobs");
}

JobsWindow::JobsWindow(QWidget *parent) : QWidget(parent, Qt::Window)
{
    setWindowTitle(tr("Jobs"));
    auto *v = new QVBoxLayout(this);
    auto *top = new QHBoxLayout;
    top->addWidget(new QLabel(tr("Queue file:")));
    m_path = new QLineEdit;
    top->addWidget(m_path, 1);
    auto *browse = new QPushButton(tr("Open…"));
    top->addWidget(browse);
    v->addLayout(top);

    m_table = new QTableWidget(0, ColCount);
    m_table->setHorizontalHeaderLabels({tr("Job"), tr("State"), tr("Progress"), tr("fps"), tr("Runner"), tr("Output"), tr("Time")});
    m_table->horizontalHeader()->setSectionResizeMode(ColOutput, QHeaderView::Stretch);
    m_table->verticalHeader()->hide();
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    v->addWidget(m_table, 1);

    auto *buttons = new QHBoxLayout;
    auto addButton = [&](const QString &text, const QString &tip) {
        auto *b = new QPushButton(text);
        b->setToolTip(tip);
        buttons->addWidget(b);
        return b;
    };
    m_up = addButton(tr("Up"), tr("Move the selected jobs up"));
    m_down = addButton(tr("Down"), tr("Move the selected jobs down"));
    m_postpone = addButton(tr("Postpone"), tr("Keep the selected waiting jobs from being started until they are un-postponed (the same button)"));
    m_reset = addButton(tr("Reset"), tr("Set the selected finished jobs back to waiting"));
    m_abort = addButton(tr("Abort"), tr("Stop the running job and postpone all waiting jobs"));
    m_remove = addButton(tr("Remove"), tr("Remove the selected jobs (not while running)"));
    m_clear = addButton(tr("Clear finished"), tr("Remove done, failed and aborted jobs"));
    m_openOut = addButton(tr("Show output"), tr("Open the folder of the selected job's output"));
    buttons->addStretch();
    m_start = addButton(tr("Start runner"), QString()); // tooltip: updateButtons
    v->addLayout(buttons);
    m_status = new QLabel;
    m_status->setWordWrap(true);
    v->addWidget(m_status);
    resize(1000, 420);

    QSettings st;
    m_path->setText(st.value(QStringLiteral("jobs/queue"), defaultQueuePath()).toString());

    connect(browse, &QPushButton::clicked, this, [this] {
        const QString f = QFileDialog::getSaveFileName(this, tr("Queue file"), queuePath(), tr("Job queues (*.tdjobs)"),
                                                       nullptr, QFileDialog::DontConfirmOverwrite);
        if (!f.isEmpty())
            setQueuePath(f.endsWith(QLatin1String(".tdjobs")) ? f : f + QStringLiteral(".tdjobs"));
    });
    connect(m_path, &QLineEdit::editingFinished, this, [this] { setQueuePath(m_path->text()); });
    connect(m_up, &QPushButton::clicked, this, [this] { move(-1); });
    connect(m_down, &QPushButton::clicked, this, [this] { move(+1); });
    connect(m_reset, &QPushButton::clicked, this, [this] {
        modifySelected([](QueueJob &j) {
            if (j.state != QLatin1String("running")) {
                // Back to a fresh waiting job: drop the last run's owner and stats.
                j.state = QStringLiteral("waiting");
                j.abortRequested = false;
                j.host.clear();
                j.pid = 0;
                j.started.clear();
                j.heartbeat.clear();
                j.finished.clear();
                j.progress = 0;
                j.frames = 0;
                j.fps = 0;
                j.error.clear();
                j.note.clear();
            }
        });
    });
    connect(m_postpone, &QPushButton::clicked, this, [this] {
        // Un-postpone when every selected job that can be is postponed, else postpone.
        const bool unpostpone = m_postpone->property("unpostpone").toBool();
        modifySelected([unpostpone](QueueJob &j) {
            if (unpostpone && j.state == QLatin1String("postponed"))
                j.state = QStringLiteral("waiting");
            else if (!unpostpone && j.state == QLatin1String("waiting"))
                j.state = QStringLiteral("postponed");
        });
    });
    connect(m_table, &QTableWidget::itemSelectionChanged, this, &JobsWindow::updateButtons);
    connect(m_abort, &QPushButton::clicked, this, [this] {
        QString err;
        if (!JobQueue(queuePath()).abortAll(&err))
            QMessageBox::warning(this, tr("Jobs"), err);
        refresh();
    });
    connect(m_remove, &QPushButton::clicked, this, [this] {
        const QStringList ids = selectedIds();
        JobQueue q(queuePath());
        QString err;
        q.modify([&](QVector<QueueJob> &jobs) {
            const auto before = jobs.size();
            jobs.erase(std::remove_if(jobs.begin(), jobs.end(), [&](const QueueJob &j) {
                return ids.contains(j.id) && j.state != QLatin1String("running");
            }), jobs.end());
            return jobs.size() != before;
        }, &err);
        refresh();
    });
    connect(m_clear, &QPushButton::clicked, this, [this] {
        JobQueue q(queuePath());
        q.modify([](QVector<QueueJob> &jobs) {
            const auto before = jobs.size();
            jobs.erase(std::remove_if(jobs.begin(), jobs.end(), [](const QueueJob &j) { return j.isFinished(); }), jobs.end());
            return jobs.size() != before;
        });
        refresh();
    });
    connect(m_openOut, &QPushButton::clicked, this, [this] {
        const int row = m_table->currentRow();
        if (row < 0)
            return;
        const QString out = m_table->item(row, ColOutput)->text();
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(out).absolutePath()));
    });
    connect(m_start, &QPushButton::clicked, this, &JobsWindow::startRunner);

    m_timer.setInterval(1000);
    connect(&m_timer, &QTimer::timeout, this, [this] {
        // Re-read when the file changed; every 10 s also reset stale jobs.
        const QDateTime mod = QFileInfo(queuePath()).lastModified();
        if (++m_ticks % 10 == 0) {
            JobQueue q(queuePath());
            q.modify([](QVector<QueueJob> &) { return false; });
        }
        if (mod != m_lastModified)
            refresh();
    });
    m_timer.start();
    refresh();
}

QString JobsWindow::queuePath() const
{
    return m_path->text();
}

void JobsWindow::setQueuePath(const QString &path)
{
    m_path->setText(path);
    QSettings().setValue(QStringLiteral("jobs/queue"), path);
    m_lastModified = QDateTime();
    refresh();
}

void JobsWindow::refresh()
{
    JobQueue q(queuePath());
    QVector<QueueJob> jobs;
    QString err;
    m_lastModified = QFileInfo(queuePath()).lastModified();
    if (!q.read(&jobs, &err)) {
        m_status->setText(tr("Cannot read %1: %2").arg(queuePath(), err));
        showTaskbarProgress({});
        return;
    }
    const QStringList selected = selectedIds();
    m_table->setRowCount(jobs.size());
    int waiting = 0, running = 0, postponed = 0;
    QStringList paused; // runner notes (low disk space)
    for (int i = 0; i < jobs.size(); ++i) {
        const QueueJob &j = jobs[i];
        waiting += j.state == QLatin1String("waiting");
        running += j.state == QLatin1String("running");
        postponed += j.state == QLatin1String("postponed");
        auto set = [&](int col, const QString &text, const QString &tip = QString()) {
            auto *item = new QTableWidgetItem(text);
            item->setData(Qt::UserRole, j.id);
            if (!tip.isEmpty())
                item->setToolTip(tip);
            m_table->setItem(i, col, item);
        };
        QString state = j.state;
        if (j.abortRequested)
            state += tr(" (aborting)");
        else if (j.isPaused())
            state = tr("paused");
        if (j.state == QLatin1String("running") && !j.note.isEmpty())
            paused << QStringLiteral("%1: %2").arg(j.name.isEmpty() ? j.id : j.name, j.note);
        set(ColName, j.name.isEmpty() ? j.id : j.name, j.id);
        set(ColState, state, j.error.isEmpty() ? j.note : j.error);
        set(ColProgress, j.state == QLatin1String("waiting") || j.state == QLatin1String("postponed") ? QString() : QStringLiteral("%1 %").arg(j.progress * 100, 0, 'f', 1));
        set(ColFps, j.fps > 0 ? QString::number(j.fps, 'f', 1) : QString());
        set(ColRunner, j.pid ? QStringLiteral("%1:%2").arg(j.host).arg(j.pid) : QString());
        set(ColOutput, j.output);
        set(ColTime, j.isFinished() ? j.finished : j.started);
        if (j.state == QLatin1String("failed"))
            m_table->item(i, ColState)->setForeground(QColor(220, 60, 60));
        else if (j.state == QLatin1String("done"))
            m_table->item(i, ColState)->setForeground(QColor(60, 160, 80));
        else if (j.state == QLatin1String("postponed"))
            m_table->item(i, ColState)->setForeground(m_table->palette().color(QPalette::Disabled, QPalette::Text));
        if (selected.contains(j.id))
            m_table->selectRow(i);
    }
    m_jobStates.clear();
    m_abortRequested.clear();
    for (const QueueJob &j : jobs) {
        m_jobStates.insert(j.id, j.state);
        if (j.abortRequested)
            m_abortRequested.insert(j.id);
    }
    updateButtons();
    showTaskbarProgress(TaskbarProgress::of(jobs));
    m_status->setText(tr("%1 jobs · %2 waiting · %3 running%4 — runner: tape-decode-gui --run-queue \"%5\" [--watch]")
                          .arg(jobs.size()).arg(waiting).arg(running)
                          .arg(postponed ? tr(" · %1 postponed").arg(postponed) : QString(), queuePath())
                      + (paused.isEmpty() ? QString() : QStringLiteral("\n") + paused.join(QLatin1Char('\n'))));
}

void JobsWindow::showTaskbarProgress(const TaskbarProgress &progress)
{
    progress.apply(this);
    emit taskbarProgress(progress);
}

void JobsWindow::updateButtons()
{
    // Enable a button only when it would change something.
    bool anyPostponed = false, anyWaiting = false, anyFinished = false, anyNotRunning = false;
    for (const QString &id : selectedIds()) {
        const QString st = m_jobStates.value(id);
        anyPostponed |= st == QLatin1String("postponed");
        anyWaiting |= st == QLatin1String("waiting");
        anyFinished |= st == QLatin1String("done") || st == QLatin1String("failed") || st == QLatin1String("aborted");
        anyNotRunning |= st != QLatin1String("running");
    }
    // "Un-postpone" when the selection has postponed jobs and no waiting one.
    const bool unpostpone = anyPostponed && !anyWaiting;
    m_postpone->setProperty("unpostpone", unpostpone);
    m_postpone->setText(unpostpone ? tr("Un-postpone") : tr("Postpone"));
    m_postpone->setEnabled(anyPostponed || anyWaiting);
    m_reset->setEnabled(anyFinished);
    m_remove->setEnabled(anyNotRunning);

    // Up/Down only when a selected row has an unselected one above/below it.
    bool canUp = false, canDown = false;
    const int rows = m_table->rowCount();
    auto isSel = [this](int r) { return m_table->selectionModel()->isRowSelected(r, QModelIndex()); };
    for (int r = 0; r < rows; ++r) {
        if (!isSel(r))
            continue;
        canUp |= r > 0 && !isSel(r - 1);
        canDown |= r + 1 < rows && !isSel(r + 1);
    }
    m_up->setEnabled(canUp);
    m_down->setEnabled(canDown);

    // These act on the whole queue, not on the selection.
    bool finishedInQueue = false, waitingInQueue = false, runningInQueue = false, abortable = false;
    for (auto it = m_jobStates.cbegin(); it != m_jobStates.cend(); ++it) {
        const QString &st = it.value();
        const bool running = st == QLatin1String("running"), waiting = st == QLatin1String("waiting");
        finishedInQueue |= st == QLatin1String("done") || st == QLatin1String("failed") || st == QLatin1String("aborted");
        waitingInQueue |= waiting;
        runningInQueue |= running;
        abortable |= waiting || (running && !m_abortRequested.contains(it.key()));
    }
    m_clear->setEnabled(finishedInQueue);
    m_abort->setEnabled(abortable);

    // One job runs at a time, and a runner with nothing to claim exits at once.
    m_start->setEnabled(waitingInQueue && !runningInQueue);
    m_start->setToolTip(runningInQueue ? tr("A runner is already working on this queue; it takes the waiting jobs one after the other")
                        : waitingInQueue
                            ? tr("Start a background process (tape-decode-gui --run-queue) that works through the waiting jobs, one at a time, and exits when none are left")
                            : tr("No waiting jobs to run (postponed jobs are skipped; Reset finished ones to run them again)"));

    const int row = m_table->currentRow();
    const QTableWidgetItem *out = row >= 0 ? m_table->item(row, ColOutput) : nullptr;
    m_openOut->setEnabled(out && !out->text().isEmpty());
}

QStringList JobsWindow::selectedIds() const
{
    QStringList ids;
    for (const QModelIndex &idx : m_table->selectionModel()->selectedRows())
        ids << idx.data(Qt::UserRole).toString();
    return ids;
}

void JobsWindow::modifySelected(const std::function<void(QueueJob &)> &fn)
{
    const QStringList ids = selectedIds();
    JobQueue q(queuePath());
    QString err;
    if (!q.modify([&](QVector<QueueJob> &jobs) {
            for (QueueJob &j : jobs)
                if (ids.contains(j.id))
                    fn(j);
            return true;
        }, &err))
        QMessageBox::warning(this, tr("Jobs"), err);
    refresh();
}

void JobsWindow::move(int delta)
{
    const QStringList ids = selectedIds();
    JobQueue q(queuePath());
    q.modify([&](QVector<QueueJob> &jobs) {
        bool changed = false;
        if (delta < 0) {
            for (int i = 1; i < jobs.size(); ++i)
                if (ids.contains(jobs[i].id) && !ids.contains(jobs[i - 1].id)) {
                    std::swap(jobs[i], jobs[i - 1]);
                    changed = true;
                }
        } else {
            for (int i = jobs.size() - 2; i >= 0; --i)
                if (ids.contains(jobs[i].id) && !ids.contains(jobs[i + 1].id)) {
                    std::swap(jobs[i], jobs[i + 1]);
                    changed = true;
                }
        }
        return changed;
    });
    refresh();
}

void JobsWindow::startRunner()
{
    const QStringList args{QStringLiteral("--run-queue"), queuePath()};
    qint64 pid = 0;
    if (QProcess::startDetached(QCoreApplication::applicationFilePath(), args, QString(), &pid))
        m_status->setText(tr("Started runner pid %1").arg(pid));
    else
        QMessageBox::warning(this, tr("Jobs"), tr("Could not start %1").arg(QCoreApplication::applicationFilePath()));
}
