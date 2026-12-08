#include "engine/framestore.h"

#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>

#include <atomic>
#include <utility>

namespace {

constexpr quint32 kMagic = 0x54444643; // "TDFC"
constexpr quint32 kVersion = 1;
// Frames waiting to be written: beyond this, evicted frames are not stored
// (they are decoded again when needed) rather than held in memory.
constexpr size_t kMaxQueue = 48;

QString sessionPrefix() { return QStringLiteral("session-"); }

bool writeField(QDataStream &out, const FieldData &f)
{
    out << f.fileLoc << qint32(f.seqNo) << f.isFirstField << f.isDuplicateField << qint32(f.syncConf)
        << qint32(f.fieldPhaseId) << qint32(f.burstStartLine) << f.decodeFaults << f.bPsnr << f.wSnr;
    out << quint32(f.luma.size());
    out.writeRawData(reinterpret_cast<const char *>(f.luma.constData()), int(f.luma.size() * sizeof(quint16)));
    out << quint32(f.chroma.size());
    out.writeRawData(reinterpret_cast<const char *>(f.chroma.constData()), int(f.chroma.size() * sizeof(quint16)));
    out << quint32(f.dropouts.size());
    for (const DropoutSpan &d : f.dropouts)
        out << qint32(d.fieldLine) << qint32(d.startx) << qint32(d.endx);
    out << f.infoJson;
    return out.status() == QDataStream::Ok;
}

bool readSamples(QDataStream &in, QVector<quint16> &v)
{
    quint32 n = 0;
    in >> n;
    if (in.status() != QDataStream::Ok || n > (64u << 20))
        return false;
    v.resize(int(n));
    const int bytes = int(n * sizeof(quint16));
    return in.readRawData(reinterpret_cast<char *>(v.data()), bytes) == bytes;
}

FieldPtr readField(QDataStream &in)
{
    auto f = std::make_shared<FieldData>();
    qint32 seqNo = 0, syncConf = 0, phase = 0, burst = 0;
    in >> f->fileLoc >> seqNo >> f->isFirstField >> f->isDuplicateField >> syncConf >> phase >> burst >> f->decodeFaults
        >> f->bPsnr >> f->wSnr;
    f->seqNo = seqNo;
    f->syncConf = syncConf;
    f->fieldPhaseId = phase;
    f->burstStartLine = burst;
    if (!readSamples(in, f->luma) || !readSamples(in, f->chroma))
        return nullptr;
    quint32 drops = 0;
    in >> drops;
    if (in.status() != QDataStream::Ok || drops > (1u << 20))
        return nullptr;
    f->dropouts.resize(int(drops));
    for (DropoutSpan &d : f->dropouts) {
        qint32 line = 0, sx = 0, ex = 0;
        in >> line >> sx >> ex;
        d = {line, sx, ex};
    }
    in >> f->infoJson;
    if (in.status() != QDataStream::Ok)
        return nullptr;
    return f;
}

} // namespace

QString DiskFrameStore::cacheRoot(const QString &base)
{
    const QString b = base.trimmed().isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::TempLocation) : base.trimmed();
    return QDir(b).filePath(QStringLiteral("tdgui-frame-cache"));
}

int DiskFrameStore::removeStaleSessions(const QString &base)
{
    const QDir root(cacheRoot(base));
    if (!root.exists())
        return 0;
    int removed = 0;
    // A session takes its lock (session-X.lock) before it creates its
    // directory (session-X) and removes the directory before releasing the
    // lock: a directory whose lock is free or missing is left over from an
    // instance that crashed.
    const QStringList dirs = root.entryList({sessionPrefix() + QLatin1Char('*')}, QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &d : dirs) {
        const QString lockPath = root.filePath(d + QStringLiteral(".lock"));
        QLockFile lf(lockPath);
        lf.setStaleLockTime(0); // stale only when its process is gone (not by age)
        if (!lf.tryLock(0))
            continue; // a running instance's
        if (QDir(root.filePath(d)).removeRecursively())
            ++removed;
        lf.unlock();
    }
    // Lock files left without a directory.
    for (const QString &l : root.entryList({sessionPrefix() + QStringLiteral("*.lock")}, QDir::Files)) {
        if (root.exists(l.chopped(5)))
            continue;
        QLockFile lf(root.filePath(l));
        lf.setStaleLockTime(0);
        if (lf.tryLock(0))
            lf.unlock();
    }
    return removed;
}

DiskFrameStore::DiskFrameStore(const QString &base, qint64 limitBytes) : m_limit(std::max<qint64>(0, limitBytes))
{
    removeStaleSessions(base);
    const QString root = cacheRoot(base);
    static std::atomic<int> counter{0};
    if (QDir().mkpath(root)) {
        for (int attempt = 0; attempt < 100 && !m_valid; ++attempt) {
            const QString name = QStringLiteral("%1%2-%3").arg(sessionPrefix()).arg(QCoreApplication::applicationPid()).arg(counter++);
            auto lock = std::make_unique<QLockFile>(QDir(root).filePath(name + QStringLiteral(".lock")));
            lock->setStaleLockTime(0);
            if (!lock->tryLock(0))
                continue;
            const QString dir = QDir(root).filePath(name);
            if (QFileInfo::exists(dir) || !QDir().mkpath(dir)) {
                lock->unlock();
                continue;
            }
            m_dir = dir;
            m_lock = std::move(lock);
            m_valid = true;
        }
    }
    if (!m_valid) {
        qWarning("frame cache: cannot create a cache directory under %s; frames are not stored on disk", qPrintable(root));
        return;
    }
    m_thread = std::thread([this] { writerLoop(); });
}

DiskFrameStore::~DiskFrameStore()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stop = true;
        m_queue.clear();
    }
    m_cv.notify_all();
    if (m_thread.joinable())
        m_thread.join();
    if (m_valid) {
        QDir(m_dir).removeRecursively();
        m_lock->unlock();
    }
}

void DiskFrameStore::setLimit(qint64 bytes)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_limit = std::max<qint64>(0, bytes);
        evictLocked();
    }
    m_cv.notify_all(); // the writer deletes the evicted files
}

qint64 DiskFrameStore::limit() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_limit;
}

qint64 DiskFrameStore::bytesUsed() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_bytes;
}

int DiskFrameStore::frameCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return int(m_items.size());
}

bool DiskFrameStore::sameFieldsLocked(const Item &item, const FramePtr &frame) const
{
    auto same = [](const std::weak_ptr<const FieldData> &w, const FieldPtr &p) {
        return !w.expired() && !w.owner_before(p) && !p.owner_before(w);
    };
    if (item.end != frame->end || item.hasSecond != bool(frame->second))
        return false;
    return same(item.first, frame->first) && (!frame->second || same(item.second, frame->second));
}

void DiskFrameStore::put(const FramePtr &frame, quint64 gen)
{
    if (!m_valid || !frame || !frame->first)
        return;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (gen != m_gen || m_limit <= 0)
            return;
        auto it = m_items.find(frame->begin);
        if (it != m_items.end() && sameFieldsLocked(it->second, frame)) {
            it->second.lastUse = ++m_tick; // stored already (read back from here)
            return;
        }
        if (m_queue.size() >= kMaxQueue)
            return;
        m_queue.push_back({frame, gen});
    }
    m_cv.notify_all();
}

FramePtr DiskFrameStore::load(quint64 sample, quint64 tolerance, quint64 gen)
{
    if (!m_valid)
        return nullptr;
    QString path;
    quint64 begin = 0;
    Item meta;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (gen != m_gen)
            return nullptr;
        // Still waiting to be written: it is in memory.
        for (const Pending &p : m_queue)
            if (p.gen == gen && p.frame->begin <= sample + tolerance && sample < p.frame->end)
                return p.frame;
        auto it = m_items.upper_bound(sample);
        if (it != m_items.begin() && std::prev(it)->second.end > sample)
            --it;
        else if (it == m_items.end() || it->first > sample + tolerance)
            return nullptr;
        it->second.lastUse = ++m_tick;
        begin = it->first;
        meta = it->second;
        path = meta.file;
    }
    FramePtr loaded = readFile(path);
    if (!loaded)
        return nullptr; // evicted or cleared meanwhile
    auto f = std::make_shared<Frame>(*loaded);
    f->begin = begin;
    f->end = meta.end;
    f->runId = meta.runId;
    f->indexInRun = meta.indexInRun;
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_items.find(begin);
    if (gen != m_gen || it == m_items.end() || it->second.file != path)
        return nullptr;
    it->second.first = f->first;
    it->second.second = f->second;
    it->second.hasSecond = bool(f->second);
    return f;
}

void DiskFrameStore::clear(quint64 gen)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_gen = gen;
        for (const auto &kv : m_items)
            m_toDelete << kv.second.file;
        m_items.clear();
        m_bytes = 0;
        m_queue.clear();
    }
    m_cv.notify_all();
}

void DiskFrameStore::flush()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    m_cv.wait(lock, [this] { return m_stop || !m_thread.joinable() || (m_queue.empty() && m_toDelete.isEmpty() && !m_writing); });
}

void DiskFrameStore::evictLocked()
{
    // Least recently used first (stored or read back longest ago).
    while (m_bytes > m_limit && !m_items.empty()) {
        auto victim = m_items.begin();
        for (auto it = m_items.begin(); it != m_items.end(); ++it)
            if (it->second.lastUse < victim->second.lastUse)
                victim = it;
        m_bytes -= victim->second.bytes;
        m_toDelete << victim->second.file;
        m_items.erase(victim);
    }
}

void DiskFrameStore::writerLoop()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    for (;;) {
        m_cv.wait(lock, [this] { return m_stop || !m_queue.empty() || !m_toDelete.isEmpty(); });
        if (m_stop)
            return;
        if (!m_toDelete.isEmpty()) {
            const QStringList files = std::exchange(m_toDelete, {});
            m_writing = true;
            lock.unlock();
            for (const QString &f : files)
                QFile::remove(f);
            lock.lock();
            m_writing = false;
            m_cv.notify_all();
            continue;
        }
        const Pending p = m_queue.front();
        m_queue.pop_front();
        if (p.gen != m_gen)
            continue;
        auto existing = m_items.find(p.frame->begin);
        if (existing != m_items.end() && sameFieldsLocked(existing->second, p.frame))
            continue;
        const QString path = QDir(m_dir).filePath(QStringLiteral("f%1.bin").arg(++m_fileNo));
        m_writing = true;
        lock.unlock();
        qint64 bytes = 0;
        const bool ok = writeFile(path, p.frame, &bytes);
        lock.lock();
        m_writing = false;
        if (!ok || p.gen != m_gen || m_stop) {
            m_toDelete << path;
            m_cv.notify_all();
            continue;
        }
        auto it = m_items.find(p.frame->begin);
        if (it != m_items.end()) {
            m_bytes -= it->second.bytes;
            m_toDelete << it->second.file;
            m_items.erase(it);
        }
        Item item;
        item.end = p.frame->end;
        item.runId = p.frame->runId;
        item.indexInRun = p.frame->indexInRun;
        item.file = path;
        item.bytes = bytes;
        item.lastUse = ++m_tick;
        item.first = p.frame->first;
        item.second = p.frame->second;
        item.hasSecond = bool(p.frame->second);
        m_items.emplace(p.frame->begin, std::move(item));
        m_bytes += bytes;
        evictLocked();
        m_cv.notify_all();
    }
}

bool DiskFrameStore::writeFile(const QString &path, const FramePtr &frame, qint64 *bytes) const
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    QDataStream out(&f);
    out.setVersion(QDataStream::Qt_6_0);
    out << kMagic << kVersion << quint8(frame->second ? 2 : 1);
    bool ok = writeField(out, *frame->first);
    if (ok && frame->second)
        ok = writeField(out, *frame->second);
    ok = ok && out.status() == QDataStream::Ok && f.flush();
    *bytes = f.size();
    f.close();
    if (!ok)
        QFile::remove(path);
    return ok;
}

FramePtr DiskFrameStore::readFile(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return nullptr;
    QDataStream in(&f);
    in.setVersion(QDataStream::Qt_6_0);
    quint32 magic = 0, version = 0;
    quint8 fields = 0;
    in >> magic >> version >> fields;
    if (magic != kMagic || version != kVersion || fields < 1 || fields > 2)
        return nullptr;
    auto frame = std::make_shared<Frame>();
    frame->first = readField(in);
    if (!frame->first)
        return nullptr;
    if (fields == 2) {
        frame->second = readField(in);
        if (!frame->second)
            return nullptr;
    }
    return frame;
}
