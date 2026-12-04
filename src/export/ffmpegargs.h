// ffmpeg command line for an export (plan §4.8): a C++ port of
// tbc-video-export's WrapperFFmpeg (process/wrapper/wrapper_ffmpeg.py) driven
// by its profile file (resources/export-profiles.json, the
// --dump-default-config output).
//
// Differences from tbc-video-export (docs/UPSTREAM.md D8):
//  - exactly one video input, `pipe:0`: a y4m stream that is already the
//    merged YUV444P16 (GRAY16 for luma only / raw 4fsc luma), so the filter
//    graph always starts with `[0:v]` (no extractplanes/mergeplanes, no
//    il=l=i:c=i for 4fsc: the caller weaves the two fields);
//  - audio inputs are raw PCM pipes (`{AUDIO<i>}` placeholders, replaced by
//    FfmpegSink), already trimmed and aligned: `-f s<bits>le -ar -ac`, no
//    `-ss/-t/-itsoffset`; `-shortest` is added as a safety net (R12);
//  - chapters come from our markers through an ffmetadata file we write;
//  - no subtitles / VBI metadata export, no two-step mode.
#pragma once

#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

#include "engine/fielddata.h"

namespace ffmpegargs {

struct Chapter
{
    double startSeconds = 0;
    double endSeconds = 0;
    QString title;
};

struct AudioInput
{
    QString title;
    QString language;
    QString layout;       // -channel_layout:a:<i> (empty = none)
    int channels = 2;
    int rate = 48000;
    int bits = 24;        // 16, 24 or 32 (signed little-endian PCM)
};

struct Request
{
    QString profile;              // profiles[].name ("" = the profile flagged default)
    QString hwaccel;              // "" | vaapi | nvenc | quicksync | amf | videotoolbox
    QString hwaccelDevice;
    QString outputPath;           // extension replaced by the profile's container
    VideoParams vp;               // system / colorSystem / isWidescreen
    bool lumaOnly = false;        // GRAY16 input, gray output format
    bool luma4fsc = false;        // raw 4fsc luma (woven GRAY16 y4m)

    // Framing, as tbc-video-export options (affect the D1 resize and DAR)
    bool standardD1 = false;      // --standard / --d1
    bool letterbox = false;       // --letterbox (DAR 16/9)
    bool fullFrame = false;       // --full-frame (ffv1 slice fix-up; no D1)
    bool fullVertical = false;    // --full-vertical (no D1)
    bool vbi = false;             // --vbi (no D1)

    QString fieldOrder = QStringLiteral("auto"); // auto | tff | bff | progressive
    bool topFieldFirst = true;    // ChromaStage::isTopFieldFirst() (used for auto)
    bool anamorphic = false;      // --force-anamorphic
    QString blackLevel;           // --force-black-level: "" | "R" | "R,G,B" (0..255)
    int videoBitDepth = 0;        // --video-bitdepth (0 = profile's format)
    QStringList appendVideoFilters;   // --append-video-filter
    QStringList appendOtherFilters;   // --append-other-filter
    QStringList appendFilterProfiles; // --append-filter (filter_profiles names)

    QList<QPair<QString, QString>> metadata; // --metadata k v
    QVector<Chapter> chapters;    // written to ffmetadataPath and mapped
    QString ffmetadataPath;       // where build() may write the ffmetadata file
    QString attachJsonPath;       // .tbc.json attached to MKV outputs ("" = none)
    QString timecode = QStringLiteral("00:00:00:00");
    bool checksum = false;        // --checksum (streamhash tee)
    bool overwrite = true;        // -y
    int threads = 0;              // -threads (0 = ffmpeg default)
    int threadQueueSize = 1024;   // --thread-queue-size

    QVector<AudioInput> audio;
    QString audioProfileOverride; // "" = the profile's audio_profile

    // Automatic metadata (tbc_* keys)
    QString applicationName = QStringLiteral("tape-decode-gui");
    QString applicationVersion;
    QString chromaDecoderLabel;   // tbc_export_chroma_decoder, e.g. "mono+pal2d"
    QString sourceGitBranch;      // videoParameters.gitBranch / gitCommit ("" = absent)
    QString sourceGitCommit;
    // tbc_export_* keys: only for options the user set explicitly
    std::optional<double> chromaGain, chromaPhase, lumaNR, chromaNR, transformThreshold;
    std::optional<bool> ntscPhaseComp;
};

struct Result
{
    QStringList args;             // without the ffmpeg executable
    QString container;            // mkv, mov, mp4, mxf
    QString outputPath;           // with the container extension
    QString videoProfile;         // selected video_profiles[].name
    QString audioProfile;
    QString error;                // non-empty: args are not usable
    bool ok() const { return error.isEmpty(); }
};

Result build(const QJsonObject &profilesJson, const Request &r);

// Profile names in file order (deprecated ones only on request).
QStringList profileNames(const QJsonObject &profilesJson, bool includeDeprecated = false);
QString defaultProfile(const QJsonObject &profilesJson);
// Hardware encoders (hardware_accel values) the profile has a variant for.
QStringList hardwareEncoders(const QJsonObject &root, const QString &profile);
// Container of the video-profile variant build() would select ("" if none).
QString containerFor(const QJsonObject &profilesJson, const QString &profile, const VideoParams &vp,
                     const QString &hwaccel);
// FFMETADATA1 file with global metadata and chapters (ms time base).
bool writeFfmetadata(const QVector<Chapter> &chapters, const QList<QPair<QString, QString>> &metadata,
                     const QString &path, QString *error);

// tbc-video-export's VideoSystem name for our parameters: pal, ntsc, pal_m, secam.
QString videoSystemName(const VideoParams &vp);

} // namespace ffmpegargs
