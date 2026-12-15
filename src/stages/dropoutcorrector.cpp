// UPSTREAM-PROVENANCE (tdgui; stripped by scripts/upstream-diff.sh)
// Upstream: third_party/tbc-tools/src/tbc-video-export/src/tbc_video_export/process/wrapper/wrapper_tbc_dropout_correct.py
// Upstream commit: e57936d6615164864c6bd1560e86dce081b28b6b
// Derived (re-expressed, not copied; review by hand on a bump):
//   - DropoutCorrectorOptions::intraField / overCorrectFor: the -i and
//     --overcorrect rules of WrapperTBCDropoutCorrect (dropout_interfield_correction,
//     overcorrect = is_tape_source)
//   - TbcDropoutCorrector::correctFrame: CorrectorPool::getInputFrame (single source,
//     frame quality = mean bPSNR) around the patched DropOutCorrect::correctFrame (D3)
// See docs/UPSTREAM.md (D3, D7).
// END-PROVENANCE
#include "stages/dropoutcorrector.h"

#include "stages/tbcadapter.h"

#include "dropoutcorrect.h" // patched copy (D3): src/thirdparty_patched/tbc-tools/src/tbc-dropout-correct

#include <QDebug>

// --- options -----------------------------------------------------------------

bool DropoutCorrectorOptions::intraField(bool chromaPlane, const VideoParams &vp) const
{
    // tbc-video-export WrapperTBCDropoutCorrect.dropout_interfield_correction
    if (interfield == Interfield::None)
        return true;
    if (!vp.hasChroma) // combined TBC
        return false;
    if (interfield == Interfield::Combined)
        return false;
    return chromaPlane ? interfield != Interfield::Chroma : interfield != Interfield::Luma;
}

bool DropoutCorrectorOptions::overCorrectFor(const VideoParams &vp) const
{
    switch (overCorrect) {
    case OverCorrect::On:
        return true;
    case OverCorrect::Off:
        return false;
    case OverCorrect::Auto:
    default:
        return TbcAdapter::isTapeSource(vp);
    }
}

// --- base ----------------------------------------------------------------------

QPair<FieldPtr, FieldPtr> DropoutCorrector::correctFrame(const FieldPtr &first, const FieldPtr &second,
                                                        const VideoParams &vp)
{
    const QVector<FieldPtr> window { first, second };
    return qMakePair(first ? correct(window, 0, vp) : first, second ? correct(window, 1, vp) : second);
}

std::unique_ptr<DropoutCorrector> DropoutCorrector::create(const QString &name,
                                                           const DropoutCorrectorOptions &options)
{
    const QString n = name.trimmed().toLower();
    if (n.isEmpty() || n == QLatin1String("none"))
        return std::make_unique<NoneDropoutCorrector>();
    if (n == QLatin1String("tbc") || n == QLatin1String("tbc-dropout-correct"))
        return std::make_unique<TbcDropoutCorrector>(options);
    return nullptr;
}

QStringList DropoutCorrector::availableCorrectors()
{
    return { QStringLiteral("none"), QStringLiteral("tbc") };
}

// --- none ----------------------------------------------------------------------

FieldPtr NoneDropoutCorrector::correct(const QVector<FieldPtr> &window, int targetIndex, const VideoParams &)
{
    return (targetIndex >= 0 && targetIndex < window.size()) ? window[targetIndex] : FieldPtr();
}

QPair<FieldPtr, FieldPtr> NoneDropoutCorrector::correctFrame(const FieldPtr &first, const FieldPtr &second,
                                                            const VideoParams &)
{
    return qMakePair(first, second);
}

// --- tbc -----------------------------------------------------------------------

TbcDropoutCorrector::TbcDropoutCorrector(const DropoutCorrectorOptions &options)
    : m_options(options)
{
}

FieldPtr TbcDropoutCorrector::correct(const QVector<FieldPtr> &window, int targetIndex, const VideoParams &vp)
{
    if (targetIndex < 0 || targetIndex >= window.size() || !window[targetIndex])
        return FieldPtr();
    const FieldPtr &target = window[targetIndex];

    // The other field of the target's frame: (first, second) frames normally,
    // (second, first) with reverse.
    const int dir = (target->isFirstField != m_options.reverse) ? +1 : -1;
    const int p = targetIndex + dir;
    FieldPtr partner;
    if (p >= 0 && p < window.size() && window[p] && window[p]->isFirstField != target->isFirstField)
        partner = window[p];

    if (target->isFirstField)
        return correctFrame(target, partner, vp).first;
    return correctFrame(partner, target, vp).second;
}

QPair<FieldPtr, FieldPtr> TbcDropoutCorrector::correctFrame(const FieldPtr &first, const FieldPtr &second,
                                                           const VideoParams &vp)
{
    const bool firstHas = first && !first->dropouts.isEmpty();
    const bool secondHas = second && !second->dropouts.isEmpty();
    if (!firstHas && !secondHas)
        return qMakePair(first, second); // upstream skips frames without dropouts

    TbcMetaData::VideoParameters tvp;
    QString error;
    if (!TbcAdapter::toVideoParameters(vp, tvp, &error)) {
        qWarning() << "TbcDropoutCorrector:" << error;
        return qMakePair(first, second);
    }
    const qint32 fieldLength = tvp.fieldWidth * tvp.fieldHeight;

    // A missing field of the frame: stand in a copy of the present one, without
    // dropouts, and correct intra-field only (the stand-in is never read then).
    const bool missing = !first || !second;
    const FieldData &a = first ? *first : *second;
    const FieldData &b = second ? *second : *first;
    TbcMetaData::Field metaFirst = first ? TbcAdapter::toField(a) : TbcMetaData::Field();
    TbcMetaData::Field metaSecond = second ? TbcAdapter::toField(b) : TbcMetaData::Field();
    if (!first) {
        metaFirst.isFirstField = true;
        metaFirst.vitsMetrics = metaSecond.vitsMetrics;
    }
    if (!second)
        metaSecond.vitsMetrics = metaFirst.vitsMetrics;

    const bool overCorrect = m_options.overCorrectFor(vp);

    std::shared_ptr<FieldData> outFirst, outSecond;
    auto correctPlane = [&](bool chromaPlane) {
        const FieldSamples &planeA = chromaPlane ? a.chroma : a.luma;
        const FieldSamples &planeB = chromaPlane ? b.chroma : b.luma;
        if (planeA.size() < fieldLength || planeB.size() < fieldLength)
            return;
        const QVector<quint16> srcA = planeA.toVector(), srcB = planeB.toVector();
        SourceVideo::Data dataFirst = srcA;   // implicitly shared until written
        SourceVideo::Data dataSecond = srcB;
        const bool intra = missing || m_options.intraField(chromaPlane, vp);

        DropOutCorrect corrector(tvp);
        DropOutCorrect::Statistics stats {};
        corrector.correctFrame(dataFirst, metaFirst, dataSecond, metaSecond, intra, overCorrect, stats);

        if (first && dataFirst.constData() != srcA.constData()) {
            if (!outFirst)
                outFirst = std::make_shared<FieldData>(*first);
            (chromaPlane ? outFirst->chroma : outFirst->luma) = dataFirst;
        }
        if (second && dataSecond.constData() != srcB.constData()) {
            if (!outSecond)
                outSecond = std::make_shared<FieldData>(*second);
            (chromaPlane ? outSecond->chroma : outSecond->luma) = dataSecond;
        }
    };

    if (m_options.correctLuma)
        correctPlane(false);
    if (m_options.correctChroma && !a.chroma.isEmpty() && !b.chroma.isEmpty())
        correctPlane(true);

    return qMakePair(outFirst ? FieldPtr(outFirst) : first, outSecond ? FieldPtr(outSecond) : second);
}
