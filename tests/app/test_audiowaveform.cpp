// Audio waveform/meter "top level" zoom: stepping, limits, signal, and that the
// widget still renders.
#include <QTest>

#include <QApplication>
#include <QSignalSpy>

#include "audio/audioengine.h"
#include "widgets/audiowaveform.h"

class TestAudioWaveform : public QObject
{
    Q_OBJECT
private slots:
    void zoomSteps()
    {
        AudioEngine audio;
        AudioWaveform w(&audio);
        w.resize(600, 80);
        w.show();
        QSignalSpy spy(&w, &AudioWaveform::topDbChanged);

        QCOMPARE(w.topDb(), 0.0);
        w.zoomOut(); // clamped at 0 dB
        QCOMPARE(w.topDb(), 0.0);
        QCOMPARE(spy.size(), 0);

        w.zoomIn();
        QCOMPARE(w.topDb(), -6.0);
        QCOMPARE(spy.size(), 1);
        QCOMPARE(spy.last().first().toDouble(), -6.0);
        for (int i = 0; i < 20; ++i)
            w.zoomIn();
        QCOMPARE(w.topDb(), AudioWaveform::kTopFloorDb);
        QVERIFY(w.grab().width() > 0); // renders at the floor
        w.zoomOut();
        QCOMPARE(w.topDb(), AudioWaveform::kTopFloorDb + 6);
        w.setTopDb(0);
        QCOMPARE(w.topDb(), 0.0);
        w.setTopDb(-100);
        QCOMPARE(w.topDb(), AudioWaveform::kTopFloorDb);
        w.setTopDb(5);
        QCOMPARE(w.topDb(), 0.0);
        QCOMPARE(spy.size(), 8 + 1 + 1 + 1 + 1); // 0 -> -48 in 8 steps, out, reset, floor, 0
    }
};

QTEST_MAIN(TestAudioWaveform)
#include "test_audiowaveform.moc"
