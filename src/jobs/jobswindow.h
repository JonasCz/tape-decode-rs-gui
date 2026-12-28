// Jobs window: shows a .tdjobs queue file (shared with other processes) and
// manages it: remove/reorder/reset/postpone jobs, abort the queue and process it
// (Start processing: in a worker thread of this process). The window has a
// process of its own, see jobs/jobsinstance.h; closing it stops the processing.
#pragma once

#include <QDateTime>
#include <QHash>
#include <QSet>
#include <QTimer>
#include <QWidget>

#include <atomic>

#include "jobs/jobqueue.h"
#include "jobs/taskbarprogress.h"

class QLabel;
class QPushButton;
class QLineEdit;
class QTableWidget;
class QThread;

class JobsWindow : public QWidget
{
    Q_OBJECT
public:
    explicit JobsWindow(QWidget *parent = nullptr);
    ~JobsWindow() override;
    QString queuePath() const;
    void setQueuePath(const QString &path);
    static QString defaultQueuePath();
    // The queue file chosen last in a Jobs window, or the default one.
    static QString savedQueuePath();
    void refresh();
    // Show it (also when minimized), in front.
    void bringToFront();
    bool isProcessing() const { return m_worker != nullptr; }
    const TaskbarProgress &taskbarProgress() const { return m_taskbar; }

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    void showTaskbarProgress(const TaskbarProgress &progress);
    void startProcessing();
    void processingFinished();
    QStringList selectedIds() const;
    void modifySelected(const std::function<void(QueueJob &)> &fn);
    void move(int delta);
    void updateButtons();

    QLineEdit *m_path;
    QPushButton *m_browse;
    QTableWidget *m_table;
    QLabel *m_status;
    QPushButton *m_up, *m_down, *m_postpone, *m_reset, *m_abort, *m_remove, *m_clear, *m_openOut, *m_start;
    QHash<QString, QString> m_jobStates; // id -> state, as last read
    QSet<QString> m_abortRequested;      // ids of running jobs already asked to stop
    TaskbarProgress m_taskbar;
    QThread *m_worker = nullptr;         // runs the queue; null when not processing
    std::atomic<bool> m_stop{false};     // tells the worker to stop
    QString m_queueError;                // written by the worker, read after it ended
    bool m_closeWhenStopped = false;
    QTimer m_timer;
    QDateTime m_lastModified;
    int m_ticks = 0;
};
