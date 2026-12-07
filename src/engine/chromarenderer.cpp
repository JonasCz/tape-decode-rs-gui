#include "engine/chromarenderer.h"

ChromaRenderer::ChromaRenderer(const ChromaOptions &chroma, const QString &corrector,
                               const DropoutCorrectorOptions &dropout)
    : m_options(chroma)
{
    if (corrector != QLatin1String("none"))
        m_corrector = DropoutCorrector::create(corrector, dropout);
    // Look-behind/ahead are known only once configured for a capture; use the
    // decoder catalogue for an estimate until then.
    m_behind = m_ahead = 1;
}

int ChromaRenderer::lookBehindFrames() const
{
    QMutexLocker l(&m_mutex);
    return m_behind;
}

int ChromaRenderer::lookAheadFrames() const
{
    QMutexLocker l(&m_mutex);
    return m_ahead;
}

QString ChromaRenderer::lastError() const
{
    QMutexLocker l(&m_mutex);
    return m_error;
}

static bool sameParams(const VideoParams &a, const VideoParams &b)
{
    return a.fieldWidth == b.fieldWidth && a.fieldHeight == b.fieldHeight && a.system == b.system
        && a.colorSystem == b.colorSystem && a.hasChroma == b.hasChroma && a.black16bIre == b.black16bIre
        && a.white16bIre == b.white16bIre && a.activeVideoStart == b.activeVideoStart;
}

std::unique_ptr<ChromaRenderer::Slot> ChromaRenderer::acquireSlot()
{
    {
        QMutexLocker l(&m_mutex);
        if (!m_freeSlots.empty()) {
            std::unique_ptr<Slot> slot = std::move(m_freeSlots.back());
            m_freeSlots.pop_back();
            return slot;
        }
    }
    return std::make_unique<Slot>();
}

void ChromaRenderer::releaseSlot(std::unique_ptr<Slot> slot)
{
    QMutexLocker l(&m_mutex);
    m_freeSlots.push_back(std::move(slot));
}

bool ChromaRenderer::ensureConfigured(Slot &slot, const VideoParams &params)
{
    if (slot.configured && sameParams(params, slot.configuredFor))
        return true;
    if (slot.failed && sameParams(params, slot.configuredFor))
        return false;
    slot.configuredFor = params;
    QString err;
    slot.configured = slot.stage.configure(params, m_options, &err); // FFTW planning is serialised inside
    slot.failed = !slot.configured;
    QMutexLocker l(&m_mutex);
    m_error = err;
    if (slot.configured) {
        m_behind = slot.stage.getLookBehind();
        m_ahead = slot.stage.getLookAhead();
    }
    return slot.configured;
}

bool ChromaRenderer::needsChroma(const RenderSettings &settings) const
{
    if (settings.source != RenderSettings::Source::Decoded)
        return m_raw.needsChroma(settings);
    return !(m_options.blackAndWhite || m_options.decoder == QLatin1String("mono"));
}

QImage ChromaRenderer::render(const QVector<FramePtr> &window, int target, const VideoParams &params,
                              const RenderSettings &settings)
{
    if (settings.source != RenderSettings::Source::Decoded)
        return m_raw.render(window, target, params, settings);
    // A superseded render (newer settings or renderer) stops between stages.
    if (settings.superseded())
        return {};
    std::unique_ptr<Slot> slot = acquireSlot();
    struct Release
    {
        ChromaRenderer *self;
        std::unique_ptr<Slot> &slot;
        ~Release() { self->releaseSlot(std::move(slot)); }
    } release{ this, slot };
    if (!ensureConfigured(*slot, params))
        return m_raw.render(window, target, params, settings);
    if (settings.superseded())
        return {};
    ChromaStage &stage = slot->stage;
    const int behind = stage.getLookBehind(), ahead = stage.getLookAhead();
    // Build the field list: frames target-behind .. target+ahead, two entries each.
    QVector<FieldPtr> fields;
    fields.reserve((behind + ahead + 1) * 2);
    for (int i = target - behind; i <= target + ahead; ++i) {
        const FramePtr f = (i >= 0 && i < window.size()) ? window[i] : nullptr;
        FieldPtr a = f ? f->first : nullptr;
        FieldPtr b = f ? (f->second ? f->second : f->first) : nullptr;
        // ChromaStage wants (first field, second field) order.
        if (a && b && !a->isFirstField && b->isFirstField)
            std::swap(a, b);
        if (m_corrector && a) {
            const auto fixed = m_corrector->correctFrame(a, b, params);
            a = fixed.first;
            b = fixed.second;
        }
        fields << a << b;
        if (settings.superseded())
            return {};
    }
    QVector<ComponentFrame> out;
    QString err;
    if (!stage.decodeFrames(fields, behind * 2, behind * 2 + 2, out, &err) || out.isEmpty()) {
        QMutexLocker l(&m_mutex);
        m_error = err;
        return m_raw.render(window, target, params, settings);
    }
    if (settings.superseded())
        return {};
    return stage.toImage(out[0], false);
}
