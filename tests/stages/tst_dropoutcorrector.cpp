// DropoutCorrector tests: synthetic fields, and bit-exactness against the
// upstream tbc-dropout-correct tool on the sample capture.
#include "stages/dropoutcorrector.h"
#include "stages/tbcadapter.h"

#include "stagestestutil.h"

#include <QTemporaryDir>
#include <QtTest>

namespace {

VideoParams palParams()
{
    VideoParams vp;
    vp.system = QStringLiteral("PAL");
    vp.fieldWidth = 1135;
    vp.fieldHeight = 313;
    vp.sampleRate = 17734375.0;
    vp.black16bIre = 14745.6;
    vp.white16bIre = 59417.6;
    vp.blanking16bIre = 16384.0;
    vp.colourBurstStart = 98;
    vp.colourBurstEnd = 138;
    vp.activeVideoStart = 185;
    vp.activeVideoEnd = 1107;
    vp.tapeFormat = QStringLiteral("TAPE");
    vp.hasChroma = true;
    return vp;
}

std::shared_ptr<FieldData> makeField(const VideoParams &vp, bool first, int seq)
{
    auto f = std::make_shared<FieldData>();
    f->seqNo = seq;
    f->isFirstField = first;
    f->bPsnr = 30.0;
    QVector<quint16> luma(vp.fieldWidth * vp.fieldHeight), chroma(vp.fieldWidth * vp.fieldHeight);
    for (int line = 0; line < vp.fieldHeight; ++line) {
        for (int x = 0; x < vp.fieldWidth; ++x) {
            luma[line * vp.fieldWidth + x] = quint16(20000 + line * 20 + (x % 4) * 300 + (first ? 0 : 7));
            chroma[line * vp.fieldWidth + x] = quint16(32768 + ((x + line) % 4 - 2) * 1000);
        }
    }
    f->luma = luma;
    f->chroma = chroma;
    return f;
}

// Sets `count` samples from `first` on to 0.
void blank(FieldSamples &plane, int first, int count)
{
    QVector<quint16> samples = plane.toVector();
    std::fill_n(samples.begin() + first, count, quint16(0));
    plane = samples;
}

} // namespace

class TestDropoutCorrector : public QObject
{
    Q_OBJECT

private slots:
    void factory();
    void noneLeavesFieldsUntouched();
    void noDropoutsReturnsSamePointers();
    void correctsSyntheticDropout_data();
    void correctsSyntheticDropout();
    void windowApiMatchesFrameApi();
    void goldenAgainstTbcDropoutCorrect_data();
    void goldenAgainstTbcDropoutCorrect();
};

void TestDropoutCorrector::factory()
{
    QCOMPARE(DropoutCorrector::create(QStringLiteral("none"))->name(), QStringLiteral("none"));
    QCOMPARE(DropoutCorrector::create(QStringLiteral("tbc"))->name(), QStringLiteral("tbc"));
    QVERIFY(!DropoutCorrector::create(QStringLiteral("bogus")));
    QCOMPARE(DropoutCorrector::availableCorrectors(), (QStringList { QStringLiteral("none"), QStringLiteral("tbc") }));
}

void TestDropoutCorrector::noneLeavesFieldsUntouched()
{
    const VideoParams vp = palParams();
    auto a = makeField(vp, true, 1);
    auto b = makeField(vp, false, 2);
    a->dropouts.append(DropoutSpan { 100, 400, 450 });
    NoneDropoutCorrector none;
    const QVector<FieldPtr> window { a, b };
    QCOMPARE(none.correct(window, 0, vp).get(), a.get());
    QCOMPARE(none.correct(window, 1, vp).get(), b.get());
    const auto pair = none.correctFrame(a, b, vp);
    QCOMPARE(pair.first.get(), a.get());
    QCOMPARE(pair.second.get(), b.get());
}

void TestDropoutCorrector::noDropoutsReturnsSamePointers()
{
    const VideoParams vp = palParams();
    auto a = makeField(vp, true, 1);
    auto b = makeField(vp, false, 2);
    TbcDropoutCorrector tbc;
    const auto pair = tbc.correctFrame(a, b, vp);
    QCOMPARE(pair.first.get(), a.get());
    QCOMPARE(pair.second.get(), b.get());
}

void TestDropoutCorrector::correctsSyntheticDropout_data()
{
    QTest::addColumn<int>("interfield");
    QTest::addColumn<int>("overcorrect");
    QTest::newRow("intra") << int(DropoutCorrectorOptions::Interfield::None) << int(DropoutCorrectorOptions::OverCorrect::Off);
    QTest::newRow("intra-overcorrect") << int(DropoutCorrectorOptions::Interfield::None) << int(DropoutCorrectorOptions::OverCorrect::Auto);
    QTest::newRow("interfield") << int(DropoutCorrectorOptions::Interfield::Combined) << int(DropoutCorrectorOptions::OverCorrect::Off);
}

void TestDropoutCorrector::correctsSyntheticDropout()
{
    QFETCH(int, interfield);
    QFETCH(int, overcorrect);
    const VideoParams vp = palParams();
    auto a = makeField(vp, true, 1);
    auto b = makeField(vp, false, 2);
    const int line = 100, sx = 400, ex = 450;
    blank(a->luma, (line - 1) * vp.fieldWidth + sx, ex - sx);
    blank(a->chroma, (line - 1) * vp.fieldWidth + sx, ex - sx);
    a->dropouts.append(DropoutSpan { line, sx, ex });
    const FieldSamples lumaBefore = a->luma.toVector();

    DropoutCorrectorOptions o;
    o.interfield = DropoutCorrectorOptions::Interfield(interfield);
    o.overCorrect = DropoutCorrectorOptions::OverCorrect(overcorrect);
    TbcDropoutCorrector tbc(o);
    const auto pair = tbc.correctFrame(a, b, vp);
    QVERIFY(pair.first.get() != a.get());
    QCOMPARE(pair.second.get(), b.get()); // no dropouts in the second field
    QCOMPARE(pair.first->dropouts.size(), 1); // dropout list is kept
    QCOMPARE(a->luma, lumaBefore);           // input untouched

    const int extra = o.overCorrectFor(vp) ? 24 : 0;
    for (int x = 0; x < vp.fieldWidth; ++x) {
        const int i = (line - 1) * vp.fieldWidth + x;
        if (x >= sx - extra && x < ex + extra) {
            QVERIFY2(pair.first->luma[i] > 10000, qPrintable(QStringLiteral("luma x=%1 not corrected").arg(x)));
            QVERIFY2(pair.first->chroma[i] > 10000, qPrintable(QStringLiteral("chroma x=%1 not corrected").arg(x)));
        } else {
            QCOMPARE(pair.first->luma[i], a->luma[i]);
            QCOMPARE(pair.first->chroma[i], a->chroma[i]);
        }
    }
    // Other lines untouched
    for (int l = 1; l <= vp.fieldHeight; ++l) {
        if (l == line)
            continue;
        const int off = (l - 1) * vp.fieldWidth;
        QVERIFY(std::equal(a->luma.begin() + off, a->luma.begin() + off + vp.fieldWidth, pair.first->luma.begin() + off));
    }

    // Luma only: chroma plane left alone
    DropoutCorrectorOptions lumaOnly = o;
    lumaOnly.correctChroma = false;
    const auto p2 = TbcDropoutCorrector(lumaOnly).correctFrame(a, b, vp);
    QCOMPARE(p2.first->chroma, a->chroma);
    QCOMPARE(p2.first->luma, pair.first->luma);
}

void TestDropoutCorrector::windowApiMatchesFrameApi()
{
    const VideoParams vp = palParams();
    auto a = makeField(vp, true, 1);
    auto b = makeField(vp, false, 2);
    auto c = makeField(vp, true, 3);
    a->dropouts.append(DropoutSpan { 50, 300, 320 });
    b->dropouts.append(DropoutSpan { 60, 500, 520 });
    blank(a->luma, 49 * vp.fieldWidth + 300, 20);
    blank(b->luma, 59 * vp.fieldWidth + 500, 20);
    DropoutCorrectorOptions o;
    o.interfield = DropoutCorrectorOptions::Interfield::Combined;
    TbcDropoutCorrector tbc(o);
    const auto pair = tbc.correctFrame(a, b, vp);
    const QVector<FieldPtr> window { a, b, c };
    QCOMPARE(tbc.correct(window, 0, vp)->luma, pair.first->luma);
    QCOMPARE(tbc.correct(window, 1, vp)->luma, pair.second->luma);
    QCOMPARE(tbc.correct(window, 2, vp).get(), c.get());
}

void TestDropoutCorrector::goldenAgainstTbcDropoutCorrect_data()
{
    QTest::addColumn<bool>("intra");
    QTest::addColumn<bool>("overcorrect");
    QTest::addColumn<bool>("synthetic"); // add many artificial dropout spans to the metadata
    for (bool synthetic : { false, true }) {
        const QByteArray tag = synthetic ? " +synthetic dropouts" : "";
        QTest::newRow("intra+overcorrect (tbc-video-export tape default)" + tag) << true << true << synthetic;
        QTest::newRow("intra" + tag) << true << false << synthetic;
        QTest::newRow("interfield" + tag) << false << false << synthetic;
        QTest::newRow("interfield+overcorrect" + tag) << false << true << synthetic;
    }
}

void TestDropoutCorrector::goldenAgainstTbcDropoutCorrect()
{
    using namespace StagesTest;
    if (!haveTestData())
        QSKIP("no test TBCs (set TDGUI_SAMPLE_DIR and TDGUI_TAPE_DECODE, see tests/stages)");
    QFETCH(bool, intra);
    QFETCH(bool, overcorrect);
    QFETCH(bool, synthetic);

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    QString json = metadataJson();
    if (synthetic) {
        // Deterministic extra spans: in the colour burst, across the burst end,
        // in the active line, past the active end, on adjacent lines and on the
        // replacement lines of other spans, so every branch of the search runs.
        QFile in(json);
        QVERIFY(in.open(QIODevice::ReadOnly));
        QJsonObject root = QJsonDocument::fromJson(in.readAll()).object();
        QJsonArray arr = root.value(QLatin1String("fields")).toArray();
        for (int i = 0; i < arr.size(); ++i) {
            QJsonObject o = arr[i].toObject();
            QJsonObject d = o.value(QLatin1String("dropOuts")).toObject();
            QJsonArray sx = d.value(QLatin1String("startx")).toArray();
            QJsonArray ex = d.value(QLatin1String("endx")).toArray();
            QJsonArray fl = d.value(QLatin1String("fieldLine")).toArray();
            const int base = 23 + (i * 37) % 250;
            const int spans[][3] = { { base, 60, 120 },      { base + 1, 130, 260 },  { base + 4, 400, 520 },
                                     { base + 8, 450, 470 },  { base + 5, 1000, 1130 }, { base + 30, 700, 760 },
                                     { base + 31, 700, 760 }, { base + 34, 690, 780 }, { 2, 300, 400 },
                                     { 311, 500, 600 },       { base + 60, 10, 1100 } };
            for (const auto &sp : spans) {
                fl.append(sp[0]);
                sx.append(sp[1]);
                ex.append(sp[2]);
            }
            d.insert(QLatin1String("startx"), sx);
            d.insert(QLatin1String("endx"), ex);
            d.insert(QLatin1String("fieldLine"), fl);
            o.insert(QLatin1String("dropOuts"), d);
            arr[i] = o;
        }
        root.insert(QLatin1String("fields"), arr);
        json = tmp.filePath(QStringLiteral("synthetic.tbc.json"));
        QFile out(json);
        QVERIFY(out.open(QIODevice::WriteOnly));
        out.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
    }

    VideoParams vp;
    QVector<FieldPtr> fields;
    QString err;
    QVERIFY2(readCapture(lumaTbc(), chromaTbc(), json, vp, fields, &err), qPrintable(err));
    auto runRef = [&](const QString &input, const QString &output) {
        QStringList args { QStringLiteral("-q"), QStringLiteral("-t"), QStringLiteral("1") };
        if (intra)
            args << QStringLiteral("-i");
        if (overcorrect)
            args << QStringLiteral("--overcorrect");
        args << QStringLiteral("--input-json") << json << input << output
             << QStringLiteral("--output-json") << output + QStringLiteral(".json");
        QString log;
        const bool ok = runTool(QStringLiteral(TDGUI_REF_DROPOUT_CORRECT), args, &log);
        if (!ok)
            qWarning().noquote() << log;
        return ok;
    };
    const QString refLuma = tmp.filePath(QStringLiteral("luma.tbc"));
    const QString refChroma = tmp.filePath(QStringLiteral("chroma.tbc"));
    QVERIFY(runRef(lumaTbc(), refLuma));
    QVERIFY(runRef(chromaTbc(), refChroma));

    DropoutCorrectorOptions o;
    o.interfield = intra ? DropoutCorrectorOptions::Interfield::None : DropoutCorrectorOptions::Interfield::Combined;
    o.overCorrect = overcorrect ? DropoutCorrectorOptions::OverCorrect::On : DropoutCorrectorOptions::OverCorrect::Off;
    TbcDropoutCorrector tbc(o);

    // Output order: per frame, the two fields in TBC order.
    QVector<FieldPtr> corrected;
    int changed = 0;
    const auto frames = TbcAdapter::pairFields(fields);
    QVERIFY(!frames.isEmpty());
    QCOMPARE(frames.first().first, 0); // sample starts on a first field: no leading field
    for (const auto &fr : frames) {
        const auto pair = tbc.correctFrame(fields[fr.first], fields[fr.second], vp);
        changed += (pair.first != fields[fr.first]) + (pair.second != fields[fr.second]);
        if (fr.first < fr.second)
            corrected << pair.first << pair.second;
        else
            corrected << pair.second << pair.first;
    }
    QVERIFY2(changed > 0, "sample has no corrected dropouts; the test would be vacuous");

    const qint64 fieldLength = qint64(vp.fieldWidth) * vp.fieldHeight;
    for (int plane = 0; plane < 2; ++plane) {
        QFile f(plane == 0 ? refLuma : refChroma);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.size(), corrected.size() * fieldLength * 2);
        for (int i = 0; i < corrected.size(); ++i) {
            const QByteArray ref = f.read(fieldLength * 2);
            const FieldSamples &ours = plane == 0 ? corrected[i]->luma : corrected[i]->chroma;
            const QByteArray oursBytes(reinterpret_cast<const char *>(ours.constData()), int(fieldLength * 2));
            if (ref != oursBytes) {
                int diffs = 0;
                for (int k = 0; k < fieldLength; ++k)
                    diffs += reinterpret_cast<const quint16 *>(ref.constData())[k] != ours[k];
                QFAIL(qPrintable(QStringLiteral("%1 field %2 (seq %3): %4 samples differ")
                                     .arg(plane == 0 ? "luma" : "chroma").arg(i).arg(corrected[i]->seqNo).arg(diffs)));
            }
        }
    }
    qInfo() << "fields changed by correction:" << changed << "of" << corrected.size();
}

QTEST_GUILESS_MAIN(TestDropoutCorrector)
#include "tst_dropoutcorrector.moc"
