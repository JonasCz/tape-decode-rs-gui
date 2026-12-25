// PreviewEngine behaviour on a real decode: read-ahead across segment
// helpers, latest-wins settings changes (superseded renders are abandoned),
// non-blocking spec / thread-count changes and the luma-only decode.
// Needs an RF capture: $TDGUI_SYNTH_SAMPLE = the synthetic PAL VHS capture
// (u8, 20 MHz, profile PAL_VHS; see the samples' generator). Skipped without.
#include <QTest>

#include <QDir>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QFileInfo>
#include <QThread>

#include <atomic>
#include <cmath>
#include <mutex>

#include "engine/chromarenderer.h"
#include "engine/playback.h"
#include "engine/previewengine.h"
#include "engine/tdcore.h"

namespace {

// Raw rendering that takes ~kRenderMs, gives up early when superseded and
// stamps the settings version into the first pixel.
class SlowRenderer : public FrameRenderer
{
public:
    static constexpr int kRenderMs = 150;
    QString name() const override { return QStringLiteral("slow"); }
    QImage render(const QVector<FramePtr> &window, int target, const VideoParams &params,
                  const RenderSettings &settings) override
    {
        started.fetchAndAddRelaxed(1);
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < kRenderMs) {
            if (settings.superseded()) {
                abandoned.fetchAndAddRelaxed(1);
                return {};
            }
            QThread::msleep(2);
        }
        if (settings.superseded())
            completedOutdated.fetchAndAddRelaxed(1);
        QImage img = m_raw.render(window, target, params, settings);
        if (!img.isNull())
            img.setPixel(0, 0, qRgb(settings.version & 255, 0, 0));
        return img;
    }
    QAtomicInt started, abandoned, completedOutdated;

private:
    RawRenderer m_raw;
};

int stampedVersion(const QImage &img)
{
    return img.isNull() ? -1 : qRed(img.pixel(0, 0));
}

} // namespace

class TestPreviewEngine : public QObject
{
    Q_OBJECT
    td::SourcePtr m_source;
    td::SpecPtr m_spec;
    quint64 m_mid = 0;

    std::unique_ptr<PreviewEngine> openEngine(int threads)
    {
        auto e = std::make_unique<PreviewEngine>();
        e->setDecodeThreads(threads);
        e->setInput(m_source, m_spec);
        e->seek(m_mid);
        return e;
    }

private slots:
    void initTestCase()
    {
        const QString path = qEnvironmentVariable("TDGUI_SYNTH_SAMPLE");
        if (path.isEmpty() || !QFileInfo::exists(path))
            QSKIP("needs $TDGUI_SYNTH_SAMPLE (synthetic PAL VHS capture, u8 20 MHz)");
        QString err;
        const bool flac = path.endsWith(QLatin1String(".flac"), Qt::CaseInsensitive);
        m_source = td::Source::open(path, flac ? td::InputFormat::Flac : td::InputFormat::U8, flac ? 40e6 : 20e6, &err);
        QVERIFY2(m_source, qPrintable(err));
        m_spec = td::Spec::create(m_source, QStringLiteral("PAL_VHS"), "{}", &err);
        QVERIFY2(m_spec, qPrintable(err));
        QVERIFY(m_spec->videoParams().hasChroma);
        m_mid = m_source->lengthSamples() / 2;
    }

    void comparisonSnapshot()
    {
        auto e = openEngine(2);
        QVERIFY(e->waitForFrame(30000));
        const auto picture = e->currentPicture();
        auto cancel = std::make_shared<td::Cancel>();
        auto job = e->comparisonJob(m_spec, picture.frame->begin, cancel);
        auto reference = job();
        QVERIFY(reference.frame && !reference.pending);
        QCOMPARE(reference.image.size(), picture.image.size());
        QCOMPARE(reference.frame->first->isFirstField, picture.frame->first->isFirstField);
        QVERIFY(std::abs(qint64(reference.frame->begin) - qint64(picture.frame->begin))
                < m_spec->videoParams().rfSamplesPerField / 4);
        QCOMPARE(e->wantedSample(), m_mid);
        auto refined = std::make_shared<Frame>(*picture.frame);
        ++refined->end;
        QVERIFY(samePictures(refined, picture.frame));
        QVERIFY(!samePictures(reference.frame, picture.frame));
        e.reset();
        cancel->trigger();
        QVERIFY(!job().frame);
    }

    void comparison3D()
    {
        ChromaOptions opts;
        opts.decoder = QStringLiteral("transform3d");
        auto renderer = std::make_shared<ChromaRenderer>(opts, "none", DropoutCorrectorOptions{});
        PreviewEngine main;
        main.setDecodeThreads(2);
        main.setRenderer(renderer);
        main.setInput(m_source, m_spec);
        main.seek(m_mid);
        QVERIFY(main.waitForFrame(30000)); // configures the renderer for this capture
        QVERIFY2(renderer->lastError().isEmpty(), qPrintable(renderer->lastError()));
        const auto required = qMakePair(renderer->lookBehindFrames(), renderer->lookAheadFrames());
        QVERIFY(required.first > 0 && required.second > 0);

        PreviewEngine preview;
        main.suspendForTuning(preview);
        QVERIFY(preview.waitForFrame(30000));
        const auto begin = preview.currentFrame()->begin;
        QVERIFY(std::abs(qint64(main.currentFrame()->begin) - qint64(begin))
                <= m_spec->videoParams().rfSamplesPerField / 4);
        // Repeat the displayed frame as a filter edit would.
        preview.setSpec(m_spec);
        QVERIFY(preview.waitForFrame(30000));
        const auto tuned = preview.currentPicture();
        QCOMPARE(tuned.neighbours, required);
        const auto original = preview.comparisonJob(m_spec, begin, std::make_shared<td::Cancel>())();
        QVERIFY(original.frame && !original.pending && !original.image.isNull());
        QCOMPARE(original.neighbours, required);
        QCOMPARE(original.frame->begin, tuned.frame->begin);
        QCOMPARE(original.image, tuned.image);
        QVERIFY2(renderer->lastError().isEmpty(), qPrintable(renderer->lastError()));

        // The last frame has no future neighbours. Both paths must finish.
        preview.seek(m_source->lengthSamples() - 1);
        QVERIFY(preview.waitForFrame(30000));
        const auto last = preview.currentPicture();
        QCOMPARE(last.neighbours.second, 0);
        const auto tail = preview.comparisonJob(m_spec, last.frame->begin, std::make_shared<td::Cancel>())();
        QVERIFY(tail.frame && !tail.pending && !tail.image.isNull());
        QCOMPARE(tail.neighbours, last.neighbours);
        QVERIFY(std::abs(qint64(last.frame->begin) - qint64(tail.frame->begin))
                <= m_spec->videoParams().rfSamplesPerField / 4);
    }

    // Regression: from the middle of the file, the read-ahead stopped at the
    // frames of another decoder (it paired the fields one
    // field later) and playback stalled after a few frames.
    void readAheadGoesOn()
    {
        auto e = openEngine(3);
        QVERIFY(e->waitForFrame(30000));
        int advanced = 0;
        QElapsedTimer t;
        t.start();
        while (advanced < 40 && t.elapsed() < 60000) {
            if (e->advanceIfReady())
                ++advanced;
            else
                QThread::msleep(5);
        }
        QCOMPARE(advanced, 40);
    }

    // One buffer for paused and playing: the read-ahead follows the buffer
    // seconds, the frames decoded while paused are the playback buffer (Play
    // starts at once once they are ready), and stopping keeps them.
    void pausedBufferIsPlaybackBuffer()
    {
        auto e = openEngine(3);
        const double R = m_spec->videoParams().fieldRate / 2;
        e->setBufferSeconds(0);
        QCOMPARE(e->readAheadFrames(), 10); // the slack only
        e->setBufferSeconds(2);
        QCOMPARE(e->readAheadFrames(), int(std::ceil(2 * R)) + 10); // at least 2 s for stepping
        QVERIFY(e->waitForFrame(30000));
        // Paused: the buffer fills in the background, up to what Play needs at
        // any speed (the full 2 s: never more than that is needed).
        const int full = int(std::ceil(2 * R));
        QTRY_VERIFY_WITH_TIMEOUT(e->framesBufferedAhead() >= full, 60000);
        QVERIFY(e->readAheadFrames() >= full);
        const quint64 shown = e->currentFrame()->begin;
        PlaybackController pc(e.get(), nullptr);
        pc.setBufferSeconds(2);
        QCOMPARE(e->bufferSeconds(), 2.0);
        QCOMPARE(e->readAheadFrames(), full + 10); // Play does not change the read-ahead
        pc.play();
        // Full already: playing at the first tick, from the frames decoded while paused.
        QTRY_VERIFY_WITH_TIMEOUT(pc.state() == PlaybackController::State::Playing, 500);
        QTRY_VERIFY_WITH_TIMEOUT(e->currentFrame()->begin > shown, 2000);
        pc.stop();
        // Stopping drops nothing: the buffer is there for the next Play.
        QVERIFY(e->framesBufferedAhead() > 0);
        QVERIFY(e->readAheadFrames() >= full);
    }

    // Regression: a seek back into frames still cached while the decoders
    // worked elsewhere restarted nothing (it checked the frames buffered after
    // the old position, not after the seek target): playing from there ran
    // dry at the end of the cached stretch and stalled for good. Also: a seek
    // pending blocks advancing (advancing from the old frame overrode it).
    void seekBackIntoCacheKeepsDecoding()
    {
        for (int threads : {1, 3}) {
            auto e = openEngine(threads);
            QVERIFY(e->waitForFrame(30000));
            const quint64 a = e->currentFrame()->begin;
            QThread::msleep(1500); // read-ahead after `a` fills
            const double spf = m_spec->videoParams().rfSamplesPerField;
            e->seek(a + quint64(150 * spf)); // 3 s on: decoding moves there
            QVERIFY(!e->advanceIfReady());   // the seek is not shown yet: no advancing
            QVERIFY(e->waitForFrame(30000));
            QThread::msleep(300);
            e->seek(a); // cached
            QVERIFY(e->waitForFrame(30000));
            QCOMPARE(e->currentFrame()->begin, a);
            int advanced = 0;
            QElapsedTimer t;
            t.start();
            while (advanced < 65 && t.elapsed() < 60000) { // past the cached stretch
                if (e->advanceIfReady())
                    ++advanced;
                else
                    QThread::msleep(5);
            }
            QCOMPARE(advanced, 65);
        }
    }

    // Rapid settings changes: renders of outdated versions are abandoned and
    // the newest version's frame is shown about one render after the last change.
    void latestSettingsWin()
    {
        auto e = openEngine(2);
        auto r = std::make_shared<SlowRenderer>();
        e->setRenderer(r);
        QVERIFY(e->waitForFrame(30000));
        QThread::msleep(500); // render threads busy rendering ahead
        RenderSettings s = e->renderSettings();
        for (int i = 0; i < 12; ++i) {
            e->setRenderSettings(s);
            QThread::msleep(20);
        }
        const int last = e->renderSettings().version;
        QElapsedTimer t;
        t.start();
        QVERIFY(e->waitForFrame(10000));
        const qint64 latency = t.elapsed();
        qInfo("newest settings shown %lld ms after the last change; renders started %d, abandoned %d",
              latency, r->started.loadRelaxed(), r->abandoned.loadRelaxed());
        QCOMPARE(stampedVersion(e->currentImage()), last & 255);
        QVERIFY(r->abandoned.loadRelaxed() > 0);
        QCOMPARE(r->completedOutdated.loadRelaxed(), 0);
        QVERIFY2(latency < 4 * SlowRenderer::kRenderMs, qPrintable(QString::number(latency)));
    }

    // setSpec() and setDecodeThreads() return without waiting for the decode
    // threads; the new spec's frame follows.
    void specAndThreadsDoNotBlock()
    {
        auto e = openEngine(3);
        QVERIFY(e->waitForFrame(30000));
        QString err;
        td::SpecPtr spec2 = td::Spec::create(m_source, QStringLiteral("PAL_VHS"), R"({"sharpness":30})", &err);
        QVERIFY2(spec2, qPrintable(err));
        qint64 worst = 0;
        for (int i = 0; i < 6; ++i) {
            QElapsedTimer t;
            t.start();
            e->setSpec(i % 2 ? m_spec : spec2);
            e->setDecodeThreads(1 + i % 4);
            worst = std::max(worst, t.elapsed());
            QThread::msleep(30);
        }
        qInfo("setSpec + setDecodeThreads: worst %lld ms", worst);
        QVERIFY2(worst < 50, qPrintable(QString::number(worst)));
        QVERIFY(e->waitForFrame(30000));
        QCOMPARE(e->spec(), m_spec); // the last one set
        QVERIFY(e->currentFrame()->begin + quint64(4 * m_spec->videoParams().rfSamplesPerField) >= m_mid);
    }

    // Regression: paused, a decoder setting change (re-decode from a decoder
    // started a little before the shown frame) showed the previous frame
    // (its estimated end reached past the shown frame's start) until a
    // later re-delivery showed the right one again. Every frame shown while
    // re-decoding, also over several changes in a row, must be the same
    // frame; the pending one keeps showing the old picture of it.
    void decoderChangeKeepsFrame()
    {
        QString err;
        td::SpecPtr spec2 = td::Spec::create(m_source, QStringLiteral("PAL_VHS"), R"({"sharpness":30})", &err);
        QVERIFY2(spec2, qPrintable(err));
        const double spf = m_spec->videoParams().rfSamplesPerField;
        const quint64 tol = quint64(spf / 4);
        auto near = [tol](quint64 a, quint64 b) { return (a > b ? a - b : b - a) <= tol; };
        for (int threads : {1, 3}) {
            for (int round = 0; round < 6; ++round) {
                // Different positions: where the fast pass's decoder locks on varies.
                auto e = std::make_unique<PreviewEngine>();
                e->setDecodeThreads(threads);
                e->setInput(m_source, m_spec);
                e->seek(m_mid + quint64(round * 7.3 * spf));
                QVERIFY(e->waitForFrame(30000));
                QThread::msleep(300);
                QCoreApplication::processEvents();
                const quint64 shown = e->currentFrame()->begin;
                std::vector<quint64> delivered;
                auto conn = connect(e.get(), &PreviewEngine::frameChanged,
                                    [&delivered](const FramePtr &f, const QImage &) { delivered.push_back(f->begin); });
                std::vector<quint64> current;
                const int changes = round % 2 ? 3 : 1; // several restarts in a row
                for (int i = 0; i < changes; ++i) {
                    e->setSpec(i % 2 ? m_spec : spec2);
                    for (int k = 0; k < 4; ++k) {
                        current.push_back(e->currentFrame()->begin);
                        QThread::msleep(10);
                    }
                }
                QElapsedTimer t;
                t.start();
                while (t.elapsed() < 3000) { // through the converge pass
                    QCoreApplication::processEvents();
                    if (FramePtr f = e->currentFrame())
                        current.push_back(f->begin);
                    QThread::msleep(5);
                }
                QVERIFY(e->waitForFrame(30000));
                QCoreApplication::processEvents();
                disconnect(conn);
                QVERIFY(!delivered.empty());
                for (quint64 b : delivered)
                    QVERIFY2(near(b, shown), qPrintable(QStringLiteral("threads %1 round %2: delivered %3, shown before %4")
                                                            .arg(threads).arg(round).arg(b).arg(shown)));
                for (quint64 b : current)
                    QVERIFY2(near(b, shown), qPrintable(QStringLiteral("threads %1 round %2: current %3, shown before %4")
                                                            .arg(threads).arg(round).arg(b).arg(shown)));
            }
        }
    }

    // Luma-only view: decoded without chroma; back to colour: frames with chroma again.
    void lumaOnlyDecode()
    {
        auto e = openEngine(1);
        QVERIFY(e->waitForFrame(30000));
        QVERIFY(!e->decodingLumaOnly());
        QVERIFY(!e->currentFrame()->first->chroma.isEmpty());
        RenderSettings s = e->renderSettings();
        s.source = RenderSettings::Source::LumaOnly;
        e->setRenderSettings(s);
        QVERIFY(e->decodingLumaOnly());
        QTRY_VERIFY_WITH_TIMEOUT(e->waitForFrame(0) && e->currentFrame()->first->chroma.isEmpty(), 30000);
        s.source = RenderSettings::Source::Decoded;
        e->setRenderSettings(s);
        QVERIFY(!e->decodingLumaOnly());
        QTRY_VERIFY_WITH_TIMEOUT(e->waitForFrame(0), 30000);
        QVERIFY(!e->currentFrame()->first->chroma.isEmpty());
        // A luma-only renderer setting (black and white) also skips chroma.
        ChromaOptions bw;
        bw.blackAndWhite = true;
        e->setRenderer(std::make_shared<ChromaRenderer>(bw, QStringLiteral("none"), DropoutCorrectorOptions{}));
        QVERIFY(e->decodingLumaOnly());
    }

    void tuningKeepsOnlyShortHistory()
    {
        auto main = openEngine(3);
        QVERIFY(main->waitForFrame(30000));
        const auto original = main->currentFrame();
        const auto config = main->cacheConfig();
        {
            PreviewEngine preview;
            main->suspendForTuning(preview);
            QCOMPARE(preview.cacheConfig().ramLimitBytes, qint64(0));
            QVERIFY(preview.diskCacheDirectory().isEmpty());
            QVERIFY(preview.waitForFrame(30000));
            const auto first = preview.currentFrame();
            int advanced = 0;
            QElapsedTimer timer;
            timer.start();
            while (advanced < 60 && timer.elapsed() < 60000) {
                if (preview.advanceIfReady())
                    ++advanced;
                else
                    QThread::msleep(2);
            }
            QCOMPARE(advanced, 60);
            // The first frame should be evicted well before the usual 160-frame floor.
            preview.seek(first->begin);
            QVERIFY(preview.waitForFrame(30000));
            QVERIFY(preview.currentFrame()->runId != first->runId);
        }
        main->resumeAfterTuning();
        // The last field read before suspension may refine the estimated
        // end. The playhead and the two decoded fields must stay unchanged.
        QCOMPARE(main->currentFrame()->begin, original->begin);
        QVERIFY(samePictures(main->currentFrame(), original));
        QCOMPARE(main->cacheConfig().ramLimitBytes, config.ramLimitBytes);
    }

    // Disk frame cache: frames played past leave memory for the disk store and
    // are read back (same decode run, not decoded again) when seeking back.
    void diskCacheRestoresFrames()
    {
        QTemporaryDir base;
        auto e = std::make_unique<PreviewEngine>();
        PreviewEngine::CacheConfig c;
        c.disk = true;
        c.diskDir = base.path();
        e->setCacheConfig(c);
        QVERIFY(!e->diskCacheDirectory().isEmpty());
        const QString dir = e->diskCacheDirectory();
        e->setDecodeThreads(3);
        e->setBufferSeconds(2); // a working set well below the 200 frames played
        e->setInput(m_source, m_spec);
        e->seek(0);
        QVERIFY(e->waitForFrame(30000));
        const FramePtr a = e->currentFrame();
        // Play past the in-memory working set (at least 160 frames).
        int advanced = 0;
        QElapsedTimer t;
        t.start();
        while (advanced < 200 && t.elapsed() < 120000) {
            if (e->advanceIfReady())
                ++advanced;
            else
                QThread::msleep(2);
        }
        QCOMPARE(advanced, 200);
        QTRY_VERIFY_WITH_TIMEOUT(e->diskCacheBytes() > 0, 10000);
        t.restart();
        e->seek(a->begin);
        QVERIFY(e->waitForFrame(30000));
        qInfo("seek back to a disk-cached frame: %lld ms, disk cache %lld MB", t.elapsed(), e->diskCacheBytes() >> 20);
        QCOMPARE(e->currentFrame()->begin, a->begin);
        QCOMPARE(e->currentFrame()->runId, a->runId); // read back, not decoded again
        QCOMPARE(e->currentFrame()->first->luma, a->first->luma);
        advanced = 0;
        t.restart();
        while (advanced < 40 && t.elapsed() < 60000) {
            if (e->advanceIfReady())
                ++advanced;
            else
                QThread::msleep(2);
        }
        QCOMPARE(advanced, 40);
        // Another decoder spec: the stored frames are dropped.
        e->setSpec(m_spec);
        QTRY_COMPARE_WITH_TIMEOUT(e->diskCacheBytes(), qint64(0), 5000);
        // Back to RAM: the session directory is deleted.
        c.disk = false;
        e->setCacheConfig(c);
        QVERIFY(e->diskCacheDirectory().isEmpty());
        // (a restore still in progress holds it for a moment).
        QTRY_VERIFY_WITH_TIMEOUT(!QDir(dir).exists(), 5000);
    }

    // Seek / buffer-fill / play-start timings on a real capture, for tuning the
    // preview on a given disk (skipped unless TDGUI_MEASURE_SEEKS=1).
    // TDGUI_MEASURE_THREADS (default 6), TDGUI_MEASURE_OFFSET (percent added
    // to the seek places: fresh, uncached places per run). Use a .flac
    // $TDGUI_SYNTH_SAMPLE (opened as 40 MHz FLAC) for a real capture.
    void measureSeeks()
    {
        if (!qEnvironmentVariableIsSet("TDGUI_MEASURE_SEEKS"))
            QSKIP("measurement only: set TDGUI_MEASURE_SEEKS=1");
        const int threads = qEnvironmentVariableIsSet("TDGUI_MEASURE_THREADS") ? qEnvironmentVariableIntValue("TDGUI_MEASURE_THREADS") : 6;
        const quint64 len = m_source->lengthSamples();
        const int off = qEnvironmentVariableIntValue("TDGUI_MEASURE_OFFSET"); // percent: fresh (uncached) places per run
        for (double buf : {2.0, 15.0}) {
            auto e = std::make_unique<PreviewEngine>();
            e->setDecodeThreads(threads);
            e->setBufferSeconds(buf);
            e->setInput(m_source, m_spec);
            QElapsedTimer t;
            for (int pct : {10, 30, 50, 70}) {
                t.start();
                e->seek(len / 100 * (pct + off));
                const bool ok = e->waitForFrame(60000);
                qInfo("threads %d buf %g: seek %d%%: %lld ms%s", threads, buf, pct, t.elapsed(), ok ? "" : " (TIMEOUT)");
                QTest::qWait(1000);
            }
            t.start();
            e->seek(len / 100 * (5 + off));
            const bool ok = e->waitForFrame(60000);
            qInfo("threads %d buf %g: seek 5%%: %lld ms%s", threads, buf, t.elapsed(), ok ? "" : " (TIMEOUT)");
            for (int s = 2; s <= 30; s += 2) {
                QTest::qWait(2000);
                qInfo("  t=%2d s: ahead %d / readAhead %d, ready %.1f fps", s, e->framesBufferedAhead(), e->readAheadFrames(),
                      e->readyFramesPerSecond());
            }
            PlaybackController pc(e.get(), nullptr);
            pc.setBufferSeconds(buf);
            t.start();
            pc.play();
            QTRY_VERIFY_WITH_TIMEOUT(pc.state() == PlaybackController::State::Playing, 120000);
            qInfo("threads %d buf %g: play start %lld ms", threads, buf, t.elapsed());
            pc.stop();
        }
    }
};

QTEST_GUILESS_MAIN(TestPreviewEngine)
#include "test_previewengine.moc"
