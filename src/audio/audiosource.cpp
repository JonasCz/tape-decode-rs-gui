#include "audio/audiosource.h"

#include <sndfile.h>

#include <algorithm>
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
    s->m_loader = std::thread([raw = s.get()] { raw->loaderLoop(); });
    return s;
}

SidecarFileSource::~SidecarFileSource()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stop = true;
    }
    m_cv.notify_all();
    if (m_loader.joinable())
        m_loader.join();
    if (m_file)
        sf_close(static_cast<SNDFILE *>(m_file));
}

SidecarFileSource::BlockData SidecarFileSource::cachedLocked(qint64 index)
{
    for (auto it = m_blocks.begin(); it != m_blocks.end(); ++it)
        if (it->index == index) {
            if (it != m_blocks.begin())
                m_blocks.splice(m_blocks.begin(), m_blocks, it);
            return m_blocks.front().data;
        }
    return nullptr;
}

void SidecarFileSource::insertLocked(qint64 index, const BlockData &data)
{
    for (const Block &b : m_blocks)
        if (b.index == index)
            return; // loaded meanwhile by another thread
    m_blocks.push_front({index, data});
    if (int(m_blocks.size()) > kMaxBlocks)
        m_blocks.pop_back();
}

SidecarFileSource::BlockData SidecarFileSource::loadBlock(qint64 index)
{
    auto data = std::make_shared<QVector<float>>();
    data->fill(0.f, kBlockFrames * m_channels);
    std::lock_guard<std::mutex> lock(m_fileMutex);
    auto *f = static_cast<SNDFILE *>(m_file);
    if (sf_seek(f, index * kBlockFrames, SEEK_SET) >= 0)
        sf_readf_float(f, data->data(), kBlockFrames);
    return data;
}

bool SidecarFileSource::copy(qint64 frame, int count, float *out, bool load, std::vector<qint64> *missing)
{
    const int ch = m_channels;
    bool complete = true;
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
        BlockData data;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            data = cachedLocked(bi);
        }
        if (!data && load) {
            data = loadBlock(bi);
            std::lock_guard<std::mutex> lock(m_mutex);
            insertLocked(bi, data);
        }
        if (data) {
            memcpy(out + size_t(done) * ch, data->constData() + size_t(off) * ch, size_t(n) * ch * sizeof(float));
        } else {
            memset(out + size_t(done) * ch, 0, size_t(n) * ch * sizeof(float));
            complete = false;
            if (missing)
                missing->push_back(bi);
        }
        done += n;
    }
    return complete;
}

void SidecarFileSource::read(qint64 frame, int count, float *out)
{
    copy(frame, count, out, true, nullptr);
}

bool SidecarFileSource::tryRead(qint64 frame, int count, float *out)
{
    std::vector<qint64> missing;
    const bool complete = copy(frame, count, out, false, &missing);
    // Playback reads on: have the next blocks loaded before it gets there.
    const qint64 next = (frame + count) / kBlockFrames;
    for (qint64 bi = next; bi <= next + 1; ++bi)
        if (bi >= 0 && bi * kBlockFrames < m_frames)
            missing.push_back(bi);
    request(missing);
    return complete;
}

bool SidecarFileSource::isReady(qint64 frame, qint64 count) const
{
    const qint64 a = std::max<qint64>(0, frame);
    const qint64 b = std::min(m_frames, frame + count);
    if (b <= a)
        return true;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (qint64 bi = a / kBlockFrames; bi <= (b - 1) / kBlockFrames; ++bi) {
        bool found = false;
        for (const Block &blk : m_blocks)
            if (blk.index == bi) {
                found = true;
                break;
            }
        if (!found)
            return false;
    }
    return true;
}

void SidecarFileSource::prefetch(qint64 frame, qint64 count)
{
    const qint64 a = std::max<qint64>(0, frame);
    const qint64 b = std::min(m_frames, frame + count);
    std::vector<qint64> blocks;
    for (qint64 bi = a / kBlockFrames; b > a && bi <= (b - 1) / kBlockFrames && int(blocks.size()) < kMaxQueue; ++bi)
        blocks.push_back(bi);
    request(blocks);
}

void SidecarFileSource::request(const std::vector<qint64> &indexes)
{
    if (indexes.empty())
        return;
    bool queued = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        // In the given order, ahead of earlier requests (the latest position first).
        for (auto it = indexes.rbegin(); it != indexes.rend(); ++it) {
            const qint64 bi = *it;
            bool cached = false;
            for (const Block &b : m_blocks)
                if (b.index == bi) {
                    cached = true;
                    break;
                }
            if (cached)
                continue;
            m_queue.erase(std::remove(m_queue.begin(), m_queue.end(), bi), m_queue.end());
            m_queue.push_front(bi);
            queued = true;
        }
        while (int(m_queue.size()) > kMaxQueue)
            m_queue.pop_back();
    }
    if (queued)
        m_cv.notify_all();
}

void SidecarFileSource::loaderLoop()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    for (;;) {
        m_cv.wait(lock, [this] { return m_stop || !m_queue.empty(); });
        if (m_stop)
            return;
        const qint64 bi = m_queue.front();
        m_queue.pop_front();
        if (cachedLocked(bi))
            continue;
        lock.unlock();
        const BlockData data = loadBlock(bi);
        lock.lock();
        insertLocked(bi, data);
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
