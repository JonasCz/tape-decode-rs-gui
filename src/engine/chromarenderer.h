// FrameRenderer running the tbc-tools chroma decoders (ChromaStage) on the
// preview frames, with optional dropout correction first.
#pragma once

#include <QMutex>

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

private:
    bool ensureConfigured(const VideoParams &params);
    ChromaOptions m_options;
    std::unique_ptr<DropoutCorrector> m_corrector;
    ChromaStage m_stage;
    VideoParams m_configuredFor;
    bool m_configured = false;
    bool m_failed = false;
    QString m_error;
    int m_behind = 0, m_ahead = 0;
    RawRenderer m_raw;
    mutable QMutex m_mutex;
};
