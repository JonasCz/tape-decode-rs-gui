#pragma once

#include <QMainWindow>
#include <QPointer>
#include <QElapsedTimer>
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
    Project currentProject() const;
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

private:
    void buildUi();
    void buildMenus();
    void openDialog();
    void onFrame(const FramePtr &frame, const QImage &image);
    void onNoSignal(quint64 from, quint64 to, bool searching);
    void updateTimeLabel();
    void requestSeek(quint64 sample);
    void updateScopes();
    void rebuildSpec();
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
    QLabel *m_timeLabel = nullptr;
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
    QLabel *m_timelineHint = nullptr;
};
