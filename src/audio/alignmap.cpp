#include "audio/alignmap.h"

#include <samplerate.h>

#include <cmath>

AlignMap::AlignMap(const AlignParams &params, double sourceRate) : m_p(params), m_srcRate(sourceRate)
{
    m_nominal = m_p.nominalRfPerField > 0 ? m_p.nominalRfPerField : m_p.rfRate / m_p.fieldRate;
}

int AlignMap::outLen(qint64 index) const
{
    const double per = m_p.outRate / m_p.fieldRate;
    return int(std::llround(double(index + 1) * per) - std::llround(double(index) * per));
}

double AlignMap::rfToSource(double rf) const
{
    return rf * (m_srcRate / m_p.rfRate) - m_p.offsetSeconds * m_srcRate;
}

QVector<FieldSpan> AlignMap::spans(const QVector<quint64> &fileLocs, quint64 nextLoc, qint64 index0, quint64 prevLoc) const
{
    QVector<FieldSpan> out;
    out.reserve(fileLocs.size());
    const double lo = m_nominal * 2.0 / 3.0, hi = m_nominal * 4.0 / 3.0;
    for (int i = 0; i < fileLocs.size(); ++i) {
        const double loc = double(fileLocs[i]);
        const quint64 nxt = i + 1 < fileLocs.size() ? fileLocs[i + 1] : nextLoc;
        double len = m_nominal;
        if (nxt > fileLocs[i]) {
            const double d = double(nxt - fileLocs[i]);
            if (d >= lo && d <= hi)
                len = d;
        }
        FieldSpan s;
        s.srcStart = rfToSource(loc);
        s.srcLen = len * (m_srcRate / m_p.rfRate);
        s.outLen = outLen(index0 + i);
        const quint64 prev = i > 0 ? fileLocs[i - 1] : prevLoc;
        if (prev == 0 && i == 0)
            s.sectionStart = true;
        else if (prev) {
            const double d = loc - double(prev);
            s.sectionStart = !(d >= lo && d <= hi);
        }
        out.push_back(s);
    }
    return out;
}

// --- FieldAudioRenderer -------------------------------------------------------

FieldAudioRenderer::FieldAudioRenderer(AudioSourcePtr source, int quality) : m_source(std::move(source)), m_quality(quality)
{
    int err = 0;
    m_src = src_callback_new(&FieldAudioRenderer::callback, quality, m_source->channels(), &err, this);
}

FieldAudioRenderer::~FieldAudioRenderer()
{
    if (m_src)
        src_delete(static_cast<SRC_STATE *>(m_src));
}

int FieldAudioRenderer::channels() const
{
    return m_source->channels();
}

void FieldAudioRenderer::reset()
{
    src_reset(static_cast<SRC_STATE *>(m_src));
    m_expected = -1e300;
}

long FieldAudioRenderer::callback(void *self, float **data)
{
    auto *r = static_cast<FieldAudioRenderer *>(self);
    constexpr int kChunk = 512;
    r->m_inBuf.resize(kChunk * r->m_source->channels());
    if (r->m_nonBlocking)
        r->m_source->tryRead(r->m_readPos, kChunk, r->m_inBuf.data());
    else
        r->m_source->read(r->m_readPos, kChunk, r->m_inBuf.data());
    r->m_readPos += kChunk;
    *data = r->m_inBuf.data();
    return kChunk;
}

void FieldAudioRenderer::render(const FieldSpan &span, QVector<float> &out)
{
    const int ch = m_source->channels();
    const int base = out.size();
    out.resize(base + span.outLen * ch);
    if (span.outLen <= 0)
        return;
    bool fadeIn = false;
    if (std::abs(span.srcStart - m_expected) > 1.0) {
        // Discontinuity: restart the converter at the span start.
        src_reset(static_cast<SRC_STATE *>(m_src));
        m_readPos = qint64(std::floor(span.srcStart));
        fadeIn = m_expected > -1e299;
    }
    const double ratio = double(span.outLen) / std::max(1e-9, span.srcLen);
    long done = 0;
    while (done < span.outLen) {
        const long n = src_callback_read(static_cast<SRC_STATE *>(m_src), ratio, span.outLen - done,
                                         out.data() + base + done * ch);
        if (n <= 0)
            break;
        done += n;
    }
    m_expected = span.srcStart + span.srcLen;
    if (fadeIn) {
        const int n = std::min(span.outLen, 96);
        for (int i = 0; i < n; ++i)
            for (int c = 0; c < ch; ++c)
                out[base + i * ch + c] *= float(i) / n;
    }
}
