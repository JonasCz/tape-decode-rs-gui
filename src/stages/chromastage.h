// Chroma decoding stage (plan §4.4, §4.8): runs tbc-chroma-decoder's decoder
// classes on in-memory fields and converts the result for display or export.
//
// Equivalence: for the same fields, VideoParams and options, decodeFrames()
// followed by convert() produces exactly the frames tbc-chroma-decoder writes,
// and for a capture with separate Y and C TBCs, exactly what tbc-video-export
// feeds ffmpeg after its "CHROMA_MERGE" mergeplanes step (Y from the luma TBC
// decoded with the luma decoder, U/V from the chroma TBC decoded with the
// chroma decoder). tests/stages checks this bit for bit.
//
// Thread safety: one ChromaStage per worker thread. configure(), the
// destructor and the static helpers may run concurrently with other stages
// (FFTW planner calls are serialised on fftwPlannerMutex()); decodeFrames()
// and the convert helpers of one instance must not be called concurrently.
// The const conversion helpers (convert, toImage, ...) are safe to call from
// several threads once configure() has returned.
#pragma once

#include "engine/fielddata.h"

#include "componentframe.h"
#include "outputwriter.h"
#include "tbcmetadata.h"

#include <QByteArray>
#include <QImage>
#include <QMutex>
#include <QString>
#include <QVector>

#include <memory>

// Mirrors tbc-chroma-decoder's command-line options (defaults are its defaults).
struct ChromaOptions
{
    // --decoder. Empty = default for the system (defaultDecoder()).
    // pal2d, transform2d, transform3d, ntsc1d, ntsc2d, ntsc3d, ntsc3dnoadapt,
    // mono, secam, secam-predemod, and nntsc3d (= nntransform3d: NTSC NN
    // Transform 3D, only when built with ONNX Runtime, D6; the CUDA-only
    // nnTransform3D is never available).
    QString decoder;
    // Decoder for the luma TBC when Y and C are separate
    // (tbc-video-export --chroma-decoder-luma; default mono).
    QString lumaDecoder = QStringLiteral("mono");

    bool blackAndWhite = false;      // -b: chroma gain 0, GRAY16 output
    double chromaGain = 1.0;         // --chroma-gain
    double chromaPhase = 0.0;        // --chroma-phase (degrees)
    double lumaNR = 0.0;             // --luma-nr (dB)
    double chromaNR = 0.0;           // --chroma-nr (NTSC, dB)

    // NTSC
    bool ntscPhaseComp = false;      // --ntsc-phase-comp
    double ntscAdaptThreshold = 1.0; // --adapt-threshold
    double ntscChromaWeight = 1.0;   // --chroma-weight

    // PAL Transform
    bool simplePAL = false;              // --simple-pal
    double transformThreshold = 0.4;     // --transform-threshold
    QVector<double> transformThresholds; // --transform-thresholds file contents (empty = uniform)

    // SECAM pre-demod: --secam-first-line-is-red (-1 auto, 0 false/blue, 1 true/red)
    int secamFirstLineIsRed = -1;

    // SECAM FM decoder
    double secamClickNr = 1.0;       // --secam-click-nr
    double secamLfExtraBreak = 0.0;  // --secam-lf-extra-break (Hz)
    double secamLfExtraRatio = 3.0;  // --secam-lf-extra-ratio
    double secamLfExtraRatioDb = 0.0; // --secam-lf-extra-ratio-db (0 = use ratio)
    double secamLfExtraRatioDr = 0.0; // --secam-lf-extra-ratio-dr (0 = use ratio)
    int secamTopFix = 0;             // --secam-top-fix
    int secamRepairFrom = 0;         // --secam-repair-lines FROM:COUNT
    int secamRepairCount = 0;
    int secamRightEdgeFix = 0;       // --secam-right-edge-fix
    // --secam-luma-guide: use the luma plane of the same fields as the guide
    // (only with separate Y/C fields). Enables guideRadiusX = 16 unless set.
    bool secamLumaGuide = false;
    int secamGuideRx = -1;           // --secam-guide-rx (-1 = 16 with the guide, else 0)
    int secamGuideRy = 3;            // --secam-guide-ry
    double secamGuideEps = 1e-4;     // --secam-guide-eps

    // Framing
    int padding = 8;                 // --pad (1 = none, max 32; out of range -> 8 as the CLI)
    bool fullFrame = false;          // --full-frame (4fsc, no trimming)
    int firstActiveFieldLine = -1;   // --ffll (-1 = system default)
    int lastActiveFieldLine = -1;    // --lfll
    int firstActiveFrameLine = -1;   // --ffrl
    int lastActiveFrameLine = -1;    // --lfrl
    // GUI-only (docs/UPSTREAM.md D15): move the active area this many 4fsc
    // samples right (negative = left). Width unchanged; limited to
    // activeAreaShiftRange(). Ignored with fullFrame.
    int activeAreaShift = 0;
    // -r. Not used by the stage itself (it consumes (first, second) frame
    // pairs); for the caller's pairing, see TbcAdapter::pairFields().
    bool reverse = false;
};

class PalColour;
class Comb;
class MonoDecoder;
class SecamDecoder;
class SecamPredemodDecoder;
struct SourceField;

class ChromaStage
{
public:
    // OutputWriter's formats (16-bit). YUV444P16 / GRAY16 are what
    // tbc-video-export pipes into ffmpeg (y4m); RGB48 is tbc-chroma-decoder's default.
    using PixelFormat = OutputWriter::PixelFormat;

    // Convenience planar formats for consumers other than the ffmpeg export.
    // Only Yuv444p16 / Gray16 equal the CLI pipeline; the others are converted
    // here (rounding / box filter), not by ffmpeg's swscale.
    enum class PlanarFormat { Gray8, Gray16, Yuv444p8, Yuv444p16, Yuv422p8, Yuv422p16, Yuv420p8, Yuv420p16 };

    struct DecoderInfo
    {
        QString name;              // value for ChromaOptions::decoder
        QString label;             // human readable
        bool available = true;
        QString unavailableReason;
        int lookBehindFrames = 0;
        int lookAheadFrames = 0;
    };

    ChromaStage();
    ~ChromaStage();
    ChromaStage(const ChromaStage &) = delete;
    ChromaStage &operator=(const ChromaStage &) = delete;

    // (Re)configure. Returns false and sets *error if the decoder does not
    // accept this video (e.g. a PAL decoder on NTSC) or an option is invalid.
    bool configure(const VideoParams &videoParams, const ChromaOptions &options, QString *error = nullptr);

    // How far the active area [start, end) can move: left to
    // kActiveAreaLeftMargin samples from the line start, right until the area,
    // widened to a multiple of `padding` as OutputWriter does, reaches the line
    // end (the 525-line area ends only 16 samples before it). Always includes 0.
    struct ShiftRange
    {
        int min = 0;
        int max = 0;
    };
    static constexpr int kActiveAreaLeftMargin = 16;
    static ShiftRange activeAreaShiftRange(int start, int end, int fieldWidth, int padding);
    // `vp` with its active area moved by `shift`, limited to that range.
    static VideoParams withActiveAreaShift(VideoParams vp, int shift, int padding);
    bool isConfigured() const { return m_configured; }

    // Frames of context decodeFrames() needs before startIndex / after endIndex.
    int getLookBehind() const { return m_lookBehind; }
    int getLookAhead() const { return m_lookAhead; }

    // Effective decoder names ("" when that pass does not run).
    QString chromaDecoderName() const { return m_chromaDecoder; }
    QString lumaDecoderName() const { return m_lumaDecoder; }
    bool separateLumaChroma() const { return m_separate; } // Y/C merge mode
    bool isLumaOnly() const { return m_lumaOnly; }         // GRAY16 output

    // Video parameters the decoders run with (line overrides, full-frame
    // bounds and padding applied), and the source ones.
    const TbcMetaData::VideoParameters &videoParameters() const { return m_vp; }
    const VideoParams &sourceParams() const { return m_src; }

    // Decode frames. fields = {look-behind frames..., [startIndex] frames to
    // decode..., [endIndex] look-ahead frames...}, two entries per frame:
    // (first field, second field), as SourceField::loadFields lays them out.
    // startIndex >= 2 * getLookBehind(), fields.size() >= endIndex + 2 * getLookAhead().
    // A null entry is a blank frame outside the capture: black, with the
    // metadata of the blank-field template (see setBlankFieldTemplate).
    // out is resized to (endIndex - startIndex) / 2.
    //
    // The SECAM FM decoder carries its carrier calibration across the frames
    // of one call; tbc-chroma-decoder uses batches of up to 16 frames per
    // thread, so use the same batches for identical SECAM output.
    bool decodeFrames(const QVector<FieldPtr> &fields, int startIndex, int endIndex,
                      QVector<ComponentFrame> &out, QString *error = nullptr);

    // Metadata for blank frames (tbc-chroma-decoder uses frame 1 of the
    // capture). Without a template, the first real first/second field of the
    // window is used.
    void setBlankFieldTemplate(const FieldPtr &firstField, const FieldPtr &secondField);

    // --- output conversion (OutputWriter; bit-identical to the CLI) ---------

    // Format of the export stream: GRAY16 when luma only, else YUV444P16.
    PixelFormat exportPixelFormat() const { return m_exportFormat; }
    int outputWidth() const;  // export frame size (after trimming / padding)
    int outputHeight() const;
    // Field order of the weaved output (the y4m "It"/"Ib" tag): TFF when
    // firstActiveFrameLine and the top padding lines have the same parity.
    // tbc-video-export feeds this to ffmpeg as setfield=tff/bff (--field-order auto).
    bool isTopFieldFirst() const;
    // yuv4mpegpipe headers exactly as tbc-chroma-decoder -p y4m writes them.
    QByteArray y4mStreamHeader() const;
    static QByteArray y4mFrameHeader();
    // Convert to the export layout (planar 16-bit, native endian), as
    // OutputWriter::convert for exportPixelFormat() / the given format.
    void convert(const ComponentFrame &frame, OutputFrame &out) const;
    void convert(const ComponentFrame &frame, OutputFrame &out, PixelFormat format) const;

    // RGB888 image for display. activeAreaOnly crops to the active area
    // (no padding lines); otherwise the full 4fsc frame (blanking shown on
    // tbc-analyse's hybrid level scale unless fullFrame is configured).
    QImage toImage(const ComponentFrame &frame, bool activeAreaOnly = true) const;

    // Convert an export frame (YUV444P16 or GRAY16 from convert()) to another
    // planar layout; returns little-endian bytes ready for a y4m FRAME payload.
    QByteArray toPlanar(const OutputFrame &exportFrame, PlanarFormat format) const;
    // y4m stream header for that layout (same W/H/F/I/A as y4mStreamHeader()).
    QByteArray y4mStreamHeader(PlanarFormat format) const;

    // --- catalogue -----------------------------------------------------------

    // Decoders for a video system name (as in VideoParams::system), in the
    // order the settings panel should list them. Includes unavailable ones
    // (the NN decoder without ONNX Runtime) with available = false.
    static QVector<DecoderInfo> decodersForSystem(const QString &system);
    // tbc-video-export's default: PAL/PAL-M pal2d (Y/C) or transform3d
    // (combined); NTSC ntsc2d (Y/C) or ntsc3d (combined); SECAM secam.
    static QString defaultDecoder(const QString &system, bool separateLumaChroma);
    static bool isDecoderAvailable(const QString &name, QString *reason = nullptr);

    // Serialises FFTW planner calls (plan creation/destruction is not
    // thread-safe in FFTW). Any other FFTW user in the process must hold it
    // while planning.
    static QMutex &fftwPlannerMutex();

private:
    struct Pass;

    bool configurePass(Pass &pass, const QString &decoder, bool chromaPlane, bool lumaPass, QString *error);
    void buildSourceFields(const Pass &pass, const QVector<FieldPtr> &fields, int first, int last,
                           QVector<SourceField> &out) const;
    void releaseDecoders();

    bool m_configured = false;
    VideoParams m_src;
    ChromaOptions m_opts;
    TbcMetaData::VideoParameters m_vp;       // decode parameters
    TbcMetaData::VideoParameters m_vpUnpadded; // before OutputWriter padding (blank fields, guides)
    qint32 m_secamNominalFirstActiveFieldLine = -1;

    QString m_chromaDecoder;
    QString m_lumaDecoder;
    bool m_separate = false;
    bool m_lumaOnly = false;
    int m_lookBehind = 0;
    int m_lookAhead = 0;

    std::unique_ptr<Pass> m_lumaPass;   // separate Y/C: luma TBC; luma only: the only pass
    std::unique_ptr<Pass> m_chromaPass; // separate Y/C: chroma TBC; combined: the only pass

    PixelFormat m_exportFormat = OutputWriter::YUV444P16;
    OutputWriter::Configuration m_outConfig;
    OutputWriter m_writerExport[3];     // indexed by PixelFormat
    OutputWriter m_writerActive;        // RGB48, active area, no padding
    OutputWriter m_writerFull;          // RGB48, full frame

    FieldPtr m_blankFirst;
    FieldPtr m_blankSecond;
};
