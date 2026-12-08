// Jobs window: shows a .tdjobs queue file (shared with other processes) and
// manages it: add/remove/reorder/reset/abort/postpone jobs and start background
// runner processes (tape-decode-gui --run-queue).
#pragma once

#include <QDateTime>
#include <QHash>
#include <QTimer>
#include <QWidget>

#include "jobs/jobqueue.h"

class QLabel;
class QPushButton;
class QLineEdit;
class QSpinBox;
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

private:
    void startWorkers();
    QStringList selectedIds() const;
    void modifySelected(const std::function<void(QueueJob &)> &fn);
    void move(int delta);
    void updatePostponeButton();

    QLineEdit *m_path;
    QTableWidget *m_table;
    QLabel *m_status;
    QSpinBox *m_workers;
    QPushButton *m_postpone;
    QHash<QString, QString> m_jobStates; // id -> state, as last read
    QTimer m_timer;
    QDateTime m_lastModified;
    int m_ticks = 0;
};
