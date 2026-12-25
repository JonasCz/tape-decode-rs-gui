// A decoded frame (first field + following second field) and the renderer
// interface turning frames into display images.
#pragma once

#include <QImage>
#include <QString>

#include <atomic>
#include <memory>

#include "engine/fielddata.h"

struct Frame
{
    FieldPtr first;           // always set (may be a lone second field when the order broke)
    FieldPtr second;          // may be null (single-field frame)
    quint64 begin = 0;        // first->fileLoc
    quint64 end = 0;          // fileLoc of the field after this frame (or estimate)
    quint64 runId = 0;        // decode run that produced it: same run = contiguous
    int indexInRun = 0;       // 0-based frame number within its run
};
using FramePtr = std::shared_ptr<const Frame>;

// Finalizing an estimated end creates a new Frame around the same fields.
inline bool samePictures(const FramePtr &a, const FramePtr &b)
{
    return a && b && a->first == b->first && a->second == b->second;
}

// What the preview shows (plan §4.4). Layout modes (woven/split/single/stretched)
// are applied by the view; the renderer produces a woven full 4fsc frame.
struct RenderSettings
{
    enum class Source { Decoded, LumaOnly, ChromaOnly };
    Source source = Source::Decoded;
    bool lumaOnlyDecode = false; // no chroma TBC exists (linked setting)
    int version = 0;             // bumped whenever anything affecting rendering changes
    // The version currently wanted (set by the preview engine; may be null).
    // A render of an older version is not used: renderers stop early when
    // superseded() turns true and return a null image.
    std::shared_ptr<const std::atomic<int>> liveVersion;
    bool superseded() const { return liveVersion && liveVersion->load(std::memory_order_relaxed) != version; }
};

class FrameRenderer
{
public:
    virtual ~FrameRenderer() = default;
    virtual QString name() const = 0;
    // Frames needed before/after the target frame (3D chroma decoders).
    virtual int lookBehindFrames() const { return 0; }
    virtual int lookAheadFrames() const { return 0; }
    // window[target] is the frame to render; neighbours may be null when unknown.
    virtual QImage render(const QVector<FramePtr> &window, int target, const VideoParams &params,
                          const RenderSettings &settings) = 0;
    // Whether rendering with these settings reads the chroma TBC planes. When
    // not, the preview decodes without chroma output (faster).
    virtual bool needsChroma(const RenderSettings &settings) const
    {
        return settings.source != RenderSettings::Source::LumaOnly;
    }
};

// Grey rendering of the raw TBC planes (composite/luma or chroma); no chroma decode.
class RawRenderer : public FrameRenderer
{
public:
    QString name() const override { return QStringLiteral("raw"); }
    QImage render(const QVector<FramePtr> &window, int target, const VideoParams &params,
                  const RenderSettings &settings) override;
};
