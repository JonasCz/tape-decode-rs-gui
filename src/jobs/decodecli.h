// Headless decode: `tape-decode-gui --decode <capture> --output <file> [...]`.
// Builds the same job spec a queued export has (jobs/jobspec.h) from the
// command line and runs it through openJobContext / prepareExport / ExportJob.
// Nothing is read from or written to the user's saved GUI settings.
#pragma once

// Needs a QCoreApplication. Returns the process exit code (0 ok, 1 failed or
// cancelled).
int runDecodeCli();

// Windows: the program is a GUI-subsystem one. Attaches to the parent's console
// (for output when not redirected, and Ctrl+C). Returns false when there is
// nowhere to print to (e.g. started from Explorer); always true elsewhere.
bool attachConsoleStreams();
