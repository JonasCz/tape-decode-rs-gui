// ffmpegargs tests. The expected command lines are tbc-video-export's own
// (`--dry-run` output of the pinned submodule, stored below), rewritten by the
// documented D8 differences (single merged y4m input on pipe:0). When python3
// can run the submodule's tbc-video-export, the stored lines are re-checked
// live so an upstream change is noticed on a bump.
#include "export/ffmpegargs.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

namespace {

struct OracleCase
{
    const char *system;  // videoParameters.system written for tbc-video-export
    const char *options; // tbc-video-export options (besides --dry-run --threads 0)
    const char *ffmpeg;  // its ffmpeg command line (without "ffmpeg")
};

// Captured with tbc-tools e57936d: tbc-video-export --dry-run --threads 0 <options> pal_vhs out
const OracleCase kOracle[] = {
    { "PAL", "--profile ffv1",
      "-hide_banner -loglevel error -progress pipe:2 -nostdin -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_LUMA] -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_CHROMA] -filter_complex [0:v]extractplanes=y[y];[1:v]extractplanes=u+v[u][v];[y][u][v]mergeplanes=0x001020:format=yuv444p16le,setfield=tff,pad=ceil(iw/2)*2:ceil(ih/2)*2:(ow-iw)/2:(oh-ih)/2,format=yuv422p10le,setparams=range=tv:colorspace=bt470bg:color_primaries=bt470bg:color_trc=bt470bg[v_output] -map [v_output] -timecode 00:00:00:00 -framerate pal -c:v ffv1 -coder 1 -level 3 -context 1 -slices 4 -slicecrc 1 -g 1 -c:a flac -compression_level 12 -metadata tbc_tools_application=tbc-video-export -metadata tbc_tools_version=0.0.0 -metadata tbc_export_mode=chroma_merge -metadata tbc_export_chroma_decoder=mono+pal2d -metadata tbc_source_black_16b_ire=14745.599975585938 -metadata tbc_source_white_16b_ire=59417.60008049011 -metadata tbc_source_blanking_16b_ire=16384.0 -metadata tbc_decode_git_branch=UNKNOWN -metadata tbc_decode_git_commit=UNKNOWN -metadata tbc_decode_version=UNKNOWN@UNKNOWN -attach pal_vhs.tbc.json -metadata:s:t:0 mimetype=application/json out.mkv" },
    { "PAL", "--profile prores_hq",
      "-hide_banner -loglevel error -progress pipe:2 -nostdin -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_LUMA] -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_CHROMA] -filter_complex [0:v]extractplanes=y[y];[1:v]extractplanes=u+v[u][v];[y][u][v]mergeplanes=0x001020:format=yuv444p16le,setfield=tff,pad=ceil(iw/2)*2:ceil(ih/2)*2:(ow-iw)/2:(oh-ih)/2,format=yuv422p10le,setparams=range=tv:colorspace=bt470bg:color_primaries=bt470bg:color_trc=bt470bg[v_output] -map [v_output] -timecode 00:00:00:00 -framerate pal -c:v prores_ks -profile:v 3 -vendor apl0 -flags +ildct+ilme -c:a pcm_s24le -metadata tbc_tools_application=tbc-video-export -metadata tbc_tools_version=0.0.0 -metadata tbc_export_mode=chroma_merge -metadata tbc_export_chroma_decoder=mono+pal2d -metadata tbc_source_black_16b_ire=14745.599975585938 -metadata tbc_source_white_16b_ire=59417.60008049011 -metadata tbc_source_blanking_16b_ire=16384.0 -metadata tbc_decode_git_branch=UNKNOWN -metadata tbc_decode_git_commit=UNKNOWN -metadata tbc_decode_version=UNKNOWN@UNKNOWN out.mov" },
    { "NTSC", "--profile h264_web",
      "-hide_banner -loglevel error -progress pipe:2 -nostdin -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_LUMA] -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_CHROMA] -filter_complex [0:v]extractplanes=y[y];[1:v]extractplanes=u+v[u][v];[y][u][v]mergeplanes=0x001020:format=yuv444p16le,setfield=tff,bwdif,pad=ceil(iw/2)*2:ceil(ih/2)*2:(ow-iw)/2:(oh-ih)/2,format=yuv420p,setparams=range=tv:colorspace=smpte170m:color_primaries=smpte170m:color_trc=bt709[v_output] -map [v_output] -timecode 00:00:00:00 -framerate ntsc -c:v libx264 -crf 18 -preset slow -g 29.97 -bf 2 -movflags +faststart -flags +cgop -x264-params videoformat=ntsc -c:a aac -ar 48000 -b:a 320K -metadata tbc_tools_application=tbc-video-export -metadata tbc_tools_version=0.0.0 -metadata tbc_export_mode=chroma_merge -metadata tbc_export_chroma_decoder=mono+ntsc2d -metadata tbc_source_black_16b_ire=14745.599975585938 -metadata tbc_source_white_16b_ire=59417.60008049011 -metadata tbc_source_blanking_16b_ire=16384.0 -metadata tbc_decode_git_branch=UNKNOWN -metadata tbc_decode_git_commit=UNKNOWN -metadata tbc_decode_version=UNKNOWN@UNKNOWN out.mp4" },
    { "PAL", "--luma-only",
      "-hide_banner -loglevel error -progress pipe:2 -nostdin -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_LUMA] -filter_complex [0:v]setfield=tff,format=gray16le,setparams=range=tv:colorspace=bt470bg:color_primaries=bt470bg:color_trc=bt470bg[v_output] -map [v_output] -timecode 00:00:00:00 -framerate pal -c:v ffv1 -coder 1 -level 3 -context 1 -slices 4 -slicecrc 1 -g 1 -c:a flac -compression_level 12 -metadata tbc_tools_application=tbc-video-export -metadata tbc_tools_version=0.0.0 -metadata tbc_export_mode=luma -metadata tbc_export_chroma_decoder=mono -metadata tbc_source_black_16b_ire=14745.599975585938 -metadata tbc_source_white_16b_ire=59417.60008049011 -metadata tbc_source_blanking_16b_ire=16384.0 -metadata tbc_decode_git_branch=UNKNOWN -metadata tbc_decode_git_commit=UNKNOWN -metadata tbc_decode_version=UNKNOWN@UNKNOWN -attach pal_vhs.tbc.json -metadata:s:t:0 mimetype=application/json out.mkv" },
    { "PAL", "--profile h264 --vaapi",
      "-hide_banner -loglevel error -progress pipe:2 -hwaccel vaapi -hwaccel_output_format vaapi -nostdin -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_LUMA] -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_CHROMA] -filter_complex [0:v]extractplanes=y[y];[1:v]extractplanes=u+v[u][v];[y][u][v]mergeplanes=0x001020:format=yuv444p16le,setfield=tff,pad=ceil(iw/2)*2:ceil(ih/4)*4:(ow-iw)/2:(oh-ih)/2,format=yuv420p,setparams=range=tv:colorspace=bt470bg:color_primaries=bt470bg:color_trc=bt470bg,hwupload[v_output] -map [v_output] -timecode 00:00:00:00 -framerate pal -c:v h264_vaapi -rc_mode CQP -global_quality 24 -movflags +faststart -c:a aac -ar 48000 -b:a 320K -metadata tbc_tools_application=tbc-video-export -metadata tbc_tools_version=0.0.0 -metadata tbc_export_mode=chroma_merge -metadata tbc_export_chroma_decoder=mono+pal2d -metadata tbc_source_black_16b_ire=14745.599975585938 -metadata tbc_source_white_16b_ire=59417.60008049011 -metadata tbc_source_blanking_16b_ire=16384.0 -metadata tbc_decode_git_branch=UNKNOWN -metadata tbc_decode_git_commit=UNKNOWN -metadata tbc_decode_version=UNKNOWN@UNKNOWN out.mp4" },
    { "SECAM", "--profile h264_web",
      "-hide_banner -loglevel error -progress pipe:2 -nostdin -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_LUMA] -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_CHROMA] -filter_complex [0:v]extractplanes=y[y];[1:v]extractplanes=u+v[u][v];[y][u][v]mergeplanes=0x001020:format=yuv444p16le,setfield=tff,bwdif,pad=ceil(iw/2)*2:ceil(ih/2)*2:(ow-iw)/2:(oh-ih)/2,format=yuv420p,setparams=range=tv:colorspace=bt470bg:color_primaries=bt470bg:color_trc=bt470bg[v_output] -map [v_output] -timecode 00:00:00:00 -framerate pal -c:v libx264 -crf 18 -preset slow -g 25 -bf 2 -movflags +faststart -flags +cgop -x264-params videoformat=secam -c:a aac -ar 48000 -b:a 320K -metadata tbc_tools_application=tbc-video-export -metadata tbc_tools_version=0.0.0 -metadata tbc_export_mode=chroma_merge -metadata tbc_export_chroma_decoder=mono+secam -metadata tbc_source_black_16b_ire=14745.599975585938 -metadata tbc_source_white_16b_ire=59417.60008049011 -metadata tbc_source_blanking_16b_ire=16384.0 -metadata tbc_decode_git_branch=UNKNOWN -metadata tbc_decode_git_commit=UNKNOWN -metadata tbc_decode_version=UNKNOWN@UNKNOWN out.mp4" },
    { "SECAM", "--profile d10",
      "-hide_banner -loglevel error -progress pipe:2 -nostdin -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_LUMA] -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_CHROMA] -filter_complex [0:v]extractplanes=y[y];[1:v]extractplanes=u+v[u][v];[y][u][v]mergeplanes=0x001020:format=yuv444p16le,setfield=tff,scale=720:576:flags=lanczos:interl=1,pad=720:608:0:32,setdar=4/3,format=yuv422p,setparams=range=tv:colorspace=bt470bg:color_primaries=bt470bg:color_trc=bt470bg[v_output] -map [v_output] -timecode 00:00:00:00 -framerate pal -c:v mpeg2video -minrate 50000000 -maxrate 50000000 -b:v 50000000 -g 1 -flags ildct+ilme+low_delay -intra_vlc 1 -non_linear_quant 1 -dc 10 -ps 1 -qmin 1 -qmax 3 -bufsize 2000000 -rc_init_occupancy 2000000 -video_format secam -c:a pcm_s24le -metadata tbc_tools_application=tbc-video-export -metadata tbc_tools_version=0.0.0 -metadata tbc_export_mode=chroma_merge -metadata tbc_export_chroma_decoder=mono+secam -metadata tbc_source_black_16b_ire=14745.599975585938 -metadata tbc_source_white_16b_ire=59417.60008049011 -metadata tbc_source_blanking_16b_ire=16384.0 -metadata tbc_decode_git_branch=UNKNOWN -metadata tbc_decode_git_commit=UNKNOWN -metadata tbc_decode_version=UNKNOWN@UNKNOWN -f mxf_d10 out.mxf" },
    { "PAL", "--checksum --force-black-level 16 --d1",
      "-hide_banner -loglevel error -progress pipe:2 -nostdin -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_LUMA] -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_CHROMA] -filter_complex [0:v]extractplanes=y[y];[1:v]extractplanes=u+v[u][v];[y][u][v]mergeplanes=0x001020:format=yuv444p16le,setfield=tff,colorlevels=rimin=16/255:gimin=16/255:bimin=16/255,scale=720:576:flags=lanczos:interl=1,setsar=128/117,pad=ceil(iw/2)*2:ceil(ih/2)*2:(ow-iw)/2:(oh-ih)/2,format=yuv422p10le,setparams=range=tv:colorspace=bt470bg:color_primaries=bt470bg:color_trc=bt470bg[v_output] -map [v_output] -timecode 00:00:00:00 -framerate pal -c:v ffv1 -coder 1 -level 3 -context 1 -slices 4 -slicecrc 1 -g 1 -c:a flac -compression_level 12 -metadata tbc_tools_application=tbc-video-export -metadata tbc_tools_version=0.0.0 -metadata tbc_export_mode=chroma_merge -metadata tbc_export_chroma_decoder=mono+pal2d -metadata tbc_source_black_16b_ire=14745.599975585938 -metadata tbc_source_white_16b_ire=59417.60008049011 -metadata tbc_source_blanking_16b_ire=16384.0 -metadata tbc_decode_git_branch=UNKNOWN -metadata tbc_decode_git_commit=UNKNOWN -metadata tbc_decode_version=UNKNOWN@UNKNOWN -metadata tbc_export_force_black_level=16,16,16 -attach pal_vhs.tbc.json -metadata:s:t:0 mimetype=application/json -f tee [f=streamhash]out.mkv.sha256|out.mkv" },
    { "PAL", "--luma-4fsc",
      "-hide_banner -loglevel error -progress pipe:2 -nostdin -f rawvideo -pix_fmt gray16le -framerate pal -video_size 1135x626 -thread_queue_size 1024 -i pal_vhs.tbc -filter_complex [0:v]il=l=i:c=i,setfield=tff,format=gray16le,setparams=range=tv:colorspace=bt470bg:color_primaries=bt470bg:color_trc=bt470bg[v_output] -map [v_output] -timecode 00:00:00:00 -framerate pal -c:v ffv1 -coder 1 -level 3 -context 1 -slices 4 -slicecrc 1 -g 1 -c:a flac -compression_level 12 -metadata tbc_tools_application=tbc-video-export -metadata tbc_tools_version=0.0.0 -metadata tbc_export_mode=luma_4fsc -metadata tbc_export_chroma_decoder=none -metadata tbc_source_black_16b_ire=14745.599975585938 -metadata tbc_source_white_16b_ire=59417.60008049011 -metadata tbc_source_blanking_16b_ire=16384.0 -metadata tbc_decode_git_branch=UNKNOWN -metadata tbc_decode_git_commit=UNKNOWN -metadata tbc_decode_version=UNKNOWN@UNKNOWN -attach pal_vhs.tbc.json -metadata:s:t:0 mimetype=application/json out.mkv" },
    { "PAL", "--full-frame",
      "-hide_banner -loglevel error -progress pipe:2 -nostdin -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_LUMA] -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_CHROMA] -filter_complex [0:v]extractplanes=y[y];[1:v]extractplanes=u+v[u][v];[y][u][v]mergeplanes=0x001020:format=yuv444p16le,setfield=tff,pad=ceil(iw/2)*2:ceil(ih/2)*2:(ow-iw)/2:(oh-ih)/2,format=yuv422p10le,setparams=range=tv:colorspace=bt470bg:color_primaries=bt470bg:color_trc=bt470bg[v_output] -map [v_output] -timecode 00:00:00:00 -framerate pal -c:v ffv1 -coder 1 -level 3 -context 1 -slices 6 -slicecrc 1 -g 1 -c:a flac -compression_level 12 -metadata tbc_tools_application=tbc-video-export -metadata tbc_tools_version=0.0.0 -metadata tbc_export_mode=chroma_merge -metadata tbc_export_chroma_decoder=mono+pal2d -metadata tbc_source_black_16b_ire=14745.599975585938 -metadata tbc_source_white_16b_ire=59417.60008049011 -metadata tbc_source_blanking_16b_ire=16384.0 -metadata tbc_decode_git_branch=UNKNOWN -metadata tbc_decode_git_commit=UNKNOWN -metadata tbc_decode_version=UNKNOWN@UNKNOWN -attach pal_vhs.tbc.json -metadata:s:t:0 mimetype=application/json out.mkv" },
    { "NTSC", "--profile h265 --nvenc --hwaccel-device 1",
      "-hide_banner -loglevel error -progress pipe:2 -nostdin -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_LUMA] -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_CHROMA] -filter_complex [0:v]extractplanes=y[y];[1:v]extractplanes=u+v[u][v];[y][u][v]mergeplanes=0x001020:format=yuv444p16le,setfield=tff,pad=ceil(iw/2)*2:ceil(ih/2)*2:(ow-iw)/2:(oh-ih)/2,format=yuv420p,setparams=range=tv:colorspace=smpte170m:color_primaries=smpte170m:color_trc=bt709[v_output] -map [v_output] -timecode 00:00:00:00 -framerate ntsc -c:v hevc_nvenc -rc constqp -qp 24 -b_ref_mode 0 -movflags +faststart -gpu 1 -c:a aac -ar 48000 -b:a 320K -metadata tbc_tools_application=tbc-video-export -metadata tbc_tools_version=0.0.0 -metadata tbc_export_mode=chroma_merge -metadata tbc_export_chroma_decoder=mono+ntsc2d -metadata tbc_source_black_16b_ire=14745.599975585938 -metadata tbc_source_white_16b_ire=59417.60008049011 -metadata tbc_source_blanking_16b_ire=16384.0 -metadata tbc_decode_git_branch=UNKNOWN -metadata tbc_decode_git_commit=UNKNOWN -metadata tbc_decode_version=UNKNOWN@UNKNOWN out.mp4" },
    { "PAL-M", "--profile h264_web --force-anamorphic",
      "-hide_banner -loglevel error -progress pipe:2 -nostdin -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_LUMA] -thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_CHROMA] -filter_complex [0:v]extractplanes=y[y];[1:v]extractplanes=u+v[u][v];[y][u][v]mergeplanes=0x001020:format=yuv444p16le,setfield=tff,bwdif,pad=ceil(iw/2)*2:ceil(ih/2)*2:(ow-iw)/2:(oh-ih)/2,setdar=16/9,format=yuv420p,setparams=range=tv:colorspace=bt470bg:color_primaries=bt470bg:color_trc=bt709[v_output] -map [v_output] -timecode 00:00:00:00 -framerate ntsc -c:v libx264 -crf 18 -preset slow -g 29.97 -bf 2 -movflags +faststart -flags +cgop -x264-params videoformat=pal -c:a aac -ar 48000 -b:a 320K -metadata tbc_tools_application=tbc-video-export -metadata tbc_tools_version=0.0.0 -metadata tbc_export_mode=chroma_merge -metadata tbc_export_chroma_decoder=mono+pal2d -metadata tbc_source_black_16b_ire=14745.599975585938 -metadata tbc_source_white_16b_ire=59417.60008049011 -metadata tbc_source_blanking_16b_ire=16384.0 -metadata tbc_decode_git_branch=UNKNOWN -metadata tbc_decode_git_commit=UNKNOWN -metadata tbc_decode_version=UNKNOWN@UNKNOWN out.mp4" },
};

QJsonObject loadProfiles()
{
    QFile f(QStringLiteral(TDGUI_EXPORT_PROFILES));
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

VideoParams sampleParams(const QString &system)
{
    VideoParams vp;
    vp.system = system == QLatin1String("SECAM") ? QStringLiteral("PAL") : system;
    vp.colorSystem = system == QLatin1String("SECAM") ? QStringLiteral("SECAM")
                     : system == QLatin1String("NTSC") ? QStringLiteral("NTSC")
                                                       : QStringLiteral("PAL");
    vp.is525 = system == QLatin1String("NTSC") || system == QLatin1String("PAL-M");
    vp.fieldWidth = 1135;
    vp.fieldHeight = 313;
    vp.black16bIre = 14745.599975585938;
    vp.white16bIre = 59417.60008049011;
    vp.blanking16bIre = 16384.0;
    vp.hasChroma = true;
    vp.tapeFormat = QStringLiteral("TAPE");
    return vp;
}

ffmpegargs::Request requestFor(const OracleCase &c)
{
    ffmpegargs::Request r;
    const QString system = QString::fromLatin1(c.system);
    r.vp = sampleParams(system);
    r.outputPath = QStringLiteral("out");
    r.overwrite = false;
    r.applicationName = QStringLiteral("tbc-video-export");
    r.applicationVersion = QStringLiteral("0.0.0");
    r.sourceGitBranch = QStringLiteral("UNKNOWN");
    r.sourceGitCommit = QStringLiteral("UNKNOWN");
    r.attachJsonPath = QStringLiteral("pal_vhs.tbc.json");
    r.profile = QStringLiteral("ffv1");
    const QStringList o = QString::fromLatin1(c.options).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    for (int i = 0; i < o.size(); ++i) {
        const QString &a = o[i];
        if (a == QLatin1String("--profile"))
            r.profile = o.value(++i);
        else if (a == QLatin1String("--luma-only"))
            r.lumaOnly = true;
        else if (a == QLatin1String("--luma-4fsc"))
            r.luma4fsc = true;
        else if (a == QLatin1String("--vaapi") || a == QLatin1String("--nvenc") || a == QLatin1String("--quicksync")
                 || a == QLatin1String("--amf"))
            r.hwaccel = a.mid(2);
        else if (a == QLatin1String("--hwaccel-device"))
            r.hwaccelDevice = o.value(++i);
        else if (a == QLatin1String("--checksum"))
            r.checksum = true;
        else if (a == QLatin1String("--force-black-level"))
            r.blackLevel = o.value(++i);
        else if (a == QLatin1String("--d1"))
            r.standardD1 = true;
        else if (a == QLatin1String("--full-frame"))
            r.fullFrame = true;
        else if (a == QLatin1String("--force-anamorphic"))
            r.anamorphic = true;
    }
    const QString chroma = system == QLatin1String("NTSC")    ? QStringLiteral("ntsc2d")
                           : system == QLatin1String("SECAM") ? QStringLiteral("secam")
                                                              : QStringLiteral("pal2d");
    r.chromaDecoderLabel = r.lumaOnly ? QStringLiteral("mono") : QStringLiteral("mono+") + chroma;
    return r;
}

// tbc-video-export's line -> ours (docs/UPSTREAM.md D8)
QStringList expectedFromUpstream(QString line)
{
    line.replace(QLatin1String("-thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_LUMA] -thread_queue_size 1024 -i "
                               "[PIPE_IN_TBC-CHROMA-DECODER_CHROMA]"),
                 QLatin1String("-i pipe:0"));
    line.replace(QLatin1String("-thread_queue_size 1024 -i [PIPE_IN_TBC-CHROMA-DECODER_LUMA]"),
                 QLatin1String("-i pipe:0"));
    line.replace(QLatin1String("-f rawvideo -pix_fmt gray16le -framerate pal -video_size 1135x626 -thread_queue_size 1024 -i pal_vhs.tbc"),
                 QLatin1String("-i pipe:0"));
    line.replace(QLatin1String("[0:v]extractplanes=y[y];[1:v]extractplanes=u+v[u][v];[y][u][v]mergeplanes=0x001020:format=yuv444p16le,"),
                 QLatin1String("[0:v]"));
    line.replace(QLatin1String("[0:v]il=l=i:c=i,"), QLatin1String("[0:v]"));
    // -thread_queue_size is an output option here (ffmpeg 9): before the
    // output, which is "<path>" or "-f <fmt> <path>".
    QStringList a = line.split(QLatin1Char(' '));
    const int at = a.size() >= 3 && a[a.size() - 3] == QLatin1String("-f") ? a.size() - 3 : a.size() - 1;
    a.insert(at, QStringLiteral("1024"));
    a.insert(at, QStringLiteral("-thread_queue_size"));
    return a;
}

QString diff(const QStringList &a, const QStringList &b)
{
    for (int i = 0; i < std::max(a.size(), b.size()); ++i) {
        if (a.value(i) != b.value(i))
            return QStringLiteral("first difference at arg %1: got \"%2\", expected \"%3\"\n got: %4\n exp: %5")
                .arg(i).arg(a.value(i), b.value(i), a.join(' '), b.join(' '));
    }
    return QString();
}

} // namespace

class TestFfmpegArgs : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase();
    void oracle_data();
    void oracle();
    void liveUpstreamDryRun_data() { oracle_data(); }
    void liveUpstreamDryRun();
    void audioTracksAndChapters();
    void variantSelection();
    void profileList();
    void errors();

private:
    QJsonObject m_profiles;
    QString m_python;
};

void TestFfmpegArgs::initTestCase()
{
    m_profiles = loadProfiles();
    QVERIFY(!m_profiles.isEmpty());
    m_python = QStandardPaths::findExecutable(QStringLiteral("python3"));
}

void TestFfmpegArgs::oracle_data()
{
    QTest::addColumn<int>("index");
    for (int i = 0; i < int(std::size(kOracle)); ++i)
        QTest::newRow(qPrintable(QStringLiteral("%1 %2").arg(kOracle[i].system, kOracle[i].options))) << i;
}

void TestFfmpegArgs::oracle()
{
    QFETCH(int, index);
    const OracleCase &c = kOracle[index];
    const ffmpegargs::Result res = ffmpegargs::build(m_profiles, requestFor(c));
    QVERIFY2(res.ok(), qPrintable(res.error));
    const QStringList expected = expectedFromUpstream(QString::fromLatin1(c.ffmpeg));
    const QString d = diff(res.args, expected);
    QVERIFY2(d.isEmpty(), qPrintable(d));
    QCOMPARE(res.outputPath, expected.last().section(QLatin1Char('|'), -1));
}

void TestFfmpegArgs::liveUpstreamDryRun()
{
    QFETCH(int, index);
    const OracleCase &c = kOracle[index];
    if (m_python.isEmpty() || QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty())
        QSKIP("python3 or ffmpeg not on PATH");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QDir d(dir.path());
    d.mkdir(QStringLiteral("bin"));
    for (const char *tool : { "tbc-chroma-decoder", "tbc-dropout-correct" })
        QFile::link(QStringLiteral("/bin/true"), d.filePath(QStringLiteral("bin/") + QLatin1String(tool)));
    for (const char *f : { "pal_vhs.tbc", "pal_vhs_chroma.tbc" }) {
        QFile e(d.filePath(QLatin1String(f)));
        QVERIFY(e.open(QIODevice::WriteOnly));
    }
    // Written as text so floats keep their JSON spelling (16384.0, not 16384).
    QFile j(d.filePath(QStringLiteral("pal_vhs.tbc.json")));
    QVERIFY(j.open(QIODevice::WriteOnly));
    QByteArray fields;
    for (int i = 0; i < 4; ++i)
        fields += QStringLiteral("%1{\"seqNo\": %2, \"isFirstField\": %3, \"fieldPhaseID\": 1}")
                      .arg(i ? "," : "").arg(i + 1).arg(i % 2 == 0 ? "true" : "false").toLatin1();
    j.write(QStringLiteral("{\"videoParameters\": {\"numberOfSequentialFields\": 4, \"gitBranch\": \"UNKNOWN\", "
                           "\"gitCommit\": \"UNKNOWN\", \"system\": \"%1\", \"fieldWidth\": 1135, "
                           "\"sampleRate\": 17734375.0, \"black16bIre\": 14745.599975585938, "
                           "\"white16bIre\": 59417.60008049011, \"blanking16bIre\": 16384.0, \"fieldHeight\": 313, "
                           "\"colourBurstStart\": 98, \"colourBurstEnd\": 138, \"activeVideoStart\": 185, "
                           "\"activeVideoEnd\": 1107, \"tapeFormat\": \"TAPE\"}, \"fields\": [")
                .arg(QLatin1String(c.system)).toLatin1()
            + fields + "]}");
    j.close();

    QProcess p;
    p.setWorkingDirectory(dir.path());
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("PATH"), d.filePath(QStringLiteral("bin")) + QLatin1Char(':') + env.value(QStringLiteral("PATH")));
    env.insert(QStringLiteral("PYTHONDONTWRITEBYTECODE"), QStringLiteral("1"));
    env.insert(QStringLiteral("PYTHONPATH"), QStringLiteral(TDGUI_TBC_VIDEO_EXPORT_SRC));
    p.setProcessEnvironment(env);
    p.setProcessChannelMode(QProcess::MergedChannels);
    QStringList args { "-m", "tbc_video_export", "--dry-run", "--threads", "0" };
    args << QString::fromLatin1(c.options).split(QLatin1Char(' '), Qt::SkipEmptyParts) << "pal_vhs" << "out";
    p.start(m_python, args);
    QVERIFY(p.waitForFinished(60000));
    const QString out = QString::fromUtf8(p.readAll());
    if (out.contains(QLatin1String("ModuleNotFoundError")))
        QSKIP("tbc-video-export dependencies missing (typing-extensions)");
    QString line;
    for (const QString &l : out.split(QLatin1Char('\n')))
        if (l.startsWith(QLatin1String("ffmpeg -")))
            line = l.mid(7);
    QVERIFY2(!line.isEmpty(), qPrintable(out.right(2000)));
    const QString d2 = diff(line.split(QLatin1Char(' ')), QString::fromLatin1(c.ffmpeg).split(QLatin1Char(' ')));
    QVERIFY2(d2.isEmpty(), qPrintable("upstream tbc-video-export changed: " + d2));
}

void TestFfmpegArgs::audioTracksAndChapters()
{
    QTemporaryDir dir;
    ffmpegargs::Request r;
    r.vp = sampleParams(QStringLiteral("PAL"));
    r.profile = QStringLiteral("ffv1");
    r.outputPath = QStringLiteral("/x/capture.mov");   // extension replaced by the container
    r.threads = 4;
    r.chromaDecoderLabel = QStringLiteral("mono+transform2d");
    r.chromaGain = 1.5;
    r.topFieldFirst = false;
    r.audio = { { QStringLiteral("HiFi"), QStringLiteral("eng"), QString(), 2, 48000, 24 },
                { QStringLiteral("Linear"), QString(), QStringLiteral("mono"), 1, 44100, 16 } };
    r.chapters = { { 0.0, 1.5, QStringLiteral("Start") }, { 1.5, 3.0, QStringLiteral("A=B") } };
    r.ffmetadataPath = dir.filePath(QStringLiteral("chapters.txt"));
    r.metadata = { { QStringLiteral("title"), QStringLiteral("Tape 1") } };
    const auto res = ffmpegargs::build(m_profiles, r);
    QVERIFY2(res.ok(), qPrintable(res.error));
    QCOMPARE(res.outputPath, QStringLiteral("/x/capture.mkv"));
    const QString expected = QStringLiteral(
        "-hide_banner -loglevel error -progress pipe:2 -y -threads 4 -nostdin -i pipe:0 "
        "-probesize 32 -analyzeduration 0 -f s24le -ar 48000 -ac 2 -i {AUDIO0} -probesize 32 -analyzeduration 0 -f s16le -ar 44100 -ac 1 -i {AUDIO1} -i %1 "
        "-filter_complex [0:v]setfield=bff,pad=ceil(iw/2)*2:ceil(ih/2)*2:(ow-iw)/2:(oh-ih)/2,format=yuv422p10le,"
        "setparams=range=tv:colorspace=bt470bg:color_primaries=bt470bg:color_trc=bt470bg[v_output] "
        "-map [v_output] -map 1:a -map 2:a -map_metadata 3 -map_chapters 3 -timecode 00:00:00:00 -framerate pal "
        "-c:v ffv1 -coder 1 -level 3 -context 1 -slices 4 -slicecrc 1 -g 1 -c:a flac -compression_level 12 "
        "-metadata tbc_tools_application=tape-decode-gui -metadata tbc_tools_version= -metadata tbc_export_mode=chroma_merge "
        "-metadata tbc_export_chroma_decoder=mono+transform2d -metadata tbc_source_black_16b_ire=14745.599975585938 "
        "-metadata tbc_source_white_16b_ire=59417.60008049011 -metadata tbc_source_blanking_16b_ire=16384.0 "
        "-metadata tbc_export_chroma_gain=1.5 -metadata title=Tape§1 "
        "-metadata:s:a:0 title=HiFi -metadata:s:a:0 language=eng -metadata:s:a:1 title=Linear -channel_layout:a:1 mono "
        "-shortest -thread_queue_size 1024 /x/capture.mkv").arg(r.ffmetadataPath);
    QStringList exp = expected.split(QLatin1Char(' '));
    for (QString &s : exp)
        s.replace(QChar(0x00A7), QLatin1Char(' '));
    const QString d = diff(res.args, exp);
    QVERIFY2(d.isEmpty(), qPrintable(d));

    QFile f(r.ffmetadataPath);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(f.readAll()),
             QStringLiteral(";FFMETADATA1\n[CHAPTER]\nTIMEBASE=1/1000\nSTART=0\nEND=1500\ntitle=Start\n"
                            "[CHAPTER]\nTIMEBASE=1/1000\nSTART=1500\nEND=3000\ntitle=A\\=B\n"));
}

void TestFfmpegArgs::variantSelection()
{
    using namespace ffmpegargs;
    const VideoParams pal = sampleParams(QStringLiteral("PAL")), ntsc = sampleParams(QStringLiteral("NTSC")),
                      secam = sampleParams(QStringLiteral("SECAM")), palm = sampleParams(QStringLiteral("PAL-M"));
    auto vprof = [&](const QString &p, const VideoParams &vp, const QString &hw = QString()) {
        Request r;
        r.profile = p;
        r.vp = vp;
        r.hwaccel = hw;
        r.outputPath = QStringLiteral("o");
        return build(m_profiles, r).videoProfile;
    };
    QCOMPARE(vprof("h264_web", pal), QStringLiteral("x264_web_pal"));
    QCOMPARE(vprof("h264_web", ntsc), QStringLiteral("x264_web_ntsc"));
    QCOMPARE(vprof("h264_web", palm), QStringLiteral("x264_web_palm"));
    QCOMPARE(vprof("h264_web", secam), QStringLiteral("x264_web_secam"));
    // Upstream quirk kept: x264_web has no SECAM variant, and the first
    // variant without a video_system (h264_vaapi) matches before the PAL
    // geometry fallback is tried (tbc-video-export --dry-run does the same).
    QCOMPARE(vprof("x264_web", secam), QStringLiteral("h264_vaapi"));
    QCOMPARE(vprof("d10", secam), QStringLiteral("d10_mpeg2_pal"));
    QCOMPARE(vprof("d10", palm), QStringLiteral("d10_mpeg2_ntsc"));       // PAL-M: NTSC geometry
    QCOMPARE(vprof("h264", pal, "nvenc"), QStringLiteral("h264_nvenc"));
    QCOMPARE(vprof("prores_hq", pal, "videotoolbox"), QStringLiteral("prores_422_hq_videotoolbox"));
    QCOMPARE(vprof("prores_hq", pal), QStringLiteral("prores_422_hq"));
    QCOMPARE(containerFor(m_profiles, "d10", pal, QString()), QStringLiteral("mxf"));
    QCOMPARE(containerFor(m_profiles, QString(), pal, QString()), QStringLiteral("mkv")); // default profile
    QCOMPARE(videoSystemName(secam), QStringLiteral("secam"));
}

void TestFfmpegArgs::profileList()
{
    const QStringList names = ffmpegargs::profileNames(m_profiles);
    QCOMPARE(names.first(), QStringLiteral("ffv1"));
    QVERIFY(names.contains(QStringLiteral("h264_web")));
    QVERIFY(!names.contains(QStringLiteral("x264_web")));
    QVERIFY(ffmpegargs::profileNames(m_profiles, true).contains(QStringLiteral("x264_web")));
    QCOMPARE(ffmpegargs::defaultProfile(m_profiles), QStringLiteral("ffv1"));
}

void TestFfmpegArgs::errors()
{
    ffmpegargs::Request r;
    r.vp = sampleParams(QStringLiteral("PAL"));
    r.profile = QStringLiteral("nope");
    QVERIFY(!ffmpegargs::build(m_profiles, r).ok());
    r.profile = QStringLiteral("ffv1");
    r.hwaccel = QStringLiteral("vaapi"); // ffv1 has no VA-API variant
    QVERIFY(!ffmpegargs::build(m_profiles, r).ok());
    r.hwaccel.clear();
    r.blackLevel = QStringLiteral("1,2");
    QVERIFY(!ffmpegargs::build(m_profiles, r).ok());
}

QTEST_GUILESS_MAIN(TestFfmpegArgs)
#include "tst_ffmpegargs.moc"
