// FrameRenderer running the tbc-tools chroma decoders (ChromaStage) on the
// preview frames, with optional dropout correction first.
//
// render() may be called concurrently from several threads (the preview
// renders frames ahead of the playhead in parallel): each call takes its own
// ChromaStage from a small pool (a ChromaStage must not decode concurrently);
// the dropout corrector is stateless and shared.
#pragma once

#include <QMutex>

#include <memory>
#include <vector>

#include "engine/frame.h"
#include "stages/chromastage.h"
#include "stages/dropoutcorrector.h"

class ChromaRenderer : public FrameRenderer
{
public:
    ChromaRenderer(const ChromaOptions &chroma, const QString &corrector, const DropoutCorrectorOptions &dropout);
    QString name() const override { return QStringLiteral("chroma"); }
    int lookBehindFrames() const override;
    int lookAheadFrames() const override;
    QImage render(const QVector<FramePtr> &window, int target, const VideoParams &params,
                  const RenderSettings &settings) override;
    QString lastError() const;
    // Composite / luma views and a luma-only (black and white, mono) decode
    // do not read the chroma TBC.
    bool needsChroma(const RenderSettings &settings) const override;

private:
    // One ChromaStage and its configuration state; used by one render() at a time.
    struct Slot
    {
        ChromaStage stage;
        VideoParams configuredFor;
        bool configured = false;
        bool failed = false;
    };
    std::unique_ptr<Slot> acquireSlot();
    void releaseSlot(std::unique_ptr<Slot> slot);
    bool ensureConfigured(Slot &slot, const VideoParams &params);
    const ChromaOptions m_options;
    std::unique_ptr<DropoutCorrector> m_corrector; // stateless: shared by all calls
    RawRenderer m_raw;                             // stateless
    mutable QMutex m_mutex;                        // guards everything below
    std::vector<std::unique_ptr<Slot>> m_freeSlots;
    QString m_error;
    int m_behind = 0, m_ahead = 0;
};
