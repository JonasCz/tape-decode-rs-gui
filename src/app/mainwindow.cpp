#include "mainwindow.h"

#include <QDockWidget>
#include <QLabel>
#include <QStatusBar>
#include <QTabWidget>

#include "tdgui_core.h"

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent)
{
    setWindowTitle(QStringLiteral("Tape Decode GUI"));
    auto *preview = new QLabel(tr("No RF capture open"));
    preview->setAlignment(Qt::AlignCenter);
    setCentralWidget(preview);

    auto *settings = new QDockWidget(tr("Settings"), this);
    settings->setObjectName(QStringLiteral("settingsDock"));
    settings->setWidget(new QLabel(tr("Settings")));
    addDockWidget(Qt::LeftDockWidgetArea, settings);

    auto *scopes = new QDockWidget(tr("Scopes"), this);
    scopes->setObjectName(QStringLiteral("scopesDock"));
    auto *tabs = new QTabWidget;
    tabs->addTab(new QLabel(tr("Waveform monitor")), tr("Waveform"));
    tabs->addTab(new QLabel(tr("Line scope")), tr("Line"));
    tabs->addTab(new QLabel(tr("Vectorscope")), tr("Vectorscope"));
    scopes->setWidget(tabs);
    addDockWidget(Qt::RightDockWidgetArea, scopes);

    auto *timeline = new QDockWidget(tr("Timeline"), this);
    timeline->setObjectName(QStringLiteral("timelineDock"));
    timeline->setWidget(new QLabel(tr("Timeline")));
    addDockWidget(Qt::BottomDockWidgetArea, timeline);

    statusBar()->showMessage(tr("tdgui-core %1").arg(QString::fromUtf8(td_core_version())));
}
