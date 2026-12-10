// Golden export equivalence (plan §7): our in-process export (ExportJob:
// tape-decode MT core -> pairing -> TbcDropoutCorrector -> ChromaStage -> y4m)
// against the reference pipeline (tape-decode CLI with --offset, then the real
// tbc-video-export driving tbc-dropout-correct and tbc-chroma-decoder built
// from the pinned upstream sources).
//
//  1. y4m: byte-identical frames (pal2d Y/C merge, and transform3d whose
//     look-behind/look-ahead reach past both range edges).
//  2. ffv1: our ffmpeg arguments (ffmpegargs) vs tbc-video-export's ffmpeg
//     invocation; decoded frames identical (framemd5), PSNR reported, same
//     stream parameters (ffprobe).
//  3. audio (R12): duration equals the video's within one audio frame, and
//     the exported PCM lines up with the source span (cross-correlation lag).
//
// Exit 77 (ctest SKIP) when the sample, the tape-decode CLI, python3 or
// ffmpeg are missing.
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QTextStream>

#include <cmath>
#include <cstdio>

#include "engine/tdcore.h"
#include "export/exportjob.h"
#include "export/ffmpegargs.h"
#include "stages/chromastage.h"

namespace {

constexpr quint64 kIn = 40000000;  // 1.0 s into the slice
constexpr quint64 kOut = 80000000; // 2.0 s
constexpr double kRf = 40e6;
constexpr double kAudioRate = 78125.0;
constexpr qint64 kSliceAudioStart = 781250; // slice starts at second 10 of the capture
constexpr qint64 kSliceAudioLen = 234375;   // 3 s

int g_failures = 0;
QTextStream out(stdout);

void check(bool ok, const QString &what)
{
    out << (ok ? "PASS  " : "FAIL  ") << what << "\n";
    out.flush();
    if (!ok)
        ++g_failures;
}

struct Run
{
    int code = -1;
    QByteArray output;
};

Run run(const QString &program, const QStringList &args, const QString &cwd = QString(),
        const QProcessEnvironment &env = QProcessEnvironment::systemEnvironment(), bool mergeStderr = true)
{
    QProcess p;
    if (!cwd.isEmpty())
        p.setWorkingDirectory(cwd);
    p.setProcessEnvironment(env);
    if (mergeStderr)
        p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(program, args);
    Run r;
    if (!p.waitForStarted())
        return r;
    p.waitForFinished(-1);
    r.output = p.readAllStandardOutput();
    r.code = p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
    return r;
}

struct Y4m
{
    QByteArray header;
    QVector<QByteArray> frames;
};

bool readY4m(const QString &path, Y4m &y)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QByteArray all = f.readAll();
    int nl = all.indexOf('\n');
    if (nl < 0)
        return false;
    y.header = all.left(nl);
    // frame size from W/H/C
    int w = 0, h = 0, bpp = 6;
    for (const QByteArray &t : y.header.split(' ')) {
        if (t.startsWith('W'))
            w = t.mid(1).toInt();
        else if (t.startsWith('H'))
            h = t.mid(1).toInt();
        else if (t == "Cmono16")
            bpp = 2;
    }
    const qint64 size = qint64(w) * h * bpp;
    qint64 pos = nl + 1;
    while (pos < all.size()) {
        const int e = all.indexOf('\n', pos);
        if (e < 0 || !all.mid(pos, 5).startsWith("FRAME"))
            return false;
        pos = e + 1;
        if (pos + size > all.size())
            return false;
        y.frames << all.mid(pos, size);
        pos += size;
    }
    return true;
}

QStringList framemd5(const QString &file)
{
    const Run r = run(QStringLiteral("ffmpeg"), { "-v", "error", "-i", file, "-map", "0:v", "-f", "framemd5", "-" },
                      QString(), QProcessEnvironment::systemEnvironment(), false);
    QStringList hashes;
    for (const QByteArray &l : r.output.split('\n')) {
        if (l.isEmpty() || l.startsWith('#'))
            continue;
        hashes << QString::fromLatin1(l.split(',').last().trimmed());
    }
    return hashes;
}

QJsonObject probe(const QString &file)
{
    const Run r = run(QStringLiteral("ffprobe"),
                      { "-v", "error", "-select_streams", "v:0", "-show_streams", "-of", "json", file }, QString(),
                      QProcessEnvironment::systemEnvironment(), false);
    return QJsonDocument::fromJson(r.output).object().value("streams").toArray().first().toObject();
}

QVector<float> readS24(const QString &path, int channels, int channel)
{
    QFile f(path);
    QVector<float> v;
    if (!f.open(QIODevice::ReadOnly))
        return v;
    const QByteArray b = f.readAll();
    const int frame = 3 * channels;
    for (qint64 i = 0; i + frame <= b.size(); i += frame) {
        const uchar *p = reinterpret_cast<const uchar *>(b.constData() + i + 3 * channel);
        qint32 s = qint32(p[0]) | (qint32(p[1]) << 8) | (qint32(p[2]) << 16);
        if (s & 0x800000)
            s |= ~0xffffff;
        v << float(s / 8388608.0);
    }
    return v;
}

QVector<float> readF32(const QString &path, int channels, int channel)
{
    QFile f(path);
    QVector<float> v;
    if (!f.open(QIODevice::ReadOnly))
        return v;
    const QByteArray b = f.readAll();
    const float *p = reinterpret_cast<const float *>(b.constData());
    for (qint64 i = channel; i < b.size() / 4; i += channels)
        v << p[i];
    return v;
}

// Lag (in samples) of `ours` relative to `ref` around position pos: ours[pos] ~ ref[pos + lag].
int bestLag(const QVector<float> &ours, const QVector<float> &ref, int pos, int len, int maxLag, double *corr)
{
    int best = 0;
    double bestC = -2;
    for (int lag = -maxLag; lag <= maxLag; ++lag) {
        double sxy = 0, sxx = 0, syy = 0;
        for (int i = 0; i < len; ++i) {
            const int a = pos + i, b = pos + i + lag;
            if (a < 0 || a >= ours.size() || b < 0 || b >= ref.size())
                continue;
            sxy += double(ours[a]) * ref[b];
            sxx += double(ours[a]) * ours[a];
            syy += double(ref[b]) * ref[b];
        }
        const double c = (sxx > 0 && syy > 0) ? sxy / std::sqrt(sxx * syy) : 0;
        if (c > bestC) {
            bestC = c;
            best = lag;
        }
    }
    *corr = bestC;
    return best;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    // --- gate ---
    const QString sampleDir = qEnvironmentVariable("TDGUI_SAMPLE_DIR");
    const QString slice = sampleDir + QStringLiteral("/slice_10s_3s.s16");
    const QString wav = sampleDir + QStringLiteral("/baseband_stereo_ch1_ch2.wav");
    QString cli = qEnvironmentVariable("TDGUI_TAPE_DECODE");
    if (cli.isEmpty())
        cli = QStringLiteral(TDGUI_TAPE_DECODE_DEFAULT);
    const QString python = QStandardPaths::findExecutable(QStringLiteral("python3"));
    const QString ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (sampleDir.isEmpty() || !QFileInfo::exists(slice) || !QFileInfo::exists(wav)) {
        out << "SKIP: needs $TDGUI_SAMPLE_DIR with slice_10s_3s.s16 and baseband_stereo_ch1_ch2.wav\n";
        return 77;
    }
    if (cli.isEmpty() || !QFileInfo(cli).isExecutable() || python.isEmpty() || ffmpeg.isEmpty()
        || QStandardPaths::findExecutable(QStringLiteral("ffprobe")).isEmpty()) {
        out << "SKIP: needs the tape-decode CLI (TDGUI_TAPE_DECODE), python3, ffmpeg and ffprobe\n";
        return 77;
    }

    QDir work(QStringLiteral(TDGUI_EXPORT_WORKDIR));
    work.removeRecursively();
    work.mkpath(QStringLiteral("."));
    work.mkpath(QStringLiteral("bin"));
    auto P = [&](const QString &n) { return work.filePath(n); };
    QFile::link(QStringLiteral(TDGUI_REF_CHROMA_DECODER), P("bin/tbc-chroma-decoder"));
    QFile::link(QStringLiteral(TDGUI_REF_DROPOUT_CORRECT), P("bin/tbc-dropout-correct"));
    QProcessEnvironment tveEnv = QProcessEnvironment::systemEnvironment();
    tveEnv.insert("PATH", P("bin") + QLatin1Char(':') + tveEnv.value("PATH"));
    tveEnv.insert("PYTHONDONTWRITEBYTECODE", "1");
    tveEnv.insert("PYTHONPATH", QStringLiteral(TDGUI_TBC_VIDEO_EXPORT_SRC));

    // tbc-video-export profile file + a raw y4m profile to capture its video stream
    QJsonObject profiles;
    {
        QFile f(QStringLiteral(TDGUI_EXPORT_PROFILES));
        check(f.open(QIODevice::ReadOnly), QStringLiteral("open ") + f.fileName());
        profiles = QJsonDocument::fromJson(f.readAll()).object();
        QJsonObject cfg = profiles;
        cfg.remove("_provenance");
        QJsonArray ps = cfg.value("profiles").toArray();
        ps.append(QJsonObject { { "name", "y4mraw" }, { "video_profile", "y4mraw" } });
        cfg.insert("profiles", ps);
        QJsonArray vs = cfg.value("video_profiles").toArray();
        vs.append(QJsonObject { { "name", "y4mraw" }, { "description", "raw y4m" }, { "codec", "rawvideo" },
                                { "video_format", "yuv444p16le" }, { "container", "y4m" },
                                { "output_format", "yuv4mpegpipe" }, { "opts", QJsonArray { "-strict", "-1" } } });
        cfg.insert("video_profiles", vs);
        QFile o(P("tve-config.json"));
        check(o.open(QIODevice::WriteOnly), QStringLiteral("open ") + o.fileName());
        o.write(QJsonDocument(cfg).toJson());
    }

    // --- sidecar audio for the slice ---
    Run r = run(ffmpeg, { "-y", "-v", "error", "-i", wav, "-af",
                          QStringLiteral("atrim=start_sample=%1:end_sample=%2").arg(kSliceAudioStart).arg(kSliceAudioStart + kSliceAudioLen),
                          "-c:a", "pcm_s24le", P("slice.wav") });
    check(r.code == 0, "slice WAV cut from the capture audio");

    // --- pipeline A, stage 1: tape-decode CLI from the in-point ---
    r = run(cli, { "decode", "--overwrite", "--input-format", "s16le", "--frequency", "40", "--profile", "PAL_VHS",
                   "--offset", QString::number(kIn), "--luma-out", P("A.tbc"), "--chroma-out", P("A_chroma.tbc"),
                   "--metadata-out", P("A.tbc.json"), slice });
    check(r.code == 0, "tape-decode CLI decode with --offset");
    if (r.code != 0) {
        out << r.output.right(3000) << "\n";
        return 1;
    }

    // --- pipeline B setup ---
    QString err;
    td::SourcePtr source = td::Source::open(slice, td::InputFormat::S16LE, kRf, &err);
    td::SpecPtr spec = source ? td::Spec::create(source, QStringLiteral("PAL_VHS"), QByteArrayLiteral("{}"), &err) : nullptr;
    if (!spec) {
        out << "cannot open the slice: " << err << "\n";
        return 1;
    }
    const VideoParams vp = spec->videoParams();
    auto track = SidecarFileSource::open(P("slice.wav"), &err);
    check(bool(track), "slice WAV opens as a sidecar");

    auto baseSettings = [&](const QString &decoder) {
        ExportSettings s;
        s.inSample = kIn;
        s.outSample = kOut;
        s.decodeThreads = 0; // serial, as the CLI default
        s.chromaThreads = 2;
        s.chroma.decoder = decoder;
        s.corrector = QStringLiteral("tbc"); // tape default: intra-field + overcorrect
        return s;
    };

    qint64 frames = 0;
    for (const QString decoder : { QStringLiteral("pal2d"), QStringLiteral("transform3d") }) {
        ExportSettings s = baseSettings(decoder);
        s.debugY4mPath = P("B_" + decoder + ".y4m");
        if (decoder == QLatin1String("pal2d")) {
            s.writeTbcSideOutputs = true; // raw (uncorrected) fields of the range: B_pal2d.tbc/_chroma.tbc/.tbc.json
            s.outputPath = P("B_pal2d.mkv");
        }
        if (decoder == QLatin1String("pal2d") && track) {
            ExportAudioTrack t;
            t.source = track;
            s.audio << t;
            s.debugPcmPaths << P("B_audio.s24le");
        }
        ExportJob job(source, spec, s);
        const ExportResult res = job.run();
        check(res.ok, QStringLiteral("ExportJob %1 (%2 frames, error \"%3\")").arg(decoder).arg(res.frames).arg(res.error));
        frames = res.frames;

        // pipeline A: the real tbc-video-export over the CLI TBC, frames 1..N
        const QString aBase = "A_" + decoder;
        r = run(python, { "-m", "tbc_video_export", "--config-file", P("tve-config.json"), "--profile", "y4mraw",
                          "--threads", "1", "--chroma-decoder", decoder, "-s", "1", "-l", QString::number(res.frames),
                          "--overwrite", "A", aBase },
                work.path(), tveEnv);
        check(r.code == 0 && QFileInfo::exists(P(aBase + ".y4m")), "tbc-video-export y4m run (" + decoder + ")");
        if (r.code != 0)
            out << r.output.right(3000) << "\n";

        Y4m a, b;
        const bool ra = readY4m(P(aBase + ".y4m"), a), rb = readY4m(s.debugY4mPath, b);
        check(ra && rb, "y4m streams parse");
        check(a.frames.size() == b.frames.size() && b.frames.size() == res.frames,
              QStringLiteral("frame count: ours %1, reference %2").arg(b.frames.size()).arg(a.frames.size()));
        int same = 0, firstDiff = -1;
        for (int i = 0; i < std::min(a.frames.size(), b.frames.size()); ++i) {
            if (a.frames[i] == b.frames[i])
                ++same;
            else if (firstDiff < 0)
                firstDiff = i;
        }
        check(same == b.frames.size() && same > 0,
              QStringLiteral("%1: %2/%3 y4m frames byte-identical (first difference: %4)")
                  .arg(decoder).arg(same).arg(b.frames.size()).arg(firstDiff));
        // W/H/F/I/A agree (ffmpeg rewrites the colour tag)
        const QList<QByteArray> ha = a.header.split(' '), hb = b.header.split(' ');
        check(ha.mid(1, 5) == hb.mid(1, 5), "y4m header W/H/F/I/A: " + QString::fromLatin1(b.header));

        if (decoder != QLatin1String("pal2d"))
            continue;

        // --- audio (R12) ---
        const qint64 expectAudio = qint64(std::llround(res.frames * 48000.0 / 25.0));
        check(std::llabs(res.audioFrames - expectAudio) <= 1,
              QStringLiteral("audio %1 frames vs video %2 frames x 1920").arg(res.audioFrames).arg(res.frames));
        const QVector<float> ours = readS24(P("B_audio.s24le"), 2, 0);
        check(ours.size() == res.audioFrames, QStringLiteral("PCM file holds %1 frames").arg(ours.size()));
        const qint64 s0 = qint64(std::floor(double(res.firstFileLoc) * kAudioRate / kRf));
        r = run(ffmpeg, { "-y", "-v", "error", "-i", P("slice.wav"), "-af",
                          QStringLiteral("atrim=start_sample=%1,asetpts=PTS-STARTPTS,aresample=48000:resampler=soxr:precision=28").arg(s0),
                          "-f", "f32le", "-ac", "2", P("ref_audio.f32") });
        const QVector<float> ref = readF32(P("ref_audio.f32"), 2, 0);
        // Expected lag at a field start: our output sample k = field*960 holds
        // source sample fileLoc/512; the reference holds it at (fileLoc/512 - s0)*48000/78125.
        const double frac = (double(res.firstFileLoc) * kAudioRate / kRf - s0) * 48000.0 / kAudioRate;
        double c1 = 0, c2 = 0;
        const int lag1 = bestLag(ours, ref, 960, 4800, 200, &c1);
        const qint64 lastField = res.fields - 1;
        const double lastRef = (double(res.lastFileLoc) * kAudioRate / kRf - s0) * 48000.0 / kAudioRate;
        const int pos2 = int(lastField * 960) - 4800;
        const double expect2 = lastRef - double(lastField * 960);
        const int lag2 = bestLag(ours, ref, pos2, 4800, 200, &c2);
        double rms = 0;
        for (float v : ours)
            rms += double(v) * v;
        rms = std::sqrt(rms / std::max<qsizetype>(1, ours.size()));
        out << QStringLiteral("audio: rms %1, start lag %2 (expected %3, corr %4), end lag %5 (expected %6, corr %7)\n")
                   .arg(rms).arg(lag1).arg(frac, 0, 'f', 2).arg(c1, 0, 'f', 4).arg(lag2).arg(expect2, 0, 'f', 2).arg(c2, 0, 'f', 4);
        check(rms > 1e-3, "exported audio is not silent");
        check(std::abs(lag1 - frac) <= 1.5 && c1 > 0.95, "audio aligned with the source at the in-point");
        check(std::abs(lag2 - expect2) <= 2.5 && c2 > 0.95, "audio aligned with the source at the out-point");
    }

    // --- ffv1: our ffmpeg arguments vs tbc-video-export's ffmpeg run ---
    {
        ChromaStage stage;
        ChromaOptions co;
        co.decoder = QStringLiteral("pal2d");
        stage.configure(vp, co, &err);
        ffmpegargs::Request req;
        req.profile = QStringLiteral("ffv1");
        req.vp = vp;
        req.outputPath = P("B_ffv1");
        req.topFieldFirst = stage.isTopFieldFirst();
        req.chromaDecoderLabel = QStringLiteral("mono+pal2d");
        req.threads = 2;
        const ffmpegargs::Result fa = ffmpegargs::build(profiles, req);
        check(fa.ok(), "ffmpegargs ffv1: " + fa.error);
        ExportSettings s = baseSettings(QStringLiteral("pal2d"));
        s.ffmpeg = ffmpeg;
        s.ffmpegArgs = fa.args;
        s.outputPath = fa.outputPath;
        ExportJob job(source, spec, s);
        const ExportResult res = job.run();
        check(res.ok, "ExportJob through ffmpeg" + (res.ok ? QString() : ": " + res.error + " " + res.ffmpegLog.right(500)));
        out << "ours:      ffmpeg " << res.commandLine.mid(1).join(' ') << "\n";

        r = run(python, { "-m", "tbc_video_export", "--profile", "ffv1", "--threads", "1", "-s", "1", "-l",
                          QString::number(frames), "--overwrite", "A", "A_ffv1" },
                work.path(), tveEnv);
        check(r.code == 0 && QFileInfo::exists(P("A_ffv1.mkv")), "tbc-video-export ffv1 run");
        const QStringList ha = framemd5(P("A_ffv1.mkv")), hb = framemd5(fa.outputPath);
        check(!hb.isEmpty() && ha == hb, QStringLiteral("ffv1 decoded frames identical (framemd5, %1 vs %2 frames)").arg(hb.size()).arg(ha.size()));
        const Run psnr = run(ffmpeg, { "-v", "info", "-i", P("A_ffv1.mkv"), "-i", fa.outputPath, "-lavfi",
                                       "[0:v][1:v]psnr;[0:v][1:v]ssim", "-f", "null", "-" });
        for (const QByteArray &l : psnr.output.split('\n'))
            if (l.contains("PSNR") || l.contains("SSIM"))
                out << "  " << l.mid(l.indexOf(']') + 2) << "\n";
        const QJsonObject pa = probe(P("A_ffv1.mkv")), pb = probe(fa.outputPath);
        for (const char *k : { "codec_name", "pix_fmt", "width", "height", "field_order", "color_range", "color_space",
                               "color_primaries", "color_transfer", "sample_aspect_ratio", "display_aspect_ratio",
                               "r_frame_rate" })
            check(pa.value(k) == pb.value(k),
                  QStringLiteral("stream %1: %2").arg(k, pb.value(k).toVariant().toString()));
    }

    // --- raw 4fsc luma: woven GRAY16 y4m vs tbc-video-export's rawvideo + il ---
    {
        ffmpegargs::Request req;
        req.profile = QStringLiteral("ffv1");
        req.vp = vp;
        req.luma4fsc = true;
        req.outputPath = P("B_4fsc");
        const ffmpegargs::Result fa = ffmpegargs::build(profiles, req);
        ExportSettings s = baseSettings(QString());
        s.luma4fsc = true;
        s.ffmpeg = ffmpeg;
        s.ffmpegArgs = fa.args;
        s.outputPath = fa.outputPath;
        ExportJob job(source, spec, s);
        const ExportResult res = job.run();
        check(res.ok, "ExportJob luma-4fsc through ffmpeg" + (res.ok ? QString() : ": " + res.error));
        // tbc-video-export reads the whole TBC as rawvideo (no range): compare the first frames
        r = run(python, { "-m", "tbc_video_export", "--luma-4fsc", "--profile", "ffv1", "--threads", "1", "--overwrite",
                          "A", "A_4fsc" },
                work.path(), tveEnv);
        check(r.code == 0 && QFileInfo::exists(P("A_4fsc.mkv")), "tbc-video-export --luma-4fsc run");
        const QStringList ha = framemd5(P("A_4fsc.mkv")), hb = framemd5(fa.outputPath);
        check(!hb.isEmpty() && ha.mid(0, hb.size()) == hb,
              QStringLiteral("4fsc decoded frames identical (%1 frames; reference has %2)").arg(hb.size()).arg(ha.size()));
        const QJsonObject pa = probe(P("A_4fsc.mkv")), pb = probe(fa.outputPath);
        for (const char *k : { "pix_fmt", "width", "height", "field_order", "color_range", "color_space",
                               "sample_aspect_ratio", "r_frame_rate" })
            check(pa.value(k) == pb.value(k),
                  QStringLiteral("4fsc stream %1: ours %2, reference %3")
                      .arg(k, pb.value(k).toVariant().toString(), pa.value(k).toVariant().toString()));
    }

    out << (g_failures ? "FAILED\n" : "ALL PASSED\n");
    return g_failures ? 1 : 0;
}
