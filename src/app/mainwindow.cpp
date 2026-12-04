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

    QSettings s;
    restoreState(s.value(QStringLiteral("window/state")).toByteArray());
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
    auto *pr = new QHBoxLayout(profileRow);
    pr->setContentsMargins(0, 0, 0, 0);
    pr->addWidget(new QLabel(tr("Tape profile:")));
    m_profileCombo = new QComboBox;
    m_profileCombo->addItems(td::profileNames());
    m_profileCombo->setEditable(true);
    m_profileCombo->setToolTip(tr("Tape format profile; also accepts a path to a custom profile file"));
    pr->addWidget(m_profileCombo, 1);
    auto *resetAll = new QToolButton;
    resetAll->setText(tr("Reset"));
    resetAll->setToolTip(tr("Reset all settings to the profile defaults"));
    pr->addWidget(resetAll);
    m_settingsPanel->setHeader(profileRow);
    m_settingsDock->setWidget(m_settingsPanel);
    connect(resetAll, &QToolButton::clicked, m_settings, &SettingsModel::resetAll);
    connect(m_profileCombo, &QComboBox::textActivated, this, [this](const QString &profile) {
        m_open.profile = profile;
        rebuildSpec();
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
    m_scopesDock->setWidget(m_scopeTabs);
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
    tlLayout->addWidget(m_wave);
    m_timeline = new Timeline;
    m_timeline->setIndex(m_engine->index());
    tlLayout->addWidget(m_timeline, 1);
    connect(m_wave, &AudioWaveform::seekRequested, this, &MainWindow::seekTo);
    connect(m_timeline, &Timeline::inOutChanged, this, [this] {
        m_wave->setInOut(m_timeline->hasIn(), m_timeline->inPoint(), m_timeline->hasOut(), m_timeline->outPoint());
        updateTimeLabel();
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
    statusBar()->addPermanentWidget(m_infoLabel);
    statusBar()->addPermanentWidget(m_bufferLabel);
}

void MainWindow::buildMenus()
{
    QMenu *file = menuBar()->addMenu(tr("&File"));
    QAction *open = file->addAction(tr("&Open RF capture…"), this, &MainWindow::openDialog);
    open->setShortcut(QKeySequence::Open);
    file->addAction(tr("Open &project…"), this, [this] {
        const QString f = QFileDialog::getOpenFileName(this, tr("Open project"), QFileInfo(m_projectPath).absolutePath(),
                                                       tr("Tape Decode projects (*.tdproj)"));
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
    QAction *exportAct = file->addAction(tr("&Export…"), this, &MainWindow::showExport);
    exportAct->setShortcut(Qt::CTRL | Qt::Key_E);
    QAction *jobsAct = file->addAction(tr("&Jobs…"), this, [this] { showJobs(); });
    jobsAct->setShortcut(Qt::CTRL | Qt::Key_J);
    file->addSeparator();
    file->addAction(tr("Add &audio track…"), this, [this] {
        const QString f = QFileDialog::getOpenFileName(this, tr("Sidecar audio"), QFileInfo(m_open.path).absolutePath(),
                                                       tr("Audio (*.wav *.flac *.w64 *.aiff *.rf64);;All files (*)"));
        QString err;
        if (!f.isEmpty() && !addAudioTrack(f, &err))
            QMessageBox::warning(this, tr("Add audio track"), err);
    });
    file->addAction(tr("Add &HiFi RF track…"), this, [this] {
        HiFiParams hp;
        const QString f = AudioTracksDialog::chooseHiFi(this, QFileInfo(m_open.path).absolutePath(), &hp);
        QString err;
        if (!f.isEmpty() && !addHiFiTrack(f, hp, &err))
            QMessageBox::warning(this, tr("Add HiFi RF track"), err);
    });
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
    QAction *setIn = new QAction(tr("Set in"), this);
    setIn->setShortcut(Qt::Key_I);
    connect(setIn, &QAction::triggered, this, [this] {
        m_timeline->setInPoint(m_frame ? m_frame->begin : m_timeline->playhead());
    });
    QAction *setOut = new QAction(tr("Set out"), this);
    setOut->setShortcut(Qt::Key_O);
    connect(setOut, &QAction::triggered, this, [this] {
        m_timeline->setOutPoint(m_frame ? m_frame->end : m_timeline->playhead());
    });
    QAction *clearIo = new QAction(tr("Clear in/out"), this);
    clearIo->setShortcut(Qt::ALT | Qt::Key_X);
    connect(clearIo, &QAction::triggered, m_timeline, &Timeline::clearInOut);
    QAction *removeMarker = new QAction(tr("Remove nearest marker"), this);
    removeMarker->setShortcut(Qt::SHIFT | Qt::Key_M);
    connect(removeMarker, &QAction::triggered, this, [this] { m_timeline->removeMarkerNear(m_timeline->playhead()); });
    addAction(removeMarker);
    QAction *marker = new QAction(tr("Add marker"), this);
    marker->setShortcut(Qt::Key_M);
    connect(marker, &QAction::triggered, this, [this] { m_timeline->addMarker(m_frame ? m_frame->begin : m_timeline->playhead()); });
    addT(setIn);
    addT(setOut);
    addT(marker);
    addAction(clearIo);
    m_transport->addSeparator();
    m_modeCombo = new QComboBox;
    m_modeCombo->addItems({tr("Slow motion"), tr("Drop frames"), tr("Buffer then play")});
    m_modeCombo->setToolTip(tr("What Play does when decoding is slower than real time"));
    m_transport->addWidget(m_modeCombo);
    m_transport->addAction(preview);
    m_previewSecs = new QDoubleSpinBox;
    m_previewSecs->setRange(1, 30);
    m_previewSecs->setValue(5);
    m_previewSecs->setSuffix(tr(" s"));
    m_transport->addWidget(m_previewSecs);
    m_playState = new QLabel;
    m_playState->setMinimumWidth(140);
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
    settingsMenu->addAction(tr("&Save preset…"), this, &MainWindow::savePreset);
    settingsMenu->addAction(tr("&Load preset…"), this, &MainWindow::loadPreset);
    settingsMenu->addAction(tr("&Reset to profile defaults"), m_settings, &SettingsModel::resetAll);

    QMenu *playback = menuBar()->addMenu(tr("&Playback"));
    playback->addActions({m_playAction, preview});
    playback->addSeparator();
    playback->addActions({home, back, fwd, end, back1s, fwd1s});

    connect(m_playback, &PlaybackController::stateChanged, this, [this](PlaybackController::State st) {
        m_playAction->setIcon(QApplication::style()->standardIcon(st == PlaybackController::State::Stopped ? QStyle::SP_MediaPlay : QStyle::SP_MediaStop));
        if (st == PlaybackController::State::Stopped)
            m_playState->clear();
        else if (st == PlaybackController::State::Playing)
            m_playState->setText(tr("playing"));
    });
    connect(m_playback, &PlaybackController::bufferingProgress, this, [this](double left, int buffered, int needed) {
        m_playState->setText(left >= 0 ? tr("starting in ~%1 s (%2/%3)").arg(left, 0, 'f', 1).arg(buffered).arg(needed)
                                       : tr("buffering %1/%2").arg(buffered).arg(needed));
    });
    connect(m_playback, &PlaybackController::behindChanged, this, [this](bool behind) {
        m_playState->setText(behind ? tr("behind — audio muted") : tr("playing"));
    });
    playback->addSeparator();
    playback->addActions({setIn, setOut, clearIo, marker, removeMarker});

    QMenu *view = menuBar()->addMenu(tr("&View"));
    auto group = [this, view](const QString &title, const QStringList &names, int current, auto apply) {
        QMenu *m = view->addMenu(title);
        auto *g = new QActionGroup(this);
        for (int i = 0; i < names.size(); ++i) {
            QAction *a = m->addAction(names[i]);
            a->setCheckable(true);
            a->setChecked(i == current);
            g->addAction(a);
            connect(a, &QAction::triggered, this, [apply, i] { apply(i); });
        }
        return g;
    };
    group(tr("Picture"), {tr("Frame (woven)"), tr("Split fields"), tr("First field"), tr("Second field"), tr("Stretched field")}, 0,
          [this](int i) { m_view->setPicture(VideoView::Picture(i)); });
    m_sourceGroup = group(tr("Source"), {tr("Decoded (luma + chroma)"), tr("Composite / luma only"), tr("Chroma only")}, 0, [this](int i) {
        RenderSettings s = m_engine->renderSettings();
        s.source = RenderSettings::Source(i);
        m_engine->setRenderSettings(s);
    });
    group(tr("Range"), {tr("Active area"), tr("Full 4fsc frame")}, 0,
          [this](int i) { m_view->setRange(VideoView::Range(i)); });
    view->addSeparator();
    auto toggle = [this, view](const QString &title, bool on, auto apply) {
        QAction *a = view->addAction(title);
        a->setCheckable(true);
        a->setChecked(on);
        connect(a, &QAction::toggled, this, apply);
        return a;
    };
    toggle(tr("Aspect-ratio correction"), true, [this](bool on) { m_view->setAspectCorrection(on); });
    toggle(tr("Dropout overlay"), true, [this](bool on) { m_view->setShowDropouts(on); });
    toggle(tr("Active-area guides"), false, [this](bool on) { m_view->setShowGuides(on); });
    toggle(tr("Quality graph on timeline"), true, [this](bool on) { m_timeline->setShowQuality(on); });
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
    OpenDialog dlg(this);
    if (!m_open.path.isEmpty())
        dlg.setPath(m_open.path);
    if (dlg.exec() != QDialog::Accepted)
        return;
    OpenRequest r;
    r.path = dlg.path();
    r.format = dlg.format();
    r.rfHz = dlg.rfHz();
    r.profile = dlg.profile();
    r.sidecar = dlg.sidecarPath();
    OpenRequest::HiFi h;
    h.path = dlg.hifiPath();
    if (!h.path.isEmpty() && AudioTracksDialog::resolveHiFi(this, h.path, &h.params))
        r.hifi << h; // (no rate given: open without the HiFi track)
    QSettings().setValue(QStringLiteral("open/profile"), r.profile);
    QString error;
    if (!openCapture(r, &error))
        QMessageBox::critical(this, tr("Open RF capture"), error);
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
    m_profileCombo->setCurrentText(request.profile);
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
        // Follow the frame unless the user is scrubbing elsewhere.
        const quint64 want = m_engine->wantedSample();
        if (want < frame->begin || want >= frame->end)
            m_timeline->setPlayhead(frame->begin);
        m_timeline->setFrameSpan(frame->begin, frame->end);
        m_wave->setPosition(frame->begin, frame->begin, frame->end);
    }
    updateTimeLabel();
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

void MainWindow::showExport()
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
    if (!d->isRunning())
        d->setContext(ctx);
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
