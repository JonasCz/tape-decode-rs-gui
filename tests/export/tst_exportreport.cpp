// Export report writer, size estimate, and the low-disk-space pause:
// LowSpaceGuard with an injected free-space query (low -> pause -> resume,
// cancel while paused) and the same through ExportJob on a synthetic noise
// capture (no picture: 0 frames, but the decode loop, the pause and the report
// run for real). No samples needed.
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <atomic>

#include "engine/tdcore.h"
#include "export/diskspace.h"
#include "export/exportjob.h"
#include "export/exportplan.h"
#include "export/exportreport.h"
#include "export/ffmpegsink.h"
#include "settings/settingsmodel.h"

class TestExportReport : public QObject
{
    Q_OBJECT
private slots:
    void writesJsonAndText();
    void sha256Streaming();
    void estimateTable();
    void guardPausesAndResumes();
    void guardCancelWhilePaused();
    void exportJobPausesResumesAndReports();
    void exportJobCancelledWhilePaused();

private:
    bool makeNoiseCapture(const QString &path, qint64 bytes);
    bool prepareNoiseExport(const QString &dir, ExportSettings *s, td::SourcePtr *src, td::SpecPtr *spec,
                            SettingsModel *model);
};

void TestExportReport::writesJsonAndText()
{
    QTemporaryDir dir;
    ExportReport r;
    r.info.appVersion = QStringLiteral("1.2.3");
    r.info.coreVersion = QStringLiteral("0.9");
    r.info.sourcePath = QStringLiteral("/captures/tape.u8");
    r.info.sourceBytes = 123456789;
    r.info.sourceFormat = QStringLiteral("u8");
    r.info.rfHz = 40e6;
    r.info.tapeProfile = QStringLiteral("PAL_VHS");
    r.info.audioTracks << QJsonObject{{"path", "/captures/tape.flac"}, {"kind", "sidecar"}, {"enabled", true}};
    r.info.changedSettings = QJsonObject{{"export_profile", "v210"}};
    r.info.inSample = 40000000;  // 1 s
    r.info.outSample = 100000000; // 2.5 s
    r.info.estimatedBytes = 1000;
    r.outputPath = dir.filePath(QStringLiteral("out.mkv"));
    r.commandLine = QStringList{QStringLiteral("ffmpeg"), QStringLiteral("-i"), QStringLiteral("pipe:0"), QStringLiteral("my file.mkv")};
    r.started = QDateTime::currentDateTime();
    r.finished = r.started.addSecs(10);
    r.wallSeconds = 10;
    r.pausedSeconds = 5;
    r.pauses.push_back({r.started.addSecs(2), true, 9'600'000'000, 0});
    r.pauses.push_back({r.started.addSecs(7), false, 12'000'000'000, 5});
    r.result = QStringLiteral("cancelled");
    r.message = QStringLiteral("cancelled by the user");
    r.frames = 100;
    r.blackFrames = 3;
    r.sha256Note = QStringLiteral("skipped: export cancelled");
    QVERIFY(qFuzzyCompare(r.averageFps(), 20.0)); // 100 frames in 10 s - 5 s paused

    QString err;
    QVERIFY2(r.write(&err), qPrintable(err));
    QFile jf(ExportReport::jsonPath(r.outputPath));
    QVERIFY(jf.open(QIODevice::ReadOnly));
    QCOMPARE(jf.fileName(), r.outputPath + QStringLiteral(".report.json"));
    const QJsonObject o = QJsonDocument::fromJson(jf.readAll()).object();
    QCOMPARE(o["result"].toObject()["status"].toString(), QStringLiteral("cancelled"));
    QCOMPARE(o["range"].toObject()["in"].toString(), QStringLiteral("0:00:01.000"));
    QCOMPARE(o["range"].toObject()["out"].toString(), QStringLiteral("0:00:02.500"));
    QCOMPARE(o["range"].toObject()["duration_s"].toDouble(), 1.5);
    QCOMPARE(o["frames"].toObject()["black_filled"].toInt(), 3);
    QCOMPARE(o["source"].toObject()["size_bytes"].toDouble(), 123456789.0);
    QCOMPARE(o["settings_changed"].toObject()["export_profile"].toString(), QStringLiteral("v210"));
    QCOMPARE(o["low_disk_space"].toObject()["events"].toArray().size(), 2);
    QCOMPARE(o["time"].toObject()["paused_s"].toDouble(), 5.0);
    QVERIFY(!o["output"].toObject().contains("size_bytes")); // no output file
    QCOMPARE(o["output"].toObject()["sha256_note"].toString(), QStringLiteral("skipped: export cancelled"));
    QCOMPARE(o["export"].toObject()["args"].toArray().size(), 4);

    QFile tf(ExportReport::textPath(r.outputPath));
    QVERIFY(tf.open(QIODevice::ReadOnly));
    const QString text = QString::fromUtf8(tf.readAll());
    QVERIFY(text.contains(QStringLiteral("Result:    cancelled")));
    QVERIFY(text.contains(QStringLiteral("'my file.mkv'")));      // quoted command
    QVERIFY(text.contains(QStringLiteral("Paused:    0:00:05.000")));
    QVERIFY(text.contains(QStringLiteral("PAL_VHS")));
}

void TestExportReport::sha256Streaming()
{
    QTemporaryDir dir;
    const QString p = dir.filePath(QStringLiteral("blob"));
    QByteArray data(9 << 20, Qt::Uninitialized); // more than two 4 MiB blocks
    for (int i = 0; i < data.size(); ++i)
        data[i] = char(i * 31 + (i >> 11));
    QFile f(p);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(data);
    f.close();
    QCOMPARE(sha256OfFile(p), QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex()));
    QString err;
    QVERIFY(sha256OfFile(p, [] { return true; }, &err).isEmpty());
    QCOMPARE(err, QStringLiteral("cancelled"));
    QVERIFY(sha256OfFile(dir.filePath(QStringLiteral("missing"))).isEmpty());
}

void TestExportReport::estimateTable()
{
    // Uncompressed v210: exactly 16 bytes per 6 pixels.
    diskspace::EstimateInput in;
    in.videoProfile = QStringLiteral("v210");
    in.audioProfile = QStringLiteral("pcm_24");
    in.frames = 25;
    in.width = 720;
    in.height = 576;
    in.seconds = 1;
    in.audio.push_back({2, 48000, 24});
    QCOMPARE(diskspace::estimateBytes(in), qint64(25 * 720 * 576 * 16 / 6 + 48000 * 2 * 3));
    // Lossy is far smaller than lossless; luma only is smaller still.
    QVERIFY(diskspace::videoBytesPerPixel(QStringLiteral("x264"), false) < diskspace::videoBytesPerPixel(QStringLiteral("ffv1"), false));
    QVERIFY(diskspace::videoBytesPerPixel(QStringLiteral("ffv1"), true) < diskspace::videoBytesPerPixel(QStringLiteral("ffv1"), false));
    QVERIFY(diskspace::videoBytesPerPixel(QStringLiteral("x264_web_pal"), false) < diskspace::videoBytesPerPixel(QStringLiteral("x264_lossless"), false));
    QCOMPARE(diskspace::formatBytes(38.24e9), QStringLiteral("38.2 GB"));
    QCOMPARE(diskspace::formatBytes(512e9), QStringLiteral("512 GB"));
    QVERIFY(diskspace::freeBytes(QDir::tempPath() + QStringLiteral("/does/not/exist/yet")) > 0);
}

void TestExportReport::guardPausesAndResumes()
{
    // Free space: 50 GB, then 9.6 GB (<= 10: pause), 10.5 GB (not above
    // 10 + 1: still paused), 11.5 GB (resume).
    QVector<qint64> answers{50'000'000'000, 9'600'000'000, 10'500'000'000, 11'500'000'000};
    int calls = 0;
    LowSpaceGuard::Options o;
    o.dir = QDir::tempPath();
    o.minFreeBytes = 10e9;
    o.hysteresisBytes = 1e9;
    o.checkMs = 0;
    o.pausedPollMs = 10;
    o.freeSpace = [&](const QString &) { return answers.value(std::min<int>(calls++, answers.size() - 1)); };
    LowSpaceGuard g(o);
    QStringList log;
    g.onChange = [&](bool paused, qint64, const QString &m) { log << (paused ? QStringLiteral("P ") : QStringLiteral("R ")) + m; };
    QVERIFY(g.enabled());
    QVERIFY(g.poll({}));          // 50 GB: nothing
    QVERIFY(log.isEmpty());
    QVERIFY(g.poll({}));          // 9.6 GB: blocks until 11.5 GB
    QCOMPARE(calls, 4);
    QVERIFY(!g.isPaused());
    QCOMPARE(g.events().size(), 2);
    QVERIFY(g.events()[0].paused && !g.events()[1].paused);
    QCOMPARE(g.events()[0].freeBytes, qint64(9'600'000'000));
    QVERIFY(g.pausedSeconds() > 0);
    QVERIFY2(log.value(0).startsWith(QStringLiteral("P Paused: only 9.6 GB free on ")), qPrintable(log.value(0)));
    QVERIFY(log.value(0).endsWith(QStringLiteral("(needs 10 GB). Free up space to continue.")));
    QVERIFY(log.last().startsWith(QStringLiteral("R Resumed")));

    // Checks are rate limited.
    o.checkMs = 60000;
    int calls2 = 0;
    o.freeSpace = [&](const QString &) { ++calls2; return qint64(50'000'000'000); };
    LowSpaceGuard g2(o);
    for (int i = 0; i < 10; ++i)
        QVERIFY(g2.poll({}));
    QCOMPARE(calls2, 1);

    // Disabled.
    o.minFreeBytes = 0;
    LowSpaceGuard off(o);
    QVERIFY(!off.enabled());
    QVERIFY(off.poll({}));
    QCOMPARE(calls2, 1);
}

void TestExportReport::guardCancelWhilePaused()
{
    LowSpaceGuard::Options o;
    o.dir = QDir::tempPath();
    o.minFreeBytes = 10e9;
    o.checkMs = 0;
    o.pausedPollMs = 10;
    o.freeSpace = [](const QString &) { return qint64(1'000'000'000); };
    LowSpaceGuard g(o);
    QElapsedTimer t;
    t.start();
    QVERIFY(!g.poll([&t] { return t.elapsed() > 150; }));
    QVERIFY(!g.isPaused());
    QCOMPARE(g.events().size(), 1);
    QVERIFY(g.pausedSeconds() >= 0.1);
}

bool TestExportReport::makeNoiseCapture(const QString &path, qint64 bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    QByteArray block(1 << 20, Qt::Uninitialized);
    QRandomGenerator rng(1234);
    for (qint64 done = 0; done < bytes; done += block.size()) {
        rng.fillRange(reinterpret_cast<quint32 *>(block.data()), block.size() / 4);
        f.write(block);
    }
    return true;
}

bool TestExportReport::prepareNoiseExport(const QString &dir, ExportSettings *s, td::SourcePtr *src, td::SpecPtr *spec,
                                          SettingsModel *model)
{
    const QString rf = dir + QStringLiteral("/noise_40msps.u8");
    if (!makeNoiseCapture(rf, 8 << 20))
        return false;
    QString err;
    *src = td::Source::open(rf, td::InputFormat::U8, 40e6, &err);
    *spec = *src ? td::Spec::create(*src, QStringLiteral("PAL_VHS"), QByteArrayLiteral("{}"), &err) : nullptr;
    if (!*spec) {
        qWarning() << "noise capture:" << err;
        return false;
    }
    model->loadBuiltinSchemas();
    const VideoParams vp = (*spec)->videoParams();
    model->setContext(vp.colorSystem, vp.colorSystem.toUpper() != QLatin1String("MONOCHROME"));
    model->setValue(QStringLiteral("export_decode_threads"), 0);
    ExportContext ctx;
    ctx.source = *src;
    ctx.spec = *spec;
    ctx.settings = model;
    ctx.range.in = 1'000'000;
    ctx.range.out = 6'000'000;
    QStringList cmd;
    if (!prepareExport(ctx, ctx.range, dir + QStringLiteral("/out.mkv"), {}, s, &cmd, &err)) {
        qWarning() << "prepare:" << err;
        return false;
    }
    s->debugY4mPath = dir + QStringLiteral("/out.y4m"); // no ffmpeg run needed
    return true;
}

void TestExportReport::exportJobPausesResumesAndReports()
{
    QTemporaryDir dir;
    ExportSettings s;
    td::SourcePtr src;
    td::SpecPtr spec;
    SettingsModel model;
    if (findFfmpeg(QString()).isEmpty())
        QSKIP("ffmpeg not found");
    QVERIFY(prepareNoiseExport(dir.path(), &s, &src, &spec, &model));
    QVERIFY(s.writeReport);                       // export_report defaults to on
    QCOMPARE(s.minFreeBytes, 10e9);               // export_min_free_gb defaults to 10
    QVERIFY(s.reportInfo.estimatedBytes > 0);
    QCOMPARE(s.reportInfo.inSample, quint64(1'000'000));
    // Low (5 GB) for the first three queries, then 20 GB.
    std::atomic<int> calls{0};
    s.freeSpace = [&calls](const QString &) { return calls++ < 3 ? qint64(5'000'000'000) : qint64(20'000'000'000); };
    s.diskCheckMs = 0;
    s.diskPausedPollMs = 20;
    // Something to hash: the debug y4m stands in for the output file.
    s.outputPath = s.debugY4mPath;

    ExportJob job(src, spec, s);
    QSignalSpy paused(&job, &ExportJob::pausedChanged);
    const ExportResult r = job.run();
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(paused.count(), 2); // paused (same figure on the next polls: no update), resumed
    QCOMPARE(paused.first().at(0).toBool(), true);
    QVERIFY(paused.first().at(1).toString().startsWith(QStringLiteral("Paused: only 5 GB free on ")));
    QCOMPARE(paused.last().at(0).toBool(), false);
    QCOMPARE(r.pauses, 1);
    QVERIFY(r.pausedSeconds > 0);

    QCOMPARE(r.reportPath, s.outputPath + QStringLiteral(".report.json"));
    QFile jf(r.reportPath);
    QVERIFY(jf.open(QIODevice::ReadOnly));
    const QJsonObject o = QJsonDocument::fromJson(jf.readAll()).object();
    QCOMPARE(o["result"].toObject()["status"].toString(), QStringLiteral("ok"));
    QCOMPARE(o["range"].toObject()["in_sample"].toDouble(), 1e6);
    QCOMPARE(o["range"].toObject()["out_sample"].toDouble(), 6e6);
    QCOMPARE(o["source"].toObject()["format"].toString(), QStringLiteral("u8"));
    QCOMPARE(o["source"].toObject()["tape_profile"].toString(), QStringLiteral("PAL_VHS"));
    QVERIFY(!o["tool"].toObject()["version"].toString().isEmpty());
    QVERIFY(o["tool"].toObject()["ffmpeg_version"].toString().startsWith(QStringLiteral("ffmpeg version")));
    QVERIFY(o["settings_changed"].toObject().contains(QStringLiteral("export_decode_threads")));
    const QJsonArray events = o["low_disk_space"].toObject()["events"].toArray();
    QCOMPARE(events.size(), 2);
    QCOMPARE(events[0].toObject()["event"].toString(), QStringLiteral("paused"));
    QCOMPARE(events[1].toObject()["event"].toString(), QStringLiteral("resumed"));
    QFile y4m(s.outputPath);
    QVERIFY(y4m.open(QIODevice::ReadOnly));
    QCOMPARE(o["output"].toObject()["sha256"].toString(),
             QString::fromLatin1(QCryptographicHash::hash(y4m.readAll(), QCryptographicHash::Sha256).toHex()));
    QVERIFY(QFile::exists(s.outputPath + QStringLiteral(".report.txt")));
}

void TestExportReport::exportJobCancelledWhilePaused()
{
    QTemporaryDir dir;
    ExportSettings s;
    td::SourcePtr src;
    td::SpecPtr spec;
    SettingsModel model;
    if (findFfmpeg(QString()).isEmpty())
        QSKIP("ffmpeg not found");
    QVERIFY(prepareNoiseExport(dir.path(), &s, &src, &spec, &model));
    s.freeSpace = [](const QString &) { return qint64(1'000'000'000); }; // always low
    s.diskCheckMs = 0;
    s.diskPausedPollMs = 20;
    ExportJob job(src, spec, s);
    std::atomic<bool> sawPause{false};
    QObject::connect(&job, &ExportJob::pausedChanged, [&](bool p, const QString &) {
        if (p)
            sawPause = true;
    });
    QThread *canceller = QThread::create([&] {
        while (!sawPause)
            QThread::msleep(5);
        QThread::msleep(100);
        job.cancel(); // Cancel works while paused
    });
    canceller->start();
    const ExportResult r = job.run();
    canceller->wait();
    delete canceller;
    QVERIFY(r.cancelled);
    QVERIFY(r.pausedSeconds >= 0.1);
    QFile jf(s.outputPath + QStringLiteral(".report.json"));
    QVERIFY(jf.open(QIODevice::ReadOnly));
    const QJsonObject o = QJsonDocument::fromJson(jf.readAll()).object();
    QCOMPARE(o["result"].toObject()["status"].toString(), QStringLiteral("cancelled"));
    QVERIFY(o["output"].toObject()["sha256"].toString().isEmpty());
    QVERIFY(!o["output"].toObject()["sha256_note"].toString().isEmpty());
}

QTEST_GUILESS_MAIN(TestExportReport)
#include "tst_exportreport.moc"
