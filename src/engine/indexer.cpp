#include "engine/indexer.h"

#include <QMetaObject>
#include <QThread>

#include "engine/fieldindex.h"

BackgroundIndexer::BackgroundIndexer(FieldIndex *index, QObject *parent) : QObject(parent), m_index(index) {}

BackgroundIndexer::~BackgroundIndexer()
{
    stop();
}

void BackgroundIndexer::start(td::SourcePtr source, td::SpecPtr spec, quint64 from)
{
    stop();
    m_cancel = std::make_shared<td::Cancel>();
    m_running = true;
    m_thread = std::thread([this, source, spec, from] { run(source, spec, from); });
}

void BackgroundIndexer::stop()
{
    if (m_cancel)
        m_cancel->trigger();
    {
        std::lock_guard<std::mutex> l(m_mutex);
        m_paused = false;
    }
    m_cv.notify_all();
    if (m_thread.joinable())
        m_thread.join();
    m_running = false;
}

void BackgroundIndexer::setPaused(bool paused)
{
    {
        std::lock_guard<std::mutex> l(m_mutex);
        m_paused = paused;
    }
    m_cv.notify_all();
}

void BackgroundIndexer::run(td::SourcePtr source, td::SpecPtr spec, quint64 from)
{
    QThread::currentThread()->setPriority(QThread::IdlePriority);
    std::shared_ptr<td::Cancel> cancel = m_cancel;
    QString err;
    std::unique_ptr<td::Session> session = td::Session::open(source, spec, from, &err);
    const quint64 len = source->lengthSamples();
    const double spf = std::max(1000.0, spec->videoParams().rfSamplesPerField);
    quint64 lastField = from;
    bool completed = false;
    double lastEmitted = -1;
    while (session) {
        {
            std::unique_lock<std::mutex> l(m_mutex);
            m_cv.wait(l, [&] { return !m_paused; });
        }
        td::DecodeChunk chunk = session->next(8, quint64(8 * spf), cancel.get());
        if (chunk.error)
            break;
        m_position = chunk.position;
        for (const FieldPtr &f : chunk.fields) {
            FieldSummary s;
            s.fileLoc = f->fileLoc;
            s.isFirstField = f->isFirstField;
            s.syncConf = f->syncConf;
            s.decodeFaults = f->decodeFaults;
            s.dropoutCount = f->dropouts.size();
            s.bPsnr = float(f->bPsnr);
            if (f->fileLoc > lastField + quint64(8 * spf))
                m_index->addNoSignal(lastField + quint64(spf), f->fileLoc);
            lastField = f->fileLoc;
            m_index->addField(s);
        }
        if (chunk.fields.isEmpty() && chunk.position > lastField + quint64(8 * spf))
            m_index->addNoSignal(lastField + (lastField > from ? quint64(spf) : 0), chunk.position);
        if (len) {
            const double frac = double(chunk.position) / double(len);
            if (frac - lastEmitted > 0.002) {
                lastEmitted = frac;
                QMetaObject::invokeMethod(this, [this, frac] { emit progress(frac); }, Qt::QueuedConnection);
            }
        }
        if (chunk.eof) {
            completed = true;
            break;
        }
        if (cancel->isTriggered())
            break;
    }
    m_running = false;
    QMetaObject::invokeMethod(this, [this, completed] { emit finished(completed); }, Qt::QueuedConnection);
}
