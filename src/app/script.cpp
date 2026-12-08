#include "app/script.h"

#include <QAction>
#include <QDialog>
#include <QJsonObject>
#include <QApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QDockWidget>
#include <QScreen>
#include <QTabWidget>
#include <QThread>
#include <QTimer>
#include <QJsonValue>
#include <QTextStream>

#include "app/audiotracksdialog.h"
#include "app/mainwindow.h"
#include "app/sourcepanel.h"
#include "engine/previewengine.h"
#include "engine/playback.h"
#include "export/exportdialog.h"
#include "export/exportplan.h"
#include "app/project.h"
#include "jobs/jobqueue.h"
#include "jobs/jobspec.h"
#include "jobs/jobswindow.h"
#include "export/exportjob.h"
#include "settings/settingsmodel.h"
#include "audio/audioengine.h"
#include <QJsonDocument>
#include "widgets/scopes.h"
#include "widgets/timeline.h"
#include "widgets/videoview.h"

namespace script {

template <typename F> bool waitUntil(F cond, int timeoutMs)
{
    QElapsedTimer t;
    t.start();
    while (!cond()) {
        if (t.elapsed() > timeoutMs)
            return false;
        QApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    // Let queued paint events through.
    for (int i = 0; i < 5; ++i)
        QApplication::processEvents(QEventLoop::AllEvents, 20);
    return true;
}

// Event-loop stalls while alive: the longest gap between ticks of a 1 ms
// timer (waitUntil() itself sleeps up to ~5 ms between event batches).
struct StallMeter
{
    QElapsedTimer clock;
    QTimer ticker;
    qint64 last = 0, maxGap = 0;
    StallMeter()
    {
        clock.start();
        ticker.setInterval(1);
        QObject::connect(&ticker, &QTimer::timeout, [this] {
            const qint64 now = clock.elapsed();
            maxGap = std::max(maxGap, now - last);
            last = now;
        });
        ticker.start();
    }
};

void addOptions(QCommandLineParser &p)
{
    p.addOptions({
        {"open", "Open an RF capture.", "path"},
        {"choose", "Open an RF capture or project as if chosen in the GUI (File > Open): format, rate and audio guessed as the Source panel does; --format/--rate then reopen it with those values.", "path"},
        {"format", "Input format (u8, s8, s16le, u16le, f32le, flac). Default: guessed.", "fmt"},
        {"rate", "RF sample rate in MHz. Default: the rate a FLAC states, else guessed from the name, else 40.", "mhz"},
        {"profile", "Tape profile. Default: PAL_VHS.", "name"},
        {"options", "Decoder options as a JSON object.", "json"},
        {"sidecar", "Sidecar audio file.", "path"},
        {"hifi", "HiFi RF capture as an audio track (repeatable).", "path"},
        {"hifi-format", "HiFi RF format (u8, s8, s16le, u16le, f32le, flac). Default: guessed.", "fmt"},
        {"hifi-rate", "HiFi RF sample rate in Hz (e.g. 5e6). Default: the rate a FLAC states, else from the file name.", "hz"},
        {"hifi-options", "HiFi decoder options as a JSON object (e.g. {\"expander\":false}).", "json"},
        {"seek", "Seek to an RF sample.", "sample"},
        {"seek-time", "Seek to an RF time in seconds.", "seconds"},
        {"settle", "Wait this long (ms) after seeking, before stepping.", "ms"},
        {"step", "Step forward N frames after seeking (negative: back).", "n"},
        {"picture", "frame | split | first | second | stretched", "mode"},
        {"source", "decoded | luma | chroma", "mode"},
        {"range", "active | full", "mode"},
        {"scope", "Scope view: 0 waveform, 1 line scope, 2 vectorscope, 3 waveform + vectorscope.", "n"},
        {"scope-line", "Show this frame line (1-based) in the line scope (as a click on the picture).", "n"},
        {"in", "Set the in point (RF sample).", "sample"},
        {"out", "Set the out point (RF sample).", "sample"},
        {"play-seconds", "Press Play for N seconds of wall-clock time and report timings.", "n"},
        {"play-buffer", "Playback buffer in seconds for --play-seconds (the playback_buffer_seconds setting).", "s"},
        {"settings-burst", "Change a setting through the values in turn (key:v1,v2,...) and report the UI-thread "
                           "stalls and the time until the last value's frame is shown.", "spec"},
        {"burst-interval", "Milliseconds between --settings-burst changes (default 30).", "ms"},
        {"repaint-bench", "Repaint the whole main window N times (as on window activation) and report the time.", "n"},
        {"enqueue", "Add an export job for the in/out range (or everything) to this .tdjobs queue file.", "queue"},
        {"output", "Output file for --enqueue.", "path"},
        {"export", "Export the in/out range (or everything) to this file and report.", "path"},
        {"set", "Set GUI/export settings from a JSON object (e.g. {\"export_profile\":\"h264\"}).", "json"},
        {"show-jobs", "Open the Jobs window on the --enqueue queue (or the default) and save its screenshot.", "png"},
        {"show-export", "Open the export window and save its screenshot to this file.", "png"},
        {"show-audio-tracks", "Open the audio tracks dialog and save its screenshot to this file.", "png"},
        {"wait", "Wait this long (ms) before screenshots.", "ms"},
        {"screenshot", "Save a screenshot of the main window.", "png"},
        {"frame-png", "Save the displayed frame image.", "png"},
        {"quit", "Quit after the scripted steps."},
        {"selftest", "Open the sample slice from $TDGUI_SAMPLE_DIR, seek and check rendering; exit 0 on success."},
        {"show-preferences", "Open the Preferences dialog and save its screenshot to this file.", "png"},
    });
}

bool wanted(const QCommandLineParser &p)
{
    return p.isSet("open") || p.isSet("choose") || p.isSet("selftest") || p.isSet("screenshot") || p.isSet("show-preferences");
}

static int fail(const QString &msg)
{
    QTextStream(stderr) << "script: " << msg << "\n";
    return 2;
}

static bool showPreferences(MainWindow *w, const QString &png)
{
    w->showPreferences();
    waitUntil([] { return false; }, 400);
    QDialog *d = nullptr;
    for (QDialog *c : w->findChildren<QDialog *>())
        if (c->isVisible() && c->windowTitle() == QObject::tr("Preferences"))
            d = c;
    return d && d->grab().save(png);
}

int run(MainWindow *w, const QCommandLineParser &p)
{
    QTextStream out(stdout);
    if (!p.isSet("open") && !p.isSet("choose") && !p.isSet("selftest")) {
        // Nothing to open: the empty window.
        waitUntil([] { return false; }, p.isSet("wait") ? p.value("wait").toInt() : 300);
        if (p.isSet("screenshot") && !w->grab().save(p.value("screenshot")))
            return fail(QStringLiteral("cannot save %1").arg(p.value("screenshot")));
        if (p.isSet("show-preferences") && !showPreferences(w, p.value("show-preferences")))
            return fail(QStringLiteral("cannot save %1").arg(p.value("show-preferences")));
        return p.isSet("quit") ? 0 : -1;
    }
    OpenRequest req;
    if (p.isSet("selftest")) {
        const QString dir = qEnvironmentVariable("TDGUI_SAMPLE_DIR");
        req.path = dir + QStringLiteral("/slice_10s_3s.s16");
        if (dir.isEmpty() || !QFileInfo::exists(req.path)) {
            QTextStream(stderr) << "selftest skipped: needs $TDGUI_SAMPLE_DIR/slice_10s_3s.s16\n";
            return 77; // ctest SKIP_RETURN_CODE
        }
        req.format = td::InputFormat::S16LE;
        req.rfHz = 40e6;
    } else if (p.isSet("choose")) {
        req.path = p.value("choose");
    } else {
        req.path = p.value("open");
        td::guessFormat(req.path, &req.format, &req.rfHz);
    }
    if (p.isSet("format") && !td::formatFromName(p.value("format"), &req.format))
        return fail(QStringLiteral("unknown format %1").arg(p.value("format")));
    if (p.isSet("rate")) {
        req.rfHz = p.value("rate").toDouble() * 1e6;
    } else if (req.format == td::InputFormat::Flac && !p.isSet("selftest")) {
        // A FLAC states its own RF rate (MISRC-GUI tag or kHz header), as in the Source panel.
        td::FlacInfo info;
        if (td::probeFlac(req.path, 0, &info, nullptr) != td::FlacCheck::Unreadable && info.statedRfHz > 0)
            req.rfHz = info.statedRfHz;
    }
    if (p.isSet("profile"))
        req.profile = p.value("profile");
    if (p.isSet("options"))
        req.optionsJson = p.value("options").toUtf8();
    req.sidecar = p.value("sidecar");
    for (const QString &path : p.values("hifi")) {
        OpenRequest::HiFi h;
        h.path = path;
        HiFiSource::guess(path, &h.params);
        if (p.isSet("hifi-format") && !td::formatFromName(p.value("hifi-format"), &h.params.format))
            return fail(QStringLiteral("unknown HiFi format %1").arg(p.value("hifi-format")));
        if (p.isSet("hifi-rate"))
            h.params.rfHz = p.value("hifi-rate").toDouble();
        if (!(h.params.rfHz > 0))
            return fail(QStringLiteral("%1: neither the name nor the file states a sample rate; give --hifi-rate").arg(path));
        if (p.isSet("hifi-options")) {
            QJsonParseError pe;
            const QJsonDocument d = QJsonDocument::fromJson(p.value("hifi-options").toUtf8(), &pe);
            if (!d.isObject())
                return fail(QStringLiteral("--hifi-options: %1").arg(pe.errorString()));
            h.params.options = d.object();
        }
        req.hifi << h;
    }

    if (p.isSet("set")) {
        // One by one: machine-level keys (threads, ffmpeg path) apply too.
        const QJsonObject set = QJsonDocument::fromJson(p.value("set").toUtf8()).object();
        for (auto it = set.begin(); it != set.end(); ++it)
            w->settings()->setValue(it.key(), it.value());
    }
    PreviewEngine *e = w->engine();
    QElapsedTimer timer;
    timer.start();
    QString error;
    if (p.isSet("choose")) {
        w->openFile(req.path);
        if (!e->source()) {
            if (p.isSet("screenshot")) { // what the window shows for it
                waitUntil([] { return false; }, 300);
                w->grab().save(p.value("screenshot"));
            }
            return fail(QStringLiteral("could not open %1").arg(req.path));
        }
        SourcePanel *sp = w->sourcePanel();
        out << "chose: " << td::formatName(sp->format()) << " " << sp->rfHz() / 1e6 << " MHz\n" << Qt::flush;
        if (p.isSet("format") || p.isSet("rate")) {
            // As if changed in the Source panel: reopen with them.
            if (!waitUntil([&] { return e->currentFrame() != nullptr; }, 60000))
                return fail(QStringLiteral("no frame after open"));
            sp->setInput(sp->path(), p.isSet("format") ? req.format : sp->format(), p.isSet("rate") ? req.rfHz : sp->rfHz());
            emit sp->inputChanged();
            out << "reopened: " << td::formatName(sp->format()) << " " << sp->rfHz() / 1e6 << " MHz\n" << Qt::flush;
        }
    } else if (!w->openCapture(req, &error)) {
        return fail(error);
    }
    if (!waitUntil([&] { return e->currentFrame() != nullptr; }, 60000))
        return fail(QStringLiteral("no frame after open"));
    out << "opened: first frame at sample " << e->currentFrame()->begin << " after " << timer.elapsed() << " ms\n" << Qt::flush;
    for (const AudioTrack &t : w->audio()->tracks())
        out << "audio track: " << (t.isHiFi() ? "hifi " : "sidecar ") << t.path << " " << t.source->sampleRate() << " Hz "
            << t.source->channels() << " ch " << t.source->frames() << " frames\n" << Qt::flush;

    if (p.isSet("picture")) {
        const QStringList modes{"frame", "split", "first", "second", "stretched"};
        w->view()->setPicture(VideoView::Picture(std::max(0, int(modes.indexOf(p.value("picture"))))));
    }
    if (p.isSet("range"))
        w->view()->setRange(p.value("range") == QLatin1String("full") ? VideoView::Range::Full : VideoView::Range::Active);
    if (p.isSet("source")) {
        RenderSettings s = e->renderSettings();
        const QString v = p.value("source");
        s.source = v == QLatin1String("luma") ? RenderSettings::Source::LumaOnly
            : v == QLatin1String("chroma")    ? RenderSettings::Source::ChromaOnly
                                              : RenderSettings::Source::Decoded;
        e->setRenderSettings(s);
    }
    if (p.isSet("in"))
        w->timeline()->setInPoint(p.value("in").toULongLong());
    if (p.isSet("out"))
        w->timeline()->setOutPoint(p.value("out").toULongLong());

    quint64 target = 0;
    bool doSeek = false;
    if (p.isSet("seek")) {
        target = p.value("seek").toULongLong();
        doSeek = true;
    } else if (p.isSet("seek-time")) {
        target = quint64(p.value("seek-time").toDouble() * req.rfHz);
        doSeek = true;
    } else if (p.isSet("selftest")) {
        target = quint64(1.5 * req.rfHz);
        doSeek = true;
    }
    if (doSeek) {
        timer.restart();
        StallMeter stalls;
        w->seekTo(target);
        if (!waitUntil([&] { return e->waitForFrame(0); }, 60000))
            return fail(QStringLiteral("seek to %1 timed out").arg(target));
        FramePtr f = e->currentFrame();
        out << "seek " << target << ": frame [" << f->begin << ", " << f->end << ") after " << timer.elapsed()
            << " ms, event loop max stall " << stalls.maxGap << " ms\n" << Qt::flush;
        if (p.isSet("selftest") && !(f->begin <= target + quint64(2 * e->videoParams().rfSamplesPerField) && f->end > target - std::min<quint64>(target, 1)))
            return fail(QStringLiteral("seek landed on the wrong frame"));
    }
    if (p.isSet("settle")) {
        StallMeter stalls;
        waitUntil([] { return false; }, p.value("settle").toInt());
        out << "settle: event loop max stall " << stalls.maxGap << " ms\n" << Qt::flush;
    }
    const int steps = p.isSet("step") ? p.value("step").toInt() : (p.isSet("selftest") ? 3 : 0);
    for (int i = 0; i < std::abs(steps); ++i) {
        const quint64 before = e->currentFrame()->begin;
        timer.restart();
        if (steps > 0)
            e->stepForward();
        else
            e->stepBack();
        if (!waitUntil([&] { return e->waitForFrame(0) && e->currentFrame()->begin != before; }, 60000))
            return fail(QStringLiteral("step %1 timed out").arg(i));
        out << "step: frame at " << e->currentFrame()->begin << " after " << timer.elapsed() << " ms\n" << Qt::flush;
    }
    if (p.isSet("settings-burst")) {
        const QString spec = p.value("settings-burst");
        const QString key = spec.section(QLatin1Char(':'), 0, 0);
        const QStringList values = spec.section(QLatin1Char(':'), 1).split(QLatin1Char(','), Qt::SkipEmptyParts);
        const int interval = p.isSet("burst-interval") ? p.value("burst-interval").toInt() : 30;
        StallMeter stalls;
        int shown = 0;
        auto conn = QObject::connect(e, &PreviewEngine::frameChanged, [&shown] { ++shown; });
        qint64 maxSet = 0;
        for (const QString &v : values) {
            bool isNum = false;
            const double d = v.toDouble(&isNum);
            const QJsonValue jv = isNum ? QJsonValue(d) : v == QLatin1String("true") ? QJsonValue(true)
                : v == QLatin1String("false")                                         ? QJsonValue(false)
                                                                                      : QJsonValue(v);
            QElapsedTimer c;
            c.start();
            w->settings()->setValue(key, jv);
            maxSet = std::max(maxSet, c.elapsed());
            waitUntil([] { return false; }, interval);
        }
        timer.restart();
        const SettingDef *def = w->settings()->def(key);
        if (def && def->consumer == QLatin1String("decoder"))
            waitUntil([] { return false; }, 400); // past the decoder-settings debounce
        const bool ok = waitUntil([&] { return e->waitForFrame(0); }, 60000);
        QObject::disconnect(conn);
        out << "settings burst " << key << " x" << values.size() << ": setValue max " << maxSet << " ms, event loop max stall "
            << stalls.maxGap << " ms, " << shown << " frames shown, last value's frame " << (ok ? "after " : "not shown after ")
            << timer.elapsed() << " ms since the last change\n" << Qt::flush;
    }
    if (p.isSet("play-buffer"))
        w->settings()->setValue(QStringLiteral("playback_buffer_seconds"), p.value("play-buffer").toInt());
    if (p.isSet("play-seconds")) {
        if (p.isSet("scope"))
            w->scopes()->setView(ScopesPanel::View(p.value("scope").toInt()));
        PlaybackController *pc = w->playback();
        StallMeter stalls;
        int shown = 0;
        auto conn = QObject::connect(e, &PreviewEngine::frameChanged, [&shown] { ++shown; });
        QElapsedTimer t;
        t.start();
        qint64 startedAt = -1;
        auto conn2 = QObject::connect(pc, &PlaybackController::stateChanged, [&](PlaybackController::State st) {
            if (st == PlaybackController::State::Playing && startedAt < 0)
                startedAt = t.elapsed();
        });
        int underruns = 0;
        auto conn3 = QObject::connect(pc, &PlaybackController::bufferingProgress, [&](double secs, double target, int b, int need) {
            static qint64 last = -1000;
            if (t.elapsed() - last > 1000) {
                last = t.elapsed();
                out << "buffering: " << secs << "/" << target << " s (" << b << "/" << need << " frames)\n" << Qt::flush;
            }
        });
        auto conn4 = QObject::connect(pc, &PlaybackController::underrun, [&] { ++underruns; });
        pc->play();
        waitUntil([] { return false; }, int(p.value("play-seconds").toDouble() * 1000));
        pc->stop();
        QObject::disconnect(conn4);
        out << "playback: buffer " << pc->bufferSeconds() << " s, ran dry (re-buffered) " << underruns << " times\n";
        QObject::disconnect(conn);
        QObject::disconnect(conn2);
        QObject::disconnect(conn3);
        out << "playback: started after " << startedAt << " ms, " << shown << " frames shown in "
            << (t.elapsed() - std::max<qint64>(0, startedAt)) << " ms (decode " << e->framesPerSecond() << " fps), event loop max stall "
            << stalls.maxGap << " ms\n";
    }
    if (p.isSet("enqueue")) {
        ExportRange r;
        r.in = w->timeline()->hasIn() ? w->timeline()->inPoint() : 0;
        r.out = w->timeline()->hasOut() ? w->timeline()->outPoint() : 0;
        QueueJob job;
        job.name = QFileInfo(p.value("output")).fileName();
        job.output = p.value("output");
        job.spec = makeJobSpec(w->currentProject(), r, p.value("output"));
        JobQueue queue(p.value("enqueue"));
        QString err;
        const QString id = queue.add(job, &err);
        if (id.isEmpty())
            return fail(QStringLiteral("enqueue: %1").arg(err));
        out << "enqueued " << id << "\n" << Qt::flush;
    }
    if (p.isSet("export")) {
        ExportDialog::Context ctx;
        ctx.source = e->source();
        ctx.spec = e->spec();
        ctx.settings = w->settings();
        ctx.tracks = w->audio()->tracks();
        ctx.markers = w->timeline()->markers();
        ctx.range.in = w->timeline()->hasIn() ? w->timeline()->inPoint() : 0;
        ctx.range.out = w->timeline()->hasOut() ? w->timeline()->outPoint() : 0;
        ExportSettings es;
        QStringList cmd;
        QString err;
        if (!prepareExport(ctx, ctx.range, p.value("export"), {}, &es, &cmd, &err))
            return fail(QStringLiteral("export: %1").arg(err));
        out << "export: " << cmd.join(QLatin1Char(' ')) << "\n" << Qt::flush;
        e->setPaused(true);
        ExportJob job(ctx.source, ctx.spec, es);
        QObject::connect(&job, &ExportJob::progress, [&out](double f, qint64 frames, double fps) {
            out << QStringLiteral("export: %1 %  %2 frames  %3 fps\n").arg(f * 100, 0, 'f', 1).arg(frames).arg(fps, 0, 'f', 1) << Qt::flush;
        });
        const ExportResult r = job.run();
        e->setPaused(false);
        out << "export: " << (r.ok ? "OK" : "FAILED") << " frames " << r.frames << " fields " << r.fields << " black " << r.blackFrames
            << " audio " << r.audioFrames << " first " << r.firstFileLoc << " last " << r.lastFileLoc << " in "
            << r.seconds << " s " << r.error << "\n" << Qt::flush;
        if (!r.ok) {
            QTextStream(stderr) << r.ffmpegLog.right(3000) << "\n";
            return 3;
        }
    }
    if (p.isSet("scope"))
        w->scopes()->setView(ScopesPanel::View(p.value("scope").toInt()));
    if (p.isSet("scope-line"))
        w->scopes()->showLine(p.value("scope-line").toInt() - 1);
    const int waitMs = p.isSet("wait") ? p.value("wait").toInt() : 300;
    waitUntil([] { return false; }, waitMs);

    if (p.isSet("repaint-bench")) {
        const int n = std::max(1, p.value("repaint-bench").toInt());
        QElapsedTimer t;
        t.start();
        qint64 worst = 0, last = 0;
        for (int i = 0; i < n; ++i) {
            w->repaint(); // synchronous, children included
            worst = std::max(worst, t.elapsed() - last);
            last = t.elapsed();
        }
        out << "repaint: whole window " << double(t.elapsed()) / n << " ms average, " << worst << " ms worst (" << n
            << " repaints)\n" << Qt::flush;
    }
    if (p.isSet("show-jobs")) {
        JobsWindow *jw = w->showJobs();
        if (p.isSet("enqueue"))
            jw->setQueuePath(p.value("enqueue"));
        waitUntil([] { return false; }, 1500);
        if (!jw->grab().save(p.value("show-jobs")))
            return fail(QStringLiteral("cannot save %1").arg(p.value("show-jobs")));
    }
    if (p.isSet("show-export")) {
        w->showExport(false);
        waitUntil([] { return false; }, 500);
        if (!w->exportDialog()->grab().save(p.value("show-export")))
            return fail(QStringLiteral("cannot save %1").arg(p.value("show-export")));
    }
    if (p.isSet("show-audio-tracks")) {
        AudioTracksDialog d(w->audio(), w);
        d.show();
        waitUntil([] { return false; }, 500);
        if (!d.grab().save(p.value("show-audio-tracks")))
            return fail(QStringLiteral("cannot save %1").arg(p.value("show-audio-tracks")));
    }
    if (p.isSet("show-preferences") && !showPreferences(w, p.value("show-preferences")))
        return fail(QStringLiteral("cannot save %1").arg(p.value("show-preferences")));
    if (p.isSet("frame-png")) {
        if (!w->view()->composedImage().save(p.value("frame-png")))
            return fail(QStringLiteral("cannot save %1").arg(p.value("frame-png")));
    }
    if (p.isSet("screenshot")) {
        if (!w->grab().save(p.value("screenshot")))
            return fail(QStringLiteral("cannot save %1").arg(p.value("screenshot")));
    }
    if (p.isSet("selftest")) {
        const QImage img = w->view()->composedImage();
        if (img.isNull())
            return fail(QStringLiteral("no image rendered"));
        // The picture must not be flat: check luma variance.
        double sum = 0, sum2 = 0;
        int n = 0;
        for (int y = 0; y < img.height(); y += 4)
            for (int x = 0; x < img.width(); x += 4) {
                const int g = qGray(img.pixel(x, y));
                sum += g;
                sum2 += double(g) * g;
                ++n;
            }
        const double mean = sum / n, var = sum2 / n - mean * mean;
        out << "selftest: image " << img.width() << "x" << img.height() << " mean " << mean << " var " << var << "\n" << Qt::flush;
        if (var < 50)
            return fail(QStringLiteral("rendered image looks flat"));
        out << "selftest: OK\n";
        return 0;
    }
    return p.isSet("quit") ? 0 : -1;
}

} // namespace script
