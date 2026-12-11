// Source panel guessing (app/captureguess): format and rate from the name,
// sidecar / HiFi RF next to the capture, the file summary; and the playback
// pre-roll the playback buffer uses.
#include <QtTest>

#include <QFile>
#include <QTemporaryDir>

#include "app/captureguess.h"
#include "engine/playback.h"

using captureguess::InputGuess;

class TestCaptureGuess : public QObject
{
    Q_OBJECT
private:
    static void touch(const QString &path, qint64 size = 0)
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        if (size > 0)
            f.resize(size);
    }
private slots:
    void formatAndRateFromName()
    {
        const InputGuess g = captureguess::guessInput(QStringLiteral("/nowhere/cap_tag_8-bit_20msps.u8"), td::InputFormat::Flac, 40e6);
        QCOMPARE(g.format, td::InputFormat::U8);
        QCOMPARE(g.rfHz, 20e6);
        QCOMPARE(g.from, InputGuess::From::Name);
    }
    void formatWithoutRateKeepsTheRate()
    {
        const InputGuess g = captureguess::guessInput(QStringLiteral("/nowhere/slice.s16"), td::InputFormat::Flac, 28.636e6);
        QCOMPARE(g.format, td::InputFormat::S16LE);
        QCOMPARE(g.rfHz, 28.636e6);
        QCOMPARE(g.from, InputGuess::From::NameNoRate);
        QVERIFY(!captureguess::hintText(g, QStringLiteral("slice.s16")).isEmpty());
    }
    void nothingGuessedKeepsTheLastValues()
    {
        const InputGuess g = captureguess::guessInput(QStringLiteral("/nowhere/capture.xyz"), td::InputFormat::U8, 33e6);
        QCOMPARE(g.format, td::InputFormat::U8);
        QCOMPARE(g.rfHz, 33e6);
        QCOMPARE(g.from, InputGuess::From::Nothing);
        QVERIFY(captureguess::hintText(g, QString()).isEmpty());
    }
    void sidecarAndHiFiNextToTheCapture()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString rf = dir.filePath(QStringLiteral("rfA_cap_12-bit.flac"));
        touch(rf);
        touch(dir.filePath(QStringLiteral("other_audio_ch1.wav")));
        touch(dir.filePath(QStringLiteral("cap_headswitch_audio_ch3.wav")));
        touch(dir.filePath(QStringLiteral("cap_stereo_ch1_ch2.wav")));
        touch(dir.filePath(QStringLiteral("cap_hifi_rf_16-bit_8.000msps.flac")));
        QCOMPARE(QFileInfo(captureguess::guessSidecar(rf)).fileName(), QStringLiteral("cap_stereo_ch1_ch2.wav"));
        QCOMPARE(QFileInfo(captureguess::guessHiFi(rf)).fileName(), QStringLiteral("cap_hifi_rf_16-bit_8.000msps.flac"));
        // The HiFi capture itself has no HiFi partner.
        QVERIFY(captureguess::guessHiFi(dir.filePath(QStringLiteral("cap_hifi_rf_16-bit_8.000msps.flac"))).isEmpty());
        QVERIFY(captureguess::guessSidecar(QString()).isEmpty());
    }
    void anotherCapturesAudioIsNeverTaken()
    {
        // Two captures in one folder, only the first with audio: the second
        // gets none (not the first one's), the first keeps its own.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString first = dir.filePath(QStringLiteral("tape1_vhs_8-bit_40msps.u8"));
        const QString second = dir.filePath(QStringLiteral("tape2_vhs_8-bit_40msps.u8"));
        touch(first);
        touch(second);
        touch(dir.filePath(QStringLiteral("tape1_stereo_ch1_ch2.wav")));
        touch(dir.filePath(QStringLiteral("tape1_hifi_rf_16-bit_8.000msps.flac")));
        QCOMPARE(QFileInfo(captureguess::guessSidecar(first)).fileName(), QStringLiteral("tape1_stereo_ch1_ch2.wav"));
        QCOMPARE(QFileInfo(captureguess::guessHiFi(first)).fileName(), QStringLiteral("tape1_hifi_rf_16-bit_8.000msps.flac"));
        QVERIFY(captureguess::guessSidecar(second).isEmpty());
        QVERIFY(captureguess::guessHiFi(second).isEmpty());
        // Audio named after no capture still goes with either.
        touch(dir.filePath(QStringLiteral("baseband.wav")));
        QCOMPARE(QFileInfo(captureguess::guessSidecar(second)).fileName(), QStringLiteral("baseband.wav"));
    }
    void headSwitchIsNeverASidecar()
    {
        QTemporaryDir dir;
        const QString rf = dir.filePath(QStringLiteral("cap.u8"));
        touch(rf);
        touch(dir.filePath(QStringLiteral("cap_headswitch_audio_ch3.wav")));
        QVERIFY(captureguess::guessSidecar(rf).isEmpty());
    }
    void summaryShowsTheDuration()
    {
        QTemporaryDir dir;
        const QString rf = dir.filePath(QStringLiteral("cap.s16"));
        touch(rf, 4000000); // 2 M samples of s16le at 1 MHz: 2 s
        const QString s = captureguess::fileSummary(rf, td::InputFormat::S16LE, 1e6);
        QVERIFY2(s.contains(QStringLiteral("0:00:02")), qPrintable(s));
        QVERIFY(captureguess::fileSummary(dir.filePath(QStringLiteral("missing.u8")), td::InputFormat::U8, 1e6).isEmpty());
    }
    void bytesPerSample()
    {
        QCOMPARE(captureguess::bytesPerSample(td::InputFormat::U8), 1);
        QCOMPARE(captureguess::bytesPerSample(td::InputFormat::S16LE), 2);
        QCOMPARE(captureguess::bytesPerSample(td::InputFormat::F32LE), 4);
        QCOMPARE(captureguess::bytesPerSample(td::InputFormat::Flac), 0);
    }
    void preRollIsAdaptive()
    {
        // Decoding at half speed: half of the 10 s buffer (plus margin) up front.
        const int half = PlaybackController::preRollFrames(10, 25, 12.5);
        QVERIFY(half > 125 && half < 250);
        // Not decoding at all (unknown speed): the whole buffer.
        QCOMPARE(PlaybackController::preRollFrames(10, 25, 0), 252);
        // Faster than real time: a few frames (0.2 s).
        QCOMPARE(PlaybackController::preRollFrames(10, 25, 100), 5);
    }
};

QTEST_MAIN(TestCaptureGuess)
#include "test_captureguess.moc"
