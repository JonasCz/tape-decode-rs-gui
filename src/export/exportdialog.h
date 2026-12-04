// Export window, "Queue export…" (plan §4.8, §6 M6/M7): output file, range
// summary, the key export options, audio tracks, an in-window export queue,
// progress and cancel; the ffmpeg command and log under "Details". The options
// shown here are bound live to the SettingsModel keys (export_profile,
// export_hwaccel, audio_profile, export_luma_only, export_chapters), so presets
// and project files carry them; the rest are in the settings panel ("More
// export settings…"). The one-shot "Export…" is quickexport::run().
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
class QCheckBox;
class QComboBox;
class QLineEdit;
class QLabel;
class QProgressBar;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;
class QToolButton;
class QTreeWidget;
class ExportJob;
class Timeline;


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
    // confirmed: the user already agreed to overwrite this exact path (e.g. in
    // a save-file chooser), so the export does not ask again.
    // Not confirmed: a suggestion (the window may rename it to follow the
    // range and to avoid collisions until the user edits it).
    void setOutputPath(const QString &path, bool confirmed = false);
    // Queue export: adds the current range/output/options; false if refused.
    bool addToQueue();
    int queueSize() const { return m_queue.size(); }
    ExportRange queueRange(int i) const { return m_queue.value(i).range; }
    QString queueOutput(int i) const { return m_queue.value(i).output; }
    QString queueState(int i) const { return m_queue.value(i).state; }
    ExportRange currentRange() const { return m_ctx.range; }

signals:
    void runningChanged(bool running);
    // "Add to job queue": the main window turns it into a .tdjobs entry.
    void enqueueRequested(ExportRange range, QString outputPath);
    // "More export settings…": reveal the Export group of the settings panel.
    void moreSettingsRequested();

protected:
    void closeEvent(QCloseEvent *e) override;

private:
    struct QueueItem
    {
        ExportRange range;
        QString output;
        QString state; // queued / running / done / failed / cancelled
        bool confirmed = false; // overwrite already confirmed for `output`
        ExportSettings settings; // prepared when added (options + tracks of that moment)
        QStringList command;
    };
    void refresh();
    void browse();
    void start();
    void followTimeline();
    QString suggestOutput(const QString &dir) const;
    QString uniquePath(const QString &path) const;
    int queueIndexOf(const QString &path) const;
    void updateEstimate(qint64 currentEstimate, const QString &currentOutput);
    bool confirmQueueSpace();
    void runNext();
    void cancel();
    void finished(const ExportResult &r);
    void updateQueueTable();
    void setRunning(bool running);
    void bindSettings(SettingsModel *settings);
    void syncOptions();
    bool outputConfirmed(const QString &path) const;
    QVector<bool> trackEnabled() const;

    Context m_ctx;
    QLineEdit *m_output;
    QLabel *m_rangeLabel;
    QLabel *m_estimate;
    QComboBox *m_profile;
    QComboBox *m_hwaccel;
    QComboBox *m_audioProfile;
    QCheckBox *m_lumaOnly;
    QCheckBox *m_chapters;
    QTreeWidget *m_tracks;
    QLabel *m_noTracks;
    QToolButton *m_detailsToggle;
    QWidget *m_details;
    QPlainTextEdit *m_command;
    QLabel *m_queueLabel;
    QTableWidget *m_queueTable;
    QProgressBar *m_progress;
    QLabel *m_status;
    QPlainTextEdit *m_log;
    QPushButton *m_start;
    QPushButton *m_cancel;
    QPushButton *m_queueAdd;
    QPushButton *m_addToQueue;
    SettingsModel *m_boundSettings = nullptr;
    QVector<QMetaObject::Connection> m_settingsConnections;
    QString m_confirmedPath; // absolute path the user agreed to overwrite
    bool m_autoOutput = true; // the output name is our suggestion (not typed/browsed)
    QStringList m_jobFileOutputs; // outputs sent to the job queue file (absolute)
    QPointer<Timeline> m_timeline;
    QMetaObject::Connection m_timelineConnection;
    QVector<QueueItem> m_queue;
    int m_current = -1;
    bool m_running = false;
    std::shared_ptr<ExportJob> m_job;
};
