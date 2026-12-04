#include "audio/hifisource.h"

#include <QJsonDocument>

#include <cstring>

std::shared_ptr<HiFiSource> HiFiSource::open(const QString &path, const HiFiParams &params, bool ntsc, QString *error)
{
    if (!(params.rfHz > 0)) {
        if (error)
            *error = QStringLiteral("the HiFi RF sample rate is not set");
        return nullptr;
    }
    QJsonObject opts = params.options;
    if (!opts.contains(QLatin1String("standard")) || opts.value(QLatin1String("standard")).isNull())
        opts.insert(QStringLiteral("standard"), ntsc ? QStringLiteral("ntsc") : QStringLiteral("pal"));
    auto h = td::HiFi::open(path, params.format, params.rfHz, QJsonDocument(opts).toJson(QJsonDocument::Compact), error);
    if (!h)
        return nullptr;
    std::shared_ptr<HiFiSource> s(new HiFiSource);
    s->m_path = path;
    s->m_options = opts;
    s->m_rate = h->sampleRate();
    s->m_channels = std::max(1, h->channels());
    s->m_frames = h->frames();
    s->m_hifi = std::move(h);
    return s;
}

// td_hifi_* take int32 counts: split long requests.
static constexpr int kMaxChunk = 1 << 20;

void HiFiSource::read(qint64 frame, int count, float *out)
{
    for (int done = 0; done < count;) {
        const int n = std::min(kMaxChunk, count - done);
        if (!m_hifi->read(frame + done, n, out + size_t(done) * m_channels))
            memset(out + size_t(done) * m_channels, 0, size_t(n) * m_channels * sizeof(float));
        done += n;
    }
}

bool HiFiSource::tryRead(qint64 frame, int count, float *out)
{
    bool ok = true;
    for (int done = 0; done < count;) {
        const int n = std::min(kMaxChunk, count - done);
        ok = m_hifi->tryRead(frame + done, n, out + size_t(done) * m_channels) && ok;
        done += n;
    }
    return ok;
}

bool HiFiSource::isReady(qint64 frame, qint64 count) const
{
    return m_hifi->isReady(frame, count);
}

void HiFiSource::prefetch(qint64 frame, qint64 count)
{
    m_hifi->prefetch(frame, count);
}

bool HiFiSource::overview(qint64 frame, qint64 count, int bins, float *out)
{
    return m_hifi->peaks(frame, count, bins, out);
}

QJsonObject HiFiSource::info() const
{
    return QJsonDocument::fromJson(m_hifi->infoJson()).object();
}

QJsonObject HiFiSource::defaults()
{
    return QJsonDocument::fromJson(td::hifiDefaultsJson()).object();
}

bool HiFiSource::guess(const QString &path, HiFiParams *params)
{
    td::InputFormat fmt = params->format;
    double hz = 0;
    if (!td::guessStatedFormat(path, &fmt, &hz))
        return false;
    // A FLAC states its own RF rate (MISRC-GUI: RF_SAMPLE_RATE tag or kHz header).
    td::FlacInfo info;
    if (fmt == td::InputFormat::Flac && td::probeFlac(path, 0, &info, nullptr) != td::FlacCheck::Unreadable
        && info.statedRfHz > 0)
        hz = info.statedRfHz;
    params->format = fmt;
    params->rfHz = hz;
    return true;
}
