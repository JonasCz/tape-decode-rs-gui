#include "app/captureguess.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QRegularExpression>

namespace captureguess {

namespace {
QString tr(const char *s)
{
    return QCoreApplication::translate("captureguess", s);
}

// The timeline's time format: 00:01:02.500.
QString durationText(double seconds)
{
    const qint64 ms = qint64(seconds * 1000 + 0.5);
    const qint64 t = ms / 1000;
    return QStringLiteral("%1:%2:%3.%4")
        .arg(t / 3600, 2, 10, QLatin1Char('0'))
        .arg((t / 60) % 60, 2, 10, QLatin1Char('0'))
        .arg(t % 60, 2, 10, QLatin1Char('0'))
        .arg(ms % 1000, 3, 10, QLatin1Char('0'));
}

// The capture's base name as MISRC-GUI builds it ("rfA_<base>_12-bit.flac",
// "<base>_<tag>_8-bit_20msps.u8"), or empty for other names.
QString misrcBaseName(const QString &rfPath)
{
    static const QRegularExpression rf(QStringLiteral("^(?:rf[ab]_(.+)|(.+)_[^_]+)_(?:8|12|16)-bit(?:_[0-9.]+msps)?\\.[a-z0-9]+$"),
                                       QRegularExpression::CaseInsensitiveOption);
    const auto m = rf.match(QFileInfo(rfPath).fileName());
    if (!m.hasMatch())
        return QString();
    return m.captured(1).isEmpty() ? m.captured(2) : m.captured(1);
}

// The name a capture's audio files start with ("<base>_..."): its MISRC-GUI
// base name, else its file name without the extension.
QString captureBaseName(const QString &rfPath)
{
    const QString base = misrcBaseName(rfPath);
    return base.isEmpty() ? QFileInfo(rfPath).completeBaseName() : base;
}

// The base names of the RF captures in `dir` (HiFi RF captures belong to one
// of them and are left out).
QStringList captureBases(const QDir &dir)
{
    const QStringList rfPatterns{QStringLiteral("*.flac"), QStringLiteral("*.u8"),  QStringLiteral("*.s8"),
                                 QStringLiteral("*.s16"),  QStringLiteral("*.u16"), QStringLiteral("*.f32"),
                                 QStringLiteral("*.raw"),  QStringLiteral("*.bin"), QStringLiteral("*.lds"),
                                 QStringLiteral("*.ldf")};
    QStringList bases;
    for (const QString &f : dir.entryList(rfPatterns, QDir::Files))
        if (!f.contains(QStringLiteral("hifi"), Qt::CaseInsensitive))
            bases << captureBaseName(dir.filePath(f));
    return bases;
}

// The capture a file next to the captures belongs to: the longest base name
// it starts with ("<base>_..."); empty when it starts with none.
QString ownerBase(const QString &fileName, const QStringList &bases)
{
    QString owner;
    for (const QString &b : bases)
        if (!b.isEmpty() && b.size() > owner.size() && fileName.startsWith(b + QLatin1Char('_'), Qt::CaseInsensitive))
            owner = b;
    return owner;
}
} // namespace

int bytesPerSample(td::InputFormat f)
{
    switch (f) {
    case td::InputFormat::U8:
    case td::InputFormat::S8: return 1;
    case td::InputFormat::S16LE:
    case td::InputFormat::U16LE: return 2;
    case td::InputFormat::F32LE: return 4;
    case td::InputFormat::Flac: return 0;
    }
    return 0;
}

InputGuess guessInput(const QString &path, td::InputFormat format, double rfHz)
{
    InputGuess g;
    g.format = format;
    g.rfHz = rfHz;
    td::InputFormat fmt = format;
    double hz = rfHz;
    if (path.isEmpty() || !td::guessFormat(path, &fmt, &hz))
        return g;
    td::InputFormat f2 = fmt;
    double stated = 0;
    td::guessStatedFormat(path, &f2, &stated);
    g.format = fmt;
    // A FLAC states its RF rate (MISRC-GUI's RF_SAMPLE_RATE tag or kHz
    // header); that beats the name.
    td::FlacInfo info;
    if (fmt == td::InputFormat::Flac && QFileInfo(path).isFile()
        && td::probeFlac(path, 0, &info, nullptr) != td::FlacCheck::Unreadable && info.statedRfHz > 0) {
        g.rfHz = info.statedRfHz;
        g.from = InputGuess::From::FlacHeader;
    } else {
        g.rfHz = hz; // (guessFormat leaves it alone when the name has no rate)
        g.from = stated > 0 ? InputGuess::From::Name : InputGuess::From::NameNoRate;
    }
    return g;
}

QString hintText(const InputGuess &g, const QString &path)
{
    if (path.isEmpty())
        return QString();
    switch (g.from) {
    case InputGuess::From::FlacHeader: return QString(); // nothing to check: the FLAC states its rate
    case InputGuess::From::Name: return tr("Format and rate guessed from the name: check them.");
    case InputGuess::From::NameNoRate: return tr("Format guessed from the name; no rate in it, last rate kept: check it.");
    case InputGuess::From::Nothing: break;
    }
    return tr("Nothing guessed from the name; last format and rate used: check them.");
}

QString fileSummary(const QString &path, td::InputFormat fmt, double rfHz, bool withFormat)
{
    const QFileInfo fi(path);
    if (path.isEmpty() || !fi.isFile())
        return QString();
    const QString size = QLocale().formattedDataSize(fi.size(), 1, QLocale::DataSizeSIFormat);
    if (fmt == td::InputFormat::Flac) {
        td::FlacInfo info;
        QString error;
        switch (td::probeFlac(path, rfHz, &info, &error)) {
        case td::FlacCheck::Unreadable:
            return tr("%1 · not readable as FLAC: %2").arg(size, error);
        case td::FlacCheck::Rejected:
            return tr("%1 · cannot be opened: %2").arg(size, error);
        case td::FlacCheck::Ok:
            break;
        }
        // Header or tags that disagree with the stream: it opens, but say so.
        const QString warn = error.isEmpty() ? QString() : tr(" · warning: %1").arg(error.split(QLatin1Char('\n')).join(QStringLiteral("; ")));
        const double hz = rfHz > 0 ? rfHz : info.statedRfHz;
        // Untagged kHz-rate FLAC: an unfinalized MISRC-GUI capture or an ld-decode .ldf.
        const QString kind = info.misrc ? (info.misrcTags ? tr("MISRC-GUI FLAC") : tr("FLAC, rate stored / 1000")) : tr("FLAC");
        if (withFormat)
            return tr("%1 · %2 · %3, %4-bit, %5 MHz")
                       .arg(size, durationText(double(info.lenSamples) / hz), kind)
                       .arg(info.bitsPerSample)
                       .arg(hz / 1e6, 0, 'g', 6)
                + warn;
        return tr("%1 · %2 · %3, %4-bit").arg(size, durationText(double(info.lenSamples) / hz), kind).arg(info.bitsPerSample) + warn;
    }
    const int bps = bytesPerSample(fmt);
    if (bps <= 0 || rfHz <= 0)
        return size;
    // The format and rate are in the fields above; with them, the length.
    if (withFormat)
        return tr("%1 · %2 · %3, %4 MHz").arg(size, durationText(double(fi.size()) / bps / rfHz), td::formatName(fmt)).arg(rfHz / 1e6, 0, 'g', 6);
    return tr("%1 · %2").arg(size, durationText(double(fi.size()) / bps / rfHz));
}

QString hifiSummary(const QString &path)
{
    if (path.isEmpty() || !QFileInfo(path).isFile())
        return QString();
    // The HiFi RF capture has its own format and rate: from its name (FLAC: its header).
    td::InputFormat hf = td::InputFormat::Flac;
    double hz = 0;
    if (!td::guessStatedFormat(path, &hf, &hz))
        return tr("Format not recognised from its name");
    if (hf != td::InputFormat::Flac && hz <= 0) // FLAC: fileSummary uses the rate it states
        return tr("%1, rate not in its name").arg(td::formatName(hf));
    return fileSummary(path, hf, hz, true);
}

// MISRC-GUI writes its audio as "<base>[_tag]_stereo_ch1_ch2.wav" (the audio
// pair), "..._stereo_ch3_ch4.wav", "..._quad_4ch.wav" and
// "<base>[_label]_audio_ch<n>.wav"; its clockgen profile labels channel 3
// "headswitch". Preference: the ch1/ch2 pair, a "*baseband*.wav" (a common user
// tag), then a single "*audio*.wav" channel; head-switch files never; files of
// the same capture (base name) first, then files of no capture in the folder.
// Files named after another capture next to it are never taken: they are that
// capture's audio, not this one's.
QString guessSidecar(const QString &rfPath)
{
    if (rfPath.isEmpty())
        return QString();
    const QDir dir = QFileInfo(rfPath).absoluteDir();
    const QString base = captureBaseName(rfPath);
    QStringList bases = captureBases(dir);
    bases << base;
    const QStringList wavs = dir.entryList({QStringLiteral("*.wav")}, QDir::Files, QDir::Name);
    const QStringList patterns{QStringLiteral("*_stereo_ch1_ch2.wav"), QStringLiteral("*baseband*.wav"), QStringLiteral("*audio*.wav")};
    for (const bool sameCapture : {true, false}) {
        if (sameCapture && base.isEmpty())
            continue;
        for (const QString &pattern : patterns) {
            const QRegularExpression re(QRegularExpression::wildcardToRegularExpression(pattern),
                                        QRegularExpression::CaseInsensitiveOption);
            for (const QString &w : wavs) {
                if (w.contains(QStringLiteral("headswitch"), Qt::CaseInsensitive) || !re.match(w).hasMatch())
                    continue;
                const QString owner = ownerBase(w, bases);
                if (sameCapture ? owner.compare(base, Qt::CaseInsensitive) != 0 : !owner.isEmpty())
                    continue;
                return dir.filePath(w);
            }
        }
    }
    return QString();
}

// MISRC-GUI: "<base>[_tag]_hifi_rf_16-bit_8.000msps.flac" from the SDR HiFi
// path, or an RF channel tagged "hifi". The same capture's first, then one of
// no capture in the folder (never another capture's).
QString guessHiFi(const QString &rfPath)
{
    if (rfPath.isEmpty())
        return QString();
    const QDir dir = QFileInfo(rfPath).absoluteDir();
    const QString base = captureBaseName(rfPath);
    QStringList bases = captureBases(dir);
    bases << base;
    const QStringList rfs = dir.entryList({QStringLiteral("*hifi*.flac"), QStringLiteral("*hifi*.u8"), QStringLiteral("*hifi*.s8"),
                                           QStringLiteral("*hifi*.s16"), QStringLiteral("*hifi*.u16")},
                                          QDir::Files, QDir::Name);
    for (const bool sameCapture : {true, false}) {
        if (sameCapture && base.isEmpty())
            continue;
        for (const QString &r : rfs) {
            if (QFileInfo(dir.filePath(r)) == QFileInfo(rfPath))
                continue;
            const QString owner = ownerBase(r, bases);
            if (sameCapture ? owner.compare(base, Qt::CaseInsensitive) != 0 : !owner.isEmpty())
                continue;
            return dir.filePath(r);
        }
    }
    return QString();
}

QString rfFileFilter(bool withProjects)
{
    const QString rf = tr("RF captures (*.flac *.u8 *.s8 *.s16 *.u16 *.f32 *.raw *.bin *.lds *.ldf)");
    return withProjects ? tr("%1;;Projects (*.tdproj);;All files (*)").arg(rf) : tr("%1;;All files (*)").arg(rf);
}

bool applyInputArguments(const QString &path, const QString &formatArg, const QString &rateArg, bool probeFlacRate,
                         td::InputFormat *format, double *rfHz, QString *error)
{
    if (!formatArg.isEmpty() && !td::formatFromName(formatArg, format)) {
        *error = QStringLiteral("unknown format %1").arg(formatArg);
        return false;
    }
    if (!rateArg.isEmpty()) {
        *rfHz = rateArg.toDouble() * 1e6;
        if (!(*rfHz > 0)) {
            *error = QStringLiteral("bad rate %1").arg(rateArg);
            return false;
        }
    } else if (*format == td::InputFormat::Flac && probeFlacRate) {
        // A FLAC states its own RF rate (MISRC-GUI tag or kHz header), as in the Source panel.
        td::FlacInfo info;
        if (td::probeFlac(path, 0, &info, nullptr) != td::FlacCheck::Unreadable && info.statedRfHz > 0)
            *rfHz = info.statedRfHz;
    }
    return true;
}

} // namespace captureguess
