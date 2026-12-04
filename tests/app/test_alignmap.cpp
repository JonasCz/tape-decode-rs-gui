// AlignMap / FieldAudioRenderer unit tests (plan §7 "Audio alignment").
#include <QtTest>

#include <cmath>

#include "audio/alignmap.h"

class TestAlignMap : public QObject
{
    Q_OBJECT
private slots:
    void outLenPal()
    {
        AlignParams p;
        AlignMap m(p, 78125);
        for (int i = 0; i < 100; ++i)
            QCOMPARE(m.outLen(i), 960);
    }
    void outLenNtscSumsExactly()
    {
        AlignParams p;
        p.fieldRate = 60000.0 / 1001.0;
        AlignMap m(p, 78125);
        qint64 total = 0;
        for (int i = 0; i < 6000; ++i)
            total += m.outLen(i);
        // 6000 fields = 100.1 s -> 4804800 samples
        QCOMPARE(total, qint64(4804800));
    }
    void spansRegular()
    {
        AlignParams p; // 40 MHz, 50 fields/s -> 800000 RF samples per field
        AlignMap m(p, 78125);
        QVector<quint64> locs;
        for (int i = 0; i < 10; ++i)
            locs << quint64(8000000 + i * 800000);
        const auto spans = m.spans(locs, 8000000 + 10 * 800000, 0);
        QCOMPARE(spans.size(), 10);
        for (int i = 0; i < 10; ++i) {
            QCOMPARE(spans[i].srcStart, (8000000.0 + i * 800000) / 512.0);
            QCOMPARE(spans[i].srcLen, 1562.5);
            QVERIFY(spans[i].sectionStart == (i == 0));
        }
    }
    void spansWithGapAndDuplicate()
    {
        AlignParams p;
        AlignMap m(p, 78125);
        // field 3 is followed by a gap (no-signal), field 5 duplicates field 4's location
        QVector<quint64> locs{0, 800000, 1600000, 2400000, 9000000, 9000000, 9800000};
        const auto spans = m.spans(locs, 10600000, 0, 0);
        QCOMPARE(spans[3].srcLen, 1562.5);       // gap -> nominal length
        QVERIFY(spans[4].sectionStart);          // section break after the gap
        QVERIFY(spans[5].sectionStart);          // duplicate (delta 0) breaks too
        QCOMPARE(spans[5].srcStart, spans[4].srcStart); // duplicate repeats audio
        QCOMPARE(spans[4].srcLen, 1562.5);       // delta 0 to the duplicate -> nominal
    }
    void offsetNudge()
    {
        AlignParams p;
        p.offsetSeconds = 0.01;
        AlignMap m(p, 78125);
        QCOMPARE(m.rfToSource(40e6), 78125.0 - 781.25);
    }
    void renderToneContinuous()
    {
        // 1 kHz tone at 78125 Hz resampled per field to 48 kHz must stay a clean 1 kHz tone.
        auto src = std::make_shared<ToneSource>(78125, 2, 78125 * 10, 1000.0);
        AlignParams p;
        AlignMap m(p, 78125);
        QVector<quint64> locs;
        for (int i = 0; i < 100; ++i)
            locs << quint64(40000000 + i * 800000); // start at 1 s
        const auto spans = m.spans(locs, 40000000 + 100 * 800000, 0);
        FieldAudioRenderer r(src);
        QVector<float> out;
        for (const auto &s : spans)
            r.render(s, out);
        QCOMPARE(out.size(), 100 * 960 * 2);
        // Compare with the ideal tone after the converter settled (skip 10 ms).
        double err = 0, ref = 0;
        for (int i = 480; i < 96000; ++i) {
            const double t = 1.0 + i / 48000.0;
            const double ideal = 0.5 * std::sin(2 * M_PI * 1000.0 * t);
            err += std::pow(out[i * 2] - ideal, 2);
            ref += ideal * ideal;
        }
        const double snr = 10 * std::log10(ref / err);
        qDebug() << "tone SNR" << snr << "dB";
        QVERIFY(snr > 60);
    }
    void rangeTrimLength()
    {
        // R12: audio of an exported range is exactly frames * samples-per-frame.
        auto src = std::make_shared<ToneSource>(78125, 2, 78125 * 75, 440.0);
        AlignParams p;
        AlignMap m(p, 78125);
        QVector<quint64> locs;
        for (int i = 0; i < 250; ++i)
            locs << quint64(400000000 + i * 800300); // slightly fast tape
        const auto spans = m.spans(locs, 400000000 + 250 * 800300, 0);
        FieldAudioRenderer r(src);
        QVector<float> out;
        for (const auto &s : spans)
            r.render(s, out);
        QCOMPARE(out.size() / 2, 125 * 1920);
    }
};

QTEST_MAIN(TestAlignMap)
#include "test_alignmap.moc"
