// Audio waveform/meter "top level" zoom buttons: stepping, limits, enabled
// state, signal, and that the widget still renders.
#include <QTest>

#include <QApplication>
#include <QSignalSpy>
#include <QToolButton>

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
        auto buttons = w.findChildren<QToolButton *>();
        QCOMPARE(buttons.size(), 3);
        QToolButton *out = buttons[0], *in = buttons[1], *reset = buttons[2];
        for (auto *b : buttons)
            if (b->text() == QStringLiteral("−"))
                out = b;
            else if (b->text() == QStringLiteral("+"))
                in = b;
            else
                reset = b;
        QSignalSpy spy(&w, &AudioWaveform::topDbChanged);

        QCOMPARE(w.topDb(), 0.0);
        QVERIFY(!out->isEnabled());
        QVERIFY(!reset->isEnabled());
        QVERIFY(in->isEnabled());
        w.zoomOut(); // clamped at 0 dB
        QCOMPARE(w.topDb(), 0.0);
        QCOMPARE(spy.size(), 0);

        in->click();
        QCOMPARE(w.topDb(), -6.0);
        QVERIFY(out->isEnabled());
        QVERIFY(reset->isEnabled());
        QVERIFY(in->toolTip().contains(QStringLiteral("-6")));
        for (int i = 0; i < 20; ++i)
            in->click();
        QCOMPARE(w.topDb(), AudioWaveform::kTopFloorDb);
        QVERIFY(!in->isEnabled());
        QVERIFY(w.grab().width() > 0); // renders at the floor
        out->click();
        QCOMPARE(w.topDb(), AudioWaveform::kTopFloorDb + 6);
        reset->click();
        QCOMPARE(w.topDb(), 0.0);
        QVERIFY(!reset->isEnabled());
        w.setTopDb(-100);
        QCOMPARE(w.topDb(), AudioWaveform::kTopFloorDb);
        w.setTopDb(5);
        QCOMPARE(w.topDb(), 0.0);
        QCOMPARE(spy.size(), 8 + 1 + 1 + 1 + 1); // 0 -> -48 in 8 steps, out, reset, floor, 0
    }
};

QTEST_MAIN(TestAudioWaveform)
#include "test_audiowaveform.moc"
