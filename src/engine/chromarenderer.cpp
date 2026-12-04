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

bool ChromaRenderer::ensureConfigured(const VideoParams &params)
{
    if (m_configured && sameParams(params, m_configuredFor))
        return true;
    if (m_failed && sameParams(params, m_configuredFor))
        return false;
    m_configuredFor = params;
    QString err;
    m_configured = m_stage.configure(params, m_options, &err);
    m_failed = !m_configured;
    QMutexLocker l(&m_mutex);
    m_error = err;
    if (m_configured) {
        m_behind = m_stage.getLookBehind();
        m_ahead = m_stage.getLookAhead();
    }
    return m_configured;
}

QImage ChromaRenderer::render(const QVector<FramePtr> &window, int target, const VideoParams &params,
                              const RenderSettings &settings)
{
    if (settings.source != RenderSettings::Source::Decoded)
        return m_raw.render(window, target, params, settings);
    if (!ensureConfigured(params))
        return m_raw.render(window, target, params, settings);
    const int behind = m_stage.getLookBehind(), ahead = m_stage.getLookAhead();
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
    }
    QVector<ComponentFrame> out;
    QString err;
    if (!m_stage.decodeFrames(fields, behind * 2, behind * 2 + 2, out, &err) || out.isEmpty()) {
        QMutexLocker l(&m_mutex);
        m_error = err;
        return m_raw.render(window, target, params, settings);
    }
    return m_stage.toImage(out[0], false);
}
