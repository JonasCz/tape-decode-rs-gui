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
    auto plausible = [&](quint64 a, quint64 b) { return b > a && double(b - a) >= lo && double(b - a) <= hi; };
    for (int i = 0; i < fileLocs.size(); ++i) {
        const double loc = double(fileLocs[i]);
        const quint64 nxt = i + 1 < fileLocs.size() ? fileLocs[i + 1] : nextLoc;
        const quint64 prv = i > 0 ? fileLocs[i - 1] : prevLoc;
        // The distance to the next field; when that is unknown (or a gap),
        // the distance from the previous one, which tracks the tape speed far
        // better than the nominal length.
        double len = m_nominal;
        if (plausible(fileLocs[i], nxt))
            len = double(nxt - fileLocs[i]);
        else if (plausible(prv, fileLocs[i]))
            len = double(fileLocs[i] - prv);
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

// --- FieldAudioLocator --------------------------------------------------------

namespace {
// Longest irregular stretch (in fields) that is re-slotted as a whole.
constexpr int kMaxStretch = 16;
}

FieldAudioLocator::FieldAudioLocator(double nominalRfPerField) : m_nominal(nominalRfPerField), m_spacing(nominalRfPerField) {}

void FieldAudioLocator::push(quint64 fileLoc, bool duplicate)
{
    m_locs << fileLoc;
    m_dup << duplicate;
    m_out << 0;
    resolve(false);
}

void FieldAudioLocator::finish()
{
    resolve(true);
}

void FieldAudioLocator::drop(int n)
{
    n = std::min(n, m_resolved);
    m_locs.remove(0, n);
    m_dup.remove(0, n);
    m_out.remove(0, n);
    m_resolved -= n;
}

bool FieldAudioLocator::regular(quint64 from, quint64 to) const
{
    if (to <= from)
        return false;
    const double d = double(to - from);
    return d >= m_nominal * 2.0 / 3.0 && d <= m_nominal * 4.0 / 3.0;
}

void FieldAudioLocator::assign(int i, quint64 loc)
{
    if (!m_dup[i] && m_last && regular(m_last, loc))
        m_spacing = double(loc - m_last);
    m_out[i] = loc;
    m_last = loc;
}

void FieldAudioLocator::resolve(bool final)
{
    const int n = m_locs.size();
    while (m_resolved < n) {
        const int i = m_resolved;
        if (!m_last || (!m_dup[i] && regular(m_last, m_locs[i]))) {
            assign(i, m_dup[i] && m_last ? m_last + quint64(std::llround(m_spacing)) : m_locs[i]);
            ++m_resolved;
            continue;
        }
        // An irregular stretch starts here: it ends at the first real field
        // that sits regularly after the real field before it.
        int end = -1;
        quint64 prevReal = m_last;
        for (int k = i; k < n && k < i + kMaxStretch; ++k) {
            if (m_dup[k])
                continue;
            if (k > i && regular(prevReal, m_locs[k])) {
                end = k;
                break;
            }
            prevReal = m_locs[k];
        }
        if (end < 0 && !final && n < i + kMaxStretch)
            return; // wait for the end of the stretch
        if (end >= 0) {
            const int m = end - i + 1;
            const double span = m_locs[end] > m_last ? double(m_locs[end] - m_last) : 0;
            if (std::abs(span - m * m_spacing) <= m_spacing / 3.0) {
                // As many fields as field slots: consecutive slots.
                const quint64 from = m_last;
                for (int k = 0; k < m; ++k)
                    m_out[i + k] = from + quint64(std::llround(span * (k + 1) / m));
                m_last = m_locs[end];
                m_resolved = end + 1;
                continue;
            }
        }
        // A real gap or an unmatched stretch: positions as decoded, one field
        // at a time.
        assign(i, m_dup[i] ? m_last + quint64(std::llround(m_spacing)) : m_locs[i]);
        ++m_resolved;
    }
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
    // Source frames to consume: the span, measured from where the converter is.
    double srcLen = span.srcLen;
    const double miss = span.srcStart - m_expected;
    if (std::abs(miss) > std::max(1.0, 0.02 * span.srcLen)) {
        // Discontinuity: restart the converter at the span start.
        src_reset(static_cast<SRC_STATE *>(m_src));
        m_readPos = qint64(std::floor(span.srcStart));
        srcLen += span.srcStart - double(m_readPos);
        fadeIn = m_expected > -1e299;
    } else {
        // Contiguous within a small mismatch (an estimated field length, tape
        // speed changes): absorb it in this span instead of restarting (a
        // click) or ignoring it (it would accumulate into an A/V drift).
        srcLen += miss;
    }
    const double ratio = double(span.outLen) / std::max(1e-9, srcLen);
    // Step to the span's ratio: libsamplerate would otherwise ramp from the
    // previous span's ratio, and consume a slightly different number of
    // frames than srcLen, an error that accumulates into an A/V drift.
    src_set_ratio(static_cast<SRC_STATE *>(m_src), ratio);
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
