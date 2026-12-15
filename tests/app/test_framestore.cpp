// DiskFrameStore (the disk tier of the preview's decoded-frame cache):
// round trip, LRU limit, generation clear, session directory clean-up.
#include <QTest>

#include <QDir>
#include <QLockFile>
#include <QTemporaryDir>

#include "engine/framestore.h"

namespace {

FieldPtr makeField(quint64 loc, bool first, int samples)
{
    auto f = std::make_shared<FieldData>();
    f->fileLoc = loc;
    f->seqNo = int(loc / 1000);
    f->isFirstField = first;
    f->syncConf = 77;
    f->decodeFaults = 3;
    f->bPsnr = 41.5;
    QVector<quint16> luma(samples);
    for (int i = 0; i < samples; ++i)
        luma[i] = quint16(loc + i);
    f->luma = luma;
    f->chroma = QVector<quint16>(samples / 2);
    f->dropouts = {{5, 10, 20}};
    f->infoJson = QByteArrayLiteral("{\"seqNo\":1}");
    return f;
}

FramePtr makeFrame(quint64 begin, int samples = 4096)
{
    auto fr = std::make_shared<Frame>();
    fr->first = makeField(begin, true, samples);
    fr->second = makeField(begin + 500, false, samples);
    fr->begin = begin;
    fr->end = begin + 1000;
    fr->runId = 7;
    fr->indexInRun = int(begin / 1000);
    return fr;
}

} // namespace

class TestFrameStore : public QObject
{
    Q_OBJECT
private slots:
    void roundTrip()
    {
        QTemporaryDir base;
        DiskFrameStore store(base.path(), qint64(64) << 20);
        QVERIFY(store.isValid());
        QVERIFY(store.directory().startsWith(DiskFrameStore::cacheRoot(base.path())));
        store.put(makeFrame(1000), 0);
        store.flush();
        QCOMPARE(store.frameCount(), 1);
        QVERIFY(store.bytesUsed() > 2 * 4096 * 2);
        // Covering sample, and a start within the tolerance.
        FramePtr f = store.load(1500, 0, 0);
        QVERIFY(f);
        QCOMPARE(f->begin, quint64(1000));
        QCOMPARE(f->end, quint64(2000));
        QCOMPARE(f->runId, quint64(7));
        QVERIFY(f->second);
        QCOMPARE(f->first->luma.size(), 4096);
        QCOMPARE(f->first->luma[10], quint16(1010));
        QCOMPARE(f->second->fileLoc, quint64(1500));
        QCOMPARE(f->first->chroma.size(), 2048);
        QCOMPARE(f->first->dropouts.size(), 1);
        QCOMPARE(f->first->dropouts[0].endx, 20);
        QCOMPARE(f->first->bPsnr, 41.5);
        QCOMPARE(f->first->infoJson, QByteArrayLiteral("{\"seqNo\":1}"));
        QVERIFY(store.load(990, 20, 0));
        QVERIFY(!store.load(900, 20, 0));
        QVERIFY(!store.load(1500, 0, 1)); // another generation
        // The frame read back and evicted again is not rewritten.
        const qint64 before = store.bytesUsed();
        store.put(f, 0);
        store.flush();
        QCOMPARE(store.bytesUsed(), before);
        QCOMPARE(QDir(store.directory()).entryList(QDir::Files).size(), 1);
    }
    void lruLimit()
    {
        QTemporaryDir base;
        DiskFrameStore store(base.path(), qint64(64) << 20);
        store.put(makeFrame(1000), 0);
        store.flush();
        const qint64 one = store.bytesUsed();
        store.setLimit(one * 3 + one / 2); // room for three
        store.put(makeFrame(2000), 0);
        store.put(makeFrame(3000), 0);
        store.flush();
        QVERIFY(store.load(1000, 0, 0)); // used: 2000 is now the least recently used
        store.put(makeFrame(4000), 0);
        store.flush();
        QCOMPARE(store.frameCount(), 3);
        QVERIFY(store.load(1000, 0, 0));
        QVERIFY(!store.load(2000, 0, 0));
        QVERIFY(store.load(3000, 0, 0));
        QVERIFY(store.load(4000, 0, 0));
        QCOMPARE(QDir(store.directory()).entryList(QDir::Files).size(), 3);
        store.setLimit(one);
        store.flush();
        QCOMPARE(store.frameCount(), 1);
        QCOMPARE(QDir(store.directory()).entryList(QDir::Files).size(), 1);
    }
    void clearAndGenerations()
    {
        QTemporaryDir base;
        DiskFrameStore store(base.path(), qint64(64) << 20);
        store.put(makeFrame(1000), 0);
        store.flush();
        store.clear(1);
        store.put(makeFrame(2000), 0); // an older generation's: dropped
        store.flush();
        QCOMPARE(store.frameCount(), 0);
        QCOMPARE(store.bytesUsed(), qint64(0));
        QVERIFY(QDir(store.directory()).entryList(QDir::Files).isEmpty());
        store.put(makeFrame(2000), 1);
        store.flush();
        QVERIFY(store.load(2000, 0, 1));
    }
    void sessionDirectories()
    {
        QTemporaryDir base;
        QString dir;
        {
            DiskFrameStore a(base.path(), qint64(64) << 20);
            DiskFrameStore b(base.path(), qint64(64) << 20); // a second instance: its own directory
            QVERIFY(a.directory() != b.directory());
            dir = a.directory();
            a.put(makeFrame(1000), 0);
            a.flush();
            QCOMPARE(DiskFrameStore::removeStaleSessions(base.path()), 0); // both locked
            QVERIFY(QDir(dir).exists());
        }
        QVERIFY(!QDir(dir).exists()); // removed on destruction
        // A crashed session: a directory whose lock is not held.
        const QDir root(DiskFrameStore::cacheRoot(base.path()));
        QVERIFY(root.mkpath(QStringLiteral("session-999999-0")));
        QFile junk(root.filePath(QStringLiteral("session-999999-0/f1.bin")));
        QVERIFY(junk.open(QIODevice::WriteOnly));
        junk.write("x");
        junk.close();
        QCOMPARE(DiskFrameStore::removeStaleSessions(base.path()), 1);
        QVERIFY(!root.exists(QStringLiteral("session-999999-0")));
    }
};

QTEST_GUILESS_MAIN(TestFrameStore)
#include "test_framestore.moc"
