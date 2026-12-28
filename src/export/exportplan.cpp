#include "export/exportplan.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonArray>

#include <algorithm>
#include <cmath>
#include <QStandardPaths>

#include "export/diskspace.h"
#include "export/ffmpegargs.h"
#include "export/ffmpegsink.h"
#include "settings/settingsmodel.h"
#include "settings/stageoptions.h"

QJsonObject exportProfilesJson()
{
    static QJsonObject cached;
    if (cached.isEmpty()) {
        QFile f(QStringLiteral(":/export-profiles.json"));
        if (f.open(QIODevice::ReadOnly))
            cached = QJsonDocument::fromJson(f.readAll()).object();
    }
    return cached;
}

QString exportAudioCodec(const SettingsModel &st)
{
    QString ap = st.value(QStringLiteral("audio_profile")).toString();
    if (ap.isEmpty() || ap == QLatin1String("auto")) {
        ap.clear();
        const QString profile = st.value(QStringLiteral("export_profile")).toString();
        for (const QJsonValue &v : exportProfilesJson().value(QLatin1String("profiles")).toArray()) {
            const QJsonObject o = v.toObject();
            if (o.value(QLatin1String("name")).toString() == profile) {
                ap = o.value(QLatin1String("audio_profile")).toString();
                break;
            }
        }
    }
    if (ap.startsWith(QLatin1String("pcm")))
        return QStringLiteral("pcm");
    return ap;
}

int exportAudioBits(const SettingsModel &st)
{
    const QJsonValue v = st.value(QStringLiteral("audio_bits"));
    const int bits = v.isDouble() ? v.toInt() : v.toString().toInt();
    return bits == 16 ? 16 : 24;
}

QString exportAudioProfile(const SettingsModel &st)
{
    const QString codec = exportAudioCodec(st);
    if (codec == QLatin1String("pcm"))
        return QStringLiteral("pcm_%1").arg(exportAudioBits(st));
    return codec;
}

bool prepareExport(const ExportContext &ctx, const ExportRange &range, const QString &outputPath,
                   const QVector<bool> &enabled, ExportSettings *s, QStringList *command, QString *error)
{
    const SettingsModel &st = *ctx.settings;
    const VideoParams vp = ctx.spec->videoParams();
    s->inSample = range.in;
    s->outSample = range.out;
    s->decodeThreads = st.value("decode_threads").toInt();
    s->chromaThreads = st.value("export_chroma_threads").toInt();
    s->priority = exportPriorityFromName(st.value("export_thread_priority").toString());
    s->chroma = stageoptions::chroma(st, vp, false);
    const bool lumaOnly = st.effectiveFlag("export_luma_only") || st.flag("skip_chroma")
        || vp.colorSystem.toUpper() == QLatin1String("MONOCHROME");
    if (lumaOnly)
        s->chroma.blackAndWhite = true;
    s->corrector = stageoptions::correctorName(st);
    s->dropout = stageoptions::dropout(st);
    s->luma4fsc = st.flag("export_luma_4fsc");
    s->audioRate = st.value("audio_rate").toInt();
    s->audioBits = exportAudioBits(st);
    s->writeTbcSideOutputs = st.flag("export_side_tbc");
    const QString noSignal = st.value("export_no_signal").toString();
    s->fillNoSignal = noSignal != QLatin1String("skip");
    s->repeatLastGood = noSignal == QLatin1String("repeat");
    s->freeRun = noSignal == QLatin1String("noise");
    s->ffmpeg = findFfmpeg(st.value("export_ffmpeg_path").toString());
    if (s->ffmpeg.isEmpty()) {
        if (error)
            *error = QObject::tr("ffmpeg not found (bundled, next to the application, or on PATH)");
        return false;
    }

    // Output geometry / field order from a configured stage.
    ChromaStage probe;
    QString err;
    if (!s->luma4fsc && !probe.configure(vp, s->chroma, &err)) {
        if (error)
            *error = err;
        return false;
    }

    ffmpegargs::Request r;
    r.profile = st.value("export_profile").toString();
    const QString hw = st.value("export_hwaccel").toString();
    r.hwaccel = hw == QLatin1String("none") ? QString() : hw;
    r.outputPath = outputPath;
    r.vp = vp;
    r.lumaOnly = lumaOnly;
    r.luma4fsc = s->luma4fsc;
    r.fullFrame = s->chroma.fullFrame;
    r.fieldOrder = st.value("export_field_order").toString();
    r.topFieldFirst = s->luma4fsc ? true : probe.isTopFieldFirst();
    r.anamorphic = st.flag("export_anamorphic");
    const QString black = st.value("export_black_level").toString();
    r.blackLevel = black == QLatin1String("auto") ? QString() : black;
    const QString filters = st.value("export_extra_filters").toString().trimmed();
    if (!filters.isEmpty())
        r.appendVideoFilters << filters;
    for (const QString &kv : st.value("export_metadata").toString().split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        const int eq = kv.indexOf(QLatin1Char('='));
        if (eq > 0)
            r.metadata.append({kv.left(eq).trimmed(), kv.mid(eq + 1).trimmed()});
    }
    // Chapters from markers are hidden for now (the "&& false" disables them even for old presets).
    if (false && st.flag("export_chapters") && !ctx.markers.isEmpty()) {
        // Chapters at markers inside the range, relative to the in-point.
        const double rf = ctx.source->rfHz();
        const quint64 out = range.out ? range.out : ctx.source->lengthSamples();
        QVector<quint64> inside;
        for (quint64 m : ctx.markers)
            if (m > range.in && m < out)
                inside << m;
        quint64 prev = range.in;
        int n = 1;
        inside << out;
        for (quint64 m : inside) {
            r.chapters.push_back({double(prev - range.in) / rf, double(m - range.in) / rf, QObject::tr("Chapter %1").arg(n++)});
            prev = m;
        }
        r.ffmetadataPath = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                               .filePath(QStringLiteral("tdgui-%1.ffmetadata").arg(QFileInfo(outputPath).completeBaseName()));
    }
    r.threads = st.value("export_ffmpeg_threads").toInt();
    // FLAC/PCM at the Bit depth (PCM: pcm_16 / pcm_24); "" = the profile has no audio.
    r.audioProfileOverride = exportAudioProfile(st);
    r.applicationVersion = QStringLiteral(TDGUI_VERSION);
    {
        const QJsonObject vpj = QJsonDocument::fromJson(ctx.spec->tbcJson({})).object().value("videoParameters").toObject();
        r.sourceGitBranch = vpj.value("gitBranch").toString();
        r.sourceGitCommit = vpj.value("gitCommit").toString();
    }
    r.chromaDecoderLabel = s->luma4fsc ? QStringLiteral("none")
        : probe.separateLumaChroma() ? probe.lumaDecoderName() + QLatin1Char('+') + probe.chromaDecoderName()
                                     : probe.chromaDecoderName();
    s->audio.clear();
    for (int i = 0; i < ctx.tracks.size(); ++i) {
        const AudioTrack &t = ctx.tracks[i];
        if (!enabled.value(i, t.enabled) || !t.source)
            continue;
        s->audio.push_back({t.source, t.offsetSeconds, t.title, t.language});
        ffmpegargs::AudioInput ai;
        ai.title = t.title;
        ai.language = t.language;
        ai.channels = t.source->channels();
        ai.rate = int(s->audioRate);
        ai.bits = s->audioBits;
        r.audio.push_back(ai);
    }
    const ffmpegargs::Result res = ffmpegargs::build(exportProfilesJson(), r);
    if (!res.ok()) {
        if (error)
            *error = res.error;
        return false;
    }
    s->ffmpegArgs = res.args;
    s->outputPath = res.outputPath;

    // Size estimate, low-space pause.
    s->minFreeBytes = std::max(0.0, st.value("export_min_free_gb").toDouble()) * 1e9;
    s->resumeHysteresisBytes = std::min(1e9, s->minFreeBytes * 0.1); // resume above min + 1 GB (less for tiny thresholds)
    const quint64 inSample = range.in;
    const quint64 outSample = range.out ? range.out : ctx.source->lengthSamples();
    const int width = s->luma4fsc ? vp.fieldWidth : probe.outputWidth();
    const int height = s->luma4fsc ? vp.fieldHeight * 2 : probe.outputHeight();
    const double rfPerField = vp.rfSamplesPerField > 0 ? vp.rfSamplesPerField
                                                       : (vp.fieldRate > 0 ? vp.rfSampleRate / vp.fieldRate : 0);
    const double rangeSamples = outSample > inSample ? double(outSample - inSample) : 0;
    const qint64 estimatedFrames = rfPerField > 0 ? qint64(std::llround(rangeSamples / (2 * rfPerField))) : 0;
    diskspace::EstimateInput est;
    est.videoProfile = res.videoProfile;
    est.audioProfile = res.audioProfile;
    est.lumaOnly = lumaOnly || s->luma4fsc;
    est.frames = estimatedFrames;
    est.width = width;
    est.height = height;
    const double rfHz = ctx.source->rfHz();
    est.seconds = rfHz > 0 ? rangeSamples / rfHz : 0;
    for (const ffmpegargs::AudioInput &ai : r.audio)
        est.audio.push_back({ai.channels, double(ai.rate), ai.bits});
    s->estimatedBytes = diskspace::estimateBytes(est);
    if (command)
        *command = QStringList{s->ffmpeg} + res.args;
    return true;
}
