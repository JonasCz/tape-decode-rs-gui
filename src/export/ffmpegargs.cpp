// UPSTREAM-PROVENANCE (tdgui; stripped by scripts/upstream-diff.sh)
// Upstream: third_party/tbc-tools/src/tbc-video-export/src/tbc_video_export/process/wrapper/wrapper_ffmpeg.py
// Upstream commit: e57936d6615164864c6bd1560e86dce081b28b6b
// Derived (re-expressed in C++, not copied; review by hand on a bump):
//   - build(): WrapperFFmpeg.command and its _get_* helpers (wrapper_ffmpeg.py:47-913)
//   - variant selection: config/config.py get_profile/_generate_profile/GetProfileFilter
//     (:97-137, :290-357, :361-393), config/profile.py ProfileVideo
//   - colour/fps/video_format tables: common/video_system.py FFmpegConfig
//   - bit-depth formats: common/enums.py VideoFormatType
// Divergences (single y4m video input, raw PCM audio pipes, chapters): docs/UPSTREAM.md D8.
// END-PROVENANCE
#include "export/ffmpegargs.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QLocale>
#include <QSet>
#include <QTextStream>

#include <cmath>

namespace ffmpegargs {

namespace {

// Python str() of a float (tbc-video-export formats metadata values with it).
QString pyFloat(double v)
{
    if (std::isfinite(v) && v == std::floor(v) && std::fabs(v) < 1e16)
        return QString::number(qint64(v)) + QStringLiteral(".0");
    return QString::number(v, 'g', QLocale::FloatingPointShortest);
}

// FlatList element -> str
QString jsonToArg(const QJsonValue &v)
{
    if (v.isString())
        return v.toString();
    if (v.isBool())
        return v.toBool() ? QStringLiteral("True") : QStringLiteral("False");
    if (v.isDouble()) {
        const double d = v.toDouble();
        if (d == std::floor(d) && std::fabs(d) < 1e15)
            return QString::number(qint64(d));
        return pyFloat(d);
    }
    return QString();
}

QStringList jsonArgs(const QJsonValue &v)
{
    QStringList out;
    for (const QJsonValue &e : v.toArray())
        out << jsonToArg(e);
    return out;
}

QJsonObject findByName(const QJsonArray &arr, const QString &name)
{
    for (const QJsonValue &v : arr) {
        const QJsonObject o = v.toObject();
        if (o.value(QLatin1String("name")).toString() == name)
            return o;
    }
    return QJsonObject();
}

QStringList stringList(const QJsonValue &v)
{
    QStringList out;
    if (v.isString())
        out << v.toString();
    else
        for (const QJsonValue &e : v.toArray())
            out << e.toString();
    return out;
}

bool isSecamFamily(const QString &s)
{
    return s == QLatin1String("secam") || s == QLatin1String("mesecam");
}

// Video-profile variants of a profile, in video_profiles file order
// (config._generate_profile iterates the video profiles in the outer loop).
QVector<QJsonObject> variants(const QJsonObject &root, const QJsonObject &profile)
{
    const QStringList names = stringList(profile.value(QLatin1String("video_profile")));
    QVector<QJsonObject> out;
    for (const QJsonValue &v : root.value(QLatin1String("video_profiles")).toArray()) {
        const QJsonObject o = v.toObject();
        for (const QString &n : names) {
            if (o.value(QLatin1String("name")).toString() == n)
                out << o;
        }
    }
    return out;
}

// GetProfileFilter.match
bool matches(const QJsonObject &video, const QString &hwaccel, const QString &system)
{
    const QString hw = video.value(QLatin1String("hardware_accel")).toString();
    if (!hwaccel.isEmpty() && hw != hwaccel)
        return false;
    const QString vs = video.value(QLatin1String("video_system")).toString();
    if (system.isEmpty() || vs.isEmpty())
        return true;
    if (isSecamFamily(system) && isSecamFamily(vs))
        return true;
    return vs == system;
}

// Config.get_profile: first matching variant, then the geometry fallback.
QJsonObject selectVariant(const QJsonObject &root, const QJsonObject &profile, const QString &hwaccel,
                          const QString &system)
{
    const QVector<QJsonObject> list = variants(root, profile);
    for (const QJsonObject &v : list) {
        if (matches(v, hwaccel, system))
            return v;
    }
    QString geometry;
    if (isSecamFamily(system))
        geometry = QStringLiteral("pal");
    else if (system == QLatin1String("pal_m"))
        geometry = QStringLiteral("ntsc");
    if (!geometry.isEmpty()) {
        for (const QJsonObject &v : list) {
            if (matches(v, hwaccel, geometry))
                return v;
        }
    }
    return QJsonObject();
}

QJsonObject findProfile(const QJsonObject &root, QString name)
{
    if (name.isEmpty())
        name = defaultProfile(root);
    return findByName(root.value(QLatin1String("profiles")).toArray(), name);
}

struct FfConfig
{
    QString colorRange, colorSpace, colorPrimaries, colorTrc, fps, videoFormat;
};

// common/video_system.py FFmpegConfig
FfConfig ffConfig(const QString &system)
{
    if (system == QLatin1String("ntsc"))
        return { "tv", "smpte170m", "smpte170m", "bt709", "ntsc", "ntsc" };
    if (system == QLatin1String("pal_m"))
        return { "tv", "bt470bg", "bt470bg", "bt709", "ntsc", "pal" };
    if (isSecamFamily(system))
        return { "tv", "bt470bg", "bt470bg", "bt470bg", "pal", "secam" };
    return { "tv", "bt470bg", "bt470bg", "bt470bg", "pal", "pal" };
}

// common/enums.py VideoFormatType
const QVector<QVector<QPair<int, QString>>> &formatTable()
{
    static const QVector<QVector<QPair<int, QString>>> t {
        { { 8, "gray8" }, { 10, "gray16le" }, { 16, "gray16le" } },
        { { 8, "yuv420p" }, { 10, "yuv420p10le" }, { 16, "yuv420p16le" } },
        { { 8, "yuv422p" }, { 10, "yuv422p10le" }, { 16, "yuv422p16le" } },
        { { 8, "yuv444p" }, { 10, "yuv444p10le" }, { 16, "yuv444p16le" } },
    };
    return t;
}

QString formatFor(int member, int depth)
{
    for (const auto &p : formatTable()[member])
        if (p.first == depth)
            return p.second;
    return QString();
}

// VideoFormatType.get_new_format
QString newFormat(const QString &current, int depth)
{
    for (const auto &member : formatTable()) {
        bool has = false;
        for (const auto &p : member)
            has = has || p.second == current;
        if (has) {
            for (const auto &p : member)
                if (p.first == depth)
                    return p.second;
            return QString();
        }
    }
    return QString();
}

QList<int> ffv1FullFrameSlices(const QString &system)
{
    if (system == QLatin1String("pal") || isSecamFamily(system))
        return { 6, 9, 15, 20, 25, 28 };
    if (system == QLatin1String("pal_m"))
        return { 4, 6, 9 };
    if (system == QLatin1String("ntsc"))
        return { 4, 6, 9, 12, 15, 16, 20, 24, 25, 28, 30 };
    return { 4 };
}

QString knownContainerStripped(const QString &path)
{
    static const QSet<QString> known { "mkv", "mov", "mp4", "mxf", "avi", "ts", "m4v", "webm", "nut", "y4m" };
    QFileInfo fi(path);
    if (known.contains(fi.suffix().toLower())) {
        const QString dir = fi.path();
        const QString base = fi.completeBaseName();
        return dir == QLatin1String(".") && !path.startsWith(QLatin1String("./")) ? base : dir + QLatin1Char('/') + base;
    }
    return path;
}

} // namespace

QString videoSystemName(const VideoParams &vp)
{
    if (vp.colorSystem.compare(QLatin1String("SECAM"), Qt::CaseInsensitive) == 0
        || vp.system.contains(QLatin1String("SECAM"), Qt::CaseInsensitive))
        return QStringLiteral("secam");
    const QString s = vp.system.toUpper().replace(QLatin1Char('_'), QLatin1Char('-'));
    if (s == QLatin1String("NTSC") || s == QLatin1String("NTSC-J"))
        return QStringLiteral("ntsc");
    if (s == QLatin1String("PAL-M") || s == QLatin1String("PALM") || s == QLatin1String("MPAL"))
        return QStringLiteral("pal_m");
    return QStringLiteral("pal");
}

QStringList profileNames(const QJsonObject &root, bool includeDeprecated)
{
    QStringList out;
    for (const QJsonValue &v : root.value(QLatin1String("profiles")).toArray()) {
        const QJsonObject o = v.toObject();
        if (!includeDeprecated && o.value(QLatin1String("deprecated")).toBool())
            continue;
        out << o.value(QLatin1String("name")).toString();
    }
    return out;
}

QString defaultProfile(const QJsonObject &root)
{
    for (const QJsonValue &v : root.value(QLatin1String("profiles")).toArray()) {
        const QJsonObject o = v.toObject();
        if (o.value(QLatin1String("default")).toBool())
            return o.value(QLatin1String("name")).toString();
    }
    return QString();
}

QStringList hardwareEncoders(const QJsonObject &root, const QString &profile)
{
    QStringList out;
    for (const QJsonObject &v : variants(root, findProfile(root, profile))) {
        const QString hw = v.value(QLatin1String("hardware_accel")).toString();
        if (!hw.isEmpty() && !out.contains(hw))
            out << hw;
    }
    return out;
}

QString containerFor(const QJsonObject &root, const QString &profile, const VideoParams &vp, const QString &hwaccel)
{
    const QJsonObject p = findProfile(root, profile);
    if (p.isEmpty())
        return QString();
    return selectVariant(root, p, hwaccel, videoSystemName(vp)).value(QLatin1String("container")).toString();
}

bool writeFfmetadata(const QVector<Chapter> &chapters, const QList<QPair<QString, QString>> &metadata,
                     const QString &path, QString *error)
{
    auto esc = [](QString s) {
        QString o;
        for (QChar c : s) {
            if (c == QLatin1Char('=') || c == QLatin1Char(';') || c == QLatin1Char('#') || c == QLatin1Char('\\')
                || c == QLatin1Char('\n'))
                o += QLatin1Char('\\');
            o += c;
        }
        return o;
    };
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error)
            *error = f.errorString();
        return false;
    }
    QTextStream ts(&f);
    ts << ";FFMETADATA1\n";
    for (const auto &kv : metadata)
        ts << esc(kv.first) << '=' << esc(kv.second) << '\n';
    for (const Chapter &c : chapters) {
        ts << "[CHAPTER]\nTIMEBASE=1/1000\n";
        ts << "START=" << qint64(std::llround(c.startSeconds * 1000.0)) << '\n';
        ts << "END=" << qint64(std::llround(c.endSeconds * 1000.0)) << '\n';
        if (!c.title.isEmpty())
            ts << "title=" << esc(c.title) << '\n';
    }
    ts.flush();
    return f.error() == QFile::NoError;
}

Result build(const QJsonObject &root, const Request &r)
{
    Result res;
    const QString system = videoSystemName(r.vp);
    const FfConfig cfg = ffConfig(system);

    const QJsonObject profile = findProfile(root, r.profile);
    if (profile.isEmpty()) {
        res.error = QStringLiteral("Unknown export profile %1").arg(r.profile);
        return res;
    }
    const QJsonObject video = selectVariant(root, profile, r.hwaccel, system);
    if (video.isEmpty()) {
        res.error = QStringLiteral("Could not find profile %1.").arg(profile.value(QLatin1String("name")).toString());
        if (!r.hwaccel.isEmpty())
            res.error += QStringLiteral(" (%1)").arg(r.hwaccel);
        return res;
    }
    res.videoProfile = video.value(QLatin1String("name")).toString();
    const QString codec = video.value(QLatin1String("codec")).toString();
    const QString codecLower = codec.toLower();
    const QString outputFormat = video.value(QLatin1String("output_format")).toString();
    res.container = video.value(QLatin1String("container")).toString();
    res.outputPath = knownContainerStripped(r.outputPath) + QLatin1Char('.') + res.container;

    QJsonObject audioProfile;
    const QString audioName = r.audioProfileOverride.isEmpty()
                                  ? profile.value(QLatin1String("audio_profile")).toString()
                                  : r.audioProfileOverride;
    if (!audioName.isEmpty()) {
        audioProfile = findByName(root.value(QLatin1String("audio_profiles")).toArray(), audioName);
        if (audioProfile.isEmpty()) {
            res.error = QStringLiteral("Unknown audio profile %1").arg(audioName);
            return res;
        }
        res.audioProfile = audioName;
    }

    const QJsonArray filterProfiles = root.value(QLatin1String("filter_profiles")).toArray();
    QStringList vfProfile, ofProfile;
    auto addFilter = [&](const QString &name) -> bool {
        const QJsonObject f = findByName(filterProfiles, name);
        if (f.isEmpty()) {
            res.error = QStringLiteral("Unable to find filter profile %1.").arg(name);
            return false;
        }
        if (f.contains(QLatin1String("video_filter")))
            vfProfile << f.value(QLatin1String("video_filter")).toString();
        if (f.contains(QLatin1String("other_filter")))
            ofProfile << f.value(QLatin1String("other_filter")).toString();
        return true;
    };
    // Profile.filter_profiles: the video profile's non-empty override, else
    // the profile's list; in filter_profiles file order.
    QStringList names = stringList(video.value(QLatin1String("filter_profiles_override")));
    if (names.isEmpty())
        names = stringList(profile.value(QLatin1String("filter_profiles")));
    for (const QJsonValue &v : filterProfiles) {
        const QJsonObject f = v.toObject();
        for (const QString &n : names) {
            if (f.value(QLatin1String("name")).toString() != n)
                continue;
            if (f.contains(QLatin1String("video_filter")))
                vfProfile << f.value(QLatin1String("video_filter")).toString();
            if (f.contains(QLatin1String("other_filter")))
                ofProfile << f.value(QLatin1String("other_filter")).toString();
        }
    }
    for (const QString &n : stringList(video.value(QLatin1String("filter_profiles_additions"))))
        if (!addFilter(n))
            return res;
    for (const QString &n : r.appendFilterProfiles)
        if (!addFilter(n))
            return res;

    // --- hwaccel (_parse_hwaccel) ---
    const QString hw = video.value(QLatin1String("hardware_accel")).toString();
    QStringList hwaccelOpts, additionalVopts;
    QString hwaccelFilter;
    if (hw == QLatin1String("vaapi")) {
        hwaccelOpts << "-hwaccel" << "vaapi" << "-hwaccel_output_format" << "vaapi";
        if (!r.hwaccelDevice.isEmpty())
            hwaccelOpts << "-vaapi_device" << r.hwaccelDevice;
        hwaccelFilter = QStringLiteral("hwupload");
    } else if (hw == QLatin1String("nvenc")) {
        if (!r.hwaccelDevice.isEmpty())
            additionalVopts << "-gpu" << r.hwaccelDevice;
    } else if (hw == QLatin1String("quicksync")) {
        hwaccelOpts << "-hwaccel" << "qsv" << "-hwaccel_output_format" << "qsv";
        if (!r.hwaccelDevice.isEmpty())
            hwaccelOpts << "-qsv_device" << r.hwaccelDevice;
    } else if (hw == QLatin1String("amf")) {
        if (!r.hwaccelDevice.isEmpty()) {
            res.error = QStringLiteral("Unable to set device for AMD AMF encoding due to FFmpeg limitiations.");
            return res;
        }
    }

    // --- video format (_get_profile_video_format) ---
    QString videoFormat = video.value(QLatin1String("video_format")).toString();
    if (r.lumaOnly || r.luma4fsc) {
        const QString g = formatFor(0, r.videoBitDepth ? r.videoBitDepth : 16);
        if (!g.isEmpty())
            videoFormat = g;
    }
    if (r.videoBitDepth) {
        const QString nf = newFormat(videoFormat, r.videoBitDepth);
        if (!nf.isEmpty())
            videoFormat = nf;
    }

    // --- filters (_get_filters) ---
    QStringList vf, of;
    QString fieldOrder = r.fieldOrder.toLower();
    if (fieldOrder.isEmpty() || fieldOrder == QLatin1String("auto"))
        fieldOrder = r.topFieldFirst ? QStringLiteral("tff") : QStringLiteral("bff");
    else if (fieldOrder == QLatin1String("progressive"))
        fieldOrder = QStringLiteral("prog");
    vf << QStringLiteral("setfield=%1").arg(fieldOrder);
    vf << vfProfile;
    if (!r.blackLevel.trimmed().isEmpty()) {
        const QStringList parts = r.blackLevel.split(QLatin1Char(','));
        QStringList v;
        bool ok = parts.size() == 1 || parts.size() == 3;
        for (const QString &p : parts) {
            bool okInt = false;
            v << QString::number(p.trimmed().toInt(&okInt));
            ok = ok && okInt;
        }
        if (!ok) {
            res.error = QStringLiteral("Invalid black levels, check --help for examples.");
            return res;
        }
        if (v.size() == 1)
            v << v[0] << v[0];
        vf << QStringLiteral("colorlevels=rimin=%1/255:gimin=%2/255:bimin=%3/255").arg(v[0], v[1], v[2]);
    }
    if (r.standardD1 && outputFormat != QLatin1String("mxf_d10") && !r.vbi && !r.fullVertical && !r.letterbox
        && !r.fullFrame && !r.luma4fsc) {
        const bool l625 = system == QLatin1String("pal") || isSecamFamily(system);
        vf << (l625 ? QStringLiteral("scale=720:576:flags=lanczos:interl=1,setsar=128/117")
                    : QStringLiteral("scale=720:486:flags=lanczos:interl=1,setsar=12/13"));
    }
    vf << r.appendVideoFilters;
    // _get_chroma_alignment_filter
    if (codecLower.startsWith(QLatin1String("libx264")) || codecLower.startsWith(QLatin1String("h264_"))
        || codecLower.startsWith(QLatin1String("libx265")) || codecLower.startsWith(QLatin1String("hevc_"))
        || codecLower.startsWith(QLatin1String("prores")) || codecLower == QLatin1String("ffv1")
        || codecLower == QLatin1String("libsvtav1") || codecLower == QLatin1String("libaom-av1")) {
        const QString fmt = videoFormat.toLower();
        const bool h264 = codecLower.startsWith(QLatin1String("libx264")) || codecLower.startsWith(QLatin1String("h264_"));
        const QString name = profile.value(QLatin1String("name")).toString().toLower();
        const bool web = name == QLatin1String("web") || name.endsWith(QLatin1String("_web"));
        if (fmt.contains(QLatin1String("420"))) {
            if (h264 && !web)
                vf << QStringLiteral("pad=ceil(iw/2)*2:ceil(ih/4)*4:(ow-iw)/2:(oh-ih)/2");
            else
                vf << QStringLiteral("pad=ceil(iw/2)*2:ceil(ih/2)*2:(ow-iw)/2:(oh-ih)/2");
        } else if (fmt.contains(QLatin1String("422"))) {
            vf << QStringLiteral("pad=ceil(iw/2)*2:ceil(ih/2)*2:(ow-iw)/2:(oh-ih)/2");
        }
    }
    if (r.vp.isWidescreen || r.anamorphic || r.letterbox)
        vf << QStringLiteral("setdar=16/9");
    vf << QStringLiteral("format=%1").arg(videoFormat);
    vf << QStringLiteral("setparams=range=%1:colorspace=%2:color_primaries=%3:color_trc=%4")
              .arg(cfg.colorRange, cfg.colorSpace, cfg.colorPrimaries, cfg.colorTrc);
    if (!r.hwaccel.isEmpty() && !hwaccelFilter.isEmpty())
        vf << hwaccelFilter;
    of << ofProfile << r.appendOtherFilters;

    // --- assemble (WrapperFFmpeg.command order) ---
    QStringList a;
    a << "-hide_banner" << "-loglevel" << "error" << "-progress" << "pipe:2";
    if (r.overwrite)
        a << "-y";
    if (r.threads != 0)
        a << "-threads" << QString::number(r.threads);
    a << hwaccelOpts;

    // inputs
    a << "-nostdin";
    // LOCAL: upstream puts -thread_queue_size before each input; ffmpeg 9
    // accepts it only as an output (muxer) option, so it goes before the
    // output file instead (docs/UPSTREAM.md D8).
    a << "-i" << "pipe:0";
    for (int i = 0; i < r.audio.size(); ++i) {
        const AudioInput &t = r.audio[i];
        if (t.bits != 16 && t.bits != 24 && t.bits != 32) {
            res.error = QStringLiteral("Unsupported audio sample size %1").arg(t.bits);
            return res;
        }
        // Raw PCM needs no probing; with the default probesize ffmpeg
        // waits for seconds of audio while we wait for it to read video.
        a << "-probesize" << "32" << "-analyzeduration" << "0";
        a << "-f" << QStringLiteral("s%1le").arg(t.bits) << "-ar" << QString::number(t.rate) << "-ac"
          << QString::number(t.channels) << "-i" << QStringLiteral("{AUDIO%1}").arg(i);
    }
    const bool chapters = !r.chapters.isEmpty() && !r.ffmetadataPath.isEmpty();
    if (chapters) {
        QString err;
        if (!writeFfmetadata(r.chapters, {}, r.ffmetadataPath, &err)) {
            res.error = QStringLiteral("Cannot write %1: %2").arg(r.ffmetadataPath, err);
            return res;
        }
        a << "-i" << r.ffmetadataPath;
    }

    // filter graph: single y4m input
    a << "-filter_complex"
      << QStringLiteral("[0:v]") + vf.join(QLatin1Char(',')) + QStringLiteral("[v_output]")
             + (of.isEmpty() ? QString() : QStringLiteral(",") + of.join(QLatin1Char(',')));

    // maps
    a << "-map" << "[v_output]";
    int inputCount = 1;
    for (int i = 0; i < r.audio.size(); ++i)
        a << "-map" << QStringLiteral("%1:a").arg(i + inputCount);
    inputCount += r.audio.size();
    if (chapters) {
        a << "-map_metadata" << QString::number(inputCount) << "-map_chapters" << QString::number(inputCount);
        ++inputCount;
    }

    a << "-timecode" << r.timecode;
    a << "-framerate" << cfg.fps;

    // codecs (_get_codec_opts / _get_video_codec_profile_opts)
    a << "-c:v" << codec;
    QStringList vopts = jsonArgs(video.value(QLatin1String("opts")));
    const bool hasOpts = video.contains(QLatin1String("opts"));
    if (hasOpts && codecLower == QLatin1String("ffv1") && r.fullFrame) {
        const QList<int> slices = ffv1FullFrameSlices(system);
        int idx = vopts.indexOf(QStringLiteral("-slices"));
        bool okCur = false;
        const int cur = (idx >= 0 && idx + 1 < vopts.size()) ? vopts[idx + 1].toInt(&okCur) : 0;
        if (!(okCur && slices.contains(cur))) {
            if (idx < 0)
                vopts << "-slices" << QString::number(slices.first());
            else if (idx + 1 < vopts.size())
                vopts[idx + 1] = QString::number(slices.first());
        }
    }
    const QString paramsOpt = codecLower == QLatin1String("libx264")   ? QStringLiteral("-x264-params")
                              : codecLower == QLatin1String("libx265") ? QStringLiteral("-x265-params")
                                                                       : QString();
    if (codecLower == QLatin1String("mpeg2video")) {
        vopts << "-video_format" << cfg.videoFormat;
    } else if (!paramsOpt.isEmpty()) {
        const int idx = vopts.indexOf(paramsOpt);
        if (idx >= 0 && idx + 1 < vopts.size())
            vopts[idx + 1] += QStringLiteral(":videoformat=") + cfg.videoFormat;
        else
            vopts << paramsOpt << QStringLiteral("videoformat=") + cfg.videoFormat;
    }
    a << vopts << additionalVopts;
    if (!audioProfile.isEmpty())
        a << "-c:a" << audioProfile.value(QLatin1String("codec")).toString()
          << jsonArgs(audioProfile.value(QLatin1String("opts")));

    // metadata (_get_metadata_opts / _get_automatic_metadata)
    QList<QPair<QString, QString>> md;
    QString mode = r.luma4fsc ? QStringLiteral("luma_4fsc")
                   : r.lumaOnly ? QStringLiteral("luma")
                   : r.vp.hasChroma ? QStringLiteral("chroma_merge")
                                    : QStringLiteral("chroma_combined");
    md << qMakePair(QStringLiteral("tbc_tools_application"), r.applicationName)
       << qMakePair(QStringLiteral("tbc_tools_version"), r.applicationVersion)
       << qMakePair(QStringLiteral("tbc_export_mode"), mode)
       << qMakePair(QStringLiteral("tbc_export_chroma_decoder"),
                    r.luma4fsc ? QStringLiteral("none")
                               : (r.chromaDecoderLabel.isEmpty() ? QStringLiteral("unknown") : r.chromaDecoderLabel));
    if (r.vp.black16bIre != 0)
        md << qMakePair(QStringLiteral("tbc_source_black_16b_ire"), pyFloat(r.vp.black16bIre));
    if (r.vp.white16bIre != 0)
        md << qMakePair(QStringLiteral("tbc_source_white_16b_ire"), pyFloat(r.vp.white16bIre));
    if (r.vp.blanking16bIre != 0)
        md << qMakePair(QStringLiteral("tbc_source_blanking_16b_ire"), pyFloat(r.vp.blanking16bIre));
    if (!r.sourceGitBranch.isEmpty())
        md << qMakePair(QStringLiteral("tbc_decode_git_branch"), r.sourceGitBranch);
    if (!r.sourceGitCommit.isEmpty())
        md << qMakePair(QStringLiteral("tbc_decode_git_commit"), r.sourceGitCommit);
    if (!r.sourceGitBranch.isEmpty() || !r.sourceGitCommit.isEmpty()) {
        const QString v = (!r.sourceGitBranch.isEmpty() && !r.sourceGitCommit.isEmpty())
                              ? r.sourceGitBranch + QLatin1Char('@') + r.sourceGitCommit
                              : (r.sourceGitBranch.isEmpty() ? r.sourceGitCommit : r.sourceGitBranch);
        md << qMakePair(QStringLiteral("tbc_decode_version"), v);
    }
    if (!r.blackLevel.trimmed().isEmpty()) {
        QStringList v = r.blackLevel.split(QLatin1Char(','));
        for (QString &s : v)
            s = QString::number(s.trimmed().toInt());
        if (v.size() == 1)
            v << v[0] << v[0];
        md << qMakePair(QStringLiteral("tbc_export_force_black_level"), v.join(QLatin1Char(',')));
    }
    if (r.chromaGain)
        md << qMakePair(QStringLiteral("tbc_export_chroma_gain"), pyFloat(*r.chromaGain));
    if (r.chromaPhase)
        md << qMakePair(QStringLiteral("tbc_export_chroma_phase"), pyFloat(*r.chromaPhase));
    if (r.lumaNR)
        md << qMakePair(QStringLiteral("tbc_export_luma_nr"), pyFloat(*r.lumaNR));
    if (r.chromaNR)
        md << qMakePair(QStringLiteral("tbc_export_chroma_nr"), pyFloat(*r.chromaNR));
    if (r.transformThreshold)
        md << qMakePair(QStringLiteral("tbc_export_transform_threshold"), pyFloat(*r.transformThreshold));
    if (r.ntscPhaseComp)
        md << qMakePair(QStringLiteral("tbc_export_ntsc_phase_compensation"),
                        *r.ntscPhaseComp ? QStringLiteral("true") : QStringLiteral("false"));
    md << r.metadata;
    for (const auto &kv : md)
        a << "-metadata" << kv.first + QLatin1Char('=') + kv.second;
    for (int i = 0; i < r.audio.size(); ++i) {
        const AudioInput &t = r.audio[i];
        if (!t.title.isEmpty())
            a << QStringLiteral("-metadata:s:a:%1").arg(i) << QStringLiteral("title=") + t.title;
        if (!t.language.isEmpty())
            a << QStringLiteral("-metadata:s:a:%1").arg(i) << QStringLiteral("language=") + t.language;
        if (!t.layout.isEmpty())
            a << QStringLiteral("-channel_layout:a:%1").arg(i) << t.layout;
    }
    if (res.container.toLower() == QLatin1String("mkv") && !r.attachJsonPath.isEmpty())
        a << "-attach" << r.attachJsonPath << "-metadata:s:t:0" << "mimetype=application/json";

    if (!r.audio.isEmpty())
        a << "-shortest";

    // output (_get_output_opt)
    a << "-thread_queue_size" << QString::number(r.threadQueueSize);
    if (r.checksum) {
        const QString target = outputFormat.isEmpty()
                                   ? res.outputPath
                                   : QStringLiteral("[f=%1]%2").arg(outputFormat, res.outputPath);
        a << "-f" << "tee" << QStringLiteral("[f=streamhash]%1.sha256|%2").arg(res.outputPath, target);
    } else if (!outputFormat.isEmpty()) {
        a << "-f" << outputFormat << res.outputPath;
    } else {
        a << res.outputPath;
    }
    res.args = a;
    return res;
}

} // namespace ffmpegargs
