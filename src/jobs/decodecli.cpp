#include "jobs/decodecli.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTextStream>

#include <atomic>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <thread>

#include "app/captureguess.h"
#include "app/project.h"
#include "engine/tdcore.h"
#include "engine/tdcoreloader.h"
#include "export/exportjob.h"
#include "export/exportplan.h"
#include "jobs/jobspec.h"
#include "settings/settingsmodel.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

bool attachConsoleStreams()
{
#ifdef Q_OS_WIN
    auto valid = [](DWORD id) {
        const HANDLE h = GetStdHandle(id);
        return h && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN;
    };
    const bool out = valid(STD_OUTPUT_HANDLE), err = valid(STD_ERROR_HANDLE);
    if (!AttachConsole(ATTACH_PARENT_PROCESS))
        return out;
    if (!out)
        std::freopen("CONOUT$", "w", stdout);
    if (!err)
        std::freopen("CONOUT$", "w", stderr);
#endif
    return true;
}

namespace {

std::atomic<bool> g_stop{false};

void onSignal(int)
{
    g_stop = true;
}

void print(FILE *stream, const QString &line)
{
    std::fprintf(stream, "%s\n", line.toLocal8Bit().constData());
    std::fflush(stream);
}
void say(const QString &line) { print(stdout, line); }
void note(const QString &line) { print(stderr, line); }
int fail(const QString &msg)
{
    note(QStringLiteral("decode: ") + msg);
    return 1;
}

// A JSON object given inline or as @file.
bool jsonObject(const QString &name, QString value, QJsonObject *out, QString *error)
{
    QByteArray json = value.toUtf8();
    if (value.startsWith(QLatin1Char('@'))) {
        QFile f(value.mid(1));
        if (!f.open(QIODevice::ReadOnly)) {
            *error = QStringLiteral("--%1: cannot read %2: %3").arg(name, f.fileName(), f.errorString());
            return false;
        }
        json = f.readAll();
        if (json.startsWith("\xEF\xBB\xBF")) // Windows PowerShell writes a BOM
            json.remove(0, 3);
    }
    QJsonParseError pe;
    const QJsonDocument d = QJsonDocument::fromJson(json, &pe);
    if (!d.isObject()) {
        *error = QStringLiteral("--%1: not a JSON object: %2").arg(name, pe.errorString());
        return false;
    }
    *out = d.object();
    return true;
}

bool samePath(const QString &a, const QString &b)
{
    const QFileInfo fa(a), fb(b);
    return !a.isEmpty() && !b.isEmpty()
        && (fa.exists() && fb.exists() ? fa == fb : fa.absoluteFilePath() == fb.absoluteFilePath());
}

void writeFieldRow(QTextStream &csv, qint64 index, double rfHz, const FieldData &f)
{
    qint64 dropoutSamples = 0;
    for (const DropoutSpan &d : f.dropouts)
        dropoutSamples += d.endx - d.startx;
    auto num = [](double v) { return std::isfinite(v) ? QString::number(v, 'f', 2) : QString(); };
    csv << index << ',' << f.seqNo << ',' << f.fileLoc << ',' << QString::number(f.fileLoc / rfHz, 'f', 6) << ','
        << int(f.isFirstField) << ',' << int(f.isDuplicateField) << ',' << f.syncConf << ',' << int(f.estimatedSync) << ','
        << f.fieldPhaseId << ',' << f.burstStartLine << ',' << f.decodeFaults << ',' << f.dropouts.size() << ','
        << dropoutSamples << ',' << num(f.bPsnr) << ',' << num(f.wSnr) << '\n';
}

} // namespace

int runDecodeCli()
{
    QCommandLineParser p;
    p.setApplicationDescription(QStringLiteral(
        "Decode a range of an RF capture straight to a video file, without a window.\n"
        "Saved GUI settings are not used: only the defaults, --options and --set.\n"
        "Exit code 0 on success, 1 on failure or Ctrl+C."));
    const QCommandLineOption help({QStringLiteral("h"), QStringLiteral("help")}, QStringLiteral("Show this help."));
    p.addOptions({
        help,
        {"decode", "RF capture to decode.", "capture"},
        {"output", "Video file to write (overwritten). The export profile may change the extension.", "file"},
        {"format", "Input format (u8, s8, s16le, u16le, f32le, flac). Default: guessed from the name.", "fmt"},
        {"rate", "RF sample rate in MHz. Default: the rate a FLAC states, else guessed from the name, else 40.", "mhz"},
        {"profile", "Tape profile. Default: PAL_VHS.", "name"},
        {"options", "Decoder options as a JSON object, or @file.json.", "json"},
        {"set", "Export/GUI settings as a JSON object or @file.json, e.g. {\"export_profile\":\"h264\"}.", "json"},
        {"start", "Start at this time of the capture. Default: the beginning.", "seconds"},
        {"duration", "Decode this much. Default: to the end.", "seconds"},
        {"in", "Start at this RF sample (instead of --start).", "sample"},
        {"out", "Stop at this RF sample (instead of --duration).", "sample"},
        {"sidecar", "Sidecar audio file.", "wav"},
        {"field-log", "Write one CSV row per decoded field: index, seq_no, file_loc (RF sample), time_s, "
                      "is_first_field, is_duplicate, sync_conf, estimated_sync (placed without a vertical interval), "
                      "field_phase_id, burst_start_line, decode_faults, dropout_count, dropout_samples, b_psnr, w_snr. "
                      "Includes the few fields decoded past the end as look-ahead.", "csv"},
    });
    const bool parsed = p.parse(QCoreApplication::arguments());
    // Also `--decode --help`, where the parser takes --help as the capture.
    if (QCoreApplication::arguments().contains(QStringLiteral("--help")) || p.isSet(help)) {
        std::fputs(p.helpText().toLocal8Bit().constData(), stdout);
        return 0;
    }
    if (!parsed)
        return fail(p.errorText() + QStringLiteral(" (see --decode --help)"));
    if (!p.positionalArguments().isEmpty())
        return fail(QStringLiteral("unexpected argument %1").arg(p.positionalArguments().first()));
    const QString capture = p.value("decode"), output = p.value("output");
    if (capture.isEmpty() || output.isEmpty())
        return fail(QStringLiteral("--decode <capture> and --output <file> are both needed"));
    if (p.isSet("in") && p.isSet("start"))
        return fail(QStringLiteral("give --start or --in, not both"));
    if (p.isSet("out") && p.isSet("duration"))
        return fail(QStringLiteral("give --duration or --out, not both"));
    if (!QFileInfo(capture).isFile())
        return fail(QStringLiteral("%1: no such file").arg(capture));

    QString error;
    if (!tdcore_dyn::ensureLoaded(&error))
        return fail(error);

    Project project;
    project.rfPath = QFileInfo(capture).absoluteFilePath();
    td::InputFormat format = td::InputFormat::Flac;
    double rfHz = 40e6;
    td::guessFormat(project.rfPath, &format, &rfHz);
    if (!captureguess::applyInputArguments(project.rfPath, p.value("format"), p.value("rate"), true, &format, &rfHz, &error))
        return fail(error);
    project.format = td::formatName(format);
    project.rfHz = rfHz;
    project.profile = p.isSet("profile") ? p.value("profile") : QStringLiteral("PAL_VHS");
    if (!td::profileNames().contains(project.profile))
        return fail(QStringLiteral("unknown profile %1 (one of: %2)").arg(project.profile, td::profileNames().join(QStringLiteral(", "))));

    // --set, then --options on top, as in the scripted mode.
    SettingsModel schema;
    schema.loadBuiltinSchemas();
    for (const char *name : {"set", "options"}) {
        if (!p.isSet(name))
            continue;
        QJsonObject o;
        if (!jsonObject(QLatin1String(name), p.value(name), &o, &error))
            return fail(error);
        for (auto it = o.begin(); it != o.end(); ++it) {
            if (!schema.def(it.key()))
                return fail(QStringLiteral("--%1: unknown setting \"%2\"").arg(QLatin1String(name), it.key()));
            project.settings.insert(it.key(), it.value());
        }
    }
    if (p.isSet("sidecar")) {
        ProjectTrack t;
        t.path = QFileInfo(p.value("sidecar")).absoluteFilePath();
        t.title = QStringLiteral("Track 1");
        project.tracks.push_back(t);
    }

    // Range in RF samples.
    ExportRange range;
    auto number = [&](const char *name, double *v) {
        bool ok = false;
        *v = p.value(name).toDouble(&ok);
        return ok && std::isfinite(*v) && *v >= 0;
    };
    double v = 0;
    if (p.isSet("start") || p.isSet("in")) {
        const char *name = p.isSet("start") ? "start" : "in";
        if (!number(name, &v))
            return fail(QStringLiteral("--%1: not a position: %2").arg(QLatin1String(name), p.value(name)));
        range.in = quint64(p.isSet("start") ? std::llround(v * rfHz) : std::llround(v));
    }
    if (p.isSet("duration") || p.isSet("out")) {
        const char *name = p.isSet("duration") ? "duration" : "out";
        if (!number(name, &v))
            return fail(QStringLiteral("--%1: not a position: %2").arg(QLatin1String(name), p.value(name)));
        range.out = p.isSet("duration") ? range.in + quint64(std::llround(v * rfHz)) : quint64(std::llround(v));
        if (range.out <= range.in)
            return fail(QStringLiteral("empty range"));
    }

    JobContext ctx;
    if (!openJobContext(makeJobSpec(project, range, QFileInfo(output).absoluteFilePath()), &ctx, &error))
        return fail(error);
    const quint64 length = ctx.export_.source->lengthSamples();
    if (length && range.in >= length)
        return fail(QStringLiteral("the start is past the end of the capture (%1 s)").arg(length / rfHz, 0, 'f', 1));
    if (length && ctx.export_.range.out > length)
        ctx.export_.range.out = 0; // to the end
    const QString warnings = ctx.export_.source->warnings();
    if (!warnings.isEmpty())
        note(QStringLiteral("warning: ") + warnings);

    ExportSettings es;
    QStringList command;
    if (!prepareExport(ctx.export_, ctx.export_.range, ctx.output, {}, &es, &command, &error))
        return fail(error);
    if (samePath(es.outputPath, capture) || samePath(es.outputPath, p.value("sidecar")))
        return fail(QStringLiteral("the output would overwrite an input: %1").arg(es.outputPath));

    QFile logFile(p.value("field-log"));
    QTextStream csv(&logFile);
    if (p.isSet("field-log")) {
        if (samePath(logFile.fileName(), capture) || samePath(logFile.fileName(), p.value("sidecar"))
            || samePath(logFile.fileName(), es.outputPath))
            return fail(QStringLiteral("--field-log would overwrite an input or the output"));
        if (!logFile.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
            return fail(QStringLiteral("cannot write %1: %2").arg(logFile.fileName(), logFile.errorString()));
        csv << "index,seq_no,file_loc,time_s,is_first_field,is_duplicate,sync_conf,estimated_sync,field_phase_id,"
               "burst_start_line,decode_faults,dropout_count,dropout_samples,b_psnr,w_snr\n";
    }
    qint64 decoded = 0, estimated = 0;
    es.onField = [&](const FieldData &f) {
        if (logFile.isOpen()) {
            writeFieldRow(csv, decoded, rfHz, f);
            csv.flush();
        }
        ++decoded;
        estimated += f.estimatedSync ? 1 : 0;
    };

    say(QStringLiteral("input: %1 (%2, %3 MHz, %4), samples %5 to %6")
            .arg(project.rfPath, project.format)
            .arg(rfHz / 1e6)
            .arg(project.profile)
            .arg(range.in)
            .arg(ctx.export_.range.out ? QString::number(ctx.export_.range.out) : QStringLiteral("the end")));
    say(QStringLiteral("output: %1").arg(es.outputPath));
    say(QStringLiteral("ffmpeg: %1").arg(command.join(QLatin1Char(' '))));

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
#ifdef SIGBREAK
    std::signal(SIGBREAK, onSignal);
#endif
    if (g_stop)
        return fail(QStringLiteral("cancelled"));
    ExportJob job(ctx.export_.source, ctx.export_.spec, es);
    QElapsedTimer since;
    since.start();
    QObject::connect(&job, &ExportJob::progress, [&](double f, qint64 frames, double fps) {
        if (since.elapsed() < 2000 && f < 1.0)
            return;
        since.restart();
        note(QStringLiteral("progress: %1 %  %2 frames  %3 fps").arg(f * 100, 0, 'f', 1).arg(frames).arg(fps, 0, 'f', 1));
    });
    QObject::connect(&job, &ExportJob::message, [](const QString &m) { note(m); });
    std::atomic<bool> running{true};
    std::thread watch([&] {
        while (running) {
            if (g_stop) {
                job.cancel();
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    });
    const ExportResult r = job.run();
    running = false;
    watch.join();

    if (!r.ok) {
        // With Ctrl+C ffmpeg gets the signal too and may fail first.
        if (r.cancelled || g_stop)
            return fail(QStringLiteral("cancelled; %1 is incomplete").arg(es.outputPath));
        if (!r.ffmpegLog.isEmpty())
            note(r.ffmpegLog.right(3000));
        return fail(r.error);
    }
    say(QStringLiteral("done: %1 frames (%2 black, %3 repeated, %4 incomplete dropped), %5 fields decoded, "
                       "%6 with estimated sync, %7 audio samples, %8 s, %9 fps")
            .arg(r.frames)
            .arg(r.blackFrames)
            .arg(r.repeatedFrames)
            .arg(r.droppedFrames)
            .arg(decoded)
            .arg(estimated)
            .arg(r.audioFrames)
            .arg(r.seconds, 0, 'f', 1)
            .arg(r.frames / std::max(1e-3, r.seconds), 0, 'f', 1));
    return 0;
}
