#include "settings/stageoptions.h"

#include "settings/settingsmodel.h"

#include <algorithm>

namespace stageoptions {

// The capture's video parameters as the preview shows them: the active area
// moved by the Framing setting, as the chroma stage moves it, so the view's
// active-area crop and guides and the scopes follow it.
VideoParams previewParams(const SettingsModel &settings, const VideoParams &vp)
{
    if (!vp.isValid() || settings.flag(QStringLiteral("full_frame")))
        return vp;
    return ChromaStage::withActiveAreaShift(vp, settings.value(QStringLiteral("active_area_shift")).toInt(),
                                            settings.value(QStringLiteral("pad")).toInt());
}

void updateShiftRange(SettingsModel &settings, const VideoParams &vp)
{
    constexpr int kMaxShift = 64; // the schema's range, without a capture
    ChromaStage::ShiftRange r{ -kMaxShift, kMaxShift };
    if (vp.isValid())
        r = ChromaStage::activeAreaShiftRange(vp.activeVideoStart, vp.activeVideoEnd, vp.fieldWidth,
                                              settings.value(QStringLiteral("pad")).toInt());
    settings.setRange(QStringLiteral("active_area_shift"), std::max(r.min, -kMaxShift), std::min(r.max, kMaxShift));
}

static QString to2d(const QString &decoder)
{
    if (decoder == QLatin1String("transform3d"))
        return QStringLiteral("transform2d");
    if (decoder == QLatin1String("ntsc3d") || decoder == QLatin1String("ntsc3dnoadapt")
        || decoder == QLatin1String("nntsc3d") || decoder == QLatin1String("nntransform3d"))
        return QStringLiteral("ntsc2d");
    return decoder;
}

ChromaOptions chroma(const SettingsModel &s, const VideoParams &vp, bool forPreview)
{
    ChromaOptions o;
    const QString dec = s.value("chroma_decoder").toString();
    o.decoder = dec == QLatin1String("auto") ? QString() : dec;
    o.lumaDecoder = s.value("luma_decoder").toString();
    o.chromaGain = s.value("chroma_gain").toDouble();
    o.chromaPhase = s.value("chroma_phase").toDouble();
    o.lumaNR = s.value("luma_nr").toDouble();
    o.chromaNR = s.value("chroma_nr").toDouble();
    o.transformThreshold = s.value("transform_threshold").toDouble();
    o.simplePAL = s.flag("simple_pal");
    o.ntscPhaseComp = s.flag("ntsc_phase_comp");
    o.ntscAdaptThreshold = s.value("ntsc_adapt_threshold").toDouble();
    const QString red = s.value("secam_first_line_red").toString();
    o.secamFirstLineIsRed = red == QLatin1String("red") ? 1 : red == QLatin1String("blue") ? 0 : -1;
    o.padding = s.value("pad").toInt();
    o.fullFrame = s.flag("full_frame");
    if (s.value("first_active_frame_line").isDouble())
        o.firstActiveFrameLine = s.value("first_active_frame_line").toInt();
    if (s.value("last_active_frame_line").isDouble())
        o.lastActiveFrameLine = s.value("last_active_frame_line").toInt();
    o.activeAreaShift = s.value("active_area_shift").toInt();
    o.reverse = s.flag("reverse_field_order");
    const bool lumaOnlyDecode = s.flag("skip_chroma") || vp.colorSystem.toUpper() == QLatin1String("MONOCHROME");
    if (lumaOnlyDecode && !vp.hasChroma && vp.colorSystem.toUpper() == QLatin1String("MONOCHROME"))
        o.decoder = QStringLiteral("mono");
    if (forPreview) {
        if (s.effectiveFlag("preview_luma_only"))
            o.blackAndWhite = true;
        if (s.flag("preview_chroma_2d")) {
            QString d = o.decoder.isEmpty() ? ChromaStage::defaultDecoder(vp.colorSystem, vp.hasChroma) : o.decoder;
            o.decoder = to2d(d);
        }
    }
    return o;
}

DropoutCorrectorOptions dropout(const SettingsModel &s)
{
    DropoutCorrectorOptions o;
    const QString i = s.value("dropout_interfield").toString();
    o.interfield = i == QLatin1String("luma")       ? DropoutCorrectorOptions::Interfield::Luma
        : i == QLatin1String("chroma")              ? DropoutCorrectorOptions::Interfield::Chroma
        : i == QLatin1String("combined")            ? DropoutCorrectorOptions::Interfield::Combined
                                                    : DropoutCorrectorOptions::Interfield::None;
    const QString oc = s.value("dropout_overcorrect").toString();
    o.overCorrect = oc == QLatin1String("on")    ? DropoutCorrectorOptions::OverCorrect::On
        : oc == QLatin1String("off")             ? DropoutCorrectorOptions::OverCorrect::Off
                                                 : DropoutCorrectorOptions::OverCorrect::Auto;
    o.reverse = s.flag("reverse_field_order");
    return o;
}

QString correctorName(const SettingsModel &s)
{
    if (s.flag("no_dod"))
        return QStringLiteral("none");
    return s.value("dropout_corrector").toString();
}

} // namespace stageoptions
