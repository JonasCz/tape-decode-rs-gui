// ChromaStage tests: catalogue / configuration, and the golden test: our
// in-memory decode must equal tbc-chroma-decoder's file path, bit for bit,
// including tbc-video-export's Y/C merge (Y from the luma TBC decoded with the
// luma decoder, U/V from the chroma TBC).
#include "stages/chromastage.h"
#include "stages/tbcadapter.h"

#include "stagestestutil.h"

#include <QTemporaryDir>
#include <QtTest>

#include <cstring>
#include <thread>

namespace {

constexpr int kStartFrame = 1;  // tests the look-behind blank frames too
constexpr int kFrames = 24;     // two DecoderPool batches (16 + 8) with -t 1
constexpr int kBatch = 16;      // DecoderPool::DEFAULT_BATCH_SIZE

struct Case
{
    QString decoder;
    bool separate = true;
    ChromaOptions opts;
    QStringList commonArgs; // CLI options shared by both passes
};

} // namespace

Q_DECLARE_METATYPE(ChromaOptions)

class TestChromaStage : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void catalogue();
    void configureErrors();
    void pairFields();
    void golden_data();
    void golden();
    void displayAndPlanar();
    void concurrentStagesMatchSerial();

private:
    bool m_haveData = false;
    VideoParams m_vp;
    QVector<FieldPtr> m_fields;
    QVector<QPair<int, int>> m_frames;
};

void TestChromaStage::initTestCase()
{
    using namespace StagesTest;
    if (!haveTestData())
        return;
    QString err;
    QVERIFY2(readCapture(lumaTbc(), chromaTbc(), metadataJson(), m_vp, m_fields, &err), qPrintable(err));
    m_frames = TbcAdapter::pairFields(m_fields);
    QVERIFY(m_frames.size() >= kFrames);
    m_haveData = true;
}

void TestChromaStage::catalogue()
{
    auto names = [](const QVector<ChromaStage::DecoderInfo> &list) {
        QStringList n;
        for (const auto &d : list)
            n << d.name;
        return n;
    };
    QCOMPARE(names(ChromaStage::decodersForSystem(QStringLiteral("PAL"))),
             (QStringList { "pal2d", "transform2d", "transform3d", "mono" }));
    QCOMPARE(names(ChromaStage::decodersForSystem(QStringLiteral("PAL-M"))),
             (QStringList { "pal2d", "transform2d", "transform3d", "mono" }));
    QCOMPARE(names(ChromaStage::decodersForSystem(QStringLiteral("NTSC"))),
             (QStringList { "ntsc1d", "ntsc2d", "ntsc3d", "ntsc3dnoadapt", "nntsc3d", "mono" }));
    QCOMPARE(names(ChromaStage::decodersForSystem(QStringLiteral("MESECAM"))),
             (QStringList { "secam", "secam-predemod", "mono" }));
    for (const auto &d : ChromaStage::decodersForSystem(QStringLiteral("NTSC"))) {
        QCOMPARE(d.available, d.name != QLatin1String("nntsc3d"));
        if (d.name == QLatin1String("ntsc3d")) {
            QCOMPARE(d.lookBehindFrames, 1);
            QCOMPARE(d.lookAheadFrames, 1);
        }
    }
    QVERIFY(!ChromaStage::isDecoderAvailable(QStringLiteral("nntransform3d")));
    QCOMPARE(ChromaStage::defaultDecoder(QStringLiteral("PAL"), true), QStringLiteral("pal2d"));
    QCOMPARE(ChromaStage::defaultDecoder(QStringLiteral("PAL"), false), QStringLiteral("transform3d"));
    QCOMPARE(ChromaStage::defaultDecoder(QStringLiteral("NTSC"), true), QStringLiteral("ntsc2d"));
    QCOMPARE(ChromaStage::defaultDecoder(QStringLiteral("NTSC"), false), QStringLiteral("ntsc3d"));
    QCOMPARE(ChromaStage::defaultDecoder(QStringLiteral("SECAM"), true), QStringLiteral("secam"));
}

void TestChromaStage::configureErrors()
{
    VideoParams vp;
    vp.system = QStringLiteral("PAL");
    vp.fieldWidth = 1135;
    vp.fieldHeight = 313;
    vp.sampleRate = 17734375.0;
    vp.black16bIre = 16384;
    vp.white16bIre = 54016;
    vp.colourBurstStart = 98;
    vp.colourBurstEnd = 138;
    vp.activeVideoStart = 185;
    vp.activeVideoEnd = 1107;
    vp.hasChroma = true;

    ChromaStage stage;
    ChromaOptions o;
    QString err;
    o.decoder = QStringLiteral("ntsc2d");
    QVERIFY(!stage.configure(vp, o, &err));
    QVERIFY(err.contains(QLatin1String("NTSC")));
    o.decoder = QStringLiteral("nntsc3d");
    QVERIFY(!stage.configure(vp, o, &err));
    QVERIFY(err.contains(QLatin1String("ONNX")));
    o.decoder = QStringLiteral("transform3d");
    o.chromaGain = -1;
    QVERIFY(!stage.configure(vp, o, &err));
    o.chromaGain = 1;
    QVERIFY2(stage.configure(vp, o, &err), qPrintable(err));
    for (const auto &d : ChromaStage::decodersForSystem(QStringLiteral("PAL"))) {
        if (d.name == QLatin1String("transform3d")) {
            QVERIFY(d.lookBehindFrames > 0 && d.lookAheadFrames > 0);
            QCOMPARE(stage.getLookBehind(), d.lookBehindFrames);
            QCOMPARE(stage.getLookAhead(), d.lookAheadFrames);
        }
    }
    QCOMPARE(stage.lumaDecoderName(), QStringLiteral("mono"));
    QCOMPARE(stage.chromaDecoderName(), QStringLiteral("transform3d"));
    QVERIFY(stage.separateLumaChroma());
    QCOMPARE(stage.exportPixelFormat(), OutputWriter::YUV444P16);
    o.decoder = QStringLiteral("mono");
    QVERIFY(stage.configure(vp, o, &err));
    QVERIFY(stage.isLumaOnly());
    QCOMPARE(stage.exportPixelFormat(), OutputWriter::GRAY16);
    QCOMPARE(stage.getLookBehind(), 0);
    // Default decoder
    o.decoder.clear();
    QVERIFY(stage.configure(vp, o, &err));
    QCOMPARE(stage.chromaDecoderName(), QStringLiteral("pal2d"));
    // Padding: 922 active samples -> 928 (multiple of 8); 576 lines
    QCOMPARE(stage.outputWidth() % 8, 0);
    QCOMPARE(stage.outputHeight(), 576);
}

void TestChromaStage::pairFields()
{
    auto mk = [](bool first) {
        auto f = std::make_shared<FieldData>();
        f->isFirstField = first;
        return FieldPtr(f);
    };
    // S F S F S F: the leading second field is skipped
    const QVector<FieldPtr> f { mk(false), mk(true), mk(false), mk(true), mk(false), mk(true) };
    const auto p = TbcAdapter::pairFields(f);
    QCOMPARE(p.size(), 2);
    QCOMPARE(p[0], qMakePair(1, 2));
    QCOMPARE(p[1], qMakePair(3, 4));
    const auto r = TbcAdapter::pairFields(f, true);
    QCOMPARE(r.size(), 3);
    QCOMPARE(r[0], qMakePair(1, 0));
}

void TestChromaStage::golden_data()
{
    QTest::addColumn<QString>("decoder");
    QTest::addColumn<bool>("separate");
    QTest::addColumn<ChromaOptions>("opts");
    QTest::addColumn<QStringList>("common");   // CLI args for both passes
    QTest::addColumn<QStringList>("lumaArgs"); // extra luma-pass args
    QTest::addColumn<QStringList>("chromaArgs");

    auto row = [](const char *name, const QString &dec, bool sep, ChromaOptions o, QStringList common,
                  QStringList luma = {}, QStringList chroma = {}) {
        o.decoder = dec;
        QTest::newRow(name) << dec << sep << o << common << luma << chroma;
    };
    ChromaOptions d;
    row("yc pal2d", "pal2d", true, d, {});
    {
        ChromaOptions o;
        o.simplePAL = true;
        o.transformThreshold = 0.55;
        row("yc transform2d simple-pal threshold", "transform2d", true, o,
            { "--simple-pal", "--transform-threshold", "0.55" });
    }
    {
        ChromaOptions o;
        o.chromaGain = 1.3;
        o.chromaPhase = 7.5;
        o.lumaNR = 2.0;
        row("yc transform3d gain phase lumaNR", "transform3d", true, o, {}, { "--luma-nr", "2" },
            { "--chroma-gain", "1.3", "--chroma-phase", "7.5" });
    }
    {
        ChromaOptions o;
        o.fullFrame = true;
        row("yc pal2d full-frame", "pal2d", true, o, { "--full-frame" });
    }
    {
        ChromaOptions o;
        o.padding = 16;
        o.firstActiveFieldLine = 30;
        o.lastActiveFieldLine = 300;
        o.firstActiveFrameLine = 61;
        o.lastActiveFrameLine = 600;
        row("yc transform2d lines padding odd-first-line", "transform2d", true, o,
            { "--pad", "16", "--ffll", "30", "--lfll", "300", "--ffrl", "61", "--lfrl", "600" });
    }
    {
        ChromaOptions o;
        o.padding = 1;
        row("yc pal2d no padding", "pal2d", true, o, { "--pad", "1" });
    }
    row("yc secam (FM on PAL data)", "secam", true, d, {});
    {
        ChromaOptions o;
        o.secamFirstLineIsRed = 1;
        o.chromaGain = 0.8;
        row("yc secam-predemod", "secam-predemod", true, o, { "--secam-first-line-is-red", "true" }, {},
            { "--chroma-gain", "0.8" });
    }
    {
        ChromaOptions o;
        o.lumaNR = 1.0;
        row("yc mono (luma only)", "mono", true, o, {}, { "--luma-nr", "1" });
    }
    {
        ChromaOptions o;
        o.lumaDecoder = QStringLiteral("pal2d");
        row("yc luma decoder pal2d", "pal2d", true, o, {});
    }
    row("combined pal2d", "pal2d", false, d, {});
    {
        ChromaOptions o;
        o.lumaNR = 1.5;
        o.chromaGain = 1.2;
        row("combined transform3d", "transform3d", false, o, { "--luma-nr", "1.5", "--chroma-gain", "1.2" });
    }
    {
        ChromaOptions o;
        o.blackAndWhite = true;
        row("combined transform2d black-and-white", "transform2d", false, o, { "-b" });
    }
}

void TestChromaStage::golden()
{
    using namespace StagesTest;
    if (!m_haveData)
        QSKIP("no test TBCs (set TDGUI_SAMPLE_DIR and TDGUI_TAPE_DECODE, see tests/stages)");

    QFETCH(QString, decoder);
    QFETCH(bool, separate);
    QFETCH(ChromaOptions, opts);
    QFETCH(QStringList, common);
    QFETCH(QStringList, lumaArgs);
    QFETCH(QStringList, chromaArgs);

    // --- ours ---
    VideoParams vp = m_vp;
    vp.hasChroma = separate;
    QVector<FieldPtr> fields = m_fields;
    if (!separate) {
        // Combined: decode the luma TBC as if it were composite
        for (FieldPtr &f : fields) {
            auto c = std::make_shared<FieldData>(*f);
            c->chroma.clear();
            f = c;
        }
    }
    ChromaStage stage;
    QString err;
    QVERIFY2(stage.configure(vp, opts, &err), qPrintable(err));
    stage.setBlankFieldTemplate(fields[m_frames[0].first], fields[m_frames[0].second]);

    QVector<OutputFrame> ours;
    for (int batchStart = kStartFrame; batchStart < kStartFrame + kFrames; batchStart += kBatch) {
        const int n = qMin(kBatch, kStartFrame + kFrames - batchStart);
        QVector<FieldPtr> window;
        for (int fr = batchStart - stage.getLookBehind(); fr < batchStart + n + stage.getLookAhead(); ++fr) {
            if (fr < 1 || fr > m_frames.size()) {
                window << FieldPtr() << FieldPtr();
            } else {
                window << fields[m_frames[fr - 1].first] << fields[m_frames[fr - 1].second];
            }
        }
        QVector<ComponentFrame> frames;
        const int s = 2 * stage.getLookBehind();
        QVERIFY2(stage.decodeFrames(window, s, s + 2 * n, frames, &err), qPrintable(err));
        QCOMPARE(frames.size(), n);
        for (const ComponentFrame &cf : frames) {
            OutputFrame of;
            stage.convert(cf, of);
            ours << of;
        }
    }

    // --- reference: tbc-chroma-decoder built from the same sources ---
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    auto runRef = [&](const QString &dec, const QString &input, const QStringList &extra, const QString &out) {
        QStringList args { "-q", "-t", "1", "-s", QString::number(kStartFrame), "-l", QString::number(kFrames),
                           "-p", "y4m", "-f", dec };
        args << common << extra << "--input-json" << metadataJson() << input << out;
        QString log;
        const bool ok = runTool(QStringLiteral(TDGUI_REF_CHROMA_DECODER), args, &log);
        if (!ok)
            qWarning().noquote() << args.join(' ') << "\n" << log;
        return ok;
    };

    const int w = stage.outputWidth();
    const int h = stage.outputHeight();
    const qint64 plane = qint64(w) * h * 2;
    const bool lumaOnly = stage.isLumaOnly();
    QCOMPARE(ours.first().size() * 2, lumaOnly ? plane : plane * 3);

    Y4m refY, refC;
    if (separate) {
        const QString lumaDec = opts.lumaDecoder;
        const QStringList lArgs = QStringList { "--chroma-gain", "0" } + lumaArgs;
        QVERIFY(runRef(lumaDec, lumaTbc(), lArgs, tmp.filePath("luma.y4m")));
        const bool lumaGray = lumaDec == QLatin1String("mono");
        QVERIFY(readY4m(tmp.filePath("luma.y4m"), lumaGray ? plane : plane * 3, refY));
        if (!lumaOnly) {
            const QStringList cArgs = QStringList { "--luma-nr", "0" } + chromaArgs;
            QVERIFY(runRef(decoder, chromaTbc(), cArgs, tmp.filePath("chroma.y4m")));
            QVERIFY(readY4m(tmp.filePath("chroma.y4m"), plane * 3, refC));
            QCOMPARE(stage.y4mStreamHeader(), refC.header);
        } else {
            QCOMPARE(stage.y4mStreamHeader(), refY.header);
        }
    } else {
        QVERIFY(runRef(decoder, lumaTbc(), lumaArgs + chromaArgs, tmp.filePath("combined.y4m")));
        QVERIFY(readY4m(tmp.filePath("combined.y4m"), lumaOnly ? plane : plane * 3, refC));
        QCOMPARE(stage.y4mStreamHeader(), refC.header);
        refY = refC;
    }
    QCOMPARE(refY.frames.size(), kFrames);
    QCOMPARE(stage.isTopFieldFirst(), stage.y4mStreamHeader().contains(" It "));

    for (int i = 0; i < kFrames; ++i) {
        const char *o = reinterpret_cast<const char *>(ours[i].constData());
        // Y plane: from the luma pass (or the only pass)
        if (std::memcmp(o, refY.frames[i].constData(), plane) != 0)
            QFAIL(qPrintable(QStringLiteral("frame %1: Y plane differs").arg(i + kStartFrame)));
        if (!lumaOnly) {
            const QByteArray &c = separate ? refC.frames[i] : refY.frames[i];
            if (std::memcmp(o + plane, c.constData() + plane, plane * 2) != 0)
                QFAIL(qPrintable(QStringLiteral("frame %1: U/V planes differ").arg(i + kStartFrame)));
        }
    }
}

void TestChromaStage::displayAndPlanar()
{
    if (!m_haveData)
        QSKIP("no test TBCs");
    ChromaStage stage;
    ChromaOptions o;
    QString err;
    QVERIFY2(stage.configure(m_vp, o, &err), qPrintable(err));
    QVector<FieldPtr> window { m_fields[m_frames[10].first], m_fields[m_frames[10].second] };
    QVector<ComponentFrame> frames;
    QVERIFY(stage.decodeFrames(window, 0, 2, frames, &err));
    const QImage active = stage.toImage(frames[0], true);
    const QImage full = stage.toImage(frames[0], false);
    QCOMPARE(active.size(), QSize(stage.videoParameters().activeVideoEnd - stage.videoParameters().activeVideoStart,
                                  stage.videoParameters().lastActiveFrameLine - stage.videoParameters().firstActiveFrameLine));
    QCOMPARE(full.size(), QSize(m_vp.fieldWidth, m_vp.fieldHeight * 2 - 1));
    QVERIFY(active.pixel(active.width() / 2, active.height() / 2) != qRgb(0, 0, 0)
            || active.pixel(active.width() / 3, active.height() / 3) != qRgb(0, 0, 0));

    OutputFrame of;
    stage.convert(frames[0], of);
    const QByteArray p16 = stage.toPlanar(of, ChromaStage::PlanarFormat::Yuv444p16);
    QCOMPARE(p16.size(), of.size() * 2);
    QCOMPARE(std::memcmp(p16.constData(), of.constData(), p16.size()), 0); // little-endian host
    const int ws = stage.outputWidth(), hs = stage.outputHeight();
    QCOMPARE(stage.toPlanar(of, ChromaStage::PlanarFormat::Yuv420p8).size(), ws * hs + 2 * ((ws + 1) / 2) * ((hs + 1) / 2));
    QCOMPARE(stage.toPlanar(of, ChromaStage::PlanarFormat::Gray8).size(), ws * hs);
    QVERIFY(stage.y4mStreamHeader(ChromaStage::PlanarFormat::Yuv422p8).contains(" C422 "));
}

void TestChromaStage::concurrentStagesMatchSerial()
{
    if (!m_haveData)
        QSKIP("no test TBCs");
    // One stage per thread, configured concurrently (FFTW planning is
    // serialised inside ChromaStage), must give the serial result.
    auto run = [this](OutputFrame &result) {
        ChromaStage stage;
        ChromaOptions o;
        o.decoder = QStringLiteral("transform3d");
        if (!stage.configure(m_vp, o))
            return;
        QVector<FieldPtr> window;
        for (int fr = 10 - stage.getLookBehind(); fr < 12 + stage.getLookAhead(); ++fr)
            window << m_fields[m_frames[fr].first] << m_fields[m_frames[fr].second];
        QVector<ComponentFrame> frames;
        const int s = 2 * stage.getLookBehind();
        if (stage.decodeFrames(window, s, s + 4, frames))
            stage.convert(frames[1], result);
    };
    OutputFrame serial;
    run(serial);
    QVERIFY(!serial.isEmpty());
    std::vector<OutputFrame> results(3);
    std::vector<std::thread> threads;
    for (auto &r : results)
        threads.emplace_back(run, std::ref(r));
    for (auto &t : threads)
        t.join();
    for (const auto &r : results)
        QVERIFY(r == serial);
}

QTEST_GUILESS_MAIN(TestChromaStage)
#include "tst_chromastage.moc"
