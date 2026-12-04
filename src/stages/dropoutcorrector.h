// Dropout correction stage (plan §4.8, divergence D3).
//
// A DropoutCorrector replaces the samples of a field's dropout spans
// (FieldData::dropouts, from RF dropout detection) using other lines of the
// same frame. It works on in-memory fields: no QThread, CorrectorPool or
// SourceVideo.
//
// Thread safety: implementations are stateless after construction; correct()
// and correctFrame() may be called concurrently from several threads on the
// same instance.
#pragma once

#include "engine/fielddata.h"

#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>

struct DropoutCorrectorOptions
{
    // Which planes get inter-field correction (tbc-dropout-correct without -i).
    // tbc-video-export runs tbc-dropout-correct once per TBC (luma, chroma)
    // and passes -i (intra-field only) unless --dropout-interfield-correction
    // names that TBC. Default None = both planes intra-field, as tbc-video-export.
    // For a capture without a separate chroma TBC (combined), any value other
    // than None enables inter-field correction (tbc-video-export behaviour).
    enum class Interfield { None, Luma, Chroma, Combined };
    Interfield interfield = Interfield::None;

    // --overcorrect: extend each dropout by 24 samples on both sides.
    // Auto = on for tape sources (videoParameters.tapeFormat set), as
    // tbc-video-export does; tbc-dropout-correct's own default is Off.
    enum class OverCorrect { Auto, Off, On };
    OverCorrect overCorrect = OverCorrect::Auto;

    // -r: frames are (second field, first field) instead of (first, second).
    // Only affects which neighbour correct() pairs the target with.
    bool reverse = false;

    // Planes to correct. The chroma plane is only touched when present.
    bool correctLuma = true;
    bool correctChroma = true;

    // Resolved values for a capture
    bool intraField(bool chromaPlane, const VideoParams &vp) const;
    bool overCorrectFor(const VideoParams &vp) const;
};

class DropoutCorrector
{
public:
    virtual ~DropoutCorrector() = default;

    // Identifier used in settings/project files ("none", "tbc").
    virtual QString name() const = 0;

    // Fields the window must hold around the target. The tbc-tools algorithm
    // only uses the other field of the same frame, so 1 and 1 are enough for
    // either field order.
    virtual int lookBehindFields() const = 0;
    virtual int lookAheadFields() const = 0;

    // Correct window[targetIndex] using its neighbours. Returns the input
    // pointer unchanged when there is nothing to correct; otherwise a new
    // FieldData (dropout list kept, so overlays still show what was fixed).
    virtual FieldPtr correct(const QVector<FieldPtr> &window, int targetIndex, const VideoParams &vp) = 0;

    // Correct both fields of one frame (first field = isFirstField). Cheaper
    // than two correct() calls; this is the unit tbc-dropout-correct works in.
    // Either pointer may be null (missing field): the other is then corrected
    // intra-field only.
    virtual QPair<FieldPtr, FieldPtr> correctFrame(const FieldPtr &first, const FieldPtr &second,
                                                   const VideoParams &vp);

    // Factory: "none" or "tbc" (alias "tbc-dropout-correct"); nullptr if unknown.
    static std::unique_ptr<DropoutCorrector> create(const QString &name,
                                                    const DropoutCorrectorOptions &options = {});
    static QStringList availableCorrectors();
};

// Pass-through: leaves every field untouched.
class NoneDropoutCorrector final : public DropoutCorrector
{
public:
    QString name() const override { return QStringLiteral("none"); }
    int lookBehindFields() const override { return 0; }
    int lookAheadFields() const override { return 0; }
    FieldPtr correct(const QVector<FieldPtr> &window, int targetIndex, const VideoParams &vp) override;
    QPair<FieldPtr, FieldPtr> correctFrame(const FieldPtr &first, const FieldPtr &second,
                                           const VideoParams &vp) override;
};

// tbc-dropout-correct's algorithm (DropOutCorrect::correctField and helpers,
// single source), applied to the luma plane and, separately, to the chroma
// plane, exactly as tbc-video-export runs tbc-dropout-correct on the Y and C
// TBCs. Output is bit-identical to tbc-dropout-correct on the same fields.
class TbcDropoutCorrector final : public DropoutCorrector
{
public:
    explicit TbcDropoutCorrector(const DropoutCorrectorOptions &options = {});

    QString name() const override { return QStringLiteral("tbc"); }
    int lookBehindFields() const override { return 1; }
    int lookAheadFields() const override { return 1; }
    FieldPtr correct(const QVector<FieldPtr> &window, int targetIndex, const VideoParams &vp) override;
    QPair<FieldPtr, FieldPtr> correctFrame(const FieldPtr &first, const FieldPtr &second,
                                           const VideoParams &vp) override;

    const DropoutCorrectorOptions &options() const { return m_options; }

private:
    DropoutCorrectorOptions m_options;
};
