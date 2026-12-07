#pragma once

#include <QMainWindow>
#include <QPointer>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QTimer>

#include "engine/frame.h"
#include "audio/hifisource.h"
#include "engine/tdcore.h"

class PreviewEngine;
class AudioEngine;
class PlaybackController;
class AudioWaveform;
class QComboBox;
class SettingsModel;
class ExportDialog;
class BackgroundIndexer;
class JobsWindow;
class SettingsPanel;
class QDoubleSpinBox;
class VideoView;
class Timeline;
class QLabel;
class QActionGroup;
class QAction;
class QToolBar;
class QToolButton;
class QMenu;
class QDockWidget;
class QTabWidget;
class WaveformPanel;
class LineScopePanel;
class VectorscopePanel;

struct Project;

struct OpenRequest
{
    QString path;
    td::InputFormat format = td::InputFormat::Flac;
    double rfHz = 40e6;
    QString profile = QStringLiteral("PAL_VHS");
    QByteArray optionsJson = "{}";
    QString sidecar;
    struct HiFi
    {
        QString path;
        HiFiParams params; // format, rate (must be > 0) and options
    };
    QVector<HiFi> hifi;    // optional HiFi RF captures (audio tracks)
};

class MainWindow : public QMainWindow
{
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    bool openCapture(const OpenRequest &request, QString *error = nullptr);
    bool openProject(const QString &path, QString *error = nullptr);
    bool saveProject(const QString &path, QString *error = nullptr);
    // withIndex = false leaves fieldIndex empty (serialising it is slow).
    Project currentProject(bool withIndex = true) const;
    ExportDialog *exportDialog();
    // chooseFile = true: Export (ask for the file, then run it with a progress
    // dialog); false: Queue export (the full export window; scripts use it).
    void showExport(bool chooseFile = true);
    JobsWindow *showJobs();
    QString projectPath() const { return m_projectPath; }
    PreviewEngine *engine() const { return m_engine; }
    AudioEngine *audio() const { return m_audio; }
    PlaybackController *playback() const { return m_playback; }
    bool addAudioTrack(const QString &path, QString *error = nullptr);
    // A HiFi RF capture as an audio track (params.rfHz must be set).
    bool addHiFiTrack(const QString &path, const HiFiParams &params, QString *error = nullptr);
    VideoView *view() const { return m_view; }
    Timeline *timeline() const { return m_timeline; }
    QDockWidget *settingsDock() const { return m_settingsDock; }
    SettingsModel *settings() const { return m_settings; }
    QTabWidget *scopeTabs() const { return m_scopeTabs; }
    // Seek by RF sample and keep the timeline in sync.
    void seekTo(quint64 sample);

    // Open the Open RF capture options for `path` (file chooser already done:
    // menu, drag and drop, click in the empty picture).
    void openDialogFor(const QString &path);

protected:
    void closeEvent(QCloseEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    void buildUi();
    void buildMenus();
    void openDialog();
    void onFrame(const FramePtr &frame, const QImage &image);
    void onNoSignal(quint64 from, quint64 to, bool searching);
    void updateTimeLabel();
    void requestSeek(quint64 sample);
    void updateScopes();
    // Builds the decoder spec for the current settings on a worker thread
    // (td::Spec::create takes ~50 ms) and applies it when done; a rebuild
    // requested meanwhile supersedes the running one (its result is dropped).
    void rebuildSpec();
    void applySpec(const td::SpecPtr &spec, const QByteArray &options);
    void updateRenderer();
    void updateSourceModes(const VideoParams &p);
    void applyPreviewThreads();
    void savePreset();
    void loadPreset();
    void scheduleAutoSave();
    void applyProjectState(const Project &p);
    void onSettingChanged(const QString &key, const QString &consumer);
    void selectProfile(const QString &key);
    void saveUserProfile();
    void updateProfileDefaults();
    void updateExportChoices();
    void addAudioTrackDialog();
    void addHiFiTrackDialog();
    void updatePlayRate();
    void rememberSettings();
    void fillRecentMenu();
    void addRecent(const QString &path);
    void closeCapture();
    // Export (Ctrl+E): the file, then straight to a progress dialog.
    void runExport();
    void setExporting(bool running);
    void seekFrames(int frames);
    void goToTimeDialog();
    void showShortcuts();
    // Enable what needs an open capture.
    void updateSourceState();
    // "<project or capture> — <profile> — Tape Decode GUI".
    void updateWindowTitle();
    QString profileDisplayName() const;
    // A transient status message; `tip` (e.g. the full path) as its tooltip.
    void showStatus(const QString &text, int ms, const QString &tip = QString());
    // An error: a status message, and kept behind the status bar's warning button.
    void reportError(const QString &message);
    void showErrors();
    // The in/out readout under the timeline and the loop range.
    void updateInOut();
    void setFullScreenMode(bool on);
    void saveFrameDialog();
    void copyFrame();

    PreviewEngine *m_engine = nullptr;
    AudioEngine *m_audio = nullptr;
    PlaybackController *m_playback = nullptr;
    AudioWaveform *m_wave = nullptr;
    QAction *m_playAction = nullptr;
    QComboBox *m_modeCombo = nullptr;
    QDoubleSpinBox *m_previewSecs = nullptr;
    QDoubleSpinBox *m_offsetMs = nullptr;
    QLabel *m_playState = nullptr;
    SettingsModel *m_settings = nullptr;
    SettingsPanel *m_settingsPanel = nullptr;
    QComboBox *m_profileCombo = nullptr;
    QTimer m_respecTimer;
    struct SpecJob
    {
        td::SourcePtr source;
        td::SpecPtr spec;
        QString profile;
        QByteArray options;
        QString error;
    };
    QFutureWatcher<SpecJob> m_specWatcher;
    bool m_specPending = false;   // rebuildSpec() called while one was running
    QTimer m_rememberTimer;       // coalesces "settings/last" writes
    QTimer m_scopeTimer;          // limits scope updates during playback
    QElapsedTimer m_scopeClock;
    QFutureWatcher<bool> m_autoSaveWatcher;
    QTimer m_autoSaveTimer;
    QActionGroup *m_sourceGroup = nullptr;
    BackgroundIndexer *m_indexer = nullptr;
    JobsWindow *m_jobs = nullptr;
    QAction *m_indexAction = nullptr;
    ExportDialog *m_exportDialog = nullptr;
    QString m_projectPath;
    bool m_restoring = false;
    VideoView *m_view = nullptr;
    Timeline *m_timeline = nullptr;
    QDockWidget *m_settingsDock = nullptr;
    QDockWidget *m_scopesDock = nullptr;
    QDockWidget *m_timelineDock = nullptr;
    QTabWidget *m_scopeTabs = nullptr;
    WaveformPanel *m_waveform = nullptr;
    LineScopePanel *m_lineScope = nullptr;
    VectorscopePanel *m_vectorscope = nullptr;
    QImage m_image;
    QToolBar *m_transport = nullptr;
    QToolBar *m_timelineBar = nullptr;
    QToolButton *m_timeLabel = nullptr; // the timecode; click: Go to
    QLabel *m_offsetLabel = nullptr;
    QLabel *m_inOutLabel = nullptr;
    QToolButton *m_errorButton = nullptr;
    QStringList m_errors;               // "hh:mm:ss  message", newest first
    QAction *m_saveProfileAction = nullptr;
    QAction *m_deleteProfileAction = nullptr;
    QAction *m_resetSettingsAction = nullptr;
    QAction *m_loopAction = nullptr;
    QAction *m_fullScreenAction = nullptr;
    QAction *m_exitFullScreenAction = nullptr;
    QList<QAction *> m_frameActions;    // disabled without a decoded frame
    QByteArray m_preFullScreenState;
    QRect m_preFullScreenRect;
    bool m_preFullScreenMaximized = false;
    QLabel *m_frameLabel = nullptr;
    QLabel *m_infoLabel = nullptr;
    QLabel *m_bufferLabel = nullptr;
    QTimer m_seekTimer;
    quint64 m_pendingSeek = 0;
    bool m_seekPending = false;
    OpenRequest m_open;
    FramePtr m_frame;
    QString m_profileKey;           // selected entry of the profile list (built-in or user)
    QVector<qint64> m_playFrameTimes; // ms of recent frames shown while playing
    QElapsedTimer m_playClock;
    QString m_playText;
    QString m_pendingSidecar, m_pendingHiFi; // dropped with an RF capture
    QMenu *m_recentMenu = nullptr;
    QList<QAction *> m_sourceActions;  // disabled without a capture
    QList<QWidget *> m_sourceWidgets;
};
