// PreviewEngine behaviour on a real decode: read-ahead across segment
// helpers, latest-wins settings changes (superseded renders are abandoned),
// non-blocking spec / thread-count changes and the luma-only decode.
// Needs an RF capture: $TDGUI_SYNTH_SAMPLE = the synthetic PAL VHS capture
// (u8, 20 MHz, profile PAL_VHS; see the samples' generator). Skipped without.
#include <QTest>

#include <QElapsedTimer>
#include <QFileInfo>
#include <QThread>

#include <atomic>
#include <mutex>

#include "engine/chromarenderer.h"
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
        m_source = td::Source::open(path, td::InputFormat::U8, 20e6, &err);
        QVERIFY2(m_source, qPrintable(err));
        m_spec = td::Spec::create(m_source, QStringLiteral("PAL_VHS"), "{}", &err);
        QVERIFY2(m_spec, qPrintable(err));
        QVERIFY(m_spec->videoParams().hasChroma);
        m_mid = m_source->lengthSamples() / 2;
    }

    // Regression: from the middle of the file, the read-ahead stopped at the
    // first segment helper's frames (its fresh decoder paired the fields one
    // field later) and playback stalled after a few frames.
    void readAheadAcrossSegments()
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
};

QTEST_GUILESS_MAIN(TestPreviewEngine)
#include "test_previewengine.moc"
