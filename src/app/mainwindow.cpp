#include "app/mainwindow.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QDockWidget>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QMenuBar>
#include <QMessageBox>
#include <QSettings>
#include <QStatusBar>
#include <QStyle>
#include <QTabWidget>
#include <QToolBar>
#include <QVBoxLayout>

#include "app/opendialog.h"
#include "app/audiotracksdialog.h"
#include <QStandardPaths>
#include <QDir>
#include <QThread>
#include "app/project.h"
#include "export/exportdialog.h"
#include "jobs/jobqueue.h"
#include "jobs/jobspec.h"
#include "jobs/jobswindow.h"
#include "audio/audioengine.h"
#include "engine/playback.h"
#include "engine/indexer.h"
#include "engine/chromarenderer.h"
#include "settings/stageoptions.h"
#include "settings/settingsmodel.h"
#include "settings/settingspanel.h"
#include <QFile>
#include <QJsonDocument>
#include "widgets/audiowaveform.h"
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QToolButton>
#include "engine/previewengine.h"
#include "widgets/scopes.h"
#include "widgets/timeline.h"
#include "widgets/videoview.h"
#include "widgets/icons.h"
#include "export/ffmpegargs.h"
#include "export/exportplan.h"
#include <QInputDialog>
#include "app/profiles.h"
#include <QCompleter>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QJsonObject>

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent)
{
    setWindowTitle(QStringLiteral("Tape Decode GUI"));
    m_engine = new PreviewEngine(this);
    m_audio = new AudioEngine(this);
    m_playback = new PlaybackController(m_engine, m_audio, this);
    m_indexer = new BackgroundIndexer(m_engine->index(), this);
    buildUi();
    buildMenus();
    applyPreviewThreads();

    m_seekTimer.setSingleShot(true);
    m_seekTimer.setInterval(40);
    connect(&m_seekTimer, &QTimer::timeout, this, [this] {
        if (m_seekPending) {
            m_seekPending = false;
            m_engine->seek(m_pendingSeek);
            m_audio->prefetch(m_pendingSeek);
        }
    });

    connect(m_engine, &PreviewEngine::frameChanged, this, &MainWindow::onFrame);
    connect(m_engine, &PreviewEngine::noSignal, this, &MainWindow::onNoSignal);
    connect(m_engine, &PreviewEngine::busyChanged, m_view, &VideoView::setBusy);
    connect(m_engine, &PreviewEngine::errorOccurred, this,
            [this](const QString &msg) { statusBar()->showMessage(tr("Decode error: %1").arg(msg), 10000); });
    connect(m_engine, &PreviewEngine::bufferChanged, this, [this](int ahead) {
        m_bufferLabel->setText(tr("buffered %1 · %2 fps").arg(ahead).arg(m_engine->framesPerSecond(), 0, 'f', 1));
    });
    connect(m_timeline, &Timeline::seekRequested, this, &MainWindow::requestSeek);

    m_autoSaveTimer.setSingleShot(true);
    m_autoSaveTimer.setInterval(2000);
    connect(&m_autoSaveTimer, &QTimer::timeout, this, [this] {
        if (!m_projectPath.isEmpty() && m_engine->source())
            saveProject(m_projectPath);
    });
    connect(m_settings, &SettingsModel::valueChanged, this, &MainWindow::scheduleAutoSave);
    connect(m_timeline, &Timeline::inOutChanged, this, &MainWindow::scheduleAutoSave);
    connect(m_timeline, &Timeline::markersChanged, this, &MainWindow::scheduleAutoSave);
    connect(m_audio, &AudioEngine::tracksChanged, this, &MainWindow::scheduleAutoSave);
    auto *indexSave = new QTimer(this);
    indexSave->setInterval(15000);
    connect(indexSave, &QTimer::timeout, this, &MainWindow::scheduleAutoSave);
    indexSave->start();

    setAcceptDrops(true);
    connect(m_view, &VideoView::emptyClicked, this, &MainWindow::openDialog);
    connect(m_timeline, &Timeline::markersChanged, this, &MainWindow::updateExportChoices);

    QSettings s;
    // Remember everything: the last tape profile and settings, the scope tab.
    m_scopeTabs->setCurrentIndex(s.value(QStringLiteral("view/scopeTab"), 0).toInt());
    connect(m_scopeTabs, &QTabWidget::currentChanged, this, [](int i) { QSettings().setValue(QStringLiteral("view/scopeTab"), i); });
    m_restoring = true;
    m_settings->setValues(QJsonDocument::fromJson(s.value(QStringLiteral("settings/last")).toByteArray()).object());
    m_restoring = false;
    m_profileKey = s.value(QStringLiteral("profile/last"), s.value(QStringLiteral("open/profile"), QStringLiteral("PAL_VHS"))).toString();
    profiles::UserProfile up;
    m_open.profile = profiles::findUserProfile(m_profileKey, &up) ? up.base : m_profileKey;
    profiles::selectKey(m_profileCombo, m_profileKey);
    updateProfileDefaults();
    updateExportChoices();
    connect(m_settings, &SettingsModel::valueChanged, this, [this](const QString &key) {
        rememberSettings();
        if (key == QLatin1String("export_profile"))
            updateExportChoices();
    });
    if (!restoreState(s.value(QStringLiteral("window/state")).toByteArray())) {
        resize(1500, 950);
        resizeDocks({m_settingsDock, m_scopesDock}, {320, 360}, Qt::Horizontal);
    }
}

MainWindow::~MainWindow() = default;

void MainWindow::closeEvent(QCloseEvent *event)
{
    QSettings s;
    s.setValue(QStringLiteral("window/state"), saveState());
    if (!m_projectPath.isEmpty() && m_engine->source())
        saveProject(m_projectPath);
    m_playback->stop();
    m_indexer->stop();
    QMainWindow::closeEvent(event);
}

void MainWindow::buildUi()
{
    m_view = new VideoView;
    setCentralWidget(m_view);

    m_settingsDock = new QDockWidget(tr("Settings"), this);
    m_settingsDock->setObjectName(QStringLiteral("settingsDock"));
    m_settings = new SettingsModel(this);
    m_settings->loadBuiltinSchemas();
    m_settingsPanel = new SettingsPanel(m_settings);
    auto *profileRow = new QWidget;
    auto *pv = new QVBoxLayout(profileRow);
    pv->setContentsMargins(0, 0, 0, 0);
    pv->setSpacing(2);
    pv->addWidget(new QLabel(tr("Tape profile:")));
    auto *pr = new QHBoxLayout;
    pr->setContentsMargins(0, 0, 0, 0);
    m_profileCombo = new QComboBox;
    profiles::setupCombo(m_profileCombo);
    pr->addWidget(m_profileCombo, 1);
    auto *profileMenuButton = new QToolButton;
    profileMenuButton->setText(tr("⋯"));
    profileMenuButton->setToolTip(tr("Save the current settings as a user profile, reset to the profile defaults"));
    profileMenuButton->setPopupMode(QToolButton::InstantPopup);
    auto *profileMenu = new QMenu(profileMenuButton);
    profileMenu->addAction(tr("Save current settings as user profile…"), this, &MainWindow::saveUserProfile);
    QAction *deleteUser = profileMenu->addAction(tr("Delete this user profile"), this, [this] {
        profiles::UserProfile up;
        if (!profiles::findUserProfile(m_profileKey, &up))
            return;
        if (QMessageBox::question(this, tr("Delete user profile"), tr("Delete the user profile “%1”?").arg(up.name)) != QMessageBox::Yes)
            return;
        QFile::remove(up.path);
        m_profileKey = up.base;
        profiles::refillCombo(m_profileCombo);
        profiles::selectKey(m_profileCombo, m_profileKey);
        QSettings().setValue(QStringLiteral("profile/last"), m_profileKey);
    });
    connect(profileMenu, &QMenu::aboutToShow, this, [this, deleteUser] { deleteUser->setEnabled(profiles::isUserKey(m_profileKey)); });
    profileMenu->addSeparator();
    profileMenu->addAction(tr("Reset all settings to the profile defaults"), this, [this] { m_settings->resetAll(); });
    profileMenuButton->setMenu(profileMenu);
    pr->addWidget(profileMenuButton);
    pv->addLayout(pr);
    m_settingsPanel->setHeader(profileRow);
    m_settingsDock->setWidget(m_settingsPanel);
    connect(m_profileCombo, &QComboBox::activated, this, [this] { selectProfile(profiles::currentKey(m_profileCombo)); });
    connect(m_profileCombo->lineEdit(), &QLineEdit::returnPressed, this, [this] { selectProfile(profiles::currentKey(m_profileCombo)); });
    auto *revert = new QAction(m_profileCombo->lineEdit());
    revert->setShortcut(Qt::Key_Escape);
    revert->setShortcutContext(Qt::WidgetShortcut);
    m_profileCombo->lineEdit()->addAction(revert);
    connect(revert, &QAction::triggered, this, [this] { profiles::selectKey(m_profileCombo, m_profileKey); });
    connect(m_profileCombo->lineEdit(), &QLineEdit::editingFinished, this, [this] {
        if (profiles::currentKey(m_profileCombo) != m_profileKey && !m_profileCombo->lineEdit()->hasFocus())
            selectProfile(profiles::currentKey(m_profileCombo)); // reverts unless it names a profile
    });
    connect(m_profileCombo->completer(), qOverload<const QString &>(&QCompleter::activated), this,
            [this](const QString &text) {
                const int i = m_profileCombo->findText(text);
                if (i >= 0)
                    m_profileCombo->setCurrentIndex(i);
                selectProfile(profiles::currentKey(m_profileCombo));
            });
    connect(m_settings, &SettingsModel::valueChanged, this, &MainWindow::onSettingChanged);
    m_respecTimer.setSingleShot(true);
    m_respecTimer.setInterval(350);
    connect(&m_respecTimer, &QTimer::timeout, this, &MainWindow::rebuildSpec);
    addDockWidget(Qt::LeftDockWidgetArea, m_settingsDock);

    m_scopesDock = new QDockWidget(tr("Scopes"), this);
    m_scopesDock->setObjectName(QStringLiteral("scopesDock"));
    m_scopeTabs = new QTabWidget;
    m_waveform = new WaveformPanel;
    m_lineScope = new LineScopePanel;
    m_vectorscope = new VectorscopePanel;
    m_scopeTabs->addTab(m_waveform, tr("Waveform"));
    m_scopeTabs->addTab(m_lineScope, tr("Line scope"));
    m_scopeTabs->addTab(m_vectorscope, tr("Vectorscope"));
    // A margin above the tabs: on macOS the centred tab bar otherwise runs
    // into the dock's title bar buttons.
    auto *scopesBox = new QWidget;
    auto *sl = new QVBoxLayout(scopesBox);
    sl->setContentsMargins(2, 8, 2, 2);
    sl->addWidget(m_scopeTabs);
    m_scopesDock->setWidget(scopesBox);
    connect(m_view, &VideoView::frameLineClicked, this, [this](int line) {
        m_lineScope->setLine(line);
        m_scopeTabs->setCurrentWidget(m_lineScope);
    });
    connect(m_scopeTabs, &QTabWidget::currentChanged, this, [this] { updateScopes(); });
    addDockWidget(Qt::RightDockWidgetArea, m_scopesDock);

    m_timelineDock = new QDockWidget(tr("Timeline"), this);
    m_timelineDock->setObjectName(QStringLiteral("timelineDock"));
    auto *tl = new QWidget;
    auto *tlLayout = new QVBoxLayout(tl);
    tlLayout->setContentsMargins(4, 2, 4, 4);
    m_wave = new AudioWaveform(m_audio);
    m_wave->setMinimumHeight(48);
    m_wave->setMaximumHeight(110);
    tlLayout->addWidget(m_wave);
    m_timeline = new Timeline;
    m_timeline->setIndex(m_engine->index());
    tlLayout->addWidget(m_timeline, 1);
    // In/out/marker buttons under the timeline (the actions are created in buildMenus()).
    m_timelineBar = new QToolBar;
    m_timelineBar->setIconSize(QSize(16, 16));
    m_timelineBar->setToolButtonStyle(Qt::ToolButtonIconOnly);
    m_timelineBar->setStyleSheet(QStringLiteral("QToolBar { border: 0; padding: 0; }"));
    tlLayout->addWidget(m_timelineBar);
    connect(m_wave, &AudioWaveform::seekRequested, this, &MainWindow::seekTo);
    connect(m_wave, &AudioWaveform::addTrackRequested, this, [this](const QPoint &at) {
        QMenu menu(this);
        menu.addAction(tr("Add sidecar audio file (WAV/FLAC)…"), this, &MainWindow::addAudioTrackDialog);
        menu.addAction(tr("Add HiFi RF capture…"), this, &MainWindow::addHiFiTrackDialog);
        menu.exec(at);
    });
    m_timelineDock->setWidget(tl);
    addDockWidget(Qt::BottomDockWidgetArea, m_timelineDock);

    m_transport = addToolBar(tr("Transport"));
    m_transport->setObjectName(QStringLiteral("transport"));
    m_timeLabel = new QLabel(QStringLiteral("--:--:--.---"));
    m_timeLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    QFont mono = m_timeLabel->font();
    mono.setFamily(QStringLiteral("monospace"));
    mono.setStyleHint(QFont::Monospace);
    m_timeLabel->setFont(mono);
    m_frameLabel = new QLabel;
    m_frameLabel->setFont(mono);
    m_infoLabel = new QLabel;
    m_bufferLabel = new QLabel;
    m_infoLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    statusBar()->addPermanentWidget(m_infoLabel);
    statusBar()->addPermanentWidget(m_bufferLabel);
}

void MainWindow::buildMenus()
{
    QMenu *file = menuBar()->addMenu(tr("&File"));
    QAction *open = file->addAction(tr("&Open RF capture…"), this, &MainWindow::openDialog);
    open->setShortcut(QKeySequence::Open);
    file->addAction(tr("Open &project…"), this, [this] {
        QSettings st;
        const QString dir = m_projectPath.isEmpty() ? st.value(QStringLiteral("project/dir"), st.value(QStringLiteral("open/dir"))).toString()
                                                    : QFileInfo(m_projectPath).absolutePath();
        const QString f = QFileDialog::getOpenFileName(this, tr("Open project"), dir, tr("Tape Decode projects (*.tdproj)"));
        if (!f.isEmpty())
            st.setValue(QStringLiteral("project/dir"), QFileInfo(f).absolutePath());
        QString err;
        if (!f.isEmpty() && !openProject(f, &err))
            QMessageBox::critical(this, tr("Open project"), err);
    });
    QAction *saveAs = file->addAction(tr("Save project &as…"), this, [this] {
        const QString f = QFileDialog::getSaveFileName(this, tr("Save project"), m_projectPath, tr("Tape Decode projects (*.tdproj)"));
        QString err;
        if (!f.isEmpty()) {
            if (saveProject(f, &err))
                m_projectPath = f;
            else
                QMessageBox::critical(this, tr("Save project"), err);
        }
    });
    saveAs->setShortcut(QKeySequence::SaveAs);
    file->addSeparator();
    QAction *exportAct = file->addAction(tr("&Export…"), this, [this] { showExport(true); });
    exportAct->setShortcut(Qt::CTRL | Qt::Key_E);
    QAction *jobsAct = file->addAction(tr("&Jobs…"), this, [this] { showJobs(); });
    jobsAct->setShortcut(Qt::CTRL | Qt::Key_J);
    file->addSeparator();
    file->addAction(tr("Add &audio track…"), this, &MainWindow::addAudioTrackDialog);
    file->addAction(tr("Add &HiFi RF track…"), this, &MainWindow::addHiFiTrackDialog);
    file->addAction(tr("Audio &tracks…"), this, [this] {
        AudioTracksDialog d(m_audio, this);
        d.exec();
        if (m_audio->monitorTrack() >= 0)
            m_offsetMs->setValue(m_audio->tracks()[m_audio->monitorTrack()].offsetSeconds * 1000);
        m_wave->update();
    });
    file->addSeparator();
    QAction *quit = file->addAction(tr("&Quit"), qApp, &QApplication::closeAllWindows);
    quit->setShortcut(QKeySequence::Quit);

    auto *style = QApplication::style();
    auto addT = [this](QAction *a) { m_transport->addAction(a); return a; };
    QAction *home = new QAction(style->standardIcon(QStyle::SP_MediaSkipBackward), tr("Go to start"), this);
    home->setShortcut(Qt::Key_Home);
    connect(home, &QAction::triggered, this, [this] { seekTo(m_timeline->hasIn() ? m_timeline->inPoint() : 0); });
    QAction *back = new QAction(style->standardIcon(QStyle::SP_MediaSeekBackward), tr("Previous frame"), this);
    back->setShortcut(Qt::Key_Left);
    connect(back, &QAction::triggered, m_engine, &PreviewEngine::stepBack);
    QAction *fwd = new QAction(style->standardIcon(QStyle::SP_MediaSeekForward), tr("Next frame"), this);
    fwd->setShortcut(Qt::Key_Right);
    connect(fwd, &QAction::triggered, m_engine, &PreviewEngine::stepForward);
    QAction *back1s = new QAction(tr("Back 1 s"), this);
    back1s->setShortcut(Qt::SHIFT | Qt::Key_Left);
    connect(back1s, &QAction::triggered, this, [this] {
        const quint64 s = quint64(m_open.rfHz);
        const quint64 p = m_timeline->playhead();
        seekTo(p > s ? p - s : 0);
    });
    QAction *fwd1s = new QAction(tr("Forward 1 s"), this);
    fwd1s->setShortcut(Qt::SHIFT | Qt::Key_Right);
    connect(fwd1s, &QAction::triggered, this, [this] { seekTo(m_timeline->playhead() + quint64(m_open.rfHz)); });
    QAction *end = new QAction(style->standardIcon(QStyle::SP_MediaSkipForward), tr("Go to end"), this);
    end->setShortcut(Qt::Key_End);
    connect(end, &QAction::triggered, this, [this] {
        seekTo(m_timeline->hasOut() ? m_timeline->outPoint() : (m_timeline->length() ? m_timeline->length() - 1 : 0));
    });
    m_playAction = new QAction(style->standardIcon(QStyle::SP_MediaPlay), tr("Play / stop"), this);
    m_playAction->setShortcut(Qt::Key_Space);
    connect(m_playAction, &QAction::triggered, this, [this] {
        m_playback->setMode(PlaybackController::Mode(m_modeCombo->currentIndex()));
        m_playback->toggle();
    });
    QAction *preview = new QAction(tr("Preview"), this);
    preview->setToolTip(tr("Buffer adaptively, then play the given number of seconds in real time with audio"));
    preview->setShortcut(Qt::Key_P);
    connect(preview, &QAction::triggered, this, [this] {
        if (m_playback->state() != PlaybackController::State::Stopped)
            m_playback->stop();
        m_playback->setMode(PlaybackController::Mode::SlowMotion);
        m_playback->previewSeconds(m_previewSecs->value());
    });
    addT(home);
    addT(back);
    addT(m_playAction);
    addT(fwd);
    addT(end);
    addAction(back1s);
    addAction(fwd1s);
    m_transport->addSeparator();
    auto tip = [](QAction *a, const QString &text) {
        a->setToolTip(QStringLiteral("%1 (%2)").arg(text, a->shortcut().toString(QKeySequence::NativeText)));
    };
    QAction *setIn = new QAction(icons::inPoint(), tr("Set in"), this);
    setIn->setShortcut(Qt::Key_I);
    tip(setIn, tr("Set the in point at the current frame"));
    connect(setIn, &QAction::triggered, this, [this] {
        m_timeline->setInPoint(m_frame ? m_frame->begin : m_timeline->playhead());
    });
    QAction *setOut = new QAction(icons::outPoint(), tr("Set out"), this);
    setOut->setShortcut(Qt::Key_O);
    tip(setOut, tr("Set the out point at the end of the current frame"));
    connect(setOut, &QAction::triggered, this, [this] {
        m_timeline->setOutPoint(m_frame ? m_frame->end : m_timeline->playhead());
    });
    QAction *clearIo = new QAction(icons::clearInOut(), tr("Clear in/out"), this);
    clearIo->setShortcut(Qt::ALT | Qt::Key_X);
    tip(clearIo, tr("Clear the in and out points"));
    connect(clearIo, &QAction::triggered, m_timeline, &Timeline::clearInOut);
    QAction *removeMarker = new QAction(icons::removeMarker(), tr("Remove nearest marker"), this);
    removeMarker->setShortcut(Qt::SHIFT | Qt::Key_M);
    tip(removeMarker, tr("Remove the marker nearest to the playhead"));
    connect(removeMarker, &QAction::triggered, this, [this] { m_timeline->removeMarkerNear(m_timeline->playhead()); });
    addAction(removeMarker);
    QAction *marker = new QAction(icons::addMarker(), tr("Add marker"), this);
    marker->setShortcut(Qt::Key_M);
    tip(marker, tr("Add a marker at the current frame (exported as a chapter)"));
    connect(marker, &QAction::triggered, this, [this] { m_timeline->addMarker(m_frame ? m_frame->begin : m_timeline->playhead()); });
    QAction *prevMarker = new QAction(icons::previousMarker(), tr("Previous marker"), this);
    prevMarker->setShortcut(Qt::CTRL | Qt::Key_Left);
    tip(prevMarker, tr("Go to the previous marker"));
    connect(prevMarker, &QAction::triggered, this, [this] {
        quint64 m;
        if (m_timeline->previousMarker(m_frame ? m_frame->begin : m_timeline->playhead(), &m))
            seekTo(m);
    });
    QAction *nextMarker = new QAction(icons::nextMarker(), tr("Next marker"), this);
    nextMarker->setShortcut(Qt::CTRL | Qt::Key_Right);
    tip(nextMarker, tr("Go to the next marker"));
    connect(nextMarker, &QAction::triggered, this, [this] {
        quint64 m;
        if (m_timeline->nextMarker(m_frame ? m_frame->begin : m_timeline->playhead(), &m))
            seekTo(m);
    });
    addT(setIn);
    addT(setOut);
    addT(marker);
    addAction(clearIo);
    addAction(prevMarker);
    addAction(nextMarker);
    m_timelineBar->addAction(setIn);
    m_timelineBar->addAction(setOut);
    m_timelineBar->addAction(clearIo);
    m_timelineBar->addSeparator();
    m_timelineBar->addAction(prevMarker);
    m_timelineBar->addAction(marker);
    m_timelineBar->addAction(removeMarker);
    m_timelineBar->addAction(nextMarker);
    m_timelineBar->addSeparator();
    auto *tlHint = new QLabel(tr("Right-click the timeline for more · wheel: zoom · shift+wheel / middle drag: pan"));
    tlHint->setStyleSheet(QStringLiteral("color: gray"));
    m_timelineBar->addWidget(tlHint);
    connect(m_timeline, &Timeline::setInRequested, m_timeline, &Timeline::setInPoint);
    connect(m_timeline, &Timeline::setOutRequested, m_timeline, &Timeline::setOutPoint);
    connect(m_timeline, &Timeline::addMarkerRequested, m_timeline, &Timeline::addMarker);
    m_transport->addSeparator();
    m_modeCombo = new QComboBox;
    m_modeCombo->addItems({tr("Slow motion"), tr("Drop frames"), tr("Buffer then play")});
    m_modeCombo->setToolTip(tr("What Play does when decoding is slower than real time"));
    m_modeCombo->setCurrentIndex(std::clamp(QSettings().value(QStringLiteral("playback/mode"), 0).toInt(), 0, 2));
    connect(m_modeCombo, &QComboBox::currentIndexChanged, this,
            [](int i) { QSettings().setValue(QStringLiteral("playback/mode"), i); });
    m_transport->addWidget(m_modeCombo);
    m_transport->addAction(preview);
    m_previewSecs = new QDoubleSpinBox;
    m_previewSecs->setRange(1, 30);
    m_previewSecs->setValue(QSettings().value(QStringLiteral("playback/previewSeconds"), 5.0).toDouble());
    m_previewSecs->setSuffix(tr(" s"));
    m_previewSecs->setToolTip(tr("Seconds played by Preview"));
    connect(m_previewSecs, &QDoubleSpinBox::valueChanged, this,
            [](double v) { QSettings().setValue(QStringLiteral("playback/previewSeconds"), v); });
    m_transport->addWidget(m_previewSecs);
    m_playState = new QLabel;
    m_playState->setMinimumWidth(170);
    m_transport->addWidget(m_playState);
    m_transport->addSeparator();
    m_transport->addWidget(new QLabel(tr("A/V offset ")));
    m_offsetMs = new QDoubleSpinBox;
    m_offsetMs->setRange(-2000, 2000);
    m_offsetMs->setDecimals(1);
    m_offsetMs->setSingleStep(1);
    m_offsetMs->setSuffix(tr(" ms"));
    m_offsetMs->setToolTip(tr("Manual audio nudge: positive = audio starts later in the sidecar file"));
    m_transport->addWidget(m_offsetMs);
    connect(m_offsetMs, &QDoubleSpinBox::valueChanged, this, [this](double ms) {
        const int t = m_audio->monitorTrack();
        if (t >= 0)
            m_audio->setOffset(t, ms / 1000.0);
    });
    m_transport->addSeparator();
    m_transport->addWidget(m_timeLabel);
    m_transport->addSeparator();
    m_transport->addWidget(m_frameLabel);

    QMenu *settingsMenu = menuBar()->addMenu(tr("&Settings"));
    settingsMenu->addAction(tr("Save as &user profile…"), this, &MainWindow::saveUserProfile);
    settingsMenu->addSeparator();
    settingsMenu->addAction(tr("&Save preset…"), this, &MainWindow::savePreset);
    settingsMenu->addAction(tr("&Load preset…"), this, &MainWindow::loadPreset);
    settingsMenu->addAction(tr("&Reset to profile defaults"), m_settings, &SettingsModel::resetAll);

    QMenu *playback = menuBar()->addMenu(tr("&Playback"));
    playback->addActions({m_playAction, preview});
    playback->addSeparator();
    playback->addActions({home, back, fwd, end, back1s, fwd1s});

    connect(m_playback, &PlaybackController::stateChanged, this, [this](PlaybackController::State st) {
        m_playAction->setIcon(QApplication::style()->standardIcon(st == PlaybackController::State::Stopped ? QStyle::SP_MediaPlay : QStyle::SP_MediaStop));
        m_playFrameTimes.clear();
        m_playClock.restart();
        if (st == PlaybackController::State::Stopped) {
            m_playText.clear();
            m_playState->clear();
        } else if (st == PlaybackController::State::Playing) {
            m_playText = tr("playing");
            updatePlayRate();
        }
    });
    connect(m_playback, &PlaybackController::bufferingProgress, this, [this](double left, int buffered, int needed) {
        m_playState->setText(left >= 0 ? tr("starting in ~%1 s (%2/%3)").arg(left, 0, 'f', 1).arg(buffered).arg(needed)
                                       : tr("buffering %1/%2").arg(buffered).arg(needed));
    });
    connect(m_playback, &PlaybackController::behindChanged, this, [this](bool behind) {
        m_playText = behind ? tr("behind — audio muted") : tr("playing");
        updatePlayRate();
    });
    playback->addSeparator();
    playback->addActions({setIn, setOut, clearIo});
    playback->addSeparator();
    playback->addActions({marker, removeMarker, prevMarker, nextMarker});

    QMenu *view = menuBar()->addMenu(tr("&View"));
    // View options are remembered (QSettings "view/<key>").
    auto group = [this, view](const QString &key, const QString &title, const QStringList &names, int current, auto apply) {
        QMenu *m = view->addMenu(title);
        auto *g = new QActionGroup(this);
        const QString skey = QStringLiteral("view/") + key;
        current = std::clamp(QSettings().value(skey, current).toInt(), 0, int(names.size()) - 1);
        for (int i = 0; i < names.size(); ++i) {
            QAction *a = m->addAction(names[i]);
            a->setCheckable(true);
            a->setChecked(i == current);
            g->addAction(a);
            connect(a, &QAction::triggered, this, [apply, i, skey] {
                QSettings().setValue(skey, i);
                apply(i);
            });
        }
        if (current != 0)
            apply(current);
        return g;
    };
    group(QStringLiteral("picture"), tr("Picture"), {tr("Frame (woven)"), tr("Split fields"), tr("First field"), tr("Second field"), tr("Stretched field")}, 0,
          [this](int i) { m_view->setPicture(VideoView::Picture(i)); });
    m_sourceGroup = group(QStringLiteral("source"), tr("Source"), {tr("Decoded (luma + chroma)"), tr("Composite / luma only"), tr("Chroma only")}, 0, [this](int i) {
        RenderSettings s = m_engine->renderSettings();
        s.source = RenderSettings::Source(i);
        m_engine->setRenderSettings(s);
    });
    group(QStringLiteral("range"), tr("Range"), {tr("Active area"), tr("Full 4fsc frame")}, 0,
          [this](int i) { m_view->setRange(VideoView::Range(i)); });
    view->addSeparator();
    auto toggle = [this, view](const QString &key, const QString &title, bool on, auto apply) {
        QAction *a = view->addAction(title);
        a->setCheckable(true);
        const QString skey = QStringLiteral("view/") + key;
        on = QSettings().value(skey, on).toBool();
        a->setChecked(on);
        apply(on);
        connect(a, &QAction::toggled, this, [apply, skey](bool v) {
            QSettings().setValue(skey, v);
            apply(v);
        });
        return a;
    };
    toggle(QStringLiteral("aspect"), tr("Aspect-ratio correction"), true, [this](bool on) { m_view->setAspectCorrection(on); });
    toggle(QStringLiteral("dropouts"), tr("Dropout overlay"), true, [this](bool on) { m_view->setShowDropouts(on); });
    toggle(QStringLiteral("guides"), tr("Active-area guides"), false, [this](bool on) { m_view->setShowGuides(on); });
    toggle(QStringLiteral("qualityGraph"), tr("Quality graph on timeline"), false, [this](bool on) { m_timeline->setShowQuality(on); });
    view->addSeparator();
    QAction *fit = view->addAction(tr("Zoom to fit"), this, [this] { m_view->setZoom(0); });
    fit->setShortcut(Qt::CTRL | Qt::Key_0);
    view->addAction(tr("Zoom 1:1"), this, [this] { m_view->setZoom(1); });
    view->addAction(tr("Timeline: zoom to fit"), this, [this] { m_timeline->zoomToFit(); });
    m_indexAction = view->addAction(tr("Index whole capture in background"));
    m_indexAction->setCheckable(true);
    m_indexAction->setToolTip(tr("Decode the whole file at low priority to fill the coverage strip and quality graph (costs a full decode)"));
    connect(m_indexAction, &QAction::toggled, this, [this](bool on) {
        if (on && m_engine->source() && m_engine->spec())
            m_indexer->start(m_engine->source(), m_engine->spec(), 0);
        else
            m_indexer->stop();
    });
    connect(m_indexer, &BackgroundIndexer::progress, this, [this](double f) {
        m_indexAction->setText(tr("Index whole capture in background (%1 %)").arg(f * 100, 0, 'f', 1));
    });
    connect(m_indexer, &BackgroundIndexer::finished, this, [this](bool completed) {
        if (completed) {
            m_indexAction->setText(tr("Index whole capture in background (done)"));
            statusBar()->showMessage(tr("Background indexing finished"), 5000);
        }
        QSignalBlocker b(m_indexAction);
        m_indexAction->setChecked(false);
        scheduleAutoSave();
    });
    view->addSeparator();
    view->addAction(m_settingsDock->toggleViewAction());
    view->addAction(m_scopesDock->toggleViewAction());
    view->addAction(m_timelineDock->toggleViewAction());

    QMenu *help = menuBar()->addMenu(tr("&Help"));
    help->addAction(tr("&About Tape Decode GUI"), this, [this] {
        QMessageBox::about(this, tr("About Tape Decode GUI"),
            tr("<h3>Tape Decode GUI %1</h3>"
               "<p>Preview, align and export analog tape RF captures.</p>"
               "<p>Built on <a href='https://github.com/namazso/tape-decode-rs'>tape-decode-rs</a> (tdgui-core %2) and "
               "<a href='https://github.com/harrypm/tbc-tools'>tbc-tools</a>; export through ffmpeg.</p>"
               "<p>License: GPL-3.0-or-later. Source: "
               "<a href='https://github.com/JonasCz/tape-decode-rs-gui'>github.com/JonasCz/tape-decode-rs-gui</a></p>")
                .arg(QStringLiteral(TDGUI_VERSION), td::coreVersion()));
    });
    help->addAction(tr("About &Qt"), qApp, &QApplication::aboutQt);
}

void MainWindow::openDialog()
{
    // The file first, then the options for it.
    QSettings s;
    const QString dir = m_open.path.isEmpty() ? s.value(QStringLiteral("open/dir"), QDir::homePath()).toString()
                                              : QFileInfo(m_open.path).absolutePath();
    const QString f = QFileDialog::getOpenFileName(this, tr("Open RF capture"), dir,
        tr("RF captures and projects (*.flac *.u8 *.s8 *.s16 *.u16 *.f32 *.raw *.bin *.lds *.ldf *.tdproj);;All files (*)"));
    if (f.isEmpty())
        return;
    s.setValue(QStringLiteral("open/dir"), QFileInfo(f).absolutePath());
    openDialogFor(f);
}

void MainWindow::openDialogFor(const QString &path)
{
    if (path.endsWith(QLatin1String(".tdproj"), Qt::CaseInsensitive)) {
        QString err;
        if (!openProject(path, &err))
            QMessageBox::critical(this, tr("Open project"), err);
        return;
    }
    OpenDialog dlg(this);
    dlg.setProfile(m_profileKey);
    dlg.setPath(path);
    if (!m_pendingSidecar.isEmpty())
        dlg.setSidecarPath(m_pendingSidecar);
    if (!m_pendingHiFi.isEmpty())
        dlg.setHiFiPath(m_pendingHiFi);
    if (dlg.exec() != QDialog::Accepted)
        return;
    OpenRequest r;
    r.path = dlg.path();
    r.format = dlg.format();
    r.rfHz = dlg.rfHz();
    const QString key = dlg.profile();
    profiles::UserProfile up;
    if (profiles::findUserProfile(key, &up)) {
        m_restoring = true;
        m_settings->resetAll();
        m_settings->setValues(up.settings);
        m_restoring = false;
        r.profile = up.base;
    } else {
        r.profile = key;
    }
    r.sidecar = dlg.sidecarPath();
    OpenRequest::HiFi h;
    h.path = dlg.hifiPath();
    if (!h.path.isEmpty() && AudioTracksDialog::resolveHiFi(this, h.path, &h.params))
        r.hifi << h; // (no rate given: open without the HiFi track)
    m_profileKey = key;
    QSettings().setValue(QStringLiteral("profile/last"), key);
    QSettings().setValue(QStringLiteral("open/dir"), QFileInfo(r.path).absolutePath());
    QString error;
    if (!openCapture(r, &error))
        QMessageBox::critical(this, tr("Open RF capture"), error);
}

void MainWindow::selectProfile(const QString &key)
{
    profiles::UserProfile up;
    // Only a listed profile or an existing profile file: text typed to filter
    // the list and then abandoned puts the current profile back.
    if (key.isEmpty() || (!td::profileNames().contains(key) && !profiles::findUserProfile(key, &up) && !QFileInfo(key).isFile())) {
        profiles::selectKey(m_profileCombo, m_profileKey);
        return;
    }
    if (profiles::findUserProfile(key, &up)) {
        m_settings->resetAll();
        m_settings->setValues(up.settings);
        m_open.profile = up.base;
    } else {
        m_open.profile = key;
    }
    m_profileKey = key;
    QSettings().setValue(QStringLiteral("profile/last"), key);
    updateProfileDefaults();
    rebuildSpec();
    m_respecTimer.stop(); // already applied
}

void MainWindow::saveUserProfile()
{
    profiles::UserProfile current;
    const bool isUser = profiles::findUserProfile(m_profileKey, &current);
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Save user profile"),
        tr("Save the current settings as a user profile based on %1.\nName:").arg(m_open.profile), QLineEdit::Normal,
        isUser ? current.name : tr("%1 (custom)").arg(QFileInfo(m_open.profile).completeBaseName()), &ok).trimmed();
    if (!ok || name.isEmpty())
        return;
    profiles::UserProfile existing;
    if (profiles::findUserProfile(profiles::userKey(name), &existing)
        && QMessageBox::question(this, tr("Save user profile"), tr("Replace the user profile “%1”?").arg(name)) != QMessageBox::Yes)
        return;
    profiles::UserProfile p;
    p.name = name;
    p.base = m_open.profile;
    p.settings = m_settings->allValues();
    QString err;
    if (!profiles::saveUserProfile(p, &err)) {
        QMessageBox::warning(this, tr("Save user profile"), err);
        return;
    }
    m_profileKey = profiles::userKey(name);
    profiles::refillCombo(m_profileCombo);
    profiles::selectKey(m_profileCombo, m_profileKey);
    QSettings().setValue(QStringLiteral("profile/last"), m_profileKey);
    statusBar()->showMessage(tr("Saved user profile “%1”").arg(name), 5000);
}

void MainWindow::updateProfileDefaults()
{
    m_settings->setProfileDefaults(QJsonDocument::fromJson(td::profileDefaultsJson(m_open.profile)).object());
}

void MainWindow::updateExportChoices()
{
    // Hardware encoders: only those the export profile has, on this platform.
#if defined(Q_OS_MACOS)
    const QStringList platform{QStringLiteral("videotoolbox")};
#elif defined(Q_OS_WIN)
    const QStringList platform{QStringLiteral("nvenc"), QStringLiteral("quicksync"), QStringLiteral("amf")};
#else
    const QStringList platform{QStringLiteral("vaapi"), QStringLiteral("nvenc"), QStringLiteral("quicksync")};
#endif
    const QString profile = m_settings->value(QStringLiteral("export_profile")).toString();
    QStringList allowed{QStringLiteral("none")};
    for (const QString &hw : ffmpegargs::hardwareEncoders(exportProfilesJson(), profile))
        if (platform.contains(hw))
            allowed << hw;
    m_settings->setAllowedChoices(QStringLiteral("export_hwaccel"), allowed);
    m_settings->setExternalDisabled(QStringLiteral("export_hwaccel"),
                                    allowed.size() > 1 ? QString() : tr("The %1 profile has no hardware encoder on this platform").arg(profile));
    if (!allowed.contains(m_settings->value(QStringLiteral("export_hwaccel")).toString()))
        m_settings->setValue(QStringLiteral("export_hwaccel"), QStringLiteral("none"));
    // Chapters come from markers.
    m_settings->setExternalDisabled(QStringLiteral("export_chapters"),
        m_timeline->markers().isEmpty()
            ? tr("No markers on the timeline: add them with M, the marker button under the timeline or its right-click menu")
            : QString());
}

void MainWindow::rememberSettings()
{
    QSettings().setValue(QStringLiteral("settings/last"), QJsonDocument(m_settings->allValues()).toJson(QJsonDocument::Compact));
}

void MainWindow::addAudioTrackDialog()
{
    QSettings s;
    const QString dir = s.value(QStringLiteral("audio/dir"), QFileInfo(m_open.path).absolutePath()).toString();
    const QString f = QFileDialog::getOpenFileName(this, tr("Sidecar audio"), dir,
                                                   tr("Audio (*.wav *.flac *.w64 *.aiff *.rf64);;All files (*)"));
    if (f.isEmpty())
        return;
    s.setValue(QStringLiteral("audio/dir"), QFileInfo(f).absolutePath());
    QString err;
    if (!addAudioTrack(f, &err))
        QMessageBox::warning(this, tr("Add audio track"), err);
}

void MainWindow::addHiFiTrackDialog()
{
    HiFiParams hp;
    const QString f = AudioTracksDialog::chooseHiFi(this, QFileInfo(m_open.path).absolutePath(), &hp);
    QString err;
    if (!f.isEmpty() && !addHiFiTrack(f, hp, &err))
        QMessageBox::warning(this, tr("Add HiFi RF track"), err);
}

void MainWindow::updatePlayRate()
{
    if (m_playback->state() == PlaybackController::State::Stopped)
        return;
    QString text = m_playText;
    if (m_playback->state() == PlaybackController::State::Playing && m_playFrameTimes.size() >= 3) {
        const double secs = (m_playFrameTimes.last() - m_playFrameTimes.first()) / 1000.0;
        const double fps = secs > 0 ? (m_playFrameTimes.size() - 1) / secs : 0;
        const double nominal = m_playback->frameRate();
        if (m_playback->mode() == PlaybackController::Mode::SlowMotion && fps < nominal * 0.95)
            text = tr("slow motion · %1 of %2 fps").arg(fps, 0, 'f', 1).arg(nominal, 0, 'f', 2);
        else
            text = tr("%1 · %2 fps").arg(m_playText).arg(fps, 0, 'f', 1);
    }
    m_playState->setText(text);
}

namespace {
bool isAudioFile(const QString &path)
{
    static const QStringList exts{QStringLiteral("wav"), QStringLiteral("w64"), QStringLiteral("aiff"), QStringLiteral("aif"),
                                  QStringLiteral("rf64")};
    return exts.contains(QFileInfo(path).suffix().toLower());
}
bool looksHiFi(const QString &path)
{
    return QFileInfo(path).fileName().contains(QLatin1String("hifi"), Qt::CaseInsensitive);
}
} // namespace

void MainWindow::dragEnterEvent(QDragEnterEvent *event)
{
    for (const QUrl &u : event->mimeData()->urls())
        if (u.isLocalFile()) {
            event->acceptProposedAction();
            return;
        }
}

void MainWindow::dropEvent(QDropEvent *event)
{
    QStringList files;
    for (const QUrl &u : event->mimeData()->urls())
        if (u.isLocalFile())
            files << u.toLocalFile();
    if (files.isEmpty())
        return;
    event->acceptProposedAction();
    for (const QString &f : files)
        if (f.endsWith(QLatin1String(".tdproj"), Qt::CaseInsensitive)) {
            openDialogFor(f);
            return;
        }
    // Onto the timeline/audio area of an open capture, or only audio files: audio tracks.
    const QPoint pos = event->position().toPoint();
    const bool onAudioArea = m_timelineDock->isVisible() && !m_timelineDock->isFloating()
        && m_timelineDock->geometry().contains(pos);
    bool allAudio = true;
    for (const QString &f : files)
        allAudio &= isAudioFile(f);
    if (m_engine->source() && (onAudioArea || allAudio)) {
        for (const QString &f : files) {
            QString err;
            bool ok;
            if (looksHiFi(f) && !isAudioFile(f)) {
                HiFiParams hp;
                ok = !AudioTracksDialog::resolveHiFi(this, f, &hp) || addHiFiTrack(f, hp, &err);
            } else {
                ok = addAudioTrack(f, &err);
            }
            if (!ok)
                QMessageBox::warning(this, tr("Add audio track"), err);
        }
        return;
    }
    // Otherwise: the RF capture (the first non-audio, non-HiFi file), with the others as its audio.
    QString rf, sidecar, hifi;
    for (const QString &f : files) {
        if (isAudioFile(f))
            sidecar = sidecar.isEmpty() ? f : sidecar;
        else if (looksHiFi(f) && files.size() > 1)
            hifi = hifi.isEmpty() ? f : hifi;
        else if (rf.isEmpty())
            rf = f;
    }
    if (rf.isEmpty()) {
        if (!sidecar.isEmpty() || !hifi.isEmpty())
            statusBar()->showMessage(tr("Open an RF capture first, then drop audio onto it"), 8000);
        return;
    }
    QSettings().setValue(QStringLiteral("open/dir"), QFileInfo(rf).absolutePath());
    m_pendingSidecar = sidecar;
    m_pendingHiFi = hifi;
    openDialogFor(rf);
    m_pendingSidecar.clear();
    m_pendingHiFi.clear();
}

bool MainWindow::openCapture(const OpenRequest &request, QString *error)
{
    QString err;
    td::SourcePtr source = td::Source::open(request.path, request.format, request.rfHz, &err);
    if (!source) {
        if (error)
            *error = tr("Cannot open %1: %2").arg(request.path, err);
        return false;
    }
    if (request.optionsJson.size() > 2)
        m_settings->setValues(QJsonDocument::fromJson(request.optionsJson).object());
    const QByteArray options = QJsonDocument(m_settings->changedValues(QStringLiteral("decoder"))).toJson(QJsonDocument::Compact);
    td::SpecPtr spec = td::Spec::create(source, request.profile, options, &err);
    if (!spec) {
        if (error)
            *error = tr("Cannot build decoder for profile %1: %2").arg(request.profile, err);
        return false;
    }
    m_open = request;
    {
        // Keep a selected user profile shown when it is the one being opened.
        profiles::UserProfile up;
        if (!(profiles::findUserProfile(m_profileKey, &up) && up.base == request.profile))
            m_profileKey = request.profile;
        profiles::selectKey(m_profileCombo, m_profileKey);
    }
    updateProfileDefaults();
    m_frame.reset();
    m_view->clearFrame();
    m_view->setMessage(QString());
    m_indexer->stop();
    if (m_indexAction) {
        QSignalBlocker b(m_indexAction);
        m_indexAction->setChecked(false);
        m_indexAction->setText(tr("Index whole capture in background"));
    }
    m_engine->setInput(source, spec);
    updateRenderer();
    m_timeline->setLength(source->lengthSamples(), request.rfHz);
    const VideoParams p = spec->videoParams();
    m_settings->setContext(p.colorSystem, p.colorSystem.toUpper() != QLatin1String("MONOCHROME"));
    updateSourceModes(p);
    m_infoLabel->setText(tr("%1 · %2 · %3 MHz · %4 · %5×%6")
                             .arg(QFileInfo(request.path).fileName(), td::formatName(request.format))
                             .arg(request.rfHz / 1e6, 0, 'g', 6)
                             .arg(request.profile)
                             .arg(p.fieldWidth)
                             .arg(p.fieldHeight));
    setWindowTitle(tr("%1 — Tape Decode GUI").arg(QFileInfo(request.path).fileName()));
    m_playback->stop();
    m_playback->setFrameRate(p.fieldRate > 0 ? p.fieldRate / 2 : 25);
    m_audio->clearTracks();
    m_audio->setVideo(request.rfHz, p.fieldRate, p.rfSamplesPerField, p.is525);
    if (!request.sidecar.isEmpty()) {
        QString aerr;
        if (!addAudioTrack(request.sidecar, &aerr))
            statusBar()->showMessage(tr("Cannot open sidecar audio: %1").arg(aerr), 10000);
    }
    for (const OpenRequest::HiFi &h : request.hifi) {
        QString aerr;
        if (!addHiFiTrack(h.path, h.params, &aerr))
            statusBar()->showMessage(tr("Cannot open HiFi RF %1: %2").arg(h.path, aerr), 10000);
    }
    // Resume an existing (auto-saved) project for this capture.
    m_projectPath = Project::autoSavePath(request.path);
    Project saved;
    if (QFileInfo::exists(m_projectPath) && Project::load(m_projectPath, &saved, nullptr)
        && QFileInfo(saved.rfPath) == QFileInfo(request.path) && saved.profile == request.profile) {
        applyProjectState(saved);
        statusBar()->showMessage(tr("Restored the auto-saved project %1").arg(m_projectPath), 8000);
    } else {
        if (QFileInfo::exists(m_projectPath) && saved.profile != request.profile)
            statusBar()->showMessage(tr("Auto-saved project %1 uses profile %2; not restored").arg(m_projectPath, saved.profile), 15000);
        seekTo(0);
    }
    return true;
}

void MainWindow::scheduleAutoSave()
{
    if (!m_restoring && m_engine->source())
        m_autoSaveTimer.start();
}

Project MainWindow::currentProject() const
{
    Project p;
    p.rfPath = m_open.path;
    p.format = td::formatName(m_open.format);
    p.rfHz = m_open.rfHz;
    p.profile = m_open.profile;
    p.settings = m_settings->allValues();
    for (const AudioTrack &t : m_audio->tracks())
        p.tracks.push_back(ProjectTrack::fromAudioTrack(t));
    p.hasIn = m_timeline->hasIn();
    p.hasOut = m_timeline->hasOut();
    p.in = m_timeline->inPoint();
    p.out = m_timeline->outPoint();
    p.markers = m_timeline->markers();
    p.playhead = m_frame ? m_frame->begin : m_timeline->playhead();
    p.fieldIndex = m_engine->index()->toJson();
    return p;
}

bool MainWindow::saveProject(const QString &path, QString *error)
{
    return currentProject().save(path, error);
}

bool MainWindow::openProject(const QString &path, QString *error)
{
    Project p;
    if (!Project::load(path, &p, error))
        return false;
    OpenRequest r;
    r.path = p.rfPath;
    if (!td::formatFromName(p.format, &r.format)) {
        if (error)
            *error = tr("Unknown input format %1").arg(p.format);
        return false;
    }
    r.rfHz = p.rfHz;
    r.profile = p.profile;
    m_restoring = true;
    m_settings->resetAll();
    m_settings->setValues(p.settings);
    m_restoring = false;
    if (!openCapture(r, error))
        return false;
    m_projectPath = path;
    applyProjectState(p);
    return true;
}

void MainWindow::applyProjectState(const Project &p)
{
    m_restoring = true;
    if (m_settings->allValues() != p.settings) {
        m_settings->resetAll();
        m_settings->setValues(p.settings);
        m_respecTimer.stop();
        rebuildSpec();
    }
    m_audio->clearTracks();
    for (const ProjectTrack &t : p.tracks) {
        QString err;
        AudioTrack at;
        if (!t.toAudioTrack(&at, &err) || !m_audio->addTrack(at, &err)) {
            statusBar()->showMessage(tr("Cannot open audio track %1: %2").arg(t.path, err), 10000);
        }
    }
    if (m_audio->monitorTrack() >= 0)
        m_offsetMs->setValue(m_audio->tracks()[m_audio->monitorTrack()].offsetSeconds * 1000);
    m_timeline->clearInOut();
    if (p.hasIn)
        m_timeline->setInPoint(p.in);
    if (p.hasOut)
        m_timeline->setOutPoint(p.out);
    m_timeline->setMarkers(p.markers);
    if (!p.fieldIndex.isEmpty())
        m_engine->index()->fromJson(p.fieldIndex);
    m_wave->update();
    m_restoring = false;
    seekTo(p.playhead);
}

bool MainWindow::addAudioTrack(const QString &path, QString *error)
{
    if (!m_audio->addTrack(path, error))
        return false;
    m_wave->update();
    return true;
}

bool MainWindow::addHiFiTrack(const QString &path, const HiFiParams &params, QString *error)
{
    AudioTrack t;
    t.kind = AudioTrackKind::HiFi;
    t.path = path;
    t.hifi = params;
    if (!m_audio->addTrack(t, error))
        return false;
    m_audio->prefetch(m_frame ? m_frame->begin : m_timeline->playhead());
    m_wave->update();
    return true;
}

void MainWindow::seekTo(quint64 sample)
{
    m_timeline->setPlayhead(sample);
    m_engine->seek(sample);
    m_audio->prefetch(sample);
}

void MainWindow::requestSeek(quint64 sample)
{
    // Coalesce scrubbing: at most one seek per timer interval, latest wins.
    m_pendingSeek = sample;
    m_seekPending = true;
    if (!m_seekTimer.isActive()) {
        m_seekPending = false;
        m_engine->seek(sample);
        m_audio->prefetch(sample);
        m_seekTimer.start();
    }
}

void MainWindow::onFrame(const FramePtr &frame, const QImage &image)
{
    m_frame = frame;
    m_view->setFrame(frame, image, m_engine->videoParams());
    m_image = image;
    updateScopes();
    SampleRange ns;
    if (m_engine->index()->isNoSignal(m_engine->wantedSample(), &ns) && frame && frame->begin > m_engine->wantedSample()) {
        m_view->setMessage(tr("No valid fields found from %1 until %2 in %3")
                               .arg(Timeline::formatTime(ns.begin, m_open.rfHz), Timeline::formatTime(frame->begin, m_open.rfHz),
                                    QFileInfo(m_open.path).fileName()));
    } else {
        m_view->setMessage(QString());
    }
    if (frame) {
        // Follow the shown frame (playback, stepping) unless the user is
        // scrubbing; a click inside the frame keeps the clicked position.
        const quint64 ph = m_timeline->playhead();
        if (!m_timeline->isScrubbing() && (ph < frame->begin || ph >= frame->end))
            m_timeline->setPlayhead(frame->begin);
        m_timeline->setFrameSpan(frame->begin, frame->end);
        m_wave->setPosition(frame->begin, frame->begin, frame->end);
    }
    updateTimeLabel();
    if (frame && m_playback->state() == PlaybackController::State::Playing) {
        // Shown frame rate while playing (slow motion runs below the nominal rate).
        const qint64 now = m_playClock.isValid() ? m_playClock.elapsed() : 0;
        m_playFrameTimes << now;
        while (m_playFrameTimes.size() > 2 && now - m_playFrameTimes.first() > 2000)
            m_playFrameTimes.removeFirst();
        static qint64 lastLabel = -1000;
        if (now - lastLabel >= 250 || now < lastLabel) {
            lastLabel = now;
            updatePlayRate();
        }
    }
}

void MainWindow::onNoSignal(quint64 from, quint64 to, bool searching)
{
    const quint64 want = m_engine->wantedSample();
    if (searching && want >= from && (!m_frame || m_frame->end <= want || m_frame->begin > want)) {
        m_view->setMessage(tr("No valid fields found at %1 in %2 — searching… (%3)")
                               .arg(Timeline::formatTime(from, m_open.rfHz), QFileInfo(m_open.path).fileName(),
                                    Timeline::formatTime(to, m_open.rfHz)));
    }
}

void MainWindow::updateTimeLabel()
{
    if (!m_frame) {
        m_timeLabel->setText(QStringLiteral("--:--:--.---"));
        m_frameLabel->clear();
        return;
    }
    m_timeLabel->setText(QStringLiteral("%1  [%2]").arg(Timeline::formatTime(m_frame->begin, m_open.rfHz)).arg(m_frame->begin));
    QString frameText;
    const double spf = m_engine->videoParams().rfSamplesPerField;
    if (m_timeline->hasIn() && spf > 0) {
        const double rel = (double(m_frame->begin) - double(m_timeline->inPoint())) / (2 * spf);
        frameText = tr("frame %1 from in").arg(qRound64(rel));
    } else if (spf > 0) {
        frameText = tr("frame ≈%1").arg(qRound64(double(m_frame->begin) / (2 * spf)));
    }
    if (m_frame->first)
        frameText += tr("  · sync %1").arg(m_frame->first->syncConf);
    if (m_frame->first && !std::isnan(m_frame->first->bPsnr))
        frameText += tr(" · bPSNR %1 dB").arg(m_frame->first->bPsnr, 0, 'f', 1);
    m_frameLabel->setText(frameText);
}


void MainWindow::updateScopes()
{
    ScopeInput in;
    in.frame = m_frame;
    in.rgb = m_image;
    in.params = m_engine->videoParams();
    // Only the visible scope is fed; the others catch up when shown.
    QWidget *w = m_scopeTabs->currentWidget();
    if (w == m_waveform)
        m_waveform->setInput(in);
    else if (w == m_lineScope)
        m_lineScope->setInput(in);
    else if (w == m_vectorscope)
        m_vectorscope->setInput(in);
}

void MainWindow::onSettingChanged(const QString &key, const QString &consumer)
{
    if (consumer == QLatin1String("decoder"))
        m_respecTimer.start(); // debounce: a spec rebuild re-seeks (~0.2-0.5 s)
    else if (consumer == QLatin1String("chroma") || consumer == QLatin1String("dropout")
             || key == QLatin1String("preview_luma_only") || key == QLatin1String("preview_chroma_2d"))
        updateRenderer(); // only the chroma stage re-runs on cached fields
    else if (key == QLatin1String("preview_cache_frames"))
        m_engine->setReadAheadFrames(m_settings->value(key).toInt());
    else if (key == QLatin1String("preview_threads"))
        applyPreviewThreads();
    else if (key == QLatin1String("preview_converge_fields"))
        m_engine->setConvergeFields(m_settings->value(key).toInt());
}

void MainWindow::rebuildSpec()
{
    td::SourcePtr source = m_engine->source();
    if (!source)
        return;
    const QByteArray options = QJsonDocument(m_settings->changedValues(QStringLiteral("decoder"))).toJson(QJsonDocument::Compact);
    QString err;
    td::SpecPtr spec = td::Spec::create(source, m_open.profile, options, &err);
    if (!spec) {
        statusBar()->showMessage(tr("Invalid decoder settings: %1").arg(err), 15000);
        return;
    }
    m_open.optionsJson = options;
    const VideoParams p = spec->videoParams();
    m_settings->setContext(p.colorSystem, p.colorSystem.toUpper() != QLatin1String("MONOCHROME"));
    updateProfileDefaults();
    updateSourceModes(p);
    m_playback->stop();
    m_playback->setFrameRate(p.fieldRate > 0 ? p.fieldRate / 2 : 25);
    m_audio->setVideo(m_open.rfHz, p.fieldRate, p.rfSamplesPerField, p.is525);
    const bool indexing = m_indexer->isRunning();
    m_indexer->stop();
    m_engine->setSpec(spec);
    if (indexing)
        m_indexer->start(m_engine->source(), spec, 0);
    updateRenderer();
    statusBar()->showMessage(tr("Decoder settings applied: %1").arg(QString::fromUtf8(options)), 5000);
}

void MainWindow::applyPreviewThreads()
{
    int n = m_settings->value(QStringLiteral("preview_threads")).toInt();
    if (n <= 0)
        n = std::max(1, QThread::idealThreadCount() - 1);
    m_engine->setDecodeThreads(n);
    m_engine->setConvergeFields(m_settings->value(QStringLiteral("preview_converge_fields")).toInt());
}

void MainWindow::updateRenderer()
{
    const VideoParams vp = m_engine->videoParams();
    if (!vp.isValid())
        return;
    const ChromaOptions chroma = stageoptions::chroma(*m_settings, vp, true);
    const QString corrector = m_settings->flag(QStringLiteral("dropout_in_preview")) ? stageoptions::correctorName(*m_settings)
                                                                                     : QStringLiteral("none");
    m_engine->setRenderer(std::make_shared<ChromaRenderer>(chroma, corrector, stageoptions::dropout(*m_settings)));
}

ExportDialog *MainWindow::exportDialog()
{
    if (!m_exportDialog) {
        m_exportDialog = new ExportDialog(this);
        connect(m_exportDialog, &ExportDialog::enqueueRequested, this, [this](ExportRange range, QString output) {
            JobsWindow *w = showJobs();
            QueueJob job;
            job.name = QFileInfo(output).fileName();
            job.output = output;
            job.spec = makeJobSpec(currentProject(), range, output);
            JobQueue queue(w->queuePath());
            QString err;
            if (queue.add(job, &err).isEmpty())
                QMessageBox::warning(this, tr("Add to job queue"), err);
            w->refresh();
        });
        connect(m_exportDialog, &ExportDialog::runningChanged, this, [this](bool running) {
            // Give the export the CPU: pause background decoding of the preview.
            if (running)
                m_playback->stop();
            m_engine->setPaused(running);
            m_indexer->setPaused(running);
            statusBar()->showMessage(running ? tr("Exporting… preview decoding paused") : tr("Export finished"), 5000);
        });
    }
    return m_exportDialog;
}

void MainWindow::showExport(bool chooseFile)
{
    if (!m_engine->source() || !m_engine->spec()) {
        QMessageBox::information(this, tr("Export"), tr("Open an RF capture first."));
        return;
    }
    ExportDialog::Context ctx;
    ctx.source = m_engine->source();
    ctx.spec = m_engine->spec();
    ctx.settings = m_settings;
    ctx.tracks = m_audio->tracks();
    ctx.markers = m_timeline->markers();
    ctx.range.in = m_timeline->hasIn() ? m_timeline->inPoint() : 0;
    ctx.range.out = m_timeline->hasOut() ? m_timeline->outPoint() : 0;
    const QFileInfo fi(m_open.path);
    ctx.suggestedBase = fi.absolutePath() + QLatin1Char('/') + fi.completeBaseName();
    ExportDialog *d = exportDialog();
    if (!d->isRunning() && !chooseFile)
        d->setContext(ctx);
    if (!d->isRunning() && chooseFile) {
        d->setContext(ctx);
        // The output file first, then the export window.
        QSettings s;
        QString suggested = d->outputPath();
        const QString dir = s.value(QStringLiteral("export/dir")).toString();
        if (!dir.isEmpty() && QFileInfo(dir).isDir())
            suggested = QDir(dir).filePath(QFileInfo(suggested).fileName());
        const QString ext = QFileInfo(suggested).suffix();
        const QString f = QFileDialog::getSaveFileName(this, tr("Export to"), suggested,
            ext.isEmpty() ? QString() : tr("%1 files (*.%2);;All files (*)").arg(ext.toUpper(), ext));
        if (f.isEmpty())
            return;
        s.setValue(QStringLiteral("export/dir"), QFileInfo(f).absolutePath());
        d->setOutputPath(f);
    }
    d->show();
    d->raise();
}

void MainWindow::savePreset()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/presets");
    QDir().mkpath(dir);
    const QString f = QFileDialog::getSaveFileName(this, tr("Save preset"), dir, tr("Presets (*.tdpreset)"));
    if (f.isEmpty())
        return;
    QJsonObject o{{"tdpreset", 1}, {"profile", m_open.profile}, {"settings", m_settings->allValues()}};
    QFile out(f.endsWith(QLatin1String(".tdpreset")) ? f : f + QStringLiteral(".tdpreset"));
    if (!out.open(QIODevice::WriteOnly) || out.write(QJsonDocument(o).toJson()) < 0)
        QMessageBox::warning(this, tr("Save preset"), out.errorString());
}

void MainWindow::loadPreset()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/presets");
    const QString f = QFileDialog::getOpenFileName(this, tr("Load preset"), dir, tr("Presets (*.tdpreset)"));
    if (f.isEmpty())
        return;
    QFile in(f);
    if (!in.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(this, tr("Load preset"), in.errorString());
        return;
    }
    const QJsonObject o = QJsonDocument::fromJson(in.readAll()).object();
    if (o.value("tdpreset").toInt() != 1) {
        QMessageBox::warning(this, tr("Load preset"), tr("Not a preset file."));
        return;
    }
    m_settings->resetAll();
    m_settings->setValues(o.value("settings").toObject());
    const QString profile = o.value("profile").toString();
    if (!profile.isEmpty() && profile != m_open.profile && m_engine->source()) {
        m_open.profile = profile;
        m_profileCombo->setCurrentText(profile);
        rebuildSpec();
    }
}

void MainWindow::updateSourceModes(const VideoParams &p)
{
    // Link rule (plan §4.7): without a chroma TBC the "Chroma only" view has
    // nothing to show. Composite formats carry colour in the luma plane.
    if (!m_sourceGroup)
        return;
    const QList<QAction *> acts = m_sourceGroup->actions();
    if (acts.size() < 3)
        return;
    const bool chroma = p.hasChroma;
    acts[2]->setEnabled(chroma);
    acts[2]->setToolTip(chroma ? QString() : tr("This decode has no separate chroma (luma only or composite)"));
    if (!chroma && acts[2]->isChecked())
        acts[0]->trigger();
}

JobsWindow *MainWindow::showJobs()
{
    if (!m_jobs)
        m_jobs = new JobsWindow(this);
    m_jobs->show();
    m_jobs->raise();
    return m_jobs;
}
