// Scripted / self-test mode (plan §11): open, seek, render, screenshot, quit,
// so CI and developers can check the GUI headlessly under xvfb-run.
#pragma once

#include <QCommandLineParser>

class MainWindow;

namespace script {
void addOptions(QCommandLineParser &parser);
bool wanted(const QCommandLineParser &parser);
// Runs the scripted steps (after the window is shown); returns the exit code
// when --quit or --selftest was given, else -1 to keep running interactively.
int run(MainWindow *window, const QCommandLineParser &parser);
} // namespace script
