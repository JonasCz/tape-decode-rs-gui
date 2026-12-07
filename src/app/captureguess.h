// What the Source panel guesses and shows for an RF capture before opening
// it: format and rate from the file name (a FLAC's own stated rate first), a
// same-clock sidecar and HiFi RF capture next to it, and a one-line summary
// (size · duration) that makes a wrong format or rate visible.
#pragma once

#include <QString>

#include "engine/tdcore.h"

namespace captureguess {

struct InputGuess
{
    td::InputFormat format = td::InputFormat::Flac;
    double rfHz = 40e6;
    enum class From {
        Nothing,      // nothing in the name: the given (last-used) values kept
        NameNoRate,   // format from the name, rate kept
        Name,         // format and rate from the name
        FlacHeader,   // format from the name, rate from the FLAC itself
    } from = From::Nothing;
};

// Format and rate for `path`, starting from `format`/`rfHz` (the last-used
// values) for whatever the name does not say.
InputGuess guessInput(const QString &path, td::InputFormat format, double rfHz);
// "Format and rate from the name." etc.; empty for an empty path.
QString hintText(const InputGuess &g, const QString &path);

// "1.9 GB · 0:00:50 at u8, 40 MHz"; empty when the file does not exist.
// FLAC: the length is the stream's real sample count, and the file is checked
// the way opening it checks it (td::probeFlac). rfHz 0 = the rate the FLAC states.
QString fileSummary(const QString &path, td::InputFormat format, double rfHz);
// The same for a HiFi RF capture (its format and rate from its name or FLAC
// header); empty for no file.
QString hifiSummary(const QString &path);

// A same-clock sidecar (MISRC-GUI names) or HiFi RF capture next to the
// capture; empty when there is none.
QString guessSidecar(const QString &rfPath);
QString guessHiFi(const QString &rfPath);

// Bytes per RF sample of a raw format; 0 for FLAC.
int bytesPerSample(td::InputFormat format);

// The file-chooser filter for RF captures (withProjects: also *.tdproj).
QString rfFileFilter(bool withProjects);

} // namespace captureguess
