// UPSTREAM-PROVENANCE (tdgui; stripped by scripts/upstream-diff.sh)
// Upstream: third_party/tbc-tools/src/library/tbc/tbcmetadata.cpp
// Upstream commit: e57936d6615164864c6bd1560e86dce081b28b6b
// Derived (re-expressed, not copied; review by hand on a bump):
//   - toVideoParameters(): VideoParameters::read(JsonReader&) (llround of IRE levels,
//     SECAM default chromaDecoder) + initialiseVideoSystemParameters() (fSC, line defaults)
//   - subcarrierFrequency(): the fSC column of VIDEO_SYSTEM_DEFAULTS
//   - pairFields(): getNumberOfFrames() / getFieldNumber()
//   - isTapeSource(): tbc-video-export common/tbc_json_helper.py is_tape_source
// See docs/UPSTREAM.md (D7).
// END-PROVENANCE
#include "stages/tbcadapter.h"

#include <QJsonDocument>
#include <QJsonObject>

#include <cmath>

namespace TbcAdapter {

double subcarrierFrequency(VideoSystem system)
{
    // Mirrors VIDEO_SYSTEM_DEFAULTS in tbc-tools src/library/tbc/tbcmetadata.cpp
    // (pinned e57936d). SECAM/MESECAM use PAL's value as a placeholder there too.
    switch (system) {
    case NTSC:
        return 315.0e6 / 88.0;
    case PAL_M:
        return 5.0e6 * (63.0 / 88.0) * (909.0 / 910.0);
    case PAL:
    case SECAM:
    case MESECAM:
    default:
        return (283.75 * 15625) + 25;
    }
}

static qint32 roundIre(double v)
{
    // JsonReader::readSignedInteger: llround of the JSON number
    return static_cast<qint32>(std::llround(v));
}

QString effectiveSystemName(const VideoParams &in)
{
    // Workaround: the decoder writes "PAL" as the system for SECAM/MESECAM
    // (upstream fix pending), which would select the PAL decoders. The colour
    // system is reported correctly, so force SECAM from it, as passing
    // --video-system secam --chroma-decoder secam to tbc-video-export does.
    if (in.colorSystem.compare(QLatin1String("SECAM"), Qt::CaseInsensitive) == 0
        && !in.system.contains(QLatin1String("SECAM"), Qt::CaseInsensitive))
        return QStringLiteral("SECAM");
    return in.system;
}

bool toVideoParameters(const VideoParams &in, TbcMetaData::VideoParameters &out, QString *error)
{
    out = TbcMetaData::VideoParameters();

    VideoSystem system = NTSC;
    const QString systemName = effectiveSystemName(in);
    if (systemName.trimmed().isEmpty() || !parseVideoSystemName(systemName, system)) {
        if (error)
            *error = QStringLiteral("unknown video system \"%1\"").arg(systemName);
        return false;
    }
    if (!in.isValid()) {
        if (error)
            *error = QStringLiteral("invalid field geometry %1x%2").arg(in.fieldWidth).arg(in.fieldHeight);
        return false;
    }

    out.system = system;
    out.isSubcarrierLocked = in.isSubcarrierLocked;
    out.isWidescreen = in.isWidescreen;
    out.colourBurstStart = in.colourBurstStart;
    out.colourBurstEnd = in.colourBurstEnd;
    out.activeVideoStart = in.activeVideoStart;
    out.activeVideoEnd = in.activeVideoEnd;
    out.white16bIre = roundIre(in.white16bIre);
    out.black16bIre = roundIre(in.black16bIre);
    out.blanking16bIre = roundIre(in.blanking16bIre);
    out.fieldWidth = in.fieldWidth;
    out.fieldHeight = in.fieldHeight;
    out.sampleRate = in.sampleRate;
    out.tapeFormat = in.tapeFormat;

    // VideoParameters::read(): SECAM family without a chromaDecoder -> "secam"
    if (system == SECAM || system == MESECAM)
        out.chromaDecoder = QStringLiteral("secam");
    out.isValid = true;

    // TbcMetaData::initialiseVideoSystemParameters(): fSC + default line ranges
    out.fSC = subcarrierFrequency(system);
    TbcMetaData::LineParameters lineParameters; // all -1: system defaults
    lineParameters.applyTo(out);
    return true;
}

TbcMetaData::Field toField(const FieldData &in)
{
    TbcMetaData::Field f;
    f.seqNo = in.seqNo;
    f.isFirstField = in.isFirstField;
    f.syncConf = in.syncConf;
    f.fieldPhaseID = in.fieldPhaseId;
    f.fileLoc = static_cast<qint64>(in.fileLoc);
    f.decodeFaults = static_cast<qint32>(in.decodeFaults);

    const bool hasB = !std::isnan(in.bPsnr);
    const bool hasW = !std::isnan(in.wSnr);
    if (hasB || hasW) {
        f.vitsMetrics.inUse = true;
        f.vitsMetrics.bPSNR = hasB ? in.bPsnr : 0.0;
        f.vitsMetrics.wSNR = hasW ? in.wSnr : 0.0;
    }

    if (!in.dropouts.isEmpty()) {
        f.dropOuts.reserve(in.dropouts.size());
        for (const DropoutSpan &d : in.dropouts)
            f.dropOuts.append(d.startx, d.endx, d.fieldLine);
    }

    // Members tape-decode does not write today, but which a field-info JSON
    // may carry (and the decoders read).
    if (!in.infoJson.isEmpty()
        && (in.infoJson.contains("secamFirstLineIsRed") || in.infoJson.contains("\"pad\"")
            || in.infoJson.contains("medianBurstIRE") || in.infoJson.contains("diskLoc"))) {
        const QJsonObject o = QJsonDocument::fromJson(in.infoJson).object();
        if (o.contains(QLatin1String("secamFirstLineIsRed")))
            f.secamFirstLineIsRed = o.value(QLatin1String("secamFirstLineIsRed")).toBool();
        if (o.contains(QLatin1String("pad")))
            f.pad = o.value(QLatin1String("pad")).toBool();
        if (o.contains(QLatin1String("medianBurstIRE")))
            f.medianBurstIRE = o.value(QLatin1String("medianBurstIRE")).toDouble();
        if (o.contains(QLatin1String("diskLoc")))
            f.diskLoc = o.value(QLatin1String("diskLoc")).toDouble();
    }
    return f;
}

QVector<QPair<int, int>> pairFields(const QVector<FieldPtr> &fields, bool reverse)
{
    QVector<QPair<int, int>> frames;
    const int n = fields.size();
    if (n < 2)
        return frames;

    auto isFirst = [&](int i) { return i >= 0 && i < n && fields[i] && fields[i]->isFirstField; };

    // TbcMetaData::getNumberOfFrames()
    int frameOffset = 0;
    if (!reverse) {
        if (!isFirst(0))
            frameOffset = 1;
    } else {
        if (isFirst(0))
            frameOffset = 1;
    }
    const int numFrames = (n / 2) - frameOffset;

    // TbcMetaData::getFieldNumber() with 0-based indexes
    for (int frame = 0; frame < numFrames; ++frame) {
        int first, second;
        if (!reverse) {
            first = frame * 2;
            second = first + 1;
        } else {
            second = frame * 2;
            first = second + 1;
        }
        bool ok = true;
        while (!isFirst(first)) {
            ++first;
            ++second;
            if (first >= n || second >= n) {
                ok = false;
                break;
            }
        }
        if (!ok || first >= n || second >= n)
            break;
        frames.append(qMakePair(first, second));
    }
    return frames;
}

bool isTapeSource(const VideoParams &vp)
{
    const QString format = vp.tapeFormat.trimmed().toLower();
    return !format.isEmpty() && format != QLatin1String("ld") && format != QLatin1String("laserdisc")
           && format != QLatin1String("laser disc");
}

} // namespace TbcAdapter
