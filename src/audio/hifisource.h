// HiFi RF as an audio source (plan §4.9): wraps the tdgui-core HiFi decoder
// (td::HiFi). Output frame n is RF time n / sampleRate(), so it behaves like a
// same-clock sidecar file that starts at RF sample 0.
#pragma once

#include <QJsonObject>

#include "audio/audiosource.h"
#include "engine/tdcore.h"

struct HiFiParams
{
    td::InputFormat format = td::InputFormat::Flac;
    double rfHz = 0;       // HiFi RF sample rate; 0 = unknown (must be set to open)
    QJsonObject options;   // options the user set (td_hifi_defaults_json keys); the rest are defaults
    bool operator==(const HiFiParams &o) const { return format == o.format && rfHz == o.rfHz && options == o.options; }
    bool operator!=(const HiFiParams &o) const { return !(*this == o); }
};

class HiFiSource : public AudioSource
{
public:
    // `ntsc` picks the standard when `params.options` has no "standard".
    static std::shared_ptr<HiFiSource> open(const QString &path, const HiFiParams &params, bool ntsc, QString *error);
    QString name() const override { return m_path; }
    double sampleRate() const override { return m_rate; }
    int channels() const override { return m_channels; }
    qint64 frames() const override { return m_frames; }
    void read(qint64 frame, int count, float *out) override;      // blocking
    bool tryRead(qint64 frame, int count, float *out) override;   // never decodes
    bool isReady(qint64 frame, qint64 count) const override;
    void prefetch(qint64 frame, qint64 count) override;
    int overviewFrames() const override { return 256; }
    bool overview(qint64 frame, qint64 count, int bins, float *out) override;
    // td_hifi_info_json (options, carriers, last_error, ...)
    QJsonObject info() const;
    // The options passed to the decoder (user options + derived standard).
    const QJsonObject &effectiveOptions() const { return m_options; }

    // All decoder options with their defaults (td_hifi_defaults_json).
    static QJsonObject defaults();
    // Format and rate from the file name (a FLAC: the rate it states itself);
    // rate 0 when neither states one.
    static bool guess(const QString &path, HiFiParams *params);

private:
    HiFiSource() = default;
    std::unique_ptr<td::HiFi> m_hifi;
    QString m_path;
    QJsonObject m_options;
    double m_rate = 0;
    int m_channels = 2;
    qint64 m_frames = 0;
};
