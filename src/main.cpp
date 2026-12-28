#include <QApplication>
#include <QIcon>
#include <QCommandLineParser>
#include <QTimer>
#include <QWidget>

#include "app/mainwindow.h"
#include "app/script.h"
#include "engine/tdcoreloader.h"
#include "jobs/decodecli.h"
#include "jobs/jobrunner.h"
#include "jobs/jobsinstance.h"
#include "jobs/jobswindow.h"
#include <QMessageBox>

#include <QElapsedTimer>
#include <cstdio>

namespace {
// TDGUI_DEBUG_UI_STALL=<ms> (default 40): report each event the UI thread
// takes longer than that to handle (event type, receiver), innermost first.
// TDGUI_DEBUG_WINDOWS=1: report each top-level window as it is shown (class,
// object name, title, size), e.g. to find a stray window flashing at start.
class App : public QApplication
{
public:
    using QApplication::QApplication;
    bool notify(QObject *receiver, QEvent *event) override
    {
        if (m_logWindows && event->type() == QEvent::Show && receiver->isWidgetType()) {
            const auto *w = static_cast<QWidget *>(receiver);
            if (w->isWindow())
                fprintf(stderr, "window shown: %s \"%s\" \"%s\" %dx%d parent %s\n", w->metaObject()->className(),
                        qPrintable(w->objectName()), qPrintable(w->windowTitle()), w->width(), w->height(),
                        w->parentWidget() ? w->parentWidget()->metaObject()->className() : "none");        }
        if (m_stallMs < 0)
            return QApplication::notify(receiver, event);
        QElapsedTimer t;
        t.start();
        const int type = int(event->type());
        const QByteArray cls = receiver->metaObject()->className();
        ++m_depth;
        const bool ok = QApplication::notify(receiver, event);
        --m_depth;
        if (t.elapsed() >= m_stallMs)
            fprintf(stderr, "ui stall: %lld ms in event %d to %s (nesting %d)\n", t.elapsed(), type, cls.constData(), m_depth);
        return ok;
    }

private:
    const int m_stallMs = qEnvironmentVariableIsSet("TDGUI_DEBUG_UI_STALL")
        ? (qEnvironmentVariableIntValue("TDGUI_DEBUG_UI_STALL") > 0 ? qEnvironmentVariableIntValue("TDGUI_DEBUG_UI_STALL") : 40)
        : -1;
    int m_depth = 0;
    const bool m_logWindows = qEnvironmentVariableIsSet("TDGUI_DEBUG_WINDOWS");
};
} // namespace

int main(int argc, char *argv[])
{
    // --help / --version must work without a display: answer them before
    // creating the GUI application.
    // Headless queue runner (no display needed).
    for (int i = 1; i < argc; ++i) {
        if (QByteArray(argv[i]) == "--run-queue") {
            QCoreApplication core(argc, argv);
            QCoreApplication::setApplicationName(QStringLiteral("tape-decode-gui"));
            QCoreApplication::setApplicationVersion(QStringLiteral(TDGUI_VERSION));
            QCommandLineParser p;
            p.setApplicationDescription(QStringLiteral("Run the export jobs of a .tdjobs queue file."));
            p.addHelpOption();
            p.addOptions({{"run-queue", "Queue file (.tdjobs).", "file"},
                          {"watch", "Keep waiting for new jobs when the queue is empty (stop with Ctrl+C)."}});
            p.process(core);
            RunnerOptions o;
            o.queuePath = p.value("run-queue");
            o.watch = p.isSet("watch");
            return runJobQueue(o);
        }
    }
    // Headless decode of one capture (no display needed).
    for (int i = 1; i < argc; ++i) {
        const QByteArray a(argv[i]);
        if (a == "--decode" || a.startsWith("--decode=")) {
            attachConsoleStreams();
            QCoreApplication core(argc, argv);
            QCoreApplication::setApplicationName(QStringLiteral("tape-decode-gui"));
            QCoreApplication::setApplicationVersion(QStringLiteral(TDGUI_VERSION));
            return runDecodeCli();
        }
    }
    for (int i = 1; i < argc; ++i) {
        const QByteArray a(argv[i]);
        if (a == "--help" || a == "-h" || a == "--version" || a == "-v" || a == "--help-all") {
            QCoreApplication core(argc, argv);
            QCoreApplication::setApplicationName(QStringLiteral("tape-decode-gui"));
            QCoreApplication::setApplicationVersion(QStringLiteral(TDGUI_VERSION));
            QCommandLineParser parser;
            parser.setApplicationDescription(QStringLiteral("Decode, preview and export analog tape RF captures."));
            parser.addHelpOption();
            parser.addVersionOption();
            script::addOptions(parser);
            parser.addOptions({{"decode", "Decode a capture to a video file without a window; --decode --help lists its options.", "capture"},
                               {"jobs", "Open the Jobs window alone, or bring the open one to the front."},
                               {"run-queue", "Run the export jobs of a .tdjobs queue file without a window.", "file"}});
            parser.addPositionalArgument(QStringLiteral("file"), QStringLiteral("RF capture or .tdproj to open."), QStringLiteral("[file]"));
            // Windows: print when there is a console or a pipe (Qt would show a message box).
            if (attachConsoleStreams() && parser.parse(core.arguments())) {
                const bool version = a == "--version" || a == "-v";
                const QString text = version
                    ? QCoreApplication::applicationName() + QLatin1Char(' ') + QCoreApplication::applicationVersion() + QLatin1Char('\n')
                    : parser.helpText();
                std::fputs(text.toLocal8Bit().constData(), stdout);
                return 0;
            }
            parser.process(core); // prints and exits
            return 0;
        }
    }
    App app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("tape-decode-gui"));
    QApplication::setOrganizationName(QStringLiteral("tape-decode-gui"));
    // Short name for window titles and the macOS application menu (QSettings
    // use the organization and application names above, which stay as they are).
    QApplication::setApplicationDisplayName(QStringLiteral("Jonas's Tape Decode"));
    QApplication::setApplicationVersion(QStringLiteral(TDGUI_VERSION));
    // The Jobs window, in a process of its own (one per user).
    bool jobsMode = false;
    for (int i = 1; i < argc; ++i)
        jobsMode |= QByteArray(argv[i]) == "--jobs";
    JobsInstance jobsInstance;
    if (jobsMode) {
        QString err;
        if (!jobsInstance.acquire(&err)) {
            if (!err.isEmpty())
                QMessageBox::warning(nullptr, QStringLiteral("Jonas's Tape Decode"), err);
            return err.isEmpty() ? 0 : 1;
        }
    }
    // The Rust core is a run-time loaded library built for several CPU levels (v3 or v2 here).
    if (QString err; !tdcore_dyn::ensureLoaded(&err)) {
        fprintf(stderr, "%s\n", qPrintable(err));
        QMessageBox::critical(nullptr, QStringLiteral("Jonas's Tape Decode"), err);
        return 1;
    }
    // Title bars, taskbar, About box: PNGs from resources/icons/make_icons.py; 16-32 px are the
    // simplified small design, QIcon picks the closest size for the device pixels it needs. On
    // macOS the window icon is also the Dock icon, so it is the macOS one (on its cream tile, like
    // the bundle's .icns) instead of the transparent drawing the other systems get.
    QIcon appIcon;
#ifdef Q_OS_MACOS
    for (int px : {64, 128, 256, 512})
        appIcon.addFile(QStringLiteral(":/icons/png/macos-%1.png").arg(px), QSize(px, px));
#else
    for (int px : {16, 24, 32, 48, 64, 128, 256})
        appIcon.addFile(QStringLiteral(":/icons/png/%1.png").arg(px), QSize(px, px));
#endif
    QApplication::setWindowIcon(appIcon);

    if (jobsMode) {
        JobsWindow jobs;
        jobsInstance.onShowRequested([&jobs] { jobs.bringToFront(); });
        jobs.bringToFront();
        return app.exec();
    }

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Decode, preview and export analog tape RF captures."));
    parser.addHelpOption();
    parser.addVersionOption();
    script::addOptions(parser);
    parser.addPositionalArgument(QStringLiteral("file"), QStringLiteral("RF capture to open."), QStringLiteral("[file]"));
    parser.process(app);

    MainWindow window;
    window.resize(1600, 950);
    window.show();

    if (script::wanted(parser)) {
        int code = -1;
        QTimer::singleShot(0, &window, [&] {
            code = script::run(&window, parser);
            if (code >= 0)
                QApplication::exit(code);
        });
        const int rc = app.exec();
        return code >= 0 ? code : rc;
    }
    if (!parser.positionalArguments().isEmpty()) {
        // As if chosen in the GUI: a project, or a capture with the format, rate
        // and audio guessed (Source panel).
        const QString file = parser.positionalArguments().first();
        QTimer::singleShot(0, &window, [&window, file] { window.openFile(file); });
    }
    QTimer::singleShot(1500, &window, [&window] { window.checkForUpdatesAtStart(); });
    return app.exec();
}
