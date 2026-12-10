#include "export/exportjob.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>

#include <condition_variable>
#include <deque>
#include <future>
#include <limits>
#include <mutex>

#include "audio/alignmap.h"
#include "export/ffmpegsink.h"
#include "stages/tbcadapter.h"

namespace {

struct ExportFrame
{
    FieldPtr first, second;
    // A black frame filling a stretch without fields (no signal): no fields,
    // nominal RF positions for its two fields.
    bool black = false;
    // RF positions the fields' audio is taken from (FieldAudioLocator: the
    // fileLoc, except around a field the decoder skipped).
    quint64 loc0 = 0, loc1 = 0;
    quint64 begin() const { return loc0; }
};

// Pool of configured ChromaStage instances, one per worker.
class StagePool
{
public:
    bool init(int n, const VideoParams &vp, const ChromaOptions &opts, QString *error)
    {
        for (int i = 0; i < n; ++i) {
            auto s = std::make_unique<ChromaStage>();
            if (!s->configure(vp, opts, error))
                return false;
            m_free.push_back(s.get());
            m_all.push_back(std::move(s));
        }
        return true;
    }
    ChromaStage *acquire()
    {
        std::unique_lock<std::mutex> l(m_mutex);
        m_cv.wait(l, [this] { return !m_free.empty(); });
        ChromaStage *s = m_free.back();
        m_free.pop_back();
        return s;
    }
    void release(ChromaStage *s)
    {
        {
            std::lock_guard<std::mutex> l(m_mutex);
            m_free.push_back(s);
        }
        m_cv.notify_one();
    }
    ChromaStage *any() const { return m_all.empty() ? nullptr : m_all.front().get(); }
    void setBlankTemplate(const FieldPtr &first, const FieldPtr &second)
    {
        for (auto &s : m_all)
            s->setBlankFieldTemplate(first, second);
    }

private:
    std::vector<std::unique_ptr<ChromaStage>> m_all;
    std::vector<ChromaStage *> m_free;
    std::mutex m_mutex;
    std::condition_variable m_cv;
};

struct BatchResult
{
    QVector<QByteArray> y4mFrames; // FRAME header + payload per frame
    QString error;
};

QByteArray pcmBytes(const QVector<float> &in, int bits)
{
    const int bytes = bits / 8;
    QByteArray out(in.size() * bytes, Qt::Uninitialized);
    char *d = out.data();
    for (float f : in) {
        const double v = std::clamp(double(f), -1.0, 1.0);
        if (bits == 16) {
            const qint16 s = qint16(std::lround(v * 32767.0));
            memcpy(d, &s, 2);
        } else if (bits == 24) {
            const qint32 s = qint32(std::lround(v * 8388607.0));
            d[0] = char(s & 0xff);
            d[1] = char((s >> 8) & 0xff);
            d[2] = char((s >> 16) & 0xff);
        } else {
            const qint32 s = qint32(std::llround(v * 2147483647.0));
            memcpy(d, &s, 4);
        }
        d += bytes;
    }
    return out;
}

// Raw 4fsc luma frame (GRAY16 woven full frame) from the luma TBC.
QByteArray luma4fscFrame(const ExportFrame &f, const VideoParams &vp)
{
    const int w = vp.fieldWidth, h = vp.fieldHeight * 2;
    QByteArray out = QByteArrayLiteral("FRAME\n");
    const int off = out.size();
    out.resize(off + w * h * 2);
    auto *dst = reinterpret_cast<quint16 *>(out.data() + off);
    if (f.black) {
        const quint16 black = quint16(std::clamp(std::lround(vp.black16bIre), 0l, 65535l));
        std::fill(dst, dst + size_t(w) * h, black);
        return out;
    }
    for (int line = 0; line < h; ++line) {
        const FieldPtr &field = (line % 2 == 0) ? f.first : (f.second ? f.second : f.first);
        const quint16 *src = field->luma.constData() + size_t(line / 2) * w;
        memcpy(dst + size_t(line) * w, src, size_t(w) * 2);
    }
    return out;
}

} // namespace

ExportJob::ExportJob(td::SourcePtr source, td::SpecPtr spec, ExportSettings settings, QObject *parent)
    : QObject(parent), m_source(std::move(source)), m_spec(std::move(spec)), m_s(std::move(settings)),
      m_cancel(std::make_shared<td::Cancel>())
{
}

ExportJob::~ExportJob() = default;

void ExportJob::cancel()
{
    m_cancelled = true;
    m_cancel->trigger();
}

ExportResult ExportJob::run()
{
    const QDateTime started = QDateTime::currentDateTime();
    LowSpaceGuard::Options go;
    go.dir = QFileInfo(m_s.outputPath).absolutePath();
    go.minFreeBytes = m_s.outputPath.isEmpty() ? 0 : m_s.minFreeBytes;
    go.hysteresisBytes = m_s.resumeHysteresisBytes;
    go.checkMs = m_s.diskCheckMs;
    go.pausedPollMs = m_s.diskPausedPollMs;
    go.freeSpace = m_s.freeSpace;
    LowSpaceGuard guard(go);
    guard.onChange = [this](bool paused, qint64, const QString &msg) {
        emit message(msg);
        emit pausedChanged(paused, msg);
    };
    ExportResult res = runExport(guard);
    res.pausedSeconds = guard.pausedSeconds();
    for (const LowSpaceGuard::Event &e : guard.events())
        res.pauses += e.paused ? 1 : 0;
    if (m_s.writeReport && !m_s.outputPath.isEmpty())
        writeReport(res, guard, started);
    return res;
}

void ExportJob::writeReport(ExportResult &res, const LowSpaceGuard &guard, const QDateTime &started)
{
    ExportReport rep;
    rep.info = m_s.reportInfo;
    rep.outputPath = m_s.outputPath;
    rep.ffmpeg = m_s.ffmpeg;
    rep.ffmpegVersion = ffmpegVersionString(m_s.ffmpeg);
    rep.commandLine = res.commandLine.isEmpty() ? QStringList{m_s.ffmpeg} + m_s.ffmpegArgs : res.commandLine;
    rep.started = started;
    rep.pausedSeconds = guard.pausedSeconds();
    rep.pauses = guard.events();
    rep.result = res.ok ? QStringLiteral("ok") : res.cancelled ? QStringLiteral("cancelled") : QStringLiteral("error");
    rep.message = res.ok ? QString() : res.cancelled ? tr("cancelled by the user") : res.error;
    rep.frames = res.frames;
    rep.fields = res.fields;
    rep.blackFrames = res.blackFrames;
    rep.droppedFrames = res.droppedFrames;
    rep.framesWithDropouts = res.framesWithDropouts;
    rep.dropouts = res.dropouts;
    rep.audioFrames = res.audioFrames;
    const QFileInfo out(m_s.outputPath);
    rep.outputBytes = out.exists() ? out.size() : -1;
    if (rep.outputBytes < 0) {
        rep.sha256Note = tr("no output file");
    } else if (!res.ok) {
        rep.sha256Note = res.cancelled ? tr("skipped: export cancelled") : tr("skipped: export failed");
    } else {
        emit message(tr("Computing the SHA-256 of the output…"));
        QString err;
        rep.sha256 = sha256OfFile(m_s.outputPath, [this] { return m_cancelled.load(); }, &err);
        if (rep.sha256.isEmpty())
            rep.sha256Note = m_cancelled ? tr("skipped: cancelled while hashing") : tr("failed: %1").arg(err);
    }
    rep.finished = QDateTime::currentDateTime();
    rep.wallSeconds = started.msecsTo(rep.finished) / 1000.0;
    QString err;
    if (rep.write(&err)) {
        res.reportPath = ExportReport::jsonPath(m_s.outputPath);
        emit message(tr("Report written: %1").arg(res.reportPath));
    } else {
        emit message(tr("Cannot write the export report: %1").arg(err));
    }
}

ExportResult ExportJob::runExport(LowSpaceGuard &guard)
{
    ExportResult res;
    QElapsedTimer clock;
    clock.start();
    auto cancelled = [this] { return m_cancelled.load(); };
    const VideoParams vp = m_spec->videoParams();
    const quint64 total = m_source->lengthSamples();
    const quint64 inS = m_s.inSample;
    const quint64 outS = m_s.outSample ? m_s.outSample : total;
    const double range = double(outS > inS ? outS - inS : 1);

    // --- stages ---
    StagePool stages;
    const int workers = std::max(1, m_s.chromaThreads);
    QString err;
    if (!m_s.luma4fsc && !stages.init(workers, vp, m_s.chroma, &err)) {
        res.error = tr("Chroma decoder: %1").arg(err);
        return res;
    }
    std::unique_ptr<DropoutCorrector> corrector;
    if (!m_s.luma4fsc && m_s.corrector != QLatin1String("none")) {
        corrector = DropoutCorrector::create(m_s.corrector, m_s.dropout);
        if (!corrector) {
            res.error = tr("Unknown dropout corrector %1").arg(m_s.corrector);
            return res;
        }
    }
    const int behind = m_s.luma4fsc ? 0 : stages.any()->getLookBehind();
    const int ahead = m_s.luma4fsc ? 0 : stages.any()->getLookAhead();
    // SECAM keeps carrier calibration across a decodeFrames call; the CLI
    // decodes in batches of up to 16 frames per thread.
    const int batchFrames = 16;

    // --- output ---
    std::unique_ptr<FfmpegSink> sink;
    std::unique_ptr<QFile> debugY4m;
    QVector<std::shared_ptr<QFile>> debugPcm;
    const int nAudio = m_s.audio.size();
    if (!m_s.debugY4mPath.isEmpty()) {
        debugY4m = std::make_unique<QFile>(m_s.debugY4mPath);
        if (!debugY4m->open(QIODevice::WriteOnly)) {
            res.error = debugY4m->errorString();
            return res;
        }
        for (int i = 0; i < nAudio; ++i) {
            auto f = std::make_shared<QFile>(m_s.debugPcmPaths.value(i));
            if (!f->open(QIODevice::WriteOnly)) {
                res.error = f->errorString();
                return res;
            }
            debugPcm << f;
        }
    } else {
        sink = std::make_unique<FfmpegSink>();
        if (!sink->start(m_s.ffmpeg, m_s.ffmpegArgs, nAudio, &err)) {
            res.error = err;
            return res;
        }
        res.commandLine = sink->commandLine();
    }
    auto writeVideo = [&](const QByteArray &b) {
        if (debugY4m)
            return debugY4m->write(b) == b.size();
        return sink->writeVideo(b);
    };
    auto writeAudio = [&](int i, const QByteArray &b) {
        if (debugY4m)
            return debugPcm[i]->write(b) == b.size();
        return sink->writeAudio(i, b);
    };

    // y4m stream header
    QByteArray header;
    if (m_s.luma4fsc) {
        const bool ntsc = vp.is525;
        // A0:0 (unknown) like tbc-video-export's rawvideo input of the TBC;
        // the woven frame equals its `il=l=i:c=i` output.
        header = QStringLiteral("YUV4MPEG2 W%1 H%2 F%3 It A%4 Cmono16 XYSCSS=MONO16\n")
                     .arg(vp.fieldWidth)
                     .arg(vp.fieldHeight * 2)
                     .arg(ntsc ? QStringLiteral("30000:1001") : QStringLiteral("25:1"))
                     .arg(QStringLiteral("0:0"))
                     .toLatin1();
    } else {
        header = stages.any()->y4mStreamHeader();
    }
    if (!writeVideo(header)) {
        res.error = tr("ffmpeg stopped accepting video");
        res.ffmpegLog = sink ? sink->log() : QString();
        return res;
    }

    // --- audio renderers (one per track, output index from the first frame) ---
    std::vector<std::unique_ptr<FieldAudioRenderer>> renderers;
    std::vector<AlignMap> maps;
    for (const ExportAudioTrack &t : m_s.audio) {
        renderers.push_back(std::make_unique<FieldAudioRenderer>(t.source, 0 /* SRC_SINC_BEST_QUALITY */));
        AlignParams ap;
        ap.rfRate = vp.rfSampleRate;
        ap.fieldRate = vp.fieldRate;
        ap.outRate = m_s.audioRate;
        ap.nominalRfPerField = vp.rfSamplesPerField;
        ap.offsetSeconds = t.offsetSeconds;
        maps.emplace_back(ap, t.source->sampleRate());
    }
    qint64 outFieldIndex = 0;

    // --- side outputs ---
    std::unique_ptr<QFile> tbcLuma, tbcChroma;
    QVector<QByteArray> fieldJson;
    if (m_s.writeTbcSideOutputs) {
        const QString base = QFileInfo(m_s.outputPath).path() + QLatin1Char('/') + QFileInfo(m_s.outputPath).completeBaseName();
        tbcLuma = std::make_unique<QFile>(base + QStringLiteral(".tbc"));
        bool opened = tbcLuma->open(QIODevice::WriteOnly);
        if (opened && vp.hasChroma) {
            tbcChroma = std::make_unique<QFile>(base + QStringLiteral("_chroma.tbc"));
            opened = tbcChroma->open(QIODevice::WriteOnly);
        }
        if (!opened) {
            const QFile &bad = (tbcChroma && !tbcChroma->isOpen()) ? *tbcChroma : *tbcLuma;
            res.error = tr("Cannot write %1: %2").arg(bad.fileName(), bad.errorString());
            res.ffmpegLog = sink ? sink->log() : QString();
            return res;
        }
    }

    // --- decode ---
    // Decode past `out` far enough to give the last batch its real look-ahead
    // frames, as tbc-chroma-decoder -l reads them from the rest of the TBC.
    // (Fields before `out` do not depend on where the decode stops.)
    quint64 decodeEnd = outS;
    if (m_s.outSample && ahead > 0) {
        const double perField = vp.rfSamplesPerField > 0 ? vp.rfSamplesPerField
                                                         : (vp.fieldRate > 0 ? vp.rfSampleRate / vp.fieldRate : 0);
        decodeEnd = std::min<quint64>(total ? total : std::numeric_limits<quint64>::max(), outS + quint64(perField * 2.0 * (ahead + 2)));
    }
    std::unique_ptr<td::ExportDecode> decode = td::ExportDecode::open(m_source, m_spec, inS, decodeEnd, m_s.decodeThreads, m_s.distance, &err);
    if (!decode) {
        res.error = tr("Decoder: %1").arg(err);
        if (sink)
            sink->kill();
        return res;
    }

    // Frames waiting to be dispatched, with context kept for look-behind.
    std::deque<ExportFrame> window;     // window[0] = oldest kept frame
    qint64 windowStartIndex = 0;        // export frame index of window[0]
    qint64 nextToDispatch = 0;          // export frame index
    std::deque<std::future<BatchResult>> inflight;
    std::deque<QVector<ExportFrame>> inflightFrames; // the frames each batch writes (for audio/side outputs)
    QVector<FieldPtr> pendingFields;    // fields not yet paired
    qint64 exportEnd = -1;              // export index of the first frame at/after `out` (context only)
    bool started = false;               // reached the first first-field at/after in
    bool haveRealFrame = false;         // a decoded frame was queued
    quint64 nextExpected = 0;           // RF position the next frame should start at
    const double spf = std::max(1000.0, vp.rfSamplesPerField);
    FieldAudioLocator locator(spf);     // audio locations of pendingFields
    quint64 lastAudioLoc = 0;           // audio location of the last written field
    bool eof = false;
    bool failed = false;

    auto writeBatch = [&](BatchResult r, const QVector<ExportFrame> &frames) -> bool {
        if (!r.error.isEmpty()) {
            res.error = r.error;
            return false;
        }
        for (int i = 0; i < frames.size(); ++i) {
            const ExportFrame &f = frames[i];
            if (res.frames == 0)
                res.firstFileLoc = f.begin();
            QVector<quint64> locs{f.loc0};
            if (f.black || f.second)
                locs << f.loc1;
            if (f.black)
                res.blackFrames++;
            for (int t = 0; t < nAudio; ++t) {
                // Next field location: from the following frame if known (gap
                // detection inside the map; unknown at the end of a batch,
                // where the map continues the previous field spacing).
                quint64 nextLoc = 0;
                if (i + 1 < frames.size())
                    nextLoc = frames[i + 1].begin();
                const auto spans = maps[size_t(t)].spans(locs, nextLoc, outFieldIndex, lastAudioLoc);
                QVector<float> pcm;
                for (const auto &s : spans)
                    renderers[size_t(t)]->render(s, pcm);
                if (t == 0)
                    res.audioFrames += pcm.size() / std::max(1, renderers[size_t(t)]->channels());
                if (!writeAudio(t, pcmBytes(pcm, m_s.audioBits))) {
                    res.error = tr("ffmpeg stopped accepting audio");
                    return false;
                }
            }
            // Video after its audio: the audio writers are asynchronous, and
            // ffmpeg may need this frame's audio before it reads more video.
            if (!writeVideo(r.y4mFrames[i])) {
                res.error = tr("ffmpeg stopped accepting video");
                return false;
            }
            outFieldIndex += locs.size();
            lastAudioLoc = locs.last();
            bool anyDropout = false;
            for (const FieldPtr &fp : {f.first, f.second}) {
                if (!fp)
                    continue;
                res.dropouts += fp->dropouts.size();
                anyDropout |= !fp->dropouts.isEmpty();
                res.fields++;
                res.lastFileLoc = fp->fileLoc;
                if (tbcLuma) {
                    tbcLuma->write(reinterpret_cast<const char *>(fp->luma.constData()), fp->luma.size() * 2);
                    if (tbcChroma)
                        tbcChroma->write(reinterpret_cast<const char *>(fp->chroma.constData()), fp->chroma.size() * 2);
                    fieldJson << fp->infoJson;
                }
            }
            res.framesWithDropouts += anyDropout ? 1 : 0;
            res.frames++;
        }
        return true;
    };

    auto dispatch = [&](bool flush) -> bool {
        // Dispatch batches whose look-ahead is available (or all at EOF).
        for (;;) {
            const qint64 available = windowStartIndex + qint64(window.size());
            const qint64 exportLimit = exportEnd >= 0 ? std::min(exportEnd, available) : available;
            qint64 n = std::min<qint64>(batchFrames, exportLimit - nextToDispatch);
            if (!flush)
                n = std::min<qint64>(n, available - ahead - nextToDispatch);
            if (n <= 0 || (!flush && n < batchFrames))
                return true;
            // Context frames: behind .. batch .. ahead (null beyond the export range).
            QVector<FieldPtr> fields;
            QVector<ExportFrame> batch;
            for (qint64 i = nextToDispatch - behind; i < nextToDispatch + n + ahead; ++i) {
                const qint64 w = i - windowStartIndex;
                ExportFrame f;
                if (i >= 0 && w >= 0 && w < qint64(window.size()))
                    f = window[size_t(w)];
                fields << f.first << f.second;
                if (i >= nextToDispatch && i < nextToDispatch + n)
                    batch << f;
            }
            const int start = behind * 2, end = start + int(n) * 2;
            DropoutCorrector *dc = corrector.get();
            const bool luma4fsc = m_s.luma4fsc;
            StagePool *pool = &stages;
            inflight.push_back(std::async(std::launch::async, [fields, start, end, dc, vp, luma4fsc, pool, batch]() mutable {
                BatchResult r;
                if (luma4fsc) {
                    for (const ExportFrame &f : batch)
                        r.y4mFrames << luma4fscFrame(f, vp);
                    return r;
                }
                if (dc) {
                    for (int i = 0; i + 1 < fields.size(); i += 2) {
                        if (!fields[i])
                            continue;
                        const auto fixed = dc->correctFrame(fields[i], fields[i + 1], vp);
                        fields[i] = fixed.first;
                        fields[i + 1] = fixed.second;
                    }
                }
                ChromaStage *stage = pool->acquire();
                QVector<ComponentFrame> out;
                QString e;
                if (!stage->decodeFrames(fields, start, end, out, &e)) {
                    pool->release(stage);
                    r.error = e.isEmpty() ? QStringLiteral("chroma decode failed") : e;
                    return r;
                }
                OutputFrame of;
                for (const ComponentFrame &cf : out) {
                    stage->convert(cf, of);
                    QByteArray b = ChromaStage::y4mFrameHeader();
                    b.append(reinterpret_cast<const char *>(of.constData()), of.size() * int(sizeof(of[0])));
                    r.y4mFrames << b;
                }
                pool->release(stage);
                return r;
            }));
            inflightFrames.push_back(batch);
            nextToDispatch += n;
            // Drop frames no future batch needs as look-behind.
            while (qint64(window.size()) > 0 && windowStartIndex < nextToDispatch - behind) {
                window.pop_front();
                ++windowStartIndex;
            }
            // Keep at most `workers` batches in flight; write completed ones in order.
            while (int(inflight.size()) >= workers) {
                BatchResult r = inflight.front().get();
                inflight.pop_front();
                QVector<ExportFrame> frames = inflightFrames.front();
                inflightFrames.pop_front();
                if (!writeBatch(std::move(r), frames))
                    return false;
            }
        }
    };

    auto pairAndQueue = [&](bool final) {
        // Pair fields into frames (as TbcMetaData does), keeping the last few
        // fields unpaired until more arrive so a pair is never split.
        if (pendingFields.isEmpty())
            return;
        const auto pairs = TbcAdapter::pairFields(pendingFields, m_s.chroma.reverse);
        int consumed = 0;
        for (const auto &p : pairs) {
            const int last = std::max(p.first, p.second);
            if (!final && (last >= pendingFields.size() - 3 || last >= locator.resolved()))
                break;
            ExportFrame f;
            f.first = p.first >= 0 && p.first < pendingFields.size() ? pendingFields[p.first] : nullptr;
            f.second = p.second >= 0 && p.second < pendingFields.size() ? pendingFields[p.second] : nullptr;
            if (!f.first || !f.second) {
                if (started && (f.first || f.second))
                    res.droppedFrames++;
                consumed = std::max(consumed, last + 1);
                continue; // incomplete frame: dropped
            }
            // Out-point: the last complete frame that starts before `out`;
            // up to `ahead` following frames are kept as look-ahead context.
            if (m_s.outSample && f.first->fileLoc >= outS) {
                if (exportEnd < 0)
                    exportEnd = windowStartIndex + qint64(window.size());
                if (windowStartIndex + qint64(window.size()) - exportEnd >= ahead) {
                    eof = true;
                    consumed = pendingFields.size();
                    break;
                }
            }
            if (!haveRealFrame && !m_s.luma4fsc) {
                // Black frames are the chroma stage's blank frames, which take
                // their metadata from a real frame.
                stages.setBlankTemplate(f.first, f.second);
            }
            f.loc0 = locator.at(p.first);
            f.loc1 = locator.at(p.second);
            if (m_s.fillNoSignal) {
                // A stretch of a frame and a half or more without fields (no
                // signal: before the decoder first locked, or a gap) becomes
                // black frames at nominal spacing, so the export keeps its
                // length and the sidecar audio stays continuous.
                const double frameLen = 2.0 * spf;
                const quint64 from = haveRealFrame ? nextExpected : inS;
                const quint64 to = f.loc0;
                if (to > from && double(to - from) >= 1.5 * frameLen) {
                    const qint64 n = qint64(std::floor(double(to - from) / frameLen));
                    for (qint64 k = 0; k < n; ++k) {
                        ExportFrame b;
                        b.black = true;
                        b.loc0 = from + quint64(double(k) * frameLen);
                        b.loc1 = b.loc0 + quint64(spf);
                        if (m_s.outSample && b.loc0 >= outS)
                            break;
                        window.push_back(b);
                    }
                }
            }
            haveRealFrame = true;
            nextExpected = f.loc1 + quint64(std::llround(locator.spacing()));
            window.push_back(f);
            consumed = std::max(consumed, last + 1);
        }
        consumed = std::min(consumed, int(pendingFields.size()));
        pendingFields.remove(0, consumed);
        locator.drop(consumed);
    };

    double lastEmit = 0;
    while (!eof && !failed) {
        // Low disk space: blocks here (nothing more goes to ffmpeg) until
        // space is back or the export is cancelled.
        if (m_cancelled || !guard.poll(cancelled)) {
            res.cancelled = true;
            break;
        }
        td::DecodeChunk chunk = decode->next(8, m_cancel.get());
        if (chunk.error) {
            res.error = tr("Decoder: %1").arg(chunk.errorText);
            failed = true;
            break;
        }
        for (const FieldPtr &f : chunk.fields) {
            if (!started) {
                // In-point: start at the first first-field at or after `in`.
                if (f->fileLoc < inS || !f->isFirstField)
                    continue;
                started = true;
            }
            pendingFields << f;
            locator.push(f->fileLoc, f->isDuplicateField);
        }
        if (chunk.eof) {
            eof = true;
            locator.finish();
        }
        pairAndQueue(eof);
        if (!dispatch(false)) {
            failed = true;
            break;
        }
        const double t = clock.elapsed() / 1000.0;
        if (t - lastEmit > 0.25) {
            lastEmit = t;
            const double frac = std::clamp((double(chunk.position) - double(inS)) / range, 0.0, 1.0);
            emit progress(frac, res.frames, res.frames / std::max(1e-3, t - guard.pausedSeconds()));
        }
    }
    if (!failed && !res.cancelled) {
        if (!dispatch(true))
            failed = true;
        while (!failed && !inflight.empty()) {
            if (!guard.poll(cancelled)) {
                res.cancelled = true;
                break;
            }
            BatchResult r = inflight.front().get();
            inflight.pop_front();
            QVector<ExportFrame> frames = inflightFrames.front();
            inflightFrames.pop_front();
            if (!writeBatch(std::move(r), frames))
                failed = true;
        }
    }
    for (auto &f : inflight) // drain on error/cancel
        f.wait();

    if (res.cancelled || failed) {
        if (sink) {
            sink->kill();
            res.ffmpegLog = sink->log();
        }
        res.seconds = clock.elapsed() / 1000.0;
        return res;
    }

    if (tbcLuma) {
        tbcLuma->close();
        if (tbcChroma)
            tbcChroma->close();
        QFile json(QFileInfo(*tbcLuma).filePath() + QStringLiteral(".json"));
        if (json.open(QIODevice::WriteOnly))
            json.write(m_spec->tbcJson(fieldJson));
    }
    if (debugY4m) {
        debugY4m->close();
        for (auto &f : debugPcm)
            f->close();
        res.ok = true;
    } else {
        emit message(tr("Finishing ffmpeg…"));
        const int code = sink->finish();
        res.ffmpegLog = sink->log();
        res.ok = code == 0;
        if (!res.ok)
            res.error = tr("ffmpeg exited with code %1").arg(code);
    }
    res.seconds = clock.elapsed() / 1000.0;
    emit progress(1.0, res.frames, res.frames / std::max(1e-3, res.seconds - guard.pausedSeconds()));
    return res;
}
