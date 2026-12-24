// Jobs window: shows a .tdjobs queue file (shared with other processes) and
// manages it: remove/reorder/reset/postpone jobs, abort the queue and start the
// background runner process (tape-decode-gui --run-queue).
#pragma once

#include <QDateTime>
#include <QHash>
#include <QSet>
#include <QTimer>
#include <QWidget>

#include "jobs/jobqueue.h"
#include "jobs/taskbarprogress.h"

class QLabel;
class QPushButton;
class QLineEdit;
class QTableWidget;

class JobsWindow : public QWidget
{
    Q_OBJECT
public:
    explicit JobsWindow(QWidget *parent = nullptr);
    QString queuePath() const;
    void setQueuePath(const QString &path);
    static QString defaultQueuePath();
    void refresh();

signals:
    // Sent with every read of the queue, for the taskbar buttons of other windows.
    void taskbarProgress(const TaskbarProgress &progress);

private:
    void showTaskbarProgress(const TaskbarProgress &progress);
    void startRunner();
    QStringList selectedIds() const;
    void modifySelected(const std::function<void(QueueJob &)> &fn);
    void move(int delta);
    void updateButtons();

    QLineEdit *m_path;
    QTableWidget *m_table;
    QLabel *m_status;
    QPushButton *m_up, *m_down, *m_postpone, *m_reset, *m_abort, *m_remove, *m_clear, *m_openOut, *m_start;
    QHash<QString, QString> m_jobStates; // id -> state, as last read
    QSet<QString> m_abortRequested;      // ids of running jobs already asked to stop
    QTimer m_timer;
    QDateTime m_lastModified;
    int m_ticks = 0;
};
