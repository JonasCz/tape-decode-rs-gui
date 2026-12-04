// HiFi RF audio tracks (plan §4.9): HiFiSource over a tiny synthetic RF file
// (open, read, non-blocking reads, options), project / job-spec round trips
// with a HiFi track and old projects without "kind". The signal content is
// not checked here (noise in, whatever the decoder makes of it out). The
// export with a HiFi track is tests/export/tst_hifiexport.cpp (needs samples).
#include <QtTest>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QTemporaryDir>

#include <cmath>

#include "app/project.h"
#include "audio/audioengine.h"
#include "audio/hifisource.h"
#include "jobs/jobspec.h"

namespace {

// `seconds` of 8-bit noise at `rate` Hz.
bool writeNoise(const QString &path, double rate, double seconds, quint32 seed)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    QRandomGenerator rng(seed);
    QByteArray block(1 << 20, Qt::Uninitialized);
    qint64 left = qint64(rate * seconds);
    while (left > 0) {
        const int n = int(std::min<qint64>(left, block.size()));
        rng.fillRange(reinterpret_cast<quint32 *>(block.data()), block.size() / 4);
        if (f.write(block.constData(), n) != n)
            return false;
        left -= n;
    }
    return true;
}

} // namespace

class TestHiFi : public QObject
{
    Q_OBJECT
private:
    QTemporaryDir m_dir;
    QString m_hifi;  // 3 s of s8 noise at 5 MHz
    QString m_video; // 0.5 s of u8 noise at 40 MHz

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        m_hifi = m_dir.filePath("hifi_test_5msps.s8");
        m_video = m_dir.filePath("video_test_40msps.u8");
        QVERIFY(writeNoise(m_hifi, 5e6, 3.0, 1));
        QVERIFY(writeNoise(m_video, 40e6, 0.5, 2));
    }

    void guessFromName()
    {
        HiFiParams p;
        QVERIFY(HiFiSource::guess(m_hifi, &p));
        QCOMPARE(p.format, td::InputFormat::S8);
        QCOMPARE(p.rfHz, 5e6);
        HiFiParams q;
        QVERIFY(HiFiSource::guess("/x/hifi_rf_8-bit_5msps.flac", &q));
        QCOMPARE(q.format, td::InputFormat::Flac);
        QCOMPARE(q.rfHz, 5e6);
        // FLAC without a stated rate: td_format_guess says 40 MHz, but for HiFi it is unknown.
        HiFiParams r;
        QVERIFY(HiFiSource::guess("/x/capture_hifi.flac", &r));
        QCOMPARE(r.rfHz, 0.0);
        HiFiParams s;
        QVERIFY(HiFiSource::guess("/x/hifi_10_msps.u8", &s));
        QCOMPARE(s.rfHz, 10e6);
    }

    void openAndRead()
    {
        HiFiParams p;
        QVERIFY(HiFiSource::guess(m_hifi, &p));
        QString err;
        auto src = HiFiSource::open(m_hifi, p, false, &err);
        QVERIFY2(src, qPrintable(err));
        QVERIFY(src->sampleRate() >= 8000);
        QCOMPARE(src->channels(), 2);
        // Frame n = RF time n / rate: 3 s of RF.
        const double expect = 3.0 * src->sampleRate();
        QVERIFY2(std::abs(double(src->frames()) - expect) <= src->sampleRate() * 0.05,
                 qPrintable(QStringLiteral("%1 frames, expected about %2").arg(src->frames()).arg(expect)));
        QCOMPARE(src->effectiveOptions().value("standard").toString(), QStringLiteral("pal"));
        QCOMPARE(src->name(), m_hifi);

        const qint64 at = qint64(src->sampleRate()); // 1 s
        const int n = 4800;
        QVector<float> a(n * 2, 99.f), b(n * 2, 99.f);
        src->read(at, n, a.data());
        for (float v : a)
            QVERIFY(std::isfinite(v) && std::abs(v) <= 16.f);
        // Read decoded audio is ready and reads the same without blocking.
        QVERIFY(src->isReady(at, n));
        QVERIFY(src->tryRead(at, n, b.data()));
        QCOMPARE(a, b);
        // Before 0 and past the end: silence.
        QVector<float> c(200, 1.f);
        src->read(-100, 100, c.data());
        for (float v : c)
            QCOMPARE(v, 0.f);
        // A cold position: prefetch, then it becomes ready in the background.
        const qint64 cold = src->frames() - qint64(src->sampleRate() / 2);
        src->prefetch(cold, n);
        QTRY_VERIFY_WITH_TIMEOUT(src->isReady(cold, n), 20000);
        QVERIFY(src->tryRead(cold, n, b.data()));
        // Deterministic: depends only on the position.
        auto again = HiFiSource::open(m_hifi, p, false, &err);
        QVERIFY(again);
        QVector<float> d(n * 2);
        again->read(at, n, d.data());
        QCOMPARE(a, d);
        QVERIFY(HiFiSource::defaults().contains("standard"));
    }

    void optionsAndStandard()
    {
        HiFiParams p;
        HiFiSource::guess(m_hifi, &p);
        QString err;
        // No "standard": follows the video system.
        auto ntsc = HiFiSource::open(m_hifi, p, true, &err);
        QVERIFY2(ntsc, qPrintable(err));
        QCOMPARE(ntsc->effectiveOptions().value("standard").toString(), QStringLiteral("ntsc"));
        // The user's choice wins.
        p.options = QJsonObject{{"standard", "pal"}, {"expander", false}, {"doc", "mute"}};
        auto pal = HiFiSource::open(m_hifi, p, true, &err);
        QVERIFY2(pal, qPrintable(err));
        QCOMPARE(pal->effectiveOptions().value("standard").toString(), QStringLiteral("pal"));
        QCOMPARE(pal->info().value("options").toObject().value("expander").toBool(true), false);
        // Unknown keys are an error.
        p.options = QJsonObject{{"no_such_option", 1}};
        QVERIFY(!HiFiSource::open(m_hifi, p, false, &err));
        QVERIFY(!err.isEmpty());
        // No rate: refused before opening.
        HiFiParams none;
        QVERIFY(!HiFiSource::open(m_hifi, none, false, &err));
    }

    void engineTracks()
    {
        AudioEngine e;
        e.setVideo(40e6, 50, 800000, false);
        AudioTrack t;
        t.kind = AudioTrackKind::HiFi;
        t.path = m_hifi;
        HiFiSource::guess(m_hifi, &t.hifi);
        QString err;
        QVERIFY2(e.addTrack(t, &err), qPrintable(err));
        QCOMPARE(e.monitorTrack(), 0);
        QVERIFY(e.tracks()[0].title.startsWith("HiFi"));
        auto *src = dynamic_cast<HiFiSource *>(e.tracks()[0].source.get());
        QVERIFY(src);
        QCOMPARE(src->effectiveOptions().value("standard").toString(), QStringLiteral("pal"));
        // A 525-line profile switches a HiFi track that follows the video.
        e.setVideo(40e6, 59.94, 40e6 / 59.94, true);
        src = dynamic_cast<HiFiSource *>(e.tracks()[0].source.get());
        QCOMPARE(src->effectiveOptions().value("standard").toString(), QStringLiteral("ntsc"));
        // Changed options reopen the source.
        const AudioSourcePtr before = e.tracks()[0].source;
        e.tracks()[0].hifi.options.insert("gain", 2.0);
        QVERIFY(e.reopenTrack(0, &err));
        QVERIFY(e.tracks()[0].source != before);
        e.prefetch(40000000); // must not block or crash
    }

    void projectRoundTrip()
    {
        Project p;
        p.rfPath = m_video;
        p.format = "u8";
        p.rfHz = 40e6;
        p.profile = "PAL_VHS";
        ProjectTrack side;
        side.path = m_dir.filePath("baseband.wav");
        side.title = "Linear";
        side.offsetSeconds = 0.25;
        ProjectTrack hifi;
        hifi.kind = "hifi";
        hifi.path = m_hifi;
        hifi.title = "HiFi";
        hifi.language = "eng";
        hifi.enabled = false;
        hifi.offsetSeconds = -0.5;
        hifi.hifiFormat = "s8";
        hifi.hifiRateHz = 5e6;
        hifi.hifiOptions = QJsonObject{{"standard", "ntsc"}, {"expander", false}};
        p.tracks = {side, hifi};

        const QJsonObject j = p.toJson();
        const QJsonArray a = j["audio_tracks"].toArray();
        QCOMPARE(a[0].toObject()["kind"].toString(), QStringLiteral("sidecar"));
        QCOMPARE(a[1].toObject()["kind"].toString(), QStringLiteral("hifi"));
        QCOMPARE(a[1].toObject()["hifi"].toObject()["rate_hz"].toDouble(), 5e6);

        const QString path = m_dir.filePath("p.tdproj");
        QString err;
        QVERIFY2(p.save(path, &err), qPrintable(err));
        // Paths inside the project folder are stored relative.
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject saved = QJsonDocument::fromJson(f.readAll()).object();
        QCOMPARE(saved["audio_tracks"].toArray()[1].toObject()["path"].toString(), QStringLiteral("hifi_test_5msps.s8"));
        Project q;
        QVERIFY2(Project::load(path, &q, &err), qPrintable(err));
        QCOMPARE(q.tracks.size(), 2);
        QVERIFY(!q.tracks[0].isHiFi());
        QCOMPARE(q.tracks[0].offsetSeconds, 0.25);
        const ProjectTrack &h = q.tracks[1];
        QVERIFY(h.isHiFi());
        QCOMPARE(h.path, m_hifi);
        QCOMPARE(h.title, QStringLiteral("HiFi"));
        QCOMPARE(h.language, QStringLiteral("eng"));
        QCOMPARE(h.enabled, false);
        QCOMPARE(h.offsetSeconds, -0.5);
        QCOMPARE(h.hifiFormat, QStringLiteral("s8"));
        QCOMPARE(h.hifiRateHz, 5e6);
        QCOMPARE(h.hifiOptions, hifi.hifiOptions);

        // ProjectTrack <-> AudioTrack
        AudioTrack at;
        QVERIFY(h.toAudioTrack(&at, &err));
        QVERIFY(at.isHiFi());
        QCOMPARE(at.hifi.format, td::InputFormat::S8);
        QCOMPARE(at.hifi.rfHz, 5e6);
        const ProjectTrack back = ProjectTrack::fromAudioTrack(at);
        QCOMPARE(back.kind, h.kind);
        QCOMPARE(back.path, h.path);
        QCOMPARE(back.title, h.title);
        QCOMPARE(back.enabled, h.enabled);
        QCOMPARE(back.offsetSeconds, h.offsetSeconds);
        QCOMPARE(back.hifiFormat, h.hifiFormat);
        QCOMPARE(back.hifiRateHz, h.hifiRateHz);
        QCOMPARE(back.hifiOptions, h.hifiOptions);
        ProjectTrack bad = h;
        bad.hifiFormat = "mp3";
        QVERIFY(!bad.toAudioTrack(&at, &err));
    }

    void oldProjectWithoutKind()
    {
        const QByteArray old = R"({"tdproj":1,"rf":{"path":"/a/cap.flac","format":"flac","rate_hz":40000000},
            "profile":"PAL_VHS","settings":{},
            "audio_tracks":[{"path":"/a/baseband.wav","title":"Track 1","language":"","enabled":true,"offset_seconds":0.1}],
            "range":{},"markers":[],"playhead":0})";
        const QString path = m_dir.filePath("old.tdproj");
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(old);
        f.close();
        Project p;
        QString err;
        QVERIFY2(Project::load(path, &p, &err), qPrintable(err));
        QCOMPARE(p.tracks.size(), 1);
        QVERIFY(!p.tracks[0].isHiFi());
        QCOMPARE(p.tracks[0].kind, QStringLiteral("sidecar"));
        QCOMPARE(p.tracks[0].path, QStringLiteral("/a/baseband.wav"));
        QCOMPARE(p.tracks[0].offsetSeconds, 0.1);
        AudioTrack at;
        QVERIFY(p.tracks[0].toAudioTrack(&at, &err));
        QCOMPARE(at.kind, AudioTrackKind::Sidecar);
    }

    void jobSpecRoundTrip()
    {
        Project p;
        p.rfPath = m_video;
        p.format = "u8";
        p.rfHz = 40e6;
        p.profile = "PAL_VHS";
        ProjectTrack h;
        h.kind = "hifi";
        h.path = m_hifi;
        h.title = "HiFi";
        h.hifiFormat = "s8";
        h.hifiRateHz = 5e6;
        h.hifiOptions = QJsonObject{{"head_switch_interpolation", false}};
        p.tracks = {h};
        ExportRange r;
        r.in = 4000000;
        r.out = 16000000;
        // Through JSON text, as in a queue file.
        const QJsonObject spec = QJsonDocument::fromJson(QJsonDocument(makeJobSpec(p, r, "/tmp/out.mkv")).toJson()).object();
        JobContext ctx;
        QString err;
        QVERIFY2(openJobContext(spec, &ctx, &err), qPrintable(err));
        QCOMPARE(ctx.export_.tracks.size(), 1);
        const AudioTrack &t = ctx.export_.tracks[0];
        QVERIFY(t.isHiFi());
        QCOMPARE(t.title, QStringLiteral("HiFi"));
        QCOMPARE(t.hifi.rfHz, 5e6);
        QCOMPARE(t.hifi.options, h.hifiOptions);
        auto *src = dynamic_cast<HiFiSource *>(t.source.get());
        QVERIFY(src);
        // PAL_VHS: the standard follows the 625-line video.
        QCOMPARE(src->effectiveOptions().value("standard").toString(), QStringLiteral("pal"));
        QCOMPARE(ctx.export_.range.in, r.in);
        QCOMPARE(ctx.export_.range.out, r.out);
        // A job whose HiFi track cannot open fails with a message.
        QJsonObject broken = spec;
        QJsonObject proj = broken["project"].toObject();
        QJsonArray tracks = proj["audio_tracks"].toArray();
        QJsonObject t0 = tracks[0].toObject();
        QJsonObject hj = t0["hifi"].toObject();
        hj["rate_hz"] = 0;
        t0["hifi"] = hj;
        tracks[0] = t0;
        proj["audio_tracks"] = tracks;
        broken["project"] = proj;
        JobContext ctx2;
        QVERIFY(!openJobContext(broken, &ctx2, &err));
    }
};

QTEST_MAIN(TestHiFi)
#include "test_hifi.moc"
