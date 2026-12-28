// UPSTREAM-PROVENANCE (tdgui; stripped by scripts/upstream-diff.sh)
// Upstream: third_party/tbc-tools/src/tbc-chroma-decoder/main.cpp
// Upstream commit: e57936d6615164864c6bd1560e86dce081b28b6b
// Derived (re-expressed, not copied; review by hand on a bump):
//   - configure()/configurePass(): option validation and decoder set-up of
//     tbc-chroma-decoder main.cpp, the DecoderPool::process() order (full-frame
//     bounds, OutputWriter padding, Decoder::configure), and the per-TBC gain/NR
//     rules of tbc-video-export wrapper_tbc_chroma_decoder.py
//   - applyFullFrameDecodeBounds(): verbatim copy from decoderpool.cpp
//   - buildSourceFields(): SourceField::loadFields() + DecoderPool::getInputFrames() guide loading
//   - isTopFieldFirst(): OutputWriter padding loop + getStreamHeader() field order
// See docs/UPSTREAM.md (D7).
// END-PROVENANCE
#include "stages/chromastage.h"

#include "stages/tbcadapter.h"

#include "comb.h"
#include "monodecoder.h"
#include "palcolour.h"
#include "secamdecoder.h"
#include "secampredemoddecoder.h"
#include "sourcefield.h"
#include "transformpal3d.h"

#include <QMutexLocker>

#include <algorithm>
#include <QtEndian>

#include <algorithm>
#include <mutex>

namespace {

enum class Plane { Luma, Chroma };

enum class Family { Pal, Ntsc, NnTransform, Mono, Secam, SecamPredemod, CudaOnly, Unknown };

Family decoderFamily(const QString &name)
{
    if (name == QLatin1String("pal2d") || name == QLatin1String("transform2d") || name == QLatin1String("transform3d"))
        return Family::Pal;
    if (name == QLatin1String("ntsc1d") || name == QLatin1String("ntsc2d") || name == QLatin1String("ntsc3d")
        || name == QLatin1String("ntsc3dnoadapt"))
        return Family::Ntsc;
    if (name == QLatin1String("mono"))
        return Family::Mono;
    if (name == QLatin1String("secam"))
        return Family::Secam;
    if (name == QLatin1String("secam-predemod"))
        return Family::SecamPredemod;
    // tbc-chroma-decoder: nntsc3d and nntransform3d are the same decoder (ONNX
    // Runtime); nnTransform3D is its CUDA kernel path, which we do not build.
    if (name == QLatin1String("nntsc3d") || name == QLatin1String("nntransform3d"))
        return Family::NnTransform;
    if (name == QLatin1String("nnTransform3D"))
        return Family::CudaOnly;
    return Family::Unknown;
}

bool isPalFamily(VideoSystem s)
{
    return s == PAL || s == PAL_M || s == SECAM || s == MESECAM;
}

// Copy of the anonymous applyFullFrameDecodeBounds() in upstream
// src/tbc-chroma-decoder/decoderpool.cpp (pinned e57936d), which DecoderPool
// applies for --full-frame before configuring the OutputWriter and decoder.
void applyFullFrameDecodeBounds(TbcMetaData::VideoParameters &videoParameters)
{
    const qint32 frameHeight = (videoParameters.fieldHeight * 2) - 1;
    constexpr qint32 horizontalMargin = 16;

    qint32 decodeStart = horizontalMargin;
    qint32 decodeEnd = videoParameters.fieldWidth - horizontalMargin;
    if (decodeEnd <= decodeStart) {
        decodeStart = 0;
        decodeEnd = videoParameters.fieldWidth;
    }

    videoParameters.activeVideoStart = decodeStart;
    videoParameters.activeVideoEnd = decodeEnd;
    videoParameters.firstActiveFieldLine = 0;
    videoParameters.lastActiveFieldLine = videoParameters.fieldHeight;
    videoParameters.firstActiveFrameLine = 0;
    videoParameters.lastActiveFrameLine = frameHeight;
}

// The ONNX Runtime we bundle is the CPU build. Upstream's default provider
// choice ("auto") first probes for the CUDA driver and provider library, which
// cannot succeed here; ask for the CPU provider unless the user chose one
// (LDDECODE_NNTRANSFORM3D_PROVIDER, read once when the first NN decode starts).
void useNnCpuProviderByDefault()
{
    static std::once_flag once;
    std::call_once(once, [] {
        if (!qEnvironmentVariableIsSet("LDDECODE_NNTRANSFORM3D_PROVIDER"))
            qputenv("LDDECODE_NNTRANSFORM3D_PROVIDER", "cpu");
    });
}

void setErr(QString *error, const QString &msg)
{
    if (error)
        *error = msg;
}

} // namespace

ChromaStage::ShiftRange ChromaStage::activeAreaShiftRange(int start, int end, int fieldWidth, int padding)
{
    // OutputWriter::updateConfiguration() widens the area right and left in
    // turn, starting on the right for an even width; it does not check the line end.
    int paddedWidth = end - start;
    int paddedEnd = end;
    while (padding > 1 && paddedWidth % padding != 0) {
        if (paddedWidth % 2 == 0)
            ++paddedEnd;
        ++paddedWidth;
    }
    return { std::min(0, kActiveAreaLeftMargin - start), std::max(0, fieldWidth - paddedEnd) };
}

VideoParams ChromaStage::withActiveAreaShift(VideoParams vp, int shift, int padding)
{
    const ShiftRange r = activeAreaShiftRange(vp.activeVideoStart, vp.activeVideoEnd, vp.fieldWidth, padding);
    const int s = std::clamp(shift, r.min, r.max);
    vp.activeVideoStart += s;
    vp.activeVideoEnd += s;
    return vp;
}

// --- decoder pass ---------------------------------------------------------------

struct ChromaStage::Pass
{
    QString name;
    Plane plane = Plane::Luma;
    bool guide = false; // SECAM: luma plane as SourceField::guide
    bool nnTransform = false; // Comb with nnTransform3D (plans FFTs while decoding)
    int lookBehind = 0;
    int lookAhead = 0;

    std::unique_ptr<PalColour> pal;
    std::unique_ptr<Comb> comb;
    std::unique_ptr<MonoDecoder> mono;
    std::unique_ptr<SecamDecoder> secam;
    std::unique_ptr<SecamPredemodDecoder> predemod;

    void decode(const QVector<SourceField> &fields, int startIndex, int endIndex, QVector<ComponentFrame> &frames)
    {
        frames.resize((endIndex - startIndex) / 2);
        if (pal)
            pal->decodeFrames(fields, startIndex, endIndex, frames);
        else if (comb)
            comb->decodeFrames(fields, startIndex, endIndex, frames);
        else if (mono)
            mono->decodeFrames(fields, startIndex, endIndex, frames);
        else if (secam)
            secam->decodeFrames(fields, startIndex, endIndex, frames);
        else if (predemod)
            predemod->decodeFrames(fields, startIndex, endIndex, frames);
    }
};

// --- lifecycle --------------------------------------------------------------------

ChromaStage::ChromaStage() = default;

ChromaStage::~ChromaStage()
{
    releaseDecoders();
}

QMutex &ChromaStage::fftwPlannerMutex()
{
    static QMutex mutex;
    return mutex;
}

void ChromaStage::releaseDecoders()
{
    // Decoder destructors destroy FFTW plans.
    QMutexLocker lock(&fftwPlannerMutex());
    m_lumaPass.reset();
    m_chromaPass.reset();
    m_configured = false;
}

bool ChromaStage::configure(const VideoParams &videoParams, const ChromaOptions &options, QString *error)
{
    releaseDecoders();
    m_src = videoParams;
    m_opts = options;
    m_chromaDecoder.clear();
    m_lumaDecoder.clear();
    m_lookBehind = m_lookAhead = 0;

    // --- option validation, as tbc-chroma-decoder main() ---
    if (m_opts.chromaGain < 0.0)
        return setErr(error, QStringLiteral("Chroma gain must not be less than 0")), false;
    if (m_opts.chromaNR < 0.0)
        return setErr(error, QStringLiteral("Chroma noise reduction cannot be negative")), false;
    if (m_opts.lumaNR < 0.0)
        return setErr(error, QStringLiteral("Luma noise reduction cannot be negative")), false;
    if (m_opts.ntscAdaptThreshold <= 0.0)
        return setErr(error, QStringLiteral("Adapt threshold must be greater than 0")), false;
    if (m_opts.ntscChromaWeight < 0.0)
        return setErr(error, QStringLiteral("Chroma weight must be greater than or equal to 0")), false;
    if (m_opts.transformThreshold < 0.0 || m_opts.transformThreshold > 1.0)
        return setErr(error, QStringLiteral("Transform threshold must be between 0 and 1")), false;
    if (m_opts.secamClickNr < 0.0)
        return setErr(error, QStringLiteral("SECAM click NR level cannot be negative")), false;
    if (m_opts.padding < 1 || m_opts.padding > 32)
        m_opts.padding = 8; // CLI: "defaulting to 8"

    // --- metadata, as TbcMetaData::read + processLineParameters ---
    TbcMetaData::VideoParameters vp;
    QString convError;
    if (!TbcAdapter::toVideoParameters(m_src, vp, &convError))
        return setErr(error, convError), false;
    TbcMetaData::LineParameters lineParameters;
    lineParameters.firstActiveFieldLine = m_opts.firstActiveFieldLine;
    lineParameters.lastActiveFieldLine = m_opts.lastActiveFieldLine;
    lineParameters.firstActiveFrameLine = m_opts.firstActiveFrameLine;
    lineParameters.lastActiveFrameLine = m_opts.lastActiveFrameLine;
    lineParameters.applyTo(vp);
    // LOCAL: GUI-only horizontal shift of the active area (UPSTREAM.md D15).
    // Full-frame bounds below replace it.
    {
        const ShiftRange r = activeAreaShiftRange(vp.activeVideoStart, vp.activeVideoEnd, vp.fieldWidth, m_opts.padding);
        const int shift = std::clamp(m_opts.activeAreaShift, r.min, r.max);
        vp.activeVideoStart += shift;
        vp.activeVideoEnd += shift;
    }
    m_secamNominalFirstActiveFieldLine = vp.firstActiveFieldLine;
    m_vpUnpadded = vp;

    // --- decoder selection (tbc-video-export export modes) ---
    m_separate = m_src.hasChroma;
    QString chromaDec = m_opts.decoder.trimmed();
    if (chromaDec.isEmpty())
        chromaDec = defaultDecoder(TbcAdapter::effectiveSystemName(m_src), m_separate);
    QString lumaDec = m_opts.lumaDecoder.trimmed();
    if (lumaDec.isEmpty())
        lumaDec = QStringLiteral("mono");
    QString reason;
    if (!isDecoderAvailable(chromaDec, &reason))
        return setErr(error, reason), false;
    if (m_separate && !isDecoderAvailable(lumaDec, &reason))
        return setErr(error, reason), false;

    const bool monoChroma = chromaDec == QLatin1String("mono");
    m_lumaOnly = monoChroma || m_opts.blackAndWhite;
    m_exportFormat = m_lumaOnly ? OutputWriter::GRAY16 : OutputWriter::YUV444P16;

    // --- DecoderPool::process: full-frame bounds, then OutputWriter padding ---
    if (m_opts.fullFrame)
        applyFullFrameDecodeBounds(vp);
    m_outConfig = OutputWriter::Configuration();
    m_outConfig.paddingAmount = m_opts.padding;
    m_outConfig.pixelFormat = m_exportFormat;
    m_outConfig.outputY4m = true;
    if (m_opts.fullFrame) {
        m_outConfig.trimToActiveRegion = false;
        m_outConfig.fullFrameDecode = true;
    }
    const TbcMetaData::VideoParameters vpBeforePadding = vp;
    m_writerExport[OutputWriter::YUV444P16].updateConfiguration(vp, m_outConfig);
    m_vp = vp; // decoders run with the padded active area
    for (PixelFormat f : { OutputWriter::RGB48, OutputWriter::GRAY16 }) {
        OutputWriter::Configuration c = m_outConfig;
        c.pixelFormat = f;
        c.outputY4m = (f != OutputWriter::RGB48);
        TbcMetaData::VideoParameters tmp = vpBeforePadding;
        m_writerExport[f].updateConfiguration(tmp, c);
    }
    {
        OutputWriter::Configuration c;
        c.pixelFormat = OutputWriter::RGB48;
        c.paddingAmount = 1;
        c.trimToActiveRegion = true;
        c.fullFrameDecode = m_opts.fullFrame;
        TbcMetaData::VideoParameters tmp = m_vp;
        m_writerActive.updateConfiguration(tmp, c);
        c.trimToActiveRegion = false;
        tmp = m_vp;
        m_writerFull.updateConfiguration(tmp, c);
    }

    // --- passes ---
    QMutexLocker lock(&fftwPlannerMutex());
    if (m_separate) {
        m_lumaPass = std::make_unique<Pass>();
        if (!configurePass(*m_lumaPass, lumaDec, false, true, error))
            return false;
        m_lumaDecoder = lumaDec;
        if (!m_lumaOnly) {
            m_chromaPass = std::make_unique<Pass>();
            if (!configurePass(*m_chromaPass, chromaDec, true, false, error))
                return false;
            m_chromaDecoder = chromaDec;
        }
    } else {
        // Combined (composite) fields: one pass on the luma plane
        auto pass = std::make_unique<Pass>();
        if (!configurePass(*pass, chromaDec, false, false, error))
            return false;
        m_chromaDecoder = chromaDec;
        if (m_lumaOnly)
            m_lumaPass = std::move(pass);
        else
            m_chromaPass = std::move(pass);
    }
    for (const Pass *p : { m_lumaPass.get(), m_chromaPass.get() }) {
        if (!p)
            continue;
        m_lookBehind = std::max(m_lookBehind, p->lookBehind);
        m_lookAhead = std::max(m_lookAhead, p->lookAhead);
    }
    m_configured = true;
    return true;
}

// Called with fftwPlannerMutex held.
bool ChromaStage::configurePass(Pass &pass, const QString &decoder, bool chromaPlane, bool lumaPass, QString *error)
{
    pass.name = decoder;
    pass.plane = chromaPlane ? Plane::Chroma : Plane::Luma;

    // tbc-video-export WrapperTBCChromaDecoder._get_gain_nr_opts: the luma TBC
    // gets --luma-nr and --chroma-gain 0 (no chroma phase / NR); the chroma TBC
    // gets gain / NR / phase and --luma-nr 0; a combined TBC gets everything.
    const bool separate = m_separate;
    double chromaGain = m_opts.chromaGain;
    double chromaPhase = m_opts.chromaPhase;
    double chromaNR = m_opts.chromaNR;
    double lumaNR = m_opts.lumaNR;
    if (separate && lumaPass) {
        chromaGain = 0.0;
        chromaPhase = 0.0;
        chromaNR = 0.0;
    } else if (separate && !lumaPass) {
        lumaNR = 0.0;
    }
    if (m_opts.blackAndWhite)
        chromaGain = 0.0;

    const VideoSystem system = m_vp.system;
    switch (decoderFamily(decoder)) {
    case Family::Pal: {
        if (system != PAL && system != PAL_M)
            return setErr(error, QStringLiteral("This decoder is for PAL video sources only")), false;
        PalColour::Configuration cfg;
        cfg.chromaGain = chromaGain;
        cfg.chromaPhase = chromaPhase;
        cfg.yNRLevel = lumaNR;
        cfg.simplePAL = m_opts.simplePAL;
        cfg.transformThreshold = m_opts.transformThreshold;
        if (decoder == QLatin1String("transform2d"))
            cfg.chromaFilter = PalColour::transform2DFilter;
        else if (decoder == QLatin1String("transform3d"))
            cfg.chromaFilter = PalColour::transform3DFilter;
        if (cfg.chromaFilter != PalColour::palColourFilter && !m_opts.transformThresholds.isEmpty()) {
            for (double v : m_opts.transformThresholds) {
                if (v < 0.0 || v > 1.0)
                    return setErr(error, QStringLiteral("Values in Transform thresholds must be between 0 and 1")), false;
            }
            cfg.transformThresholds = m_opts.transformThresholds;
            if (cfg.transformThresholds.size() != cfg.getThresholdsSize())
                return setErr(error, QStringLiteral("Transform thresholds contained %1 values, expecting %2")
                                         .arg(cfg.transformThresholds.size())
                                         .arg(cfg.getThresholdsSize())),
                       false;
        }
        pass.pal = std::make_unique<PalColour>();
        pass.pal->updateConfiguration(m_vp, cfg);
        pass.lookBehind = cfg.getLookBehind();
        pass.lookAhead = cfg.getLookAhead();
        return true;
    }
    case Family::Ntsc:
    case Family::NnTransform: {
        if (system != NTSC)
            return setErr(error, QStringLiteral("This decoder is for NTSC video sources only")), false;
        Comb::Configuration cfg;
        cfg.chromaGain = chromaGain;
        cfg.chromaPhase = chromaPhase;
        cfg.cNRLevel = chromaNR;
        cfg.yNRLevel = lumaNR;
        cfg.phaseCompensation = m_opts.ntscPhaseComp;
        cfg.adaptThreshold = m_opts.ntscAdaptThreshold;
        cfg.chromaWeight = m_opts.ntscChromaWeight;
        if (decoder == QLatin1String("ntsc1d")) {
            cfg.dimensions = 1;
        } else if (decoder == QLatin1String("ntsc2d")) {
            cfg.dimensions = 2;
        } else if (decoder == QLatin1String("ntsc3d")) {
            cfg.dimensions = 3;
        } else if (decoderFamily(decoder) == Family::NnTransform) {
            // main.cpp "nntransform3d" / "nntsc3d"
            cfg.dimensions = 3;
            cfg.nnTransform3D = true;
            pass.nnTransform = true;
            useNnCpuProviderByDefault();
        } else { // ntsc3dnoadapt
            cfg.dimensions = 3;
            cfg.adaptive = false;
        }
        pass.comb = std::make_unique<Comb>();
        pass.comb->updateConfiguration(m_vp, cfg);
        pass.lookBehind = cfg.getLookBehind();
        pass.lookAhead = cfg.getLookAhead();
        return true;
    }
    case Family::Mono: {
        MonoDecoder::MonoConfiguration cfg;
        cfg.yNRLevel = lumaNR;
        pass.mono = std::make_unique<MonoDecoder>(cfg);
        if (!pass.mono->configure(m_vp))
            return setErr(error, QStringLiteral("mono decoder rejected the video parameters")), false;
        return true;
    }
    case Family::Secam: {
        SecamDecoder::SecamConfiguration cfg;
        cfg.chromaGain = chromaGain;
        cfg.chromaPhase = chromaPhase;
        cfg.clickNrLevel = m_opts.secamClickNr;
        if (m_opts.secamLfExtraBreak < 0.0)
            return setErr(error, QStringLiteral("SECAM extra LF shelf break frequency cannot be negative")), false;
        if (m_opts.secamLfExtraRatio < 1.0
            || (m_opts.secamLfExtraRatioDb != 0.0 && m_opts.secamLfExtraRatioDb < 1.0)
            || (m_opts.secamLfExtraRatioDr != 0.0 && m_opts.secamLfExtraRatioDr < 1.0))
            return setErr(error, QStringLiteral("SECAM extra LF shelf ratio must be at least 1")), false;
        cfg.lfExtraBreak = m_opts.secamLfExtraBreak;
        cfg.lfExtraRatio = m_opts.secamLfExtraRatio;
        cfg.lfExtraRatioDb = m_opts.secamLfExtraRatioDb;
        cfg.lfExtraRatioDr = m_opts.secamLfExtraRatioDr;
        if (m_opts.secamTopFix < 0 || m_opts.secamRightEdgeFix < 0)
            return setErr(error, QStringLiteral("SECAM border fixes cannot be negative")), false;
        if ((m_opts.secamRepairFrom != 0 || m_opts.secamRepairCount != 0)
            && (m_opts.secamRepairFrom <= 0 || m_opts.secamRepairCount <= 0
                || m_opts.secamRepairCount > m_opts.secamRepairFrom))
            return setErr(error, QStringLiteral("SECAM repair lines must be FROM:COUNT with 0 < COUNT <= FROM")), false;
        cfg.topFix = m_opts.secamTopFix;
        cfg.repairFromBottom = m_opts.secamRepairFrom;
        cfg.repairCount = m_opts.secamRepairCount;
        cfg.rightEdgeFix = m_opts.secamRightEdgeFix;
        pass.guide = m_opts.secamLumaGuide && chromaPlane;
        if (m_opts.secamLumaGuide && !pass.guide)
            return setErr(error, QStringLiteral("--secam-luma-guide needs separate luma and chroma fields")), false;
        cfg.guideRadiusX = m_opts.secamGuideRx >= 0 ? m_opts.secamGuideRx : (pass.guide ? 16 : 0);
        if (cfg.guideRadiusX > 0 && !pass.guide)
            return setErr(error, QStringLiteral("--secam-guide-rx needs --secam-luma-guide")), false;
        if (m_opts.secamGuideRy < 0)
            return setErr(error, QStringLiteral("SECAM luma guide radius cannot be negative")), false;
        if (m_opts.secamGuideEps <= 0.0)
            return setErr(error, QStringLiteral("SECAM luma guide regularisation must be greater than 0")), false;
        cfg.guideRadiusY = m_opts.secamGuideRy;
        cfg.guideEps = m_opts.secamGuideEps;
        cfg.nominalFirstActiveFieldLine = m_secamNominalFirstActiveFieldLine;
        pass.secam = std::make_unique<SecamDecoder>(cfg);
        if (!pass.secam->configure(m_vp))
            return setErr(error, QStringLiteral("This decoder is for PAL-line (SECAM/MESECAM) video only")), false;
        return true;
    }
    case Family::SecamPredemod: {
        SecamPredemodDecoder::SecamConfiguration cfg;
        cfg.chromaGain = chromaGain;
        cfg.firstLineIsRedOverride = static_cast<qint8>(qBound(-1, m_opts.secamFirstLineIsRed, 1));
        pass.predemod = std::make_unique<SecamPredemodDecoder>(cfg);
        if (!pass.predemod->configure(m_vp))
            return setErr(error, QStringLiteral("secam-predemod decoder rejected the video parameters")), false;
        return true;
    }
    case Family::CudaOnly:
    case Family::Unknown:
    default: {
        QString reason;
        isDecoderAvailable(decoder, &reason);
        return setErr(error, reason), false;
    }
    }
}

void ChromaStage::setBlankFieldTemplate(const FieldPtr &firstField, const FieldPtr &secondField)
{
    m_blankFirst = firstField;
    m_blankSecond = secondField;
}

// SourceField::loadFields (+ DecoderPool's guide loading), from memory.
void ChromaStage::buildSourceFields(const Pass &pass, const QVector<FieldPtr> &fields, int first, int last,
                                    QVector<SourceField> &out) const
{
    const qint32 fieldLength = m_vp.fieldWidth * m_vp.fieldHeight;
    const quint16 black = static_cast<quint16>(m_vp.black16bIre);
    const bool shiftSecond = isPalFamily(m_vp.system) && m_vp.isSubcarrierLocked;

    auto templateFor = [&](bool firstField) -> FieldPtr {
        const FieldPtr &t = firstField ? m_blankFirst : m_blankSecond;
        if (t)
            return t;
        for (const FieldPtr &f : fields) {
            if (f && f->isFirstField == firstField)
                return f;
        }
        return FieldPtr();
    };

    auto shifted = [&](SourceVideo::Data data) {
        data.remove(0, 2);
        for (int j = 0; j < 2; j++)
            data.append(black);
        return data;
    };

    out.resize(last - first);
    for (int i = first; i < last; ++i) {
        SourceField &sf = out[i - first];
        sf.guide.clear();
        const FieldPtr &f = fields[i];
        const bool slotIsFirst = ((i - first) % 2) == 0;
        if (f) {
            sf.field = TbcAdapter::toField(*f);
            sf.fieldNumber = f->seqNo > 0 ? f->seqNo : 1;
            const FieldSamples &plane = pass.plane == Plane::Chroma ? f->chroma : f->luma;
            if (plane.size() >= fieldLength) {
                sf.data = QVector<quint16>(plane.begin(), plane.begin() + fieldLength);
                // loadFields shifts the frame's second slot; DecoderPool the
                // guide of any !isFirstField field.
                if (shiftSecond && !slotIsFirst)
                    sf.data = shifted(sf.data);
            } else {
                sf.data.fill(black, fieldLength); // plane missing: treat as black
            }
            if (pass.guide && f->luma.size() >= fieldLength) {
                sf.guide = QVector<quint16>(f->luma.begin(), f->luma.begin() + fieldLength);
                if (shiftSecond && !sf.field.isFirstField)
                    sf.guide = shifted(sf.guide);
            }
        } else {
            const FieldPtr t = templateFor(slotIsFirst);
            if (t) {
                sf.field = TbcAdapter::toField(*t);
            } else {
                sf.field = TbcMetaData::Field();
                sf.field.isFirstField = slotIsFirst;
            }
            sf.fieldNumber = -1;
            sf.data.fill(black, fieldLength);
        }
    }
}

bool ChromaStage::decodeFrames(const QVector<FieldPtr> &fields, int startIndex, int endIndex,
                               QVector<ComponentFrame> &out, QString *error)
{
    if (!m_configured)
        return setErr(error, QStringLiteral("ChromaStage is not configured")), false;
    if (startIndex < 0 || endIndex < startIndex || ((endIndex - startIndex) % 2) != 0 || endIndex > fields.size())
        return setErr(error, QStringLiteral("invalid field range %1..%2 of %3").arg(startIndex).arg(endIndex).arg(fields.size())),
               false;

    QVector<ComponentFrame> lumaFrames, chromaFrames;
    QVector<SourceField> sourceFields;
    for (Pass *pass : { m_lumaPass.get(), m_chromaPass.get() }) {
        if (!pass)
            continue;
        const int first = startIndex - 2 * pass->lookBehind;
        const int last = endIndex + 2 * pass->lookAhead;
        if (first < 0 || last > fields.size())
            return setErr(error, QStringLiteral("decoder %1 needs %2 frame(s) before and %3 after the range")
                                     .arg(pass->name)
                                     .arg(pass->lookBehind)
                                     .arg(pass->lookAhead)),
                   false;
        buildSourceFields(*pass, fields, first, last, sourceFields);
        // Comb's nnTransform3D creates its FFTW plans (thread_local) in the first
        // decode on each thread, outside any lock: serialise that one with the
        // other FFTW planner users.
        static thread_local bool nnPlannedOnThisThread = false;
        std::unique_lock<QMutex> planLock(fftwPlannerMutex(), std::defer_lock);
        if (pass->nnTransform && !nnPlannedOnThisThread && endIndex > startIndex) {
            planLock.lock();
            nnPlannedOnThisThread = true;
        }
        pass->decode(sourceFields, startIndex - first, endIndex - first,
                     pass == m_lumaPass.get() ? lumaFrames : chromaFrames);
    }

    if (m_lumaPass && m_chromaPass) {
        // CHROMA_MERGE: Y from the luma TBC, U/V from the chroma TBC
        out = std::move(chromaFrames);
        for (int i = 0; i < out.size(); ++i)
            out[i].setY(*lumaFrames[i].getY());
    } else if (m_lumaPass) {
        out = std::move(lumaFrames);
    } else {
        out = std::move(chromaFrames);
    }
    return true;
}

// --- output -------------------------------------------------------------------

int ChromaStage::outputWidth() const
{
    if (!m_outConfig.trimToActiveRegion)
        return m_vp.fieldWidth;
    return m_vp.activeVideoEnd - m_vp.activeVideoStart;
}

int ChromaStage::outputHeight() const
{
    if (!m_outConfig.trimToActiveRegion)
        return (m_vp.fieldHeight * 2) - 1;
    int h = m_vp.lastActiveFrameLine - m_vp.firstActiveFrameLine;
    if (m_outConfig.paddingAmount > 1) {
        while (h % m_outConfig.paddingAmount)
            ++h;
    }
    return h;
}

bool ChromaStage::isTopFieldFirst() const
{
    // OutputWriter::updateConfiguration padding loop + getStreamHeader parity
    int topPadLines = 0;
    if (m_outConfig.trimToActiveRegion && m_outConfig.paddingAmount > 1) {
        const int activeHeight = m_vp.lastActiveFrameLine - m_vp.firstActiveFrameLine;
        int bottomPadLines = 0;
        while (true) {
            const int outputHeight = topPadLines + activeHeight + bottomPadLines;
            if ((outputHeight % m_outConfig.paddingAmount) == 0)
                break;
            if ((outputHeight % 2) == 0)
                ++bottomPadLines;
            else
                ++topPadLines;
        }
    }
    return !((m_vp.firstActiveFrameLine % 2) ^ (topPadLines % 2));
}

QByteArray ChromaStage::y4mStreamHeader() const
{
    return m_writerExport[m_exportFormat].getStreamHeader();
}

QByteArray ChromaStage::y4mFrameHeader()
{
    return QByteArrayLiteral("FRAME\n");
}

void ChromaStage::convert(const ComponentFrame &frame, OutputFrame &out) const
{
    m_writerExport[m_exportFormat].convert(frame, out);
}

void ChromaStage::convert(const ComponentFrame &frame, OutputFrame &out, PixelFormat format) const
{
    m_writerExport[format].convert(frame, out);
}

QImage ChromaStage::toImage(const ComponentFrame &frame, bool activeAreaOnly) const
{
    const OutputWriter &w = activeAreaOnly ? m_writerActive : m_writerFull;
    int width, height;
    if (activeAreaOnly) {
        width = m_vp.activeVideoEnd - m_vp.activeVideoStart;
        height = m_vp.lastActiveFrameLine - m_vp.firstActiveFrameLine;
    } else {
        width = m_vp.fieldWidth;
        height = (m_vp.fieldHeight * 2) - 1;
    }
    OutputFrame rgb;
    w.convert(frame, rgb);
    QImage img(width, height, QImage::Format_RGB888);
    if (rgb.size() < width * height * 3)
        return QImage();
    const quint16 *src = rgb.constData();
    for (int y = 0; y < height; ++y) {
        uchar *dst = img.scanLine(y);
        const quint16 *s = src + static_cast<size_t>(y) * width * 3;
        for (int x = 0; x < width * 3; ++x)
            dst[x] = static_cast<uchar>(s[x] >> 8);
    }
    return img;
}

QByteArray ChromaStage::toPlanar(const OutputFrame &exportFrame, PlanarFormat format) const
{
    const int w = outputWidth();
    const int h = outputHeight();
    const int planeSize = w * h;
    const bool srcHasChroma = exportFrame.size() >= planeSize * 3;
    if (exportFrame.size() < planeSize)
        return QByteArray();

    const bool eight = format == PlanarFormat::Gray8 || format == PlanarFormat::Yuv444p8
                       || format == PlanarFormat::Yuv422p8 || format == PlanarFormat::Yuv420p8;
    const bool gray = format == PlanarFormat::Gray8 || format == PlanarFormat::Gray16;
    int cw = w, ch = h;
    if (format == PlanarFormat::Yuv422p8 || format == PlanarFormat::Yuv422p16) {
        cw = (w + 1) / 2;
    } else if (format == PlanarFormat::Yuv420p8 || format == PlanarFormat::Yuv420p16) {
        cw = (w + 1) / 2;
        ch = (h + 1) / 2;
    }
    const int bytesPerSample = eight ? 1 : 2;
    QByteArray out;
    out.resize((planeSize + (gray ? 0 : 2 * cw * ch)) * bytesPerSample);
    char *dst = out.data();

    auto put = [&](int &pos, quint32 v16) {
        if (eight) {
            dst[pos++] = static_cast<char>(std::min<quint32>(255, (v16 + 128) >> 8));
        } else {
            qToLittleEndian<quint16>(static_cast<quint16>(v16), dst + pos);
            pos += 2;
        }
    };

    int pos = 0;
    const quint16 *yPlane = exportFrame.constData();
    for (int i = 0; i < planeSize; ++i)
        put(pos, yPlane[i]);
    if (gray)
        return out;

    const quint16 neutral = 128 * 256;
    for (int c = 1; c <= 2; ++c) {
        const quint16 *p = srcHasChroma ? exportFrame.constData() + c * planeSize : nullptr;
        for (int cy = 0; cy < ch; ++cy) {
            for (int cx = 0; cx < cw; ++cx) {
                if (!p) {
                    put(pos, neutral);
                    continue;
                }
                // Box filter. For 4:2:0 the two source rows are the same
                // field's (interlaced chroma siting): rows 4k,4k+2 and 4k+1,4k+3.
                quint32 sum = 0, n = 0;
                const int xs = (cw == w) ? cx : cx * 2;
                const int xn = (cw == w) ? 1 : 2;
                int rows[2] = { cy, -1 };
                if (ch != h) {
                    const int base = (cy / 2) * 4 + (cy % 2);
                    rows[0] = base;
                    rows[1] = base + 2;
                }
                for (int r : rows) {
                    if (r < 0 || r >= h)
                        continue;
                    for (int dx = 0; dx < xn; ++dx) {
                        if (xs + dx >= w)
                            continue;
                        sum += p[r * w + xs + dx];
                        ++n;
                    }
                }
                put(pos, n ? (sum + n / 2) / n : neutral);
            }
        }
    }
    return out;
}

QByteArray ChromaStage::y4mStreamHeader(PlanarFormat format) const
{
    QByteArray header = m_writerExport[OutputWriter::YUV444P16].getStreamHeader();
    const int c = header.indexOf(" C444p16");
    if (c < 0)
        return header;
    const int end = header.indexOf(' ', c + 1);
    const char *tag = "444p16";
    switch (format) {
    case PlanarFormat::Gray8: tag = "mono"; break;
    case PlanarFormat::Gray16: tag = "mono16"; break;
    case PlanarFormat::Yuv444p8: tag = "444"; break;
    case PlanarFormat::Yuv444p16: tag = "444p16"; break;
    case PlanarFormat::Yuv422p8: tag = "422"; break;
    case PlanarFormat::Yuv422p16: tag = "422p16"; break;
    case PlanarFormat::Yuv420p8: tag = "420mpeg2"; break;
    case PlanarFormat::Yuv420p16: tag = "420p16"; break;
    }
    header.replace(c, (end < 0 ? header.size() - 1 : end) - c, QByteArray(" C") + tag);
    return header;
}

// --- catalogue ------------------------------------------------------------------

bool ChromaStage::isDecoderAvailable(const QString &name, QString *reason)
{
    switch (decoderFamily(name)) {
    case Family::NnTransform:
#if LDCHROMA_HAS_ONNX
        return true;
#else
        if (reason)
            *reason = QStringLiteral("%1 needs ONNX Runtime, which this build does not include").arg(name);
        return false;
#endif
    case Family::CudaOnly:
        if (reason)
            *reason = QStringLiteral("%1 is tbc-chroma-decoder's CUDA path, which this build does not include; "
                                     "use nntsc3d (NN Transform 3D on the CPU)").arg(name);
        return false;
    case Family::Unknown:
        if (reason)
            *reason = QStringLiteral("Unknown decoder %1").arg(name);
        return false;
    default:
        return true;
    }
}

QVector<ChromaStage::DecoderInfo> ChromaStage::decodersForSystem(const QString &system)
{
    VideoSystem s = PAL;
    if (!parseVideoSystemName(system, s))
        return {};
    auto info = [](const char *name, const char *label, int lb = 0, int la = 0) {
        DecoderInfo d;
        d.name = QString::fromLatin1(name);
        d.label = QString::fromLatin1(label);
        d.lookBehindFrames = lb;
        d.lookAheadFrames = la;
        isDecoderAvailable(d.name, &d.unavailableReason);
        d.available = d.unavailableReason.isEmpty();
        return d;
    };
    QVector<DecoderInfo> list;
    switch (s) {
    case PAL:
    case PAL_M:
        list << info("pal2d", "PAL 2D (PALcolour)")
             << info("transform2d", "Transform PAL 2D")
             << info("transform3d", "Transform PAL 3D", TransformPal3D::getLookBehind(), TransformPal3D::getLookAhead());
        break;
    case NTSC:
        list << info("ntsc1d", "NTSC 1D comb")
             << info("ntsc2d", "NTSC 2D comb")
             << info("ntsc3d", "NTSC 3D adaptive comb", 1, 1)
             << info("ntsc3dnoadapt", "NTSC 3D comb (non-adaptive)", 1, 1)
             << info("nntsc3d", "NTSC NN Transform 3D (ONNX)", 1, 2);
        break;
    case SECAM:
    case MESECAM:
        list << info("secam", "SECAM (FM)")
             << info("secam-predemod", "SECAM (pre-demodulated Dr/Db)");
        break;
    }
    list << info("mono", "Mono (luma only)");
    return list;
}

QString ChromaStage::defaultDecoder(const QString &system, bool separateLumaChroma)
{
    // tbc-video-export common/video_system.py chroma_decoder[ExportMode]
    VideoSystem s = PAL;
    if (!parseVideoSystemName(system, s))
        return QStringLiteral("mono");
    switch (s) {
    case NTSC:
        return separateLumaChroma ? QStringLiteral("ntsc2d") : QStringLiteral("ntsc3d");
    case SECAM:
    case MESECAM:
        return QStringLiteral("secam");
    case PAL:
    case PAL_M:
    default:
        return separateLumaChroma ? QStringLiteral("pal2d") : QStringLiteral("transform3d");
    }
}
