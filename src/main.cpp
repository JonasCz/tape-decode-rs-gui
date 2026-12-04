#include <QApplication>
#include <QIcon>
#include <QCommandLineParser>
#include <QTimer>

#include "app/mainwindow.h"
#include "app/script.h"
#include "jobs/jobrunner.h"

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
                          {"workers", "Jobs to run at the same time in this process (default 1).", "n"},
                          {"watch", "Keep waiting for new jobs when the queue is empty (stop with Ctrl+C)."}});
            p.process(core);
            RunnerOptions o;
            o.queuePath = p.value("run-queue");
            o.workers = p.isSet("workers") ? std::max(1, p.value("workers").toInt()) : 1;
            o.watch = p.isSet("watch");
            return runJobQueue(o);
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
            parser.addPositionalArgument(QStringLiteral("file"), QStringLiteral("RF capture or .tdproj to open."), QStringLiteral("[file]"));
            parser.process(core); // prints and exits
            return 0;
        }
    }
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("tape-decode-gui"));
    QApplication::setOrganizationName(QStringLiteral("tape-decode-gui"));
    QApplication::setApplicationDisplayName(QStringLiteral("Tape Decode GUI"));
    QApplication::setApplicationVersion(QStringLiteral(TDGUI_VERSION));
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/icons/tape-decode-gui.svg")));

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
        const QString file = parser.positionalArguments().first();
        if (file.endsWith(QLatin1String(".tdproj"), Qt::CaseInsensitive)) {
            QTimer::singleShot(0, &window, [&window, file] { window.openProject(file); });
        } else {
            OpenRequest r;
            r.path = file;
            td::guessFormat(r.path, &r.format, &r.rfHz);
            QTimer::singleShot(0, &window, [&window, r] { window.openCapture(r); });
        }
    }
    return app.exec();
}
