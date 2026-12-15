// UI-thread cost of the widgets that repaint per frame or on window
// activation (scopes, video view, timeline) and of the preview renderer's
// settings changes, measured on synthetic PAL frames. Prints timings (run
// with -v1 or look at the "PERF" lines) and checks only behaviour, so it
// does not fail on slow machines.
#include <QTest>

#include <QApplication>
#include <QElapsedTimer>
#include <QPainter>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QFile>

#include <cmath>

#include "engine/chromarenderer.h"
#include "engine/fieldindex.h"
#include "engine/tdcore.h"
#include "widgets/scopes.h"
#include "widgets/timeline.h"
#include "widgets/videoview.h"

namespace {

VideoParams palParams()
{
    VideoParams vp;
    vp.system = QStringLiteral("PAL");
    vp.colorSystem = QStringLiteral("PAL");
    vp.fieldWidth = 1135;
    vp.fieldHeight = 313;
    vp.sampleRate = 17734475;
    vp.black16bIre = 16384;
    vp.white16bIre = 54016;
    vp.blanking16bIre = 16384;
    vp.colourBurstStart = 98;
    vp.colourBurstEnd = 138;
    vp.activeVideoStart = 185;
    vp.activeVideoEnd = 1107;
    vp.rfSamplesPerField = 800000;
    vp.hasChroma = true;
    return vp;
}

// A frame with a luma ramp and a 4fsc subcarrier on the chroma plane (the
// densest line-scope trace there is).
FramePtr makeFrame(const VideoParams &vp, int n)
{
    auto frame = std::make_shared<Frame>();
    FieldPtr fields[2];
    for (int k = 0; k < 2; ++k) {
        auto f = std::make_shared<FieldData>();
        f->seqNo = n * 2 + k + 1;
        f->isFirstField = k == 0;
        f->fieldPhaseId = ((n * 2 + k) % 8) + 1;
        f->syncConf = 100;
        f->fileLoc = quint64(f->seqNo) * 800000;
        QVector<quint16> luma(vp.fieldWidth * vp.fieldHeight), chroma(vp.fieldWidth * vp.fieldHeight);
        for (int y = 0; y < vp.fieldHeight; ++y)
            for (int x = 0; x < vp.fieldWidth; ++x) {
                const size_t i = size_t(y) * vp.fieldWidth + x;
                luma[i] = quint16(16384 + (x * 37000) / vp.fieldWidth + (n % 7) * 100);
                chroma[i] = quint16(32768 + 9000 * std::sin(x * M_PI / 2 + y * 0.3 + n));
            }
        f->luma = luma;
        f->chroma = chroma;
        f->dropouts.append(DropoutSpan{50, 300, 340});
        fields[k] = f;
    }
    frame->first = fields[0];
    frame->second = fields[1];
    frame->begin = fields[0]->fileLoc;
    frame->end = fields[1]->fileLoc + 800000;
    return frame;
}

QImage makeRgb(const VideoParams &vp, int n)
{
    QImage img(vp.fieldWidth, vp.fieldHeight * 2, QImage::Format_RGB888);
    for (int y = 0; y < img.height(); ++y) {
        uchar *row = img.scanLine(y);
        for (int x = 0; x < img.width(); ++x) {
            row[x * 3] = uchar((x + n) & 255);
            row[x * 3 + 1] = uchar((y * 2) & 255);
            row[x * 3 + 2] = uchar((x ^ y) & 255);
        }
    }
    return img;
}

// Mean ms of `body` over `rounds` runs.
template <typename F> double timeMs(int rounds, F body)
{
    QElapsedTimer t;
    t.start();
    for (int i = 0; i < rounds; ++i)
        body(i);
    return double(t.nsecsElapsed()) / 1e6 / rounds;
}

void report(const char *what, double ms)
{
    qInfo("PERF %-48s %8.3f ms", what, ms);
}

// Paint a widget as an expose would (repaint() runs paintEvent synchronously).
double paintMs(QWidget *w, int rounds)
{
    return timeMs(rounds, [w](int) { w->repaint(); });
}

} // namespace

class TestUiPerf : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        // ScopesPanel remembers its view: not in the user's settings.
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("tdgui-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_uiperf"));
    }

    void scopes()
    {
        const VideoParams vp = palParams();
        QVector<FramePtr> frames;
        QVector<QImage> images;
        for (int i = 0; i < 8; ++i) {
            frames << makeFrame(vp, i);
            images << makeRgb(vp, i);
        }
        auto input = [&](int i) {
            ScopeInput in;
            in.frame = frames[i % frames.size()];
            in.rgb = images[i % images.size()];
            in.params = vp;
            return in;
        };

        LineScopePanel line;
        line.resize(420, 360);
        line.show();
        QVERIFY(QTest::qWaitForWindowExposed(&line));
        line.setLine(100); // (no line is chosen at first)
        line.setInput(input(0));
        report("line scope: setInput + paint (per frame)", timeMs(40, [&](int i) {
                   line.setInput(input(i));
                   line.scope()->repaint();
               }));
        report("line scope: repaint (expose)", paintMs(line.scope(), 40));

        WaveformPanel wave;
        wave.resize(420, 360);
        wave.show();
        QVERIFY(QTest::qWaitForWindowExposed(&wave));
        report("waveform: setInput + paint (per frame)", timeMs(20, [&](int i) {
                   wave.setInput(input(i));
                   wave.scope()->repaint();
                   QTest::qWait(0);
               }));
        wave.scope()->waitForTrace();
        report("waveform: repaint (expose)", paintMs(wave.scope(), 40));

        VectorscopePanel vec;
        vec.resize(420, 360);
        vec.show();
        QVERIFY(QTest::qWaitForWindowExposed(&vec));
        report("vectorscope: setInput + paint (per frame)", timeMs(20, [&](int i) {
                   vec.setInput(input(i));
                   vec.scope()->repaint();
                   QTest::qWait(0);
               }));
        vec.scope()->waitForTrace();
        report("vectorscope: repaint (expose)", paintMs(vec.scope(), 40));

        // The dock's default view: waveform over vectorscope, both fed.
        ScopesPanel panel;
        panel.setView(ScopesPanel::View::WaveformAndVectorscope);
        panel.resize(380, 900);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        QVERIFY(panel.waveform()->isVisible() && panel.vectorscope()->isVisible() && !panel.lineScope()->isVisible());
        // Stacked: the vectorscope square under the waveform; side by side when wide.
        QVERIFY(panel.vectorscope()->geometry().top() >= panel.waveform()->geometry().bottom());
        QVERIFY(std::abs(panel.vectorscope()->scope()->width() - panel.vectorscope()->scope()->height()) <= 2);
        report("waveform + vectorscope: setInput + paint (per frame)", timeMs(20, [&](int i) {
                   panel.setInput(input(i));
                   panel.repaint();
                   QTest::qWait(0);
               }));
        panel.waveform()->scope()->waitForTrace();
        panel.vectorscope()->scope()->waitForTrace();
        report("waveform + vectorscope: repaint (expose)", paintMs(&panel, 40));
        panel.resize(1000, 380);
        QTest::qWait(0);
        QVERIFY(panel.vectorscope()->geometry().left() >= panel.waveform()->geometry().right());
        // Clicking a picture line switches to the line scope and feeds it.
        panel.showLine(120);
        QCOMPARE(panel.view(), ScopesPanel::View::LineScope);
        QCOMPARE(panel.lineScope()->scope()->line(), 120);
    }

    void videoView()
    {
        const VideoParams vp = palParams();
        VideoView view;
        view.resize(1400, 1000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        const FramePtr frame = makeFrame(vp, 0);
        const QImage img = makeRgb(vp, 0);
        view.setFrame(frame, img, vp);
        QVector<QImage> imgs;
        for (int i = 0; i < 4; ++i)
            imgs << makeRgb(vp, i);
        report("video view: setFrame + paint (per frame)", timeMs(20, [&](int i) {
                   view.setFrame(frame, imgs[i % imgs.size()], vp);
                   view.repaint();
               }));
        QTest::qWait(300); // the scaled picture is made on a worker thread
        view.repaint();
        report("video view: repaint (expose)", paintMs(&view, 40));
    }

    void timeline()
    {
        FieldIndex index;
        const double spf = 800000;
        const int fields = 180000; // one hour of PAL, fully decoded
        index.clear(quint64(fields * spf), spf);
        for (int i = 0; i < fields; ++i) {
            FieldSummary s;
            s.fileLoc = quint64(i * spf);
            s.isFirstField = i % 2 == 0;
            s.syncConf = (i % 997) == 0 ? 10 : 100;
            s.bPsnr = 30 + (i % 50) * 0.2f;
            index.addField(s);
        }
        QApplication::processEvents();
        Timeline tl;
        tl.setIndex(&index);
        tl.setLength(quint64(fields * spf), 40e6);
        tl.resize(1400, 90);
        tl.show();
        QVERIFY(QTest::qWaitForWindowExposed(&tl));
        report("timeline: repaint (expose)", paintMs(&tl, 20));
        report("timeline: setPlayhead + paint (per frame)", timeMs(20, [&](int i) {
                   tl.setPlayhead(quint64((1000 + i) * 2 * spf));
                   tl.repaint();
               }));
    }

    void specCreate()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("blank.u8"));
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QByteArray(4 << 20, char(128)));
        f.close();
        QString err;
        td::SourcePtr src = td::Source::open(path, td::InputFormat::U8, 40e6, &err);
        QVERIFY2(src, qPrintable(err));
        for (const char *opts : {"{}", "{\"skip_chroma\":true}"}) {
            const double ms = timeMs(3, [&](int) {
                QVERIFY(td::Spec::create(src, QStringLiteral("PAL_VHS"), QByteArray(opts), &err));
            });
            report(qPrintable(QStringLiteral("Spec::create PAL_VHS %1").arg(QLatin1String(opts))), ms);
        }
    }

    void rendererSettingsChange()
    {
        const VideoParams vp = palParams();
        QVector<FramePtr> frames;
        for (int i = 0; i < 5; ++i)
            frames << makeFrame(vp, i);
        for (const QString &decoder : {QStringLiteral("pal2d"), QStringLiteral("transform2d"), QStringLiteral("transform3d")}) {
            ChromaOptions opts;
            opts.decoder = decoder;
            RenderSettings rs;
            double construct = 0, first = 0, next = 0;
            for (int round = 0; round < 3; ++round) {
                opts.chromaGain = 1.0 + round * 0.1;
                QElapsedTimer t;
                t.start();
                ChromaRenderer r(opts, QStringLiteral("none"), DropoutCorrectorOptions{});
                construct += t.nsecsElapsed() / 1e6;
                t.restart();
                r.render(frames, 2, vp, rs);
                first += t.nsecsElapsed() / 1e6;
                t.restart();
                r.render(frames, 2, vp, rs);
                next += t.nsecsElapsed() / 1e6;
                QVERIFY2(r.lastError().isEmpty(), qPrintable(r.lastError()));
            }
            report(qPrintable(decoder + QStringLiteral(": new ChromaRenderer")), construct / 3);
            report(qPrintable(decoder + QStringLiteral(": first render (configure)")), first / 3);
            report(qPrintable(decoder + QStringLiteral(": next render")), next / 3);
        }
    }
};

QTEST_MAIN(TestUiPerf)
#include "test_uiperf.moc"
