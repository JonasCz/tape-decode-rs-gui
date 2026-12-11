// Export window, "Export…" (plan §4.8, §6 M6/M7): output file, range
// summary, the export options, audio tracks, progress and cancel; "Add to
// Job Queue" appends the export to the .tdjobs queue instead (the only
// queue); the ffmpeg command and log under "Details". The options are the
// SettingsModel's Export Video / Export Audio settings (not shown in the
// settings panel), bound live, so presets and project files carry them and
// Quick Export uses them; the machine-level ones (threads, ffmpeg path,
// low-space pause) are in Preferences. The one-shot "Export…" is quickexport::run().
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
class QFormLayout;
class QLineEdit;
class QLabel;
class QProgressBar;
class QPlainTextEdit;
class QPushButton;
class QToolButton;
class QThread;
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
    ExportRange currentRange() const { return m_ctx.range; }

signals:
    void runningChanged(bool running);
    // "Add to job queue": the main window turns it into a .tdjobs entry.
    void enqueueRequested(ExportRange range, QString outputPath);
    void viewQueueRequested(); // "View Job Queue": show the Jobs window

protected:
    void closeEvent(QCloseEvent *e) override;

private:
    enum class OptionKind { Combo, Check, Line, Spin };
    struct Option
    {
        QString key;
        OptionKind kind;
        QWidget *widget;
        QFormLayout *form; // nullptr: kept but never shown
    };
    // An editor for a settings key (its object name), added to form.
    void addOption(QFormLayout *form, const QString &key, const QString &label, OptionKind kind);
    bool hasOption(const QString &key) const;
    void refresh();
    void browse();
    void start();
    void followTimeline();
    QString suggestOutput(const QString &dir) const;
    QString uniquePath(const QString &path) const;
    void updateEstimate(qint64 currentEstimate, const QString &currentOutput);
    void cancel();
    void finished(const ExportResult &r);
    void setRunning(bool running);
    void bindSettings(SettingsModel *settings);
    void syncOptions();
    bool outputConfirmed(const QString &path) const;
    QVector<bool> trackEnabled() const;

    Context m_ctx;
    QLineEdit *m_output;
    QLabel *m_rangeLabel;
    QLabel *m_estimate;
    QVector<Option> m_options;
    QTreeWidget *m_tracks;
    QLabel *m_noTracks;
    QToolButton *m_detailsToggle;
    QWidget *m_details;
    QPlainTextEdit *m_command;
    QProgressBar *m_progress;
    QLabel *m_status;
    QPlainTextEdit *m_log;
    QPushButton *m_start;
    QPushButton *m_cancel;
    QPushButton *m_queueAdd;
    SettingsModel *m_boundSettings = nullptr;
    QVector<QMetaObject::Connection> m_settingsConnections;
    QString m_confirmedPath; // absolute path the user agreed to overwrite
    bool m_autoOutput = true; // the output name is our suggestion (not typed/browsed)
    QStringList m_jobFileOutputs; // outputs sent to the job queue file (absolute)
    QPointer<Timeline> m_timeline;
    QMetaObject::Connection m_timelineConnection;
    bool m_running = false;
    std::shared_ptr<ExportJob> m_job;
    QPointer<QThread> m_thread;
};
