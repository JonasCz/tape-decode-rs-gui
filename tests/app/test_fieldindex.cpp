#include <QtTest>

#include "engine/fieldindex.h"

class TestFieldIndex : public QObject
{
    Q_OBJECT
private slots:
    void noSignalMergeAndShrink()
    {
        FieldIndex idx;
        idx.clear(100000000, 800000);
        idx.addNoSignal(0, 5000000);
        idx.addNoSignal(4000000, 9000000);
        QCOMPARE(idx.noSignalRanges().size(), 1);
        QCOMPARE(idx.noSignalRanges()[0].end, quint64(9000000));
        FieldSummary f;
        f.fileLoc = 6000000;
        f.syncConf = 50;
        idx.addField(f);
        const auto r = idx.noSignalRanges();
        QCOMPARE(r.size(), 2);
        QCOMPARE(r[0].end, quint64(6000000));
        QCOMPARE(r[1].begin, quint64(6800000));
        QVERIFY(idx.isNoSignal(100));
        QVERIFY(!idx.isNoSignal(6000001));
    }
    void coverageKinds()
    {
        FieldIndex idx;
        idx.clear(10000000, 800000);
        FieldSummary a;
        a.fileLoc = 0;
        a.syncConf = 50;
        idx.addField(a);
        FieldSummary b;
        b.fileLoc = 800000;
        b.syncConf = 10; // faulty
        idx.addField(b);
        idx.addNoSignal(2000000, 3000000);
        FieldSummary c;
        c.fileLoc = 4000000;
        c.syncConf = 10; // free-running wins over faulty
        c.estimatedSync = true;
        idx.addField(c);
        const auto spans = idx.coverage(0, 10000000);
        QCOMPARE(spans.size(), 4);
        QCOMPARE(int(spans[0].kind), int(FieldIndex::Coverage::Decoded));
        QCOMPARE(int(spans[1].kind), int(FieldIndex::Coverage::Faulty));
        QCOMPARE(int(spans[2].kind), int(FieldIndex::Coverage::NoSignal));
        QCOMPARE(int(spans[3].kind), int(FieldIndex::Coverage::FreeRun));
    }
    void jsonRoundTrip()
    {
        FieldIndex idx;
        idx.clear(10000000, 800000);
        FieldSummary a;
        a.fileLoc = 1234;
        a.isFirstField = true;
        a.syncConf = 45;
        a.bPsnr = 40.5f;
        idx.addField(a);
        FieldSummary b;
        b.fileLoc = 900000;
        b.estimatedSync = true;
        idx.addField(b);
        idx.addNoSignal(5000000, 6000000);
        FieldIndex idx2;
        idx2.clear(10000000, 800000);
        idx2.fromJson(idx.toJson());
        FieldSummary out;
        QVERIFY(idx2.fieldAtOrAfter(0, &out));
        QCOMPARE(out.fileLoc, quint64(1234));
        QCOMPARE(out.bPsnr, 40.5f);
        QVERIFY(!out.estimatedSync);
        QVERIFY(idx2.fieldAtOrAfter(2000, &out));
        QVERIFY(out.estimatedSync);
        QVERIFY(idx2.isNoSignal(5500000));
    }
};

QTEST_MAIN(TestFieldIndex)
#include "test_fieldindex.moc"
