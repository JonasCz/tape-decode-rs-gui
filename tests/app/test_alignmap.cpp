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
    void renderInBatchesMatchesContinuous()
    {
        // The export renders spans per batch of frames, without the location
        // of the field after a batch. On a tape off nominal speed that must
        // neither restart the converter (a click every batch) nor let the
        // estimated lengths add up to an A/V drift.
        auto src = std::make_shared<ToneSource>(78125, 2, 78125 * 30, 1000.0);
        AlignParams p;
        AlignMap m(p, 78125);
        const int n = 1000;
        QVector<quint64> locs;
        // ~0.19 % slow tape with a wow of a few hundred RF samples per field
        for (int i = 0; i < n; ++i)
            locs << quint64(40000000 + qint64(i) * 801500 + std::llround(20000.0 * std::sin(i / 9.0)));
        QVector<float> whole, batched;
        {
            FieldAudioRenderer r(src);
            for (const auto &s : m.spans(locs, 0, 0))
                r.render(s, whole);
        }
        {
            FieldAudioRenderer r(src);
            const int batch = 32;
            for (int b = 0; b < n; b += batch) {
                const QVector<quint64> part = locs.mid(b, batch);
                for (const auto &s : m.spans(part, 0, b, b > 0 ? locs[b - 1] : 0))
                    r.render(s, batched);
            }
        }
        QCOMPARE(batched.size(), whole.size());
        double err = 0, ref = 0;
        for (int i = 480 * 2; i < whole.size(); ++i) {
            err += std::pow(batched[i] - whole[i], 2);
            ref += whole[i] * whole[i];
        }
        const double snr = 10 * std::log10(ref / std::max(1e-30, err));
        qDebug() << "batched vs continuous SNR" << snr << "dB";
        QVERIFY(snr > 40);
    }
    void renderDoesNotDriftOverLongRuns()
    {
        // Thousands of fields of jittery spacing: the rendered audio must stay
        // where the spans put it, not slowly drift away.
        const double rate = 48000, f = 10.0;
        auto src = std::make_shared<ToneSource>(rate, 1, qint64(rate * 1000), f);
        AlignParams p;
        AlignMap m(p, rate);
        const int n = 20000;
        QVector<quint64> locs;
        quint32 seed = 1;
        for (int i = 0; i < n; ++i) {
            seed = seed * 1664525u + 1013904223u;
            const double jitter = (double(seed >> 8) / double(1 << 24) - 0.5) * 4000.0;
            locs << quint64(40000000 + qint64(i) * 801500 + std::llround(20000.0 * std::sin(i / 9.0) + jitter));
        }
        const auto spans = m.spans(locs, 0, 0);
        FieldAudioRenderer r(src);
        QVector<float> out;
        for (const auto &s : spans)
            r.render(s, out);
        // Time error over fields [a, b): fit the phase offset of the tone.
        auto offsetMs = [&](int a, int b) {
            double num = 0, den = 0;
            qint64 j = 0;
            for (int k = 0; k < a; ++k)
                j += spans[k].outLen;
            for (int k = a; k < b; ++k) {
                const auto &s = spans[k];
                for (int u = 0; u < s.outLen; ++u, ++j) {
                    const double th = 2 * M_PI * f * (s.srcStart + s.srcLen * u / s.outLen) / rate;
                    num += (out[j] - 0.5 * std::sin(th)) * std::cos(th);
                    den += 0.5 * std::cos(th) * std::cos(th);
                }
            }
            return num / den / (2 * M_PI * f) * 1000.0;
        };
        const double start = offsetMs(50, 250), end = offsetMs(n - 200, n);
        qDebug() << "offset start" << start << "ms end" << end << "ms";
        QVERIFY(std::abs(end - start) < 0.05);
    }
    static QVector<quint64> locate(const QVector<QPair<double, bool>> &fields)
    {
        // Fields given in field slots (800000 RF samples) and duplicate flags.
        FieldAudioLocator l(800000);
        for (const auto &f : fields)
            l.push(quint64(std::llround((10 + f.first) * 800000)), f.second);
        l.finish();
        QVector<quint64> out;
        for (int i = 0; i < l.resolved(); ++i)
            out << quint64(std::llround(double(l.at(i)) / 800000 - 10));
        return out;
    }
    void locatorRegular()
    {
        QCOMPARE(locate({{0, false}, {1, false}, {2, false}, {3, false}}), (QVector<quint64>{0, 1, 2, 3}));
    }
    void locatorSkipBeforeDuplicate()
    {
        // tape-decode on a skipped field: the next field (order flipped), then
        // a duplicate of an earlier one, then the stream goes on. Four output
        // fields over four field slots: consecutive slots.
        QCOMPARE(locate({{0, false}, {1, false}, {3, false}, {1, true}, {4, false}, {5, false}}),
                 (QVector<quint64>{0, 1, 2, 3, 4, 5}));
    }
    void locatorSkipAfterDuplicate()
    {
        QCOMPARE(locate({{0, false}, {1, false}, {2, false}, {1, true}, {4, false}, {5, false}}),
                 (QVector<quint64>{0, 1, 2, 3, 4, 5}));
    }
    void locatorRealGapKeepsPositions()
    {
        // A field missing without a duplicate: audio follows the video (skips).
        QCOMPARE(locate({{0, false}, {1, false}, {3, false}, {4, false}, {5, false}}),
                 (QVector<quint64>{0, 1, 3, 4, 5}));
        // A long no-signal gap.
        QCOMPARE(locate({{0, false}, {1, false}, {40, false}, {41, false}}), (QVector<quint64>{0, 1, 40, 41}));
    }
    void locatorDuplicateWithoutSkip()
    {
        // A duplicate with no slot to fill: it takes the next slot (the
        // following field then repeats that slot's audio, as decoded).
        QCOMPARE(locate({{0, false}, {1, false}, {1, true}, {2, false}, {3, false}}),
                 (QVector<quint64>{0, 1, 2, 2, 3}));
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
