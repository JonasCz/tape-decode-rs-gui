#include "audio/audiosource.h"

#include <sndfile.h>

#include <cmath>
#include <cstring>

std::shared_ptr<SidecarFileSource> SidecarFileSource::open(const QString &path, QString *error)
{
    SF_INFO info;
    memset(&info, 0, sizeof(info));
#ifdef _WIN32
    SNDFILE *f = sf_wchar_open(reinterpret_cast<const wchar_t *>(path.utf16()), SFM_READ, &info);
#else
    SNDFILE *f = sf_open(path.toLocal8Bit().constData(), SFM_READ, &info);
#endif
    if (!f) {
        if (error)
            *error = QString::fromUtf8(sf_strerror(nullptr));
        return nullptr;
    }
    std::shared_ptr<SidecarFileSource> s(new SidecarFileSource);
    s->m_path = path;
    s->m_file = f;
    s->m_rate = info.samplerate;
    s->m_channels = info.channels;
    s->m_frames = info.frames;
    return s;
}

SidecarFileSource::~SidecarFileSource()
{
    if (m_file)
        sf_close(static_cast<SNDFILE *>(m_file));
}

const SidecarFileSource::Block &SidecarFileSource::block(qint64 index)
{
    for (auto it = m_blocks.begin(); it != m_blocks.end(); ++it)
        if (it->index == index) {
            if (it != m_blocks.begin())
                m_blocks.splice(m_blocks.begin(), m_blocks, it);
            return m_blocks.front();
        }
    Block b;
    b.index = index;
    b.data.fill(0.f, kBlockFrames * m_channels);
    auto *f = static_cast<SNDFILE *>(m_file);
    if (sf_seek(f, index * kBlockFrames, SEEK_SET) >= 0)
        sf_readf_float(f, b.data.data(), kBlockFrames);
    m_blocks.push_front(std::move(b));
    if (int(m_blocks.size()) > kMaxBlocks)
        m_blocks.pop_back();
    return m_blocks.front();
}

void SidecarFileSource::read(qint64 frame, int count, float *out)
{
    QMutexLocker lock(&m_mutex);
    const int ch = m_channels;
    int done = 0;
    while (done < count) {
        const qint64 pos = frame + done;
        if (pos < 0 || pos >= m_frames) {
            // silence up to the file range or the end of the request
            qint64 n = count - done;
            if (pos < 0)
                n = std::min<qint64>(n, -pos);
            memset(out + size_t(done) * ch, 0, size_t(n) * ch * sizeof(float));
            done += int(n);
            continue;
        }
        const qint64 bi = pos / kBlockFrames;
        const int off = int(pos - bi * kBlockFrames);
        const int n = int(std::min<qint64>({qint64(count - done), qint64(kBlockFrames - off), m_frames - pos}));
        const Block &b = block(bi);
        memcpy(out + size_t(done) * ch, b.data.constData() + size_t(off) * ch, size_t(n) * ch * sizeof(float));
        done += n;
    }
}

void ToneSource::read(qint64 frame, int count, float *out)
{
    for (int i = 0; i < count; ++i) {
        const qint64 pos = frame + i;
        const float v = (pos < 0 || pos >= m_frames) ? 0.f : float(0.5 * std::sin(2 * M_PI * m_freq * double(pos) / m_rate));
        for (int c = 0; c < m_channels; ++c)
            out[size_t(i) * m_channels + c] = v;
    }
}
