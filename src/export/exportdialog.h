// Export window (plan §4.8, §6 M6/M7): output file, range summary, audio
// tracks, ffmpeg command preview, a batch queue, progress and cancel. All
// export options themselves live in the settings panel (groups "Export" and
// "Audio"), so presets and project files carry them.
#pragma once

#include <QDialog>
#include <QJsonObject>
#include <QPointer>
#include <QVector>

#include <atomic>
#include <memory>

#include "audio/audioengine.h"
#include "engine/tdcore.h"
#include "export/exportjob.h"
#include "export/exportplan.h"

class SettingsModel;
class QLineEdit;
class QLabel;
class QProgressBar;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;
class QTreeWidget;
class ExportJob;


class ExportDialog : public QDialog
{
    Q_OBJECT
public:
    using Context = ExportContext;

    explicit ExportDialog(QWidget *parent = nullptr);
    ~ExportDialog() override;
    void setContext(const Context &ctx);
    bool isRunning() const { return m_running; }
    QString outputPath() const;
    void setOutputPath(const QString &path);

signals:
    void runningChanged(bool running);
    // "Add to job queue": the main window turns it into a .tdjobs entry.
    void enqueueRequested(ExportRange range, QString outputPath);

protected:
    void closeEvent(QCloseEvent *e) override;

private:
    struct QueueItem
    {
        ExportRange range;
        QString output;
        QString state; // queued / running / done / failed / cancelled
    };
    void refresh();
    void browse();
    void addToQueue();
    void start();
    void runNext();
    void cancel();
    void finished(const ExportResult &r);
    void updateQueueTable();
    QVector<bool> trackEnabled() const;

    Context m_ctx;
    QLineEdit *m_output;
    QLabel *m_rangeLabel;
    QLabel *m_profileLabel;
    QTreeWidget *m_tracks;
    QPlainTextEdit *m_command;
    QTableWidget *m_queueTable;
    QProgressBar *m_progress;
    QLabel *m_status;
    QPlainTextEdit *m_log;
    QPushButton *m_start;
    QPushButton *m_cancel;
    QPushButton *m_queueAdd;
    QVector<QueueItem> m_queue;
    int m_current = -1;
    bool m_running = false;
    std::shared_ptr<ExportJob> m_job;
};
