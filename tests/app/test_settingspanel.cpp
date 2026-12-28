// Settings panel: changed count, "Changed Only" filter, copy text / command
// line; inverted and machine-level settings; tape profile names (System +
// Format); presets.
#include <QAction>
#include <QCheckBox>
#include <QWheelEvent>
#include <cmath>
#include <QComboBox>
#include <QJsonDocument>
#include <QAbstractItemView>
#include <QUuid>
#include <QLabel>
#include <QMessageBox>
#include <QSignalSpy>
#include <QSemaphore>
#include <QStandardPaths>
#include <QTabWidget>
#include <QtTest>
#include <QToolButton>

#include "app/profiles.h"
#include "app/sourcepanel.h"
#include "app/project.h"
#include "app/mainwindow.h"
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QTemporaryDir>
#include "engine/tdcore.h"
#include "engine/previewengine.h"
#include "widgets/rfspectrum.h"
#include "widgets/videoview.h"
#include "settings/preferencesdialog.h"
#include "settings/settingsmodel.h"
#include "settings/settingspanel.h"
#include "settings/spinboxes.h"
#include "settings/stageoptions.h"
#include "stages/chromastage.h"

class SettingsPanelTest : public QObject
{
    Q_OBJECT
private slots:
    void rfProfileExport()
    {
        SettingsModel model;
        model.loadBuiltinSchemas();
        model.setValue("video_lpf_extra", 5250000);
        model.setValue("video_bpf_low", 610000);
        model.setValue("video_bpf_high", 8000000);
        model.setValue("video_bpf_order", 4);
        model.setValue("video_rf_peak_gain", 0);
        const auto options = QJsonDocument(model.changedValues("decoder")).toJson();
        QString error;
        const auto json = td::exportProfileJson("PAL_VHS", options, 20e6, &error);
        QVERIFY2(!json.isEmpty(), qPrintable(error));
        const auto profile = QJsonDocument::fromJson(json).object();
        QVERIFY(!profile.contains("format") && !profile.contains("tdpreset"));
        QVERIFY(profile.value("sys_params").isObject());
        const auto params = profile.value("decoder_params").toObject();
        QCOMPARE(params.value("video_lpf_extra").toInt(), 5250000);
        QVERIFY(params.value("video_rf_peak").isNull());

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile file(dir.filePath("tuned.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(json), json.size());
        file.close();
        const auto defaults = QJsonDocument::fromJson(td::profileDefaultsJson(file.fileName())).object();
        QCOMPARE(defaults.value("video_bpf_low").toInt(), 610000);
        QCOMPARE(defaults.value("video_lpf_extra").toInt(), 5250000);
        QVERIFY(td::exportProfileJson("PAL_SVHS", R"({"video_bpf_high":8000000})", 20e6, &error).isEmpty());
        QVERIFY(!error.isEmpty());
    }

    void customRfProfileExport()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile file(dir.filePath("custom.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        // A standalone custom profile with a nested filter, an explicit null and a fractional carrier.
        QString error;
        auto expected = QJsonDocument::fromJson(td::exportProfileJson("PAL_VHS", "{}", 20e6, &error)).object();
        QVERIFY2(!expected.isEmpty(), qPrintable(error));
        auto params = expected.value("decoder_params").toObject();
        params.insert("video_bpf", QJsonObject{{"low", 500000}, {"high", 6500000}, {"order", 8}});
        params.insert("video_rf_peak", QJsonValue::Null);
        params.insert("color_under_carrier", 629370.6293706294);
        params.insert("video_lpf_extra", 5900000);
        expected.insert("decoder_params", params);
        const auto bytes = QJsonDocument(expected).toJson();
        QCOMPARE(file.write(bytes), bytes.size());
        file.close();

        const auto path = file.fileName();
        const auto unchanged = td::exportProfileJson(path, "{}", 20e6, &error);
        QVERIFY2(!unchanged.isEmpty(), qPrintable(error));
        QCOMPARE(QJsonDocument::fromJson(unchanged).object(), expected);
        params.insert("video_lpf_extra", 5750000);
        expected.insert("decoder_params", params);
        const auto tuned = td::exportProfileJson(path, R"({"video_lpf_extra":5750000})", 20e6, &error);
        QCOMPARE(QJsonDocument::fromJson(tuned).object(), expected);

        for (int low : {6499999, 6500000, 6500001}) {
            const auto options = QJsonDocument(QJsonObject{{"video_bpf_low", low}}).toJson();
            const auto json = td::exportProfileJson(path, options, 20e6, &error);
            QCOMPARE(json.isEmpty(), low >= 6500000);
            if (json.isEmpty())
                QVERIFY(error.contains("video_bpf"));
        }
        const QByteArray cutoff = R"({"video_lpf_extra":12000000})";
        QVERIFY(td::exportProfileJson(path, cutoff, 20e6, &error).isEmpty());
        QVERIFY(!td::exportProfileJson(path, cutoff, 40e6, &error).isEmpty());
    }

    void rfOpeningOverride()
    {
        SettingsModel model;
        model.loadBuiltinSchemas();
        model.setProfileDefaults({{"video_lpf_extra", 6750000}});
        model.setValue("video_lpf_extra", 6750000);
        PreviewEngine engine;
        RfSpectrumWindow window(&engine, &model, nullptr);
        auto *count = window.findChild<QLabel *>("rfChangeCount");
        auto *label = window.findChild<QLabel *>("rfLabel_video_lpf_extra");
        QCOMPARE(count->text(), "0 changed");
        window.findChild<QPushButton *>("rfReset")->click();
        QCOMPARE(count->text(), "1 changed");
        QVERIFY(label->text().endsWith('*'));
        QVERIFY(label->toolTip().contains("Current: Auto"));
        QVERIFY(label->toolTip().contains("Difference: +0"));
        window.findChild<QPushButton *>("rfUndo")->click();
        QCOMPARE(count->text(), "0 changed");
        QVERIFY(!label->text().endsWith('*'));
    }

    void rfControls()
    {
        SettingsModel model;
        model.loadBuiltinSchemas();
        PreviewEngine engine;
        RfSpectrumWindow window(&engine, &model, nullptr);
        auto *low = window.findChild<QDoubleSpinBox *>("rf_video_lpf_extra");
        QVERIFY(low);
        model.setProfileDefaults({{"video_lpf_extra", 6750000}});
        QCOMPARE(low->value(), 6.75);
        window.show();
        auto *undo = window.findChild<QPushButton *>("rfUndo");
        auto *reset = window.findChild<QPushButton *>("rfReset");
        auto *redo = window.findChild<QPushButton *>("rfRedo");
        QVERIFY(undo && redo && reset && !undo->isEnabled() && !redo->isEnabled());
        low->setValue(5.25);
        auto *help = qobject_cast<QToolButton *>(window.findChild<QTabWidget *>()->cornerWidget());
        QVERIFY(help && help->isVisible());
        help->click();
        auto *guide = window.findChild<QMessageBox *>();
        QVERIFY(guide && guide->isVisible());
        QVERIFY(guide->text().contains("Space"));
        guide->close();
        QCOMPARE(low->value(), 5.25);
        low->setValue(5.5);
        QTest::keyClick(low, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(low->value(), 5.25);
        QTest::keyClick(low, Qt::Key_Y, Qt::ControlModifier);
        QCOMPARE(low->value(), 5.5);
        QVERIFY(!redo->isEnabled());
        undo->click();
        reset->click();
        QVERIFY(!redo->isEnabled());
        QCOMPARE(low->value(), 6.75);
        undo->click();
        QCOMPARE(low->value(), 5.25);
        undo->click();
        QVERIFY(!undo->isEnabled());
        QVERIFY(model.isDefault("video_lpf_extra"));
        redo->click();
        QCOMPARE(low->value(), 5.25);
        redo->click();
        QVERIFY(model.isDefault("video_lpf_extra"));
        QVERIFY(!redo->isEnabled());
        low->setValue(5.25);
        QCOMPARE(model.changedValues("decoder").value("video_lpf_extra").toInt(), 5250000);
        model.reset("video_lpf_extra");
        QCOMPARE(low->value(), 6.75);
        QVERIFY(model.isDefault("video_lpf_extra"));
    }

    void rfComparison()
    {
        const QString path = qEnvironmentVariable("TDGUI_SYNTH_SAMPLE");
        if (path.isEmpty())
            QSKIP("needs synthetic PAL VHS capture");
        QString err;
        const bool flac = path.endsWith(".flac", Qt::CaseInsensitive);
        auto src = td::Source::open(path, flac ? td::InputFormat::Flac : td::InputFormat::U8,
                                    flac ? 40e6 : 20e6, &err);
        QVERIFY2(src, qPrintable(err));
        auto spec = td::Spec::create(src, "PAL_VHS", "{}", &err);
        QVERIFY2(spec, qPrintable(err));
        SettingsModel model;
        model.loadBuiltinSchemas();
        model.setProfileDefaults(QJsonDocument::fromJson(td::profileDefaultsJson("PAL_VHS")).object());
        PreviewEngine engine;
        engine.setDecodeThreads(2);
        engine.setInput(src, spec);
        engine.seek(src->lengthSamples() / 2);
        RfSpectrumWindow window(&engine, &model, nullptr);
        window.show();
        auto *view = window.findChild<VideoView *>();
        auto *original = view->findChild<VideoView *>();
        auto *split = window.findChild<QPushButton *>("rfCompare");
        auto *hold = window.findChild<QPushButton *>("rfHold");
        auto *divider = window.findChild<QWidget *>("rfDivider");
        auto *version = window.findChild<QLabel *>("rfVersion");
        QVERIFY(original && split && hold && divider && version);
        QTRY_VERIFY_WITH_TIMEOUT(hold->isEnabled(), 30000);
        const auto opening = view->composedImage();
        QVERIFY(!opening.isNull());
        QTRY_VERIFY_WITH_TIMEOUT(engine.framesBufferedAhead() >= 2 && !engine.seekPending(), 10000);
        const auto firstSample = engine.currentFrame()->begin;
        window.findChild<QPushButton *>("rfNext")->click();
        QTRY_VERIFY_WITH_TIMEOUT(engine.currentFrame()->begin > firstSample && hold->isEnabled(), 10000);
        const auto nextOpening = view->composedImage();
        QTest::keyClick(view, Qt::Key_Left);
        QTRY_VERIFY_WITH_TIMEOUT(engine.currentFrame()->begin == firstSample && hold->isEnabled(), 10000);
        window.findChild<QDoubleSpinBox *>("rf_video_lpf_extra")->setValue(5.5);
        QVERIFY(!hold->isEnabled());
        QTRY_VERIFY_WITH_TIMEOUT(hold->isEnabled() && engine.spec() != spec, 10000);
        const auto draft = model.allValues();
        split->click();
        QTRY_VERIFY_WITH_TIMEOUT(divider->isVisible(), 10000);
        QCOMPARE(original->composedImage(), opening);
        QVERIFY(view->composedImage() != opening);
        const auto center = view->pictureRect().center().toPoint();
        QVERIFY(qAbs(divider->geometry().center().x() - center.x()) <= 1);
        const auto moved = center + QPoint(40, 0);
        QTest::mousePress(view, Qt::LeftButton, Qt::NoModifier, center);
        QTest::mouseRelease(view, Qt::LeftButton, Qt::NoModifier, moved);
        QCOMPARE(divider->geometry().center().x(), moved.x());
        QCOMPARE(original->mask().boundingRect().width(), moved.x());
        QTest::keyPress(view, Qt::Key_Space);
        QVERIFY(!divider->isVisible() && original->isVisible() && original->mask().isEmpty());
        QCOMPARE(version->text(), "Original");
        QTest::keyRelease(view, Qt::Key_Space);
        QVERIFY(divider->isVisible());
        window.setPlaying(true);
        QVERIFY(!split->isEnabled() && !original->isVisible());
        window.setPlaying(false);
        QVERIFY(divider->isVisible());

        const auto start = engine.currentFrame()->begin;
        QTest::keyClick(view, Qt::Key_Right);
        QTRY_VERIFY_WITH_TIMEOUT(engine.currentFrame()->begin > start && divider->isVisible(), 10000);
        QCOMPARE(original->composedImage(), nextOpening);
        QCOMPARE(divider->geometry().center().x(), moved.x());
        split->click();
        QVERIFY(!original->isVisible());
        QTest::mousePress(hold, Qt::LeftButton);
        QVERIFY(original->isVisible()); // cached, no event loop or new decode
        QTest::mouseRelease(hold, Qt::LeftButton);
        QVERIFY(!original->isVisible());
        QTest::keyClick(view, Qt::Key_Left);
        QTRY_VERIFY_WITH_TIMEOUT(engine.currentFrame()->begin == start && hold->isEnabled(), 10000);
        QTest::keyClick(view, Qt::Key_Space);
        QTest::qWait(250);
        QVERIFY(!original->isVisible());
        QCOMPARE(model.allValues(), draft);
        split->click();
        QTRY_VERIFY_WITH_TIMEOUT(divider->isVisible(), 10000);
        QCOMPARE(divider->geometry().center().x(), moved.x());
        split->click();
        QTest::keyClick(view, Qt::Key_Right);
        QTRY_VERIFY_WITH_TIMEOUT(engine.currentFrame()->begin > start && hold->isEnabled(), 10000);
        split->click();
        window.close(); // pending worker must not touch the closed dialog
    }

    void rfDelayedRender()
    {
        const QString path = qEnvironmentVariable("TDGUI_SYNTH_SAMPLE");
        if (!path.endsWith(".u8", Qt::CaseInsensitive))
            QSKIP("needs synthetic PAL VHS u8 capture");
        QString err;
        auto src = td::Source::open(path, td::InputFormat::U8, 20e6, &err);
        QVERIFY2(src, qPrintable(err));
        auto spec = td::Spec::create(src, "PAL_VHS", "{}", &err);
        QVERIFY2(spec, qPrintable(err));
        SettingsModel model;
        model.loadBuiltinSchemas();
        PreviewEngine engine;
        engine.setDecodeThreads(2);
        engine.setPaused(true);
        engine.setInput(src, spec);
        engine.seek(src->lengthSamples() / 2);
        RfSpectrumWindow window(&engine, &model, nullptr);
        window.show();
        auto *view = window.findChild<VideoView *>();
        auto *hold = window.findChild<QPushButton *>("rfHold");
        QTRY_VERIFY_WITH_TIMEOUT(hold->isEnabled(), 30000);
        const auto before = view->composedImage();
        const auto frame = engine.currentFrame();

        struct DelayedRenderer : RawRenderer {
            QSemaphore started, resume;
            QImage render(const QVector<FramePtr> &frames, int i, const VideoParams &params,
                          const RenderSettings &settings) override
            {
                started.release();
                resume.tryAcquire(1, 10000);
                auto image = RawRenderer::render(frames, i, params, settings);
                image.fill(Qt::magenta);
                return image;
            }
        };
        auto renderer = std::make_shared<DelayedRenderer>();
        const auto unblock = qScopeGuard([&] { renderer->resume.release(); });
        engine.setRenderer(renderer);
        QTRY_VERIFY_WITH_TIMEOUT(renderer->started.available() && !hold->isEnabled(), 5000);
        QCOMPARE(view->composedImage(), before);
        renderer->resume.release();
        QTRY_VERIFY_WITH_TIMEOUT(hold->isEnabled(), 5000);
        QVERIFY(samePictures(engine.currentFrame(), frame));
        QVERIFY(view->composedImage() != before);
        QCOMPARE(view->composedImage().pixelColor(view->composedImage().rect().center()), QColor(Qt::magenta));
    }

    void rfPreview()
    {
        const QString path = qEnvironmentVariable("TDGUI_SYNTH_SAMPLE");
        if (!path.endsWith(".u8", Qt::CaseInsensitive))
            QSKIP("needs $TDGUI_SYNTH_SAMPLE (synthetic PAL VHS capture, u8 20 MHz)");
        QString err;
        auto src = td::Source::open(path, td::InputFormat::U8, 20e6, &err);
        QVERIFY2(src, qPrintable(err));
        auto spec = td::Spec::create(src, "PAL_VHS", "{}", &err);
        QVERIFY2(spec, qPrintable(err));
        SettingsModel model;
        model.loadBuiltinSchemas();
        model.setProfileDefaults(QJsonDocument::fromJson(td::profileDefaultsJson("PAL_VHS")).object());
        model.setValues({{"preview_anamorphic", true}, {"preview_black_level", "16"}, {"active_area_shift", 24}});
        PreviewEngine engine;
        engine.setDecodeThreads(2);
        engine.setInput(src, spec);
        RfSpectrumWindow window(&engine, &model, nullptr);
        QSignalSpy ready(&window, &RfSpectrumWindow::spectrumReady);
        window.show();
        engine.seek(src->lengthSamples() / 2);
        auto *view = window.findChild<VideoView *>();
        QVERIFY(view);
        QTRY_VERIFY_WITH_TIMEOUT(!view->composedImage().isNull(), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(!ready.isEmpty() && ready.last().first().toULongLong() == engine.currentFrame()->begin, 10000);
        // The RF picture uses the same crop, levels and display aspect as the main view.
        VideoView expected;
        expected.resize(view->size());
        expected.setWidescreen(true);
        expected.setBlackLevel(16);
        expected.setFrame(engine.currentFrame(), engine.currentImage(),
                          ChromaStage::withActiveAreaShift(engine.videoParams(), 24, model.value("pad").toInt()));
        QCOMPARE(view->composedImage(), expected.composedImage());
        const auto frameImage = engine.currentImage();
        QCOMPARE(view->displayTransform()(frameImage), expected.displayTransform()(frameImage));
        QVERIFY(!window.grab().isNull());
        const auto picture = view->grab().toImage();
        QTest::mouseClick(view, Qt::LeftButton, Qt::NoModifier, view->rect().center());
        QCOMPARE(view->grab().toImage(), picture);
        const auto first = engine.currentFrame()->begin;
        QTest::keyClick(view, Qt::Key_Right);
        QTRY_VERIFY_WITH_TIMEOUT(engine.currentFrame() && engine.currentFrame()->begin > first, 10000);
        const auto second = engine.currentFrame()->begin;
        QTRY_COMPARE_WITH_TIMEOUT(ready.last().first().toULongLong(), second, 10000);
        QTest::keyClick(view, Qt::Key_Left);
        QTRY_VERIFY_WITH_TIMEOUT(engine.currentFrame() && engine.currentFrame()->begin == first, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(ready.last().first().toULongLong(), first, 10000);
        QTest::keyClick(view, Qt::Key_Right);
        QTRY_VERIFY_WITH_TIMEOUT(engine.currentFrame() && engine.currentFrame()->begin == second, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(ready.last().first().toULongLong(), engine.currentFrame()->begin, 10000);
        auto *cutoff = window.findChild<QDoubleSpinBox *>("rf_video_lpf_extra");
        QVERIFY(cutoff);
        auto *plot = window.findChild<QWidget *>("rfPlot");
        auto *hpf = window.findChild<QDoubleSpinBox *>("rf_video_hpf_extra");
        auto *peak = window.findChild<QDoubleSpinBox *>("rf_video_rf_peak_freq");
        auto *gain = window.findChild<QDoubleSpinBox *>("rf_video_rf_peak_gain");
        QVERIFY(plot && hpf && peak && gain);
        // Locate the visible target at a known frequency without assuming
        // a particular gain (which also depends on the other filter stages).
        const QRect graph = plot->rect().adjusted(48, 25, -24, -31);
        auto pointAt = [&](double mhz) {
            const int x = graph.left() + qRound((graph.width() - 1) * mhz / 10);
            for (int y = graph.top(); y <= graph.bottom(); y += 3) {
                QTest::mouseMove(plot, {x, y});
                if (plot->cursor().shape() == Qt::OpenHandCursor)
                    return QPoint(x, y + 6);
            }
            return QPoint();
        };
        auto dragTo = [&](QPoint pos, Qt::KeyboardModifiers mods) {
            QMouseEvent move(QEvent::MouseMove, QPointF(pos), QPointF(plot->mapToGlobal(pos)),
                             Qt::NoButton, Qt::LeftButton, mods);
            QApplication::sendEvent(plot, &move);
        };
        const double before = cutoff->value();
        const double bottom = hpf->value();
        const QPoint pos = pointAt(before);
        QVERIFY(!pos.isNull());
        auto scrollAt = [&](QPoint p, int delta, Qt::KeyboardModifiers mods = Qt::NoModifier) {
            QWheelEvent event(p, plot->mapToGlobal(p), {}, {0, delta},
                              Qt::NoButton, mods, Qt::NoScrollPhase, false);
            QApplication::sendEvent(plot, &event);
        };
        // Four zoom steps about zero end at 3.164 MHz. The PAL luma filter
        // is in-band there. Its off-screen roll-off must not fill the last column.
        const QPoint origin(graph.left(), graph.center().y());
        for (int i = 0; i < 4; ++i)
            scrollAt(origin, 120);
        QTest::mouseMove(plot, {2, 2});
        auto *luma = window.findChild<QCheckBox *>("rfLumaFilter");
        QVERIFY(luma && luma->isChecked());
        const QRect tail(graph.right() - 1, graph.center().y(), 2, graph.height() / 3);
        const auto withFilter = plot->grab(tail).toImage();
        luma->setChecked(false);
        QCOMPARE(plot->grab(tail).toImage(), withFilter);
        luma->setChecked(true);
        QTest::mouseDClick(plot, Qt::LeftButton, Qt::NoModifier, origin);
        // A single edge must not cross its partner or reach Nyquist.
        QTest::mousePress(plot, Qt::LeftButton, Qt::NoModifier, pos);
        dragTo(pos - QPoint(graph.width(), 0), Qt::NoModifier);
        QVERIFY(cutoff->value() > bottom && cutoff->value() < bottom + 0.001);
        dragTo(pos + QPoint(graph.width(), 0), Qt::NoModifier);
        QVERIFY(cutoff->value() < 10 && cutoff->value() > 9.99);
        QTest::keyClick(plot, Qt::Key_Escape);
        QTest::mouseRelease(plot, Qt::LeftButton, Qt::NoModifier, pos);
        QCOMPARE(cutoff->value(), before);
        const QPoint left = pos - QPoint(30, 0);
        const double delta = 30 * 10.0 / (graph.width() - 1);
        ready.clear();
        QTest::mousePress(plot, Qt::LeftButton, Qt::ControlModifier, pos);
        dragTo(left, Qt::ControlModifier | Qt::ShiftModifier);
        QVERIFY(std::abs(cutoff->value() - before + delta / 10) < 1e-6);
        QCOMPARE(qRound((cutoff->value() - hpf->value()) * 1e6), qRound((before - bottom) * 1e6));
        QTRY_VERIFY_WITH_TIMEOUT(!ready.isEmpty(), 5000);
        dragTo(left - QPoint(2, 0), Qt::ControlModifier);
        QTest::mouseRelease(plot, Qt::LeftButton, Qt::ControlModifier, left - QPoint(2, 0));
        QVERIFY(!model.isDefault("video_lpf_extra") && !model.isDefault("video_hpf_extra"));
        auto *count = window.findChild<QLabel *>("rfChangeCount");
        QCOMPARE(count->text(), "2 changed");
        const auto linked = model.allValues();
        QTest::keyClick(plot, Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(!window.findChild<QPushButton *>("rfUndo")->isEnabled());
        QVERIFY(model.isDefault("video_lpf_extra") && model.isDefault("video_hpf_extra"));
        QCOMPARE(count->text(), "0 changed");
        QCOMPARE(cutoff->value(), before);
        QCOMPARE(hpf->value(), bottom);

        QTest::keyClick(plot, Qt::Key_Y, Qt::ControlModifier);
        QCOMPARE(model.allValues(), linked);
        QCOMPARE(count->text(), "2 changed");
        QTest::keyClick(plot, Qt::Key_Z, Qt::ControlModifier);
        const QPoint peakPos = pointAt(peak->value());
        QVERIFY(!peakPos.isNull());
        const double oldGain = gain->value();
        auto *width = window.findChild<QDoubleSpinBox *>("rf_video_rf_peak_bandwidth");
        QVERIFY(width && width->value() > 0);
        const double initialWidth = width->value();
        const auto initialPeak = model.allValues();
        auto wheel = [&](int delta, Qt::KeyboardModifiers mods = Qt::NoModifier) {
            scrollAt(peakPos, delta, mods);
        };
        // At 20 MS/s, the decoder normalizes the bandwidth to 10 MHz.
        auto q = [](double mhz) { return 0.5 / std::sinh(std::log(2.0) * mhz / 20); };
        wheel(120);
        const double narrow = width->value();
        QVERIFY(narrow < initialWidth);
        QVERIFY(std::abs(q(narrow) / q(initialWidth) - std::exp2(1.0 / 12)) < 1e-5);
        QCOMPARE(gain->value(), oldGain);
        QTest::keyClick(plot, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(model.allValues(), initialPeak);
        QTest::keyClick(plot, Qt::Key_Y, Qt::ControlModifier);
        QCOMPARE(width->value(), narrow);
        wheel(-120, Qt::ShiftModifier);
        QVERIFY(width->value() > narrow && width->value() < initialWidth);
        QTest::keyClick(plot, Qt::Key_Z, Qt::ControlModifier);
        QTest::keyClick(plot, Qt::Key_Z, Qt::ControlModifier);
        wheel(120, Qt::ControlModifier);
        QCOMPARE(gain->value(), oldGain + 0.5);
        QCOMPARE(width->value(), initialWidth);
        QTest::keyClick(plot, Qt::Key_Z, Qt::ControlModifier);
        QTest::mousePress(plot, Qt::LeftButton, Qt::NoModifier, peakPos);
        wheel(120);
        QCOMPARE(width->value(), narrow);
        dragTo(peakPos - QPoint(0, 6), Qt::NoModifier);
        QVERIFY(gain->value() > oldGain);
        QTest::keyClick(plot, Qt::Key_Escape);
        QTest::mouseRelease(plot, Qt::LeftButton, Qt::NoModifier, peakPos);
        QCOMPARE(gain->value(), oldGain);
        QCOMPARE(model.allValues(), initialPeak);

        const QPoint start = pointAt(before);
        QVERIFY(!start.isNull());
        QTest::mousePress(plot, Qt::LeftButton, Qt::NoModifier, start);
        QTest::mouseRelease(plot, Qt::LeftButton, Qt::NoModifier, start - QPoint(30, 0));
        QVERIFY(std::abs(cutoff->value() - before + delta) < 1e-6);
        QCOMPARE(hpf->value(), bottom);
        auto options = QJsonDocument(model.changedValues("decoder")).toJson(QJsonDocument::Compact);
        ready.clear();
        QTRY_VERIFY_WITH_TIMEOUT(engine.spec()->optionsJson() == options && !ready.isEmpty()
                                 && !engine.seekPending(), 10000);
        auto *overlay = window.findChild<QCheckBox *>("rfOriginalResponse");
        QVERIFY(overlay && !overlay->isChecked());
        const auto tuned = plot->grab().toImage();
        overlay->setChecked(true);
        QVERIFY(plot->grab().toImage() != tuned);
        luma->setChecked(false);
        const auto hidden = plot->grab().toImage();
        overlay->setChecked(false);
        QCOMPARE(plot->grab().toImage(), hidden);
        luma->setChecked(true);
        QCOMPARE(plot->grab().toImage(), tuned);
        ready.clear();
        QTest::keyClick(plot, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(cutoff->value(), before);
        QTRY_VERIFY_WITH_TIMEOUT(engine.spec()->optionsJson() == spec->optionsJson() && !ready.isEmpty()
                                 && !engine.seekPending(), 10000);
        ready.clear();
        QTest::keyClick(plot, Qt::Key_Y, Qt::ControlModifier);
        QTRY_VERIFY_WITH_TIMEOUT(engine.spec()->optionsJson() == options && !ready.isEmpty()
                                 && !engine.seekPending(), 10000);
        auto *order = window.findChild<QDoubleSpinBox *>("rf_video_lpf_extra_order");
        auto *otherOrder = window.findChild<QDoubleSpinBox *>("rf_video_hpf_extra_order");
        QVERIFY(order && otherOrder);
        const double originalOrder = order->value();
        const double highPassOrder = otherOrder->value();
        const double frequency = cutoff->value();
        const auto edge = pointAt(frequency);
        QVERIFY(!edge.isNull());
        scrollAt(edge, 60);
        QCOMPARE(order->value(), originalOrder);
        scrollAt(edge, 60);
        QCOMPARE(order->value(), originalOrder + 1);
        QCOMPARE(otherOrder->value(), highPassOrder);
        QCOMPARE(cutoff->value(), frequency);
        ready.clear();
        QTRY_VERIFY_WITH_TIMEOUT(QJsonDocument::fromJson(engine.spec()->optionsJson()).object()
                                     .value("video_lpf_extra_order").toDouble() == originalOrder + 1
                                 && !ready.isEmpty() && !engine.seekPending(), 10000);
        scrollAt(edge, -120);
        QCOMPARE(order->value(), originalOrder);
        QTest::keyClick(plot, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(order->value(), originalOrder + 1);
        QTest::keyClick(plot, Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(model.isDefault("video_lpf_extra_order"));
        window.close();
        window.show();
        QVERIFY(!view->composedImage().isNull());
        engine.setInput(nullptr, nullptr);
        QTRY_VERIFY(view->composedImage().isNull());
    }

    void rfProjectValidation()
    {
        QStandardPaths::setTestModeEnabled(true);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto format = QSettings::defaultFormat();
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
        const auto restore = qScopeGuard([format] { QSettings::setDefaultFormat(format); });
        OpenRequest request;
        request.path = dir.filePath("capture.u8");
        request.format = td::InputFormat::U8;
        request.rfHz = 20e6;
        QFile capture(request.path);
        QVERIFY(capture.open(QIODevice::WriteOnly));
        QVERIFY(capture.resize(400000));
        capture.close();

        Project saved;
        saved.rfPath = request.path;
        saved.profile = request.profile;
        saved.format = td::formatName(request.format);
        saved.rfHz = request.rfHz;
        saved.settings = {{"video_lpf_extra", 5250000}};
        QString error;
        QVERIFY2(saved.save(Project::autoSavePath(request.path), &error), qPrintable(error));
        MainWindow main;
        // A 40 MS/s preset's cutoff cannot build at 20 MS/s.
        main.settings()->setValue("video_lpf_extra", 12000000);
        QVERIFY(!main.openCapture(request, &error, false));
        QVERIFY2(main.openCapture(request, &error), qPrintable(error));
        const auto original = main.engine()->spec();
        QCOMPARE(QJsonDocument::fromJson(original->optionsJson()).object().value("video_lpf_extra").toInt(), 5250000);
        const auto values = main.settings()->allValues();
        QCOMPARE(values.value("video_lpf_extra").toInt(), 5250000);

        // A named project takes precedence over the valid adjacent project.
        const auto broken = dir.filePath("broken.tdproj");
        saved.settings = {{"video_lpf_extra", 12000000}, {"track_phase", 1}};
        for (const auto &path : {request.path, dir.filePath("missing.u8")}) {
            saved.rfPath = path;
            QVERIFY2(saved.save(broken, &error), qPrintable(error));
            QVERIFY(!main.openProject(broken, &error));
            QCOMPARE(main.engine()->spec(), original);
            QCOMPARE(main.currentProject(false).settings, values);
            QCOMPARE(main.currentProject(false).rfPath, request.path);
        }
    }

    void invalidRfAutoSave()
    {
        QStandardPaths::setTestModeEnabled(true);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto format = QSettings::defaultFormat();
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
        const auto restore = qScopeGuard([format] { QSettings::setDefaultFormat(format); });
        QSettings().setValue("open/rateMHz", 20.0);
        MainWindow main;
        main.settings()->setValue("autosave_project", true);
        OpenRequest request;
        request.path = dir.filePath("capture_20msps.u8");
        request.format = td::InputFormat::U8;
        request.rfHz = 20e6;
        QFile capture(request.path);
        QVERIFY(capture.open(QIODevice::WriteOnly));
        QVERIFY(capture.resize(400000));
        capture.close();
        Project saved;
        saved.rfPath = request.path;
        saved.profile = request.profile;
        saved.format = td::formatName(request.format);
        saved.rfHz = 40e6;
        saved.settings = {{"video_lpf_extra", 12000000}};
        const auto path = Project::autoSavePath(request.path);
        QString error;
        QVERIFY2(saved.save(path, &error), qPrintable(error));
        QFile original(path);
        QVERIFY(original.open(QIODevice::ReadOnly));
        const auto bytes = original.readAll();
        original.close();
        QVERIFY(!main.openCapture(request, &error)); // Non-interactive callers still receive the error.
        QVERIFY(!error.isEmpty());
        for (auto answer : {QMessageBox::Cancel, QMessageBox::Yes}) {
            bool prompted = false;
            QObject session;
            QTimer::singleShot(0, &session, [&] {
                auto *box = main.findChild<QMessageBox *>();
                if (!box)
                    return;
                prompted = box->standardButtons().testFlag(answer);
                if (prompted)
                    box->button(answer)->click();
                else
                    box->reject();
            });
            main.openFile(request.path);
            QVERIFY(prompted);
            QCOMPARE(bool(main.engine()->source()), answer == QMessageBox::Yes);
        }
        QVERIFY(main.projectPath().isEmpty());
        QVERIFY(main.settings()->isDefault("video_lpf_extra"));
        QVERIFY(!main.engine()->spec()->optionsJson().contains("video_lpf_extra"));
        main.close();
        QVERIFY(original.open(QIODevice::ReadOnly));
        QCOMPARE(original.readAll(), bytes);
    }

    void rfSession()
    {
        const QString path = qEnvironmentVariable("TDGUI_SYNTH_SAMPLE");
        if (!path.endsWith(".u8", Qt::CaseInsensitive))
            QSKIP("needs $TDGUI_SYNTH_SAMPLE (synthetic PAL VHS capture, u8 20 MHz)");
        QStandardPaths::setTestModeEnabled(true);
        QTemporaryDir preferences;
        QVERIFY(preferences.isValid());
        const auto format = QSettings::defaultFormat();
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, preferences.path());
        const auto restore = qScopeGuard([format] { QSettings::setDefaultFormat(format); });
        // A previous build remembered experimental RF settings globally.
        QSettings().setValue("settings/last", QByteArray(R"({"video_bpf_high":3716092,"video_rf_peak_gain":-15.99,"track_phase":1})"));
        MainWindow main;
        QVERIFY(main.settings()->isDefault("video_bpf_high"));
        QVERIFY(main.settings()->isDefault("video_rf_peak_gain"));
        QCOMPARE(main.settings()->value("track_phase").toInt(), 1);
        main.show();
        OpenRequest request;
        request.path = path;
        request.format = td::InputFormat::U8;
        request.rfHz = 20e6;
        QString error;
        QVERIFY2(main.openCapture(request, &error, false), qPrintable(error));
        QTRY_VERIFY_WITH_TIMEOUT(!main.view()->composedImage().isNull() && !main.engine()->seekPending(), 10000);
        auto *action = main.findChild<QAction *>("tuneRf");
        QVERIFY(action && action->isEnabled());
        auto *tuneButton = main.findChild<QPushButton *>("tuneRfButton");
        QVERIFY(tuneButton && tuneButton->isEnabled());
        const auto initial = main.engine()->spec();
        const auto image = main.view()->composedImage();
        const auto values = main.settings()->allValues();
        const auto position = main.engine()->currentFrame()->begin;
        for (const QString mode : {QString("cancel"), QString("close"), QString("apply")}) {
            bool opened = false;
            QObject session;
            QTimer::singleShot(0, &session, [&] {
                auto *dialog = main.findChild<RfSpectrumWindow *>();
                QVERIFY(dialog);
                auto cleanup = qScopeGuard([&] { dialog->reject(); });
                auto *cutoff = dialog->findChild<QDoubleSpinBox *>("rf_video_lpf_extra");
                auto *apply = dialog->findChild<QPushButton *>("rfApply");
                auto *cancel = dialog->findChild<QPushButton *>("rfCancel");
                auto *video = dialog->findChild<VideoView *>();
                QVERIFY(cutoff && apply && cancel && video);
                opened = true;
                if (mode == "cancel") {
                    QTRY_VERIFY_WITH_TIMEOUT(!video->composedImage().isNull(), 10000);
                    const auto old = video->composedImage();
                    cutoff->setValue(5.1);
                    QTRY_VERIFY_WITH_TIMEOUT(video->composedImage() != old, 10000);
                    auto *next = dialog->findChild<QPushButton *>("rfNext");
                    QVERIFY(next);
                    const auto tuned = video->composedImage();
                    next->click();
                    QTRY_VERIFY_WITH_TIMEOUT(video->composedImage() != tuned, 10000);
                    QCOMPARE(main.engine()->currentFrame()->begin, position);
                } else if (mode == "close") {
                    cutoff->setValue(15); // invalid at a 20 MS/s capture rate
                    apply->click();
                    QTRY_VERIFY_WITH_TIMEOUT(apply->isEnabled() && dialog->isVisible(), 5000);
                } else {
                    auto *hpf = dialog->findChild<QDoubleSpinBox *>("rf_video_hpf_extra");
                    QVERIFY(hpf && main.settings()->isDefault("video_hpf_extra"));
                    const double initialHighPass = hpf->value();
                    hpf->setValue(initialHighPass + 0.1);
                    QVERIFY(hpf->value() != initialHighPass);
                    hpf->setValue(initialHighPass);
                    cutoff->setValue(5.25);
                }
                QCOMPARE(main.settings()->allValues(), values);
                QCOMPARE(main.engine()->spec(), initial);
                QCOMPARE(main.view()->composedImage(), image);
                cleanup.dismiss();
                if (mode == "apply") {
                    QTimer::singleShot(10000, dialog, &QDialog::reject);
                    apply->click();
                } else if (mode == "close") {
                    dialog->close();
                } else {
                    cancel->click();
                }
            });
            if (mode == "cancel")
                tuneButton->click(); // the settings panel's way in
            else
                action->trigger();
            QVERIFY(opened);
            if (mode != "apply") {
                QCOMPARE(main.settings()->allValues(), values);
                QCOMPARE(main.engine()->spec(), initial);
                QCOMPARE(main.view()->composedImage(), image);
                QCOMPARE(main.engine()->currentFrame()->begin, position);
            }
        }
        auto expected = values;
        expected.insert("video_lpf_extra", 5250000);
        QCOMPARE(main.settings()->allValues(), expected);
        QVERIFY(!main.engine()->spec()->optionsJson().contains("video_hpf_extra"));
        QTRY_VERIFY_WITH_TIMEOUT(!main.engine()->seekPending() && main.view()->composedImage() != image, 10000);
        QCOMPARE(main.engine()->currentFrame()->begin, position);

        const auto project = preferences.filePath("tuned.tdproj");
        QVERIFY2(main.saveProject(project, &error), qPrintable(error));
        request.path = preferences.filePath("other.u8");
        QVERIFY(QFile::copy(path, request.path));
        QVERIFY2(main.openCapture(request, &error, false), qPrintable(error));
        QVERIFY(main.settings()->isDefault("video_lpf_extra"));
        QVERIFY(!main.engine()->spec()->optionsJson().contains("video_lpf_extra"));
        QCOMPARE(main.settings()->value("track_phase").toInt(), 1);
        QVERIFY2(main.openProject(project, &error), qPrintable(error));
        QCOMPARE(main.settings()->value("video_lpf_extra").toInt(), 5250000);
        QTest::qWait(500);
        const auto last = QJsonDocument::fromJson(QSettings().value("settings/last").toByteArray()).object();
        QVERIFY(!last.contains("video_lpf_extra"));
        QCOMPARE(last.value("track_phase").toInt(), 1);
        MainWindow restarted;
        QVERIFY(restarted.settings()->isDefault("video_lpf_extra"));
    }

    void changedCountAndText()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        SettingsPanel p(&m);
        QCOMPARE(p.changedCount(), 0);
        QVERIFY(p.changedSettingsText().isEmpty());
        m.setValue(QStringLiteral("sharpness"), 20);
        m.setValue(QStringLiteral("no_comb"), true);
        QCOMPARE(p.changedCount(), 2);
        const QString text = p.changedSettingsText();
        QVERIFY2(text.contains(QStringLiteral("Sharpness: 20")), qPrintable(text));
        // no_comb = true is shown as its positive: "Chroma comb" off.
        QVERIFY2(text.contains(QStringLiteral("Chroma comb: Off")), qPrintable(text));
        QCOMPARE(text.count(QLatin1Char('\n')), 1);
        m.reset(QStringLiteral("sharpness"));
        QCOMPARE(p.changedCount(), 1);
    }
    void resetButtons()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        SettingsPanel p(&m);
        const QString key = QStringLiteral("sharpness");
        QToolButton *reset = nullptr;
        for (QToolButton *b : p.findChildren<QToolButton *>())
            if (b->property("tdgui_key").toString() == key)
                reset = b;
        QVERIFY(reset);
        QVERIFY(!reset->isEnabled()); // at the default
        m.setValue(key, 20);
        QVERIFY(reset->isEnabled());
        reset->click();
        QVERIFY(m.isDefault(key));
        QVERIFY(!reset->isEnabled());
        QCOMPARE(p.changedCount(), 0);
    }
    void commandLine()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        SettingsPanel p(&m);
        m.setValue(QStringLiteral("sharpness"), 20);
        m.setValue(QStringLiteral("no_comb"), true);
        m.setValue(QStringLiteral("cafc"), false);
        m.setValue(QStringLiteral("level_adjust"), -0.2);
        m.setValue(QStringLiteral("chroma_gain"), 1.5); // GUI-only
        QString c = p.commandLineText();
        QVERIFY2(c.contains(QStringLiteral("--profile <profile>")), qPrintable(c));
        QVERIFY(c.contains(QStringLiteral("<input>")));
        p.setCommandContext(QStringLiteral("PAL_VHS"), QStringLiteral("u8"), 40, QStringLiteral("/tmp/a b.u8"));
        c = p.commandLineText();
        QVERIFY2(c.contains(QStringLiteral("--profile PAL_VHS")), qPrintable(c));
        QVERIFY(c.contains(QStringLiteral("--input-format u8")));
        QVERIFY(c.contains(QStringLiteral("--frequency 40")));
        QVERIFY(c.contains(QStringLiteral("--sharpness 20")));
        QVERIFY(c.contains(QStringLiteral("--no-comb")));
        QVERIFY(c.contains(QStringLiteral("--cafc=false")));
        QVERIFY(c.contains(QStringLiteral("--level-adjust=-0.2")));
        QVERIFY(c.contains(QStringLiteral("'/tmp/a b.u8'")));
        QVERIFY2(c.contains(QStringLiteral("\n# ")) && c.contains(QStringLiteral("Chroma gain")), qPrintable(c));
        QVERIFY(!c.contains(QStringLiteral("--chroma-gain")));
        // Profile tuning: no flag, a comment.
        m.setValue(QStringLiteral("video_lpf_freq"), 4805000.0);
        c = p.commandLineText();
        QVERIFY(!c.contains(QStringLiteral("--video-lpf-freq")));
        QVERIFY2(c.contains(QStringLiteral("--profile-file")), qPrintable(c));
        for (const QString &key : QStringList{"PAL_VHS+MONO", "PAL_UMATIC_HI+SECAM_VHS"}) {
            p.setCommandContext(key, "u8", 40, "test.u8");
            c = p.commandLineText();
            QVERIFY(c.contains("--profile-file tuned.json"));
            QVERIFY(c.contains("Export RF Profile"));
            QVERIFY(!c.contains("--profile " + key));
        }
        p.setCommandContext("custom+file.json", "u8", 40, "test.u8");
        QVERIFY(p.commandLineText().contains("--profile-file custom+file.json"));
    }
    void vhsDecodeParamsImport()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        m.setValue(QStringLiteral("deemph_q"), 0.3); // not in the file: back to the profile's
        const QJsonObject file = QJsonDocument::fromJson(R"({"rf_params": {
            "deemph_gain": 13.0, "deemph_mid": 273755.82, "nonlinear_bandpass_order": 1,
            "nonlinear_scaling_1": null, "nonlinear_static_factor": 0.0, "use_sub_deemphasis": true,
            "video_custom_luma_filters": [{"type": "highshelf", "gain": 4.0, "midfreq": 2000000, "q": 0.5}],
            "video_lpf_supergauss": false, "chroma_rotation": [2, 0], "video_bpf_high": null,
            "video_eq": {"loband": {"corner": 2620000.0, "order_limit": 20, "transition": 500000.0}},
            "deemph_tau": 1e-6}, "sys_params": {"ire0": 3400000, "fsc_mhz": 4.43}})").object();
        QJsonObject s;
        QStringList ignored;
        QVERIFY(profiles::vhsDecodeParamsToSettings(file, m, &s, &ignored, nullptr));
        m.setValues(s);
        QCOMPARE(m.value(QStringLiteral("deemph_gain")).toDouble(), 13.0);
        QCOMPARE(m.value(QStringLiteral("deemph_mid")).toDouble(), 273755.82);
        QVERIFY(m.isDefault(QStringLiteral("deemph_q")));
        QCOMPARE(m.value(QStringLiteral("nonlinear_bandpass_order")).toInt(), 1);
        QCOMPARE(m.value(QStringLiteral("nonlinear_scaling_1")).toDouble(), 1.0);
        QCOMPARE(m.value(QStringLiteral("video_lpf_supergauss")).toBool(), false);
        QCOMPARE(m.value(QStringLiteral("use_sub_deemphasis")).toBool(), true);
        QCOMPARE(m.value(QStringLiteral("chroma_rotation")).toString(), QStringLiteral("2, 0"));
        QCOMPARE(m.value(QStringLiteral("video_bpf_high")).toDouble(), 0.0);
        QCOMPARE(m.value(QStringLiteral("video_eq_loband_order_limit")).toInt(), 20);
        QCOMPARE(m.value(QStringLiteral("ire0")).toDouble(), 3400000.0);
        QVERIFY(m.value(QStringLiteral("video_custom_luma_filters")).toString().contains(QStringLiteral("highshelf")));
        QCOMPARE(ignored, (QStringList{QStringLiteral("deemph_tau"), QStringLiteral("sys_params.fsc_mhz")}));
        QString err;
        QVERIFY(!profiles::vhsDecodeParamsToSettings(QJsonObject{{"rf_params", 1}}, m, &s, &ignored, &err));
    }
    void subDeemphasisFollowsTheProfile()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        const QString key = QStringLiteral("subdeemp");
        QVERIFY(m.isEnabled(key));
        m.setProfileDefaults(QJsonObject{{"use_sub_deemphasis", true}}); // e.g. S-VHS
        QVERIFY(!m.isEnabled(key));
        QVERIFY(m.effectiveFlag(key));
        QVERIFY(m.disabledReason(key).contains(QStringLiteral("Sub de-emphasis in profile")));
        m.setValue(QStringLiteral("use_sub_deemphasis"), false); // overridden off: the option decides
        QVERIFY(m.isEnabled(key));
        QVERIFY(!m.effectiveFlag(key));
        m.setProfileDefaults(QJsonObject{{"use_sub_deemphasis", false}});
        m.setValue(QStringLiteral("use_sub_deemphasis"), true);
        QVERIFY(!m.isEnabled(key));
    }
    // NTSC NN Transform 3D: offered exactly when this build has ONNX Runtime; the
    // preview's "2D chroma decoder" replaces it with ntsc2d.
    void nnChromaDecoderChoice()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        const SettingDef *d = m.def(QStringLiteral("chroma_decoder"));
        QVERIFY(d);
        QCOMPARE(d->choices.size(), d->choiceLabels.size());
        const bool haveNn = ChromaStage::isDecoderAvailable(QStringLiteral("nntsc3d"));
        QCOMPARE(haveNn, LDCHROMA_HAS_ONNX != 0);
        QCOMPARE(d->choices.contains(QStringLiteral("nntsc3d")), haveNn);
        QCOMPARE(d->help.contains(QStringLiteral("Not available in this build")), !haveNn);
        QVERIFY(d->choices.contains(QStringLiteral("ntsc3d")));

        VideoParams vp;
        vp.system = vp.colorSystem = QStringLiteral("NTSC");
        m.setValue(QStringLiteral("chroma_decoder"), QStringLiteral("nntsc3d"));
        QCOMPARE(stageoptions::chroma(m, vp, false).decoder, QStringLiteral("nntsc3d"));
        m.setValue(QStringLiteral("preview_chroma_2d"), true);
        QCOMPARE(stageoptions::chroma(m, vp, true).decoder, QStringLiteral("ntsc2d"));
        QCOMPARE(stageoptions::chroma(m, vp, false).decoder, QStringLiteral("nntsc3d"));
    }
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true); // presets go to a test folder
    }
    // Negative options ("no_comb") are ticked when the value is false.
    void invertedCheckBoxes()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        SettingsPanel p(&m);
        const SettingDef *d = m.def(QStringLiteral("no_comb"));
        QVERIFY(d && d->invert);
        QCOMPARE(d->label, QStringLiteral("Chroma comb"));
        QCheckBox *box = nullptr;
        for (QCheckBox *b : p.findChildren<QCheckBox *>())
            if (b->property("tdgui_key").toString() == QLatin1String("no_comb"))
                box = b;
        QVERIFY(box);
        QVERIFY(box->isChecked()); // default false = comb on
        box->setChecked(false);
        QCOMPARE(m.value(QStringLiteral("no_comb")).toBool(), true);
        m.reset(QStringLiteral("no_comb"));
        QVERIFY(box->isChecked());
        QVERIFY(p.commandLineText().isEmpty() == false);
        m.setValue(QStringLiteral("no_comb"), true);
        QVERIFY(p.commandLineText().contains(QStringLiteral("--no-comb"))); // the CLI is unchanged
    }
    // A profile without colour forces the preview and export luma-only: shown
    // ticked and greyed, the user's own choice untouched and restored afterwards.
    void forcedValuesShownAndRestored()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        SettingsPanel p(&m);
        auto boxFor = [&](const char *key) {
            for (QCheckBox *b : p.findChildren<QCheckBox *>())
                if (b->property("tdgui_key").toString() == QLatin1String(key))
                    return b;
            return static_cast<QCheckBox *>(nullptr);
        };
        QCheckBox *prev = boxFor("preview_luma_only");
        QVERIFY(prev);
        QVERIFY(!boxFor("skip_chroma")); // merged into preview_luma_only
        VideoParams vp;
        vp.system = vp.colorSystem = QStringLiteral("NTSC");
        QVERIFY(!prev->isChecked());
        QVERIFY(prev->isEnabled());
        m.setContext(QStringLiteral("PAL"), false);
        QVERIFY(!prev->isEnabled());
        QVERIFY(prev->isChecked());
        QVERIFY(!m.flag(QStringLiteral("preview_luma_only"))); // not persisted as the user's choice
        QVERIFY(m.isDefault(QStringLiteral("preview_luma_only")));
        m.setContext(QStringLiteral("PAL"), true);
        QVERIFY(prev->isEnabled());
        QVERIFY(!prev->isChecked());
        QVERIFY(!stageoptions::chroma(m, vp, true).blackAndWhite);
        m.setValue(QStringLiteral("preview_luma_only"), true);
        QVERIFY(stageoptions::chroma(m, vp, true).blackAndWhite);
        QVERIFY(!stageoptions::chroma(m, vp, false).blackAndWhite); // not the export's
        // The user's own choice returns.
        m.setContext(QStringLiteral("PAL"), false);
        m.setContext(QStringLiteral("PAL"), true);
        QVERIFY(prev->isChecked() && prev->isEnabled());
    }
    // The shift's spin box offers what the open capture allows; the stored
    // value stays for a capture that allows it.
    void shiftRangeFollowsCapture()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        SettingsPanel panel(&m);
        QSpinBox *shift = nullptr;
        for (auto *s : panel.findChildren<QSpinBox *>())
            if (s->accessibleName() == m.def(QStringLiteral("active_area_shift"))->label)
                shift = s;
        QVERIFY(shift);
        VideoParams ntsc;
        ntsc.fieldWidth = 910;
        ntsc.fieldHeight = 263;
        ntsc.activeVideoStart = 134;
        ntsc.activeVideoEnd = 894;
        QVERIFY(ntsc.isValid());
        m.setValue(QStringLiteral("active_area_shift"), 28);
        stageoptions::updateShiftRange(m, ntsc);
        QCOMPARE(shift->minimum(), -64);
        QCOMPARE(shift->maximum(), 16);
        QCOMPARE(shift->value(), 16);
        QCOMPARE(stageoptions::previewParams(m, ntsc).activeVideoEnd, 910);
        QCOMPARE(m.value(QStringLiteral("active_area_shift")).toInt(), 28);
        m.setValue(QStringLiteral("pad"), 32);
        stageoptions::updateShiftRange(m, ntsc);
        QCOMPARE(shift->maximum(), 12);
        QCOMPARE(stageoptions::previewParams(m, ntsc).activeVideoEnd, 906);
        stageoptions::updateShiftRange(m, {});
        QCOMPARE(shift->maximum(), 64);
        QCOMPARE(shift->value(), 28);
        QCOMPARE(m.value(QStringLiteral("active_area_shift")).toInt(), 28);
    }
    // The old "Luma-only decode" (skip_chroma) becomes luma-only preview and export.
    void skipChromaMigrated()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        m.setValues(QJsonObject{{"skip_chroma", true}});
        QVERIFY(m.flag(QStringLiteral("preview_luma_only")));
        QVERIFY(m.flag(QStringLiteral("export_luma_only")));
        QVERIFY(!m.flag(QStringLiteral("skip_chroma")));
        SettingsModel n;
        n.loadBuiltinSchemas();
        n.setValue(QStringLiteral("skip_chroma"), true); // script --set
        QVERIFY(n.flag(QStringLiteral("preview_luma_only")) && n.flag(QStringLiteral("export_luma_only")));
        QVERIFY(!n.flag(QStringLiteral("skip_chroma")));
    }
    // Machine-level settings: not in the panel, presets or Reset All.
    void machineSettings()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        SettingsPanel p(&m);
        for (const QString &key : {QStringLiteral("export_ffmpeg_path"), QStringLiteral("decode_threads"),
                                   QStringLiteral("export_chroma_threads"), QStringLiteral("export_ffmpeg_threads"),
                                   QStringLiteral("export_thread_priority"),
                                   QStringLiteral("playback_buffer_seconds"),
                                   QStringLiteral("export_min_free_gb"), QStringLiteral("frame_cache_mode"),
                                   QStringLiteral("frame_cache_ram_mb"), QStringLiteral("frame_cache_disk_mb"),
                                   QStringLiteral("frame_cache_dir")})
            QVERIFY2(m.isMachine(key), qPrintable(key));
        QVERIFY(!m.isMachine(QStringLiteral("sharpness")));
        for (QWidget *w : p.findChildren<QWidget *>())
            QVERIFY(w->property("tdgui_key").toString() != QLatin1String("decode_threads"));
        m.setValue(QStringLiteral("decode_threads"), 8);
        m.setValue(QStringLiteral("sharpness"), 5);
        QCOMPARE(p.changedCount(), 1);
        QVERIFY(!m.presetValues().contains(QStringLiteral("decode_threads")));
        QVERIFY(m.machineValues().contains(QStringLiteral("decode_threads")));
        QVERIFY(m.allValues().contains(QStringLiteral("decode_threads"))); // projects / job specs keep them
        m.resetAll();
        QVERIFY(m.isDefault(QStringLiteral("sharpness")));
        QCOMPARE(m.value(QStringLiteral("decode_threads")).toInt(), 8);
        // Locked (MainWindow): projects and presets do not change them; setValue does.
        m.setMachineValuesLocked(true);
        m.setValues(QJsonObject{{"decode_threads", 2}, {"sharpness", 7}});
        QCOMPARE(m.value(QStringLiteral("decode_threads")).toInt(), 8);
        QCOMPARE(m.value(QStringLiteral("sharpness")).toInt(), 7);
        m.setValue(QStringLiteral("decode_threads"), 3);
        QCOMPARE(m.value(QStringLiteral("decode_threads")).toInt(), 3);
        m.resetMachine();
        QVERIFY(m.isDefault(QStringLiteral("decode_threads")));
        // Settings that no longer exist (old projects, presets and jobs) are ignored.
        m.setValues(QJsonObject{{"export_mt_distance", 12}, {"preview_threads", 9}, {"sharpness", 8}});
        QCOMPARE(m.value(QStringLiteral("sharpness")).toInt(), 8);
        QVERIFY(!m.allValues().contains(QStringLiteral("export_mt_distance")) && !m.allValues().contains(QStringLiteral("preview_threads")));
    }
    // Preferences: the frame cache mode is a combo box; only its limit (and
    // the folder for Disk) are enabled.
    void preferencesFrameCache()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        PreferencesDialog d(&m);
        QComboBox *mode = nullptr;
        QWidget *ram = nullptr, *disk = nullptr, *dir = nullptr;
        for (QWidget *w : d.findChildren<QWidget *>()) {
            if (w->accessibleName() == m.def(QStringLiteral("frame_cache_mode"))->label)
                mode = qobject_cast<QComboBox *>(w);
            else if (w->accessibleName() == m.def(QStringLiteral("frame_cache_ram_mb"))->label)
                ram = w;
            else if (w->accessibleName() == m.def(QStringLiteral("frame_cache_disk_mb"))->label)
                disk = w;
            else if (w->accessibleName() == m.def(QStringLiteral("frame_cache_dir"))->label)
                dir = w;
        }
        QVERIFY(mode && ram && disk && dir);
        QCOMPARE(mode->currentData().toString(), QStringLiteral("ram"));
        QVERIFY(ram->isEnabled() && !disk->isEnabled() && !dir->isEnabled());
        m.setValue(QStringLiteral("frame_cache_mode"), QStringLiteral("disk"));
        QCOMPARE(mode->currentData().toString(), QStringLiteral("disk"));
        QVERIFY(!ram->isEnabled() && disk->isEnabled() && dir->isEnabled());
        mode->setCurrentIndex(mode->findData(QStringLiteral("ram")));
        emit mode->activated(mode->currentIndex());
        QCOMPARE(m.value(QStringLiteral("frame_cache_mode")).toString(), QStringLiteral("ram"));
        QCOMPARE(m.value(QStringLiteral("frame_cache_ram_mb")).toInt(), 2048);
    }
    // Preferences: one tab per section, every machine-level setting on one of
    // them; "Frames decoded ahead" is gone (Buffer before playing is the one
    // buffer).
    void preferencesTabs()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        QVERIFY(!m.def(QStringLiteral("preview_cache_frames")));
        PreferencesDialog d(&m);
        auto *tabs = d.findChild<QTabWidget *>(QStringLiteral("preferencesTabs"));
        QVERIFY(tabs);
        QStringList titles;
        for (int i = 0; i < tabs->count(); ++i)
            titles << tabs->tabText(i);
        QCOMPARE(titles.mid(0, 4), (QStringList{QStringLiteral("Preview && Playback"), QStringLiteral("Frame Cache"),
                                                QStringLiteral("Project"), QStringLiteral("Export")}));
        for (const SettingDef &def : m.defs()) {
            if (!def.machine)
                continue;
            QWidget *editor = nullptr;
            for (QWidget *w : d.findChildren<QWidget *>())
                if (w->accessibleName() == def.label)
                    editor = w;
            QVERIFY2(editor, qPrintable(def.key));
            bool onTab = false;
            for (int i = 0; i < tabs->count(); ++i)
                onTab = onTab || tabs->widget(i)->isAncestorOf(editor);
            QVERIFY2(onTab, qPrintable(def.key));
        }
        auto *buffer = d.findChild<QWidget *>(QStringLiteral("preferencesPage_preview"));
        QVERIFY(buffer);
        QVERIFY(d.width() >= 520);
    }
    void groupsInPipelineOrder()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        const QStringList g = m.groups();
        const QStringList want{QStringLiteral("rf_demod"), QStringLiteral("profile_rf"), QStringLiteral("profile_luma"),
                               QStringLiteral("profile_chroma"), QStringLiteral("profile_levels"), QStringLiteral("sync_tbc"), QStringLiteral("chroma_decode"),
                               QStringLiteral("dropouts"), QStringLiteral("dropout_correction"), QStringLiteral("chroma_decoder"),
                               QStringLiteral("framing"), QStringLiteral("output"), QStringLiteral("preview"),
                               QStringLiteral("export"), QStringLiteral("audio")};
        int last = -1;
        for (const QString &k : want) {
            const int i = int(g.indexOf(k));
            QVERIFY2(i > last, qPrintable(k));
            last = i;
        }
        QCOMPARE(SettingsModel::groupLabel(QStringLiteral("sync_tbc")), QStringLiteral("Sync & Time Base"));
    }
    void valueTexts()
    {
        SettingsModel m;
        m.loadBuiltinSchemas();
        QCOMPARE(SettingsModel::valueText(*m.def(QStringLiteral("notch")), 1.4), QStringLiteral("1.4 MHz"));
        QCOMPARE(SettingsModel::valueText(*m.def(QStringLiteral("notch")), QJsonValue()), QStringLiteral("Off"));
        QCOMPARE(SettingsModel::valueText(*m.def(QStringLiteral("cafc")), QJsonValue()), QStringLiteral("Auto"));
        QCOMPARE(SettingsModel::valueText(*m.def(QStringLiteral("chroma_trap")), true), QStringLiteral("On"));
        QCOMPARE(m.changeSummary(QJsonObject{}, QJsonObject{{"sharpness", 10}, {"cafc", false}}),
                 QStringLiteral("Sharpness = 10, Chroma AFC = Off"));
        QCOMPARE(m.changeSummary(QJsonObject{{"sharpness", 10}}, QJsonObject{{"sharpness", 10}}), QString());
        TrimmedDoubleSpinBox spin;
        spin.setDecimals(4);
        spin.setRange(0, 100);
        spin.setSuffix(QStringLiteral(" MHz"));
        spin.setValue(20);
        QCOMPARE(spin.text(), QStringLiteral("20 MHz"));
        spin.setValue(28.636);
        QCOMPARE(spin.text(), QStringLiteral("28.636 MHz"));
        QCOMPARE(TrimmedDoubleSpinBox::decimalsFor(0.05), 2);
        QCOMPARE(TrimmedDoubleSpinBox::decimalsFor(1), 0);
    }
    void importedRfProfile()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto name = QUuid::createUuid().toString(QUuid::WithoutBraces);
        QFile source(dir.filePath(name + ".json"));
        QVERIFY(source.open(QIODevice::WriteOnly));
        QString error;
        const auto json = td::exportProfileJson("PAL_VHS+MONO", "{}", 20e6, &error);
        QVERIFY2(!json.isEmpty(), qPrintable(error));
        QCOMPARE(source.write(json), json.size());
        source.close();
        const auto path = profiles::importRfProfile(source.fileName(), &error);
        QVERIFY2(!path.isEmpty(), qPrintable(error));
        QVERIFY(path != source.fileName());
        const auto cleanup = qScopeGuard([&] {
            QFile::remove(path + ".removed");
            QFile::remove(path);
        });
        QCOMPARE(profiles::importRfProfile(source.fileName(), &error), path);
        SourcePanel panel;
        auto *family = panel.findChild<QComboBox *>("tapeFormat");
        QVERIFY(family);
        connect(&panel, &SourcePanel::importedRfChosen, &panel, &SourcePanel::setTapeProfile);
        connect(&panel, &SourcePanel::tapeProfileChosen, &panel, &SourcePanel::setTapeProfile);
        panel.setTapeProfile("PAL_VHS+MONO");
        const int i = family->findData(path);
        QVERIFY(i >= 0);
        family->showPopup();
        auto *view = family->view();
        const auto index = family->model()->index(i, 0);
        view->scrollTo(index);
        QTest::qWait(450);
        QTest::mouseClick(view->viewport(), Qt::LeftButton, Qt::NoModifier,
                          QPoint(10, view->visualRect(index).center().y()));
        QTRY_COMPARE(panel.tapeProfile(), path);
        QCOMPARE(family->currentText(), name);
        family->showPopup();
        const auto row = view->visualRect(family->model()->index(family->currentIndex(), 0));
        auto *viewport = view->viewport();
        const QPoint cross(qMin(row.right(), viewport->width() - 1) - 5, row.center().y());
        QTest::mouseMove(viewport, cross);
        QTRY_COMPARE(viewport->cursor().shape(), Qt::PointingHandCursor);
        const auto hover = viewport->grab().toImage();
        QTest::mouseMove(viewport, QPoint(10, row.center().y()));
        QTRY_VERIFY(viewport->cursor().shape() != Qt::PointingHandCursor);
        QVERIFY(hover != viewport->grab().toImage());
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, cross);
        QVERIFY(QFileInfo::exists(path));
        QVERIFY(source.exists());
        QCOMPARE(family->findData(path), -1);
        QCOMPARE(panel.tapeProfile(), QString("PAL_VHS"));
        QVERIFY(source.open(QIODevice::WriteOnly));
        const auto other = td::exportProfileJson("NTSC_VHS", "{}", 20e6, &error);
        QVERIFY(!other.isEmpty());
        QCOMPARE(source.write(other), other.size());
        source.close();
        const auto second = profiles::importRfProfile(source.fileName(), &error);
        QVERIFY(!second.isEmpty() && second != path);
        const auto cleanupSecond = qScopeGuard([&] { QFile::remove(second); });
        QCOMPARE(td::exportProfileJson(path, "{}", 20e6, &error), json);
        panel.setTapeProfile(second);
        QCOMPARE(family->findData(path), -1);
        panel.importProfile(path);
        QCOMPARE(panel.tapeProfile(), path);
        QVERIFY(family->findData(path) >= 0);
    }

    void importedRfError()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto format = QSettings::defaultFormat();
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
        const auto restore = qScopeGuard([format] { QSettings::setDefaultFormat(format); });
        QFile source(dir.filePath(QUuid::createUuid().toString(QUuid::WithoutBraces) + ".json"));
        QVERIFY(source.open(QIODevice::WriteOnly));
        source.write("{}");
        source.close();
        QString error;
        const auto path = QDir(profiles::rfProfileDir()).filePath(QFileInfo(source).fileName());
        MainWindow main;
        auto *panel = main.findChild<SourcePanel *>();
        QVERIFY(panel);
        auto *family = panel->findChild<QComboBox *>("tapeFormat");
        QVERIFY(family);
        auto *presets = main.findChild<profiles::PresetController *>();
        QVERIFY(presets);
        profiles::Preset saved;
        saved.name = QUuid::createUuid().toString(QUuid::WithoutBraces);
        saved.base = "PAL_VHS";
        saved.settings = {{"video_lpf_extra", 5250000}, {"sharpness", 30}};
        const auto presetPath = profiles::presetPath(saved.name);
        QVERIFY(profiles::savePresetFile(presetPath, saved, &error));
        const auto cleanupPreset = qScopeGuard([&] { QFile::remove(presetPath); });
        presets->selectPreset(saved.name);
        QCOMPARE(main.settings()->value("video_lpf_extra").toInt(), 5250000);
        QStringList imported;
        const auto removeImports = qScopeGuard([&] {
            for (const auto &file : imported)
                QFile::remove(file);
        });
        for (const QString &id : QStringList{"PAL_VHS", "NTSC_VHS"}) {
            QFile valid(dir.filePath(QUuid::createUuid().toString(QUuid::WithoutBraces) + ".json"));
            QVERIFY(valid.open(QIODevice::WriteOnly));
            const auto json = td::exportProfileJson(id, "{}", 20e6, &error);
            QVERIFY2(!json.isEmpty(), qPrintable(error));
            QCOMPARE(valid.write(json), json.size());
            valid.close();
            const auto stored = QDir(profiles::rfProfileDir()).filePath(QFileInfo(valid).fileName());
            imported.append(stored);
            panel->importProfile(valid.fileName());
            QVERIFY(presets->savedSettings().isEmpty());
            QVERIFY(QSettings().value("preset/last").toString().isEmpty());
            QVERIFY(main.settings()->isDefault("video_lpf_extra"));
            QCOMPARE(main.settings()->value("sharpness").toInt(), 30);
            QCOMPARE(panel->tapeProfile(), stored);
            QCOMPARE(family->currentData().toString(), stored);
        }
        const auto previous = panel->tapeProfile();
        main.settings()->setValue("video_lpf_extra", 5250000);
        QString message;
        QTimer timer;
        timer.setSingleShot(true);
        connect(&timer, &QTimer::timeout, &main, [&] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                message = box->text();
                box->accept();
            }
        });
        timer.start(0);
        panel->importProfile(source.fileName());
        td::profileDefaultsJson(source.fileName(), &error);
        QVERIFY(!error.isEmpty());
        QCOMPARE(message, error);
        QCOMPARE(panel->tapeProfile(), previous);
        QCOMPARE(family->currentData().toString(), previous);
        QCOMPARE(main.settings()->value("video_lpf_extra").toInt(), 5250000);
        QVERIFY(!QFileInfo::exists(path));
        QVERIFY(source.exists());
        QCOMPARE(family->findData(path), -1);
    }

    void tapeOverride()
    {
        SourcePanel panel;
        connect(&panel, &SourcePanel::tapeProfileChosen, &panel, &SourcePanel::setTapeProfile);
        panel.setTapeProfile("PAL_UMATIC_HI");
        auto *box = panel.findChild<QCheckBox *>("overrideSystem");
        auto *source = panel.findChild<QComboBox *>("tapeSystem");
        QVERIFY(box && source);
        QCOMPARE(source->count(), 2);
        box->click();
        QCOMPARE(source->count(), 9);
        source->setCurrentIndex(source->findText("SECAM"));
        emit source->activated(source->currentIndex());
        QCOMPARE(panel.tapeProfile(), QString("PAL_UMATIC_HI+SECAM_VHS"));
        QCOMPARE(source->currentText(), QString("SECAM"));
        QString error;
        auto get = [&](QString key) {
            return QJsonDocument::fromJson(td::exportProfileJson(key, "{}", 40e6, &error)).object();
        };
        auto mixed = get(panel.tapeProfile());
        QVERIFY2(!mixed.isEmpty(), qPrintable(error));
        QCOMPARE(mixed["sys_params"], get("SECAM_VHS")["sys_params"]);
        QCOMPARE(mixed["decoder_params"], get("PAL_UMATIC_HI")["decoder_params"]);
        box->click();
        QCOMPARE(panel.tapeProfile(), QString("PAL_UMATIC_HI"));
        QCOMPARE(source->count(), 2);
        panel.setTapeProfile("PAL_UMATIC_HI+SECAM_VHS");
        QVERIFY(box->isChecked());
        QCOMPARE(source->currentText(), QString("SECAM"));
        auto *family = panel.findChild<QComboBox *>("tapeFormat");
        auto *variant = panel.findChild<QComboBox *>("tapeVariant");
        QVERIFY(family && variant);
        auto pick = [](QComboBox *combo, const QString &text) {
            const int i = combo->findText(text);
            QVERIFY(i >= 0);
            combo->setCurrentIndex(i);
            emit combo->activated(i);
        };
        pick(family, "Video 2000");
        QCOMPARE(source->currentText(), QString("SECAM"));
        QCOMPARE(variant->currentText(), QString("Hi-band"));
        pick(source, "NTSC");
        QCOMPARE(family->currentText(), QString("Video 2000"));
        QCOMPARE(variant->currentText(), QString("Hi-band"));
        pick(variant, "LP");
        QCOMPARE(panel.tapeProfile(), QString("PAL_VIDEO2000_LP+NTSC_VHS"));
        pick(variant, "ET");
        QCOMPARE(panel.tapeProfile(), QString("PAL_VIDEO2000+NTSC_VHS+NTSC_SVHS_ET"));
        QCOMPARE(source->currentText(), QString("NTSC"));
        QCOMPARE(family->currentText(), QString("Video 2000"));
        QCOMPARE(variant->currentText(), QString("ET"));
        pick(source, "Monochrome");
        QCOMPARE(panel.tapeProfile(), QString("PAL_VIDEO2000+NTSC_VHS+NTSC_SVHS_ET+MONO"));
        auto mono = get(panel.tapeProfile());
        QVERIFY2(!mono.isEmpty(), qPrintable(error));
        auto params = mono.value("sys_params").toObject();
        QCOMPARE(params.value("color_system").toString(), QString("Monochrome"));
        QCOMPARE(params.value("frame_lines").toInt(), 525);
        pick(family, "S-VHS");
        QCOMPARE(panel.tapeProfile(), QString("NTSC_SVHS_ET+MONO"));
        QCOMPARE(source->currentText(), QString("Monochrome"));
        pick(source, "PAL");
        pick(source, "Monochrome");
        QCOMPARE(get(panel.tapeProfile()).value("sys_params").toObject().value("frame_lines").toInt(), 625);
        pick(source, "NTSC");
        QCOMPARE(panel.tapeProfile(), QString("NTSC_SVHS_ET"));
        QVERIFY(box->isChecked());
        panel.setTapeProfile("custom+file.json");
        QVERIFY(!box->isEnabled() && !source->isEnabled());
    }

    void tapeVariants()
    {
        SourcePanel panel;
        auto *family = panel.findChild<QComboBox *>(QStringLiteral("tapeFormat"));
        auto *variant = panel.findChild<QComboBox *>(QStringLiteral("tapeVariant"));
        auto *system = panel.findChild<QComboBox *>(QStringLiteral("tapeSystem"));
        QVERIFY(family && system && variant);
        QSignalSpy chosen(&panel, &SourcePanel::tapeProfileChosen);
        const auto ids = td::profileNames();
        for (const QString &id : ids) {
            panel.setTapeProfile(id);
            const auto info = profiles::describe(id);
            QCOMPARE(family->currentText(), info.family);
            QCOMPARE(variant->currentData().toString(), id);
            QCOMPARE(system->currentText(), info.system);
            QCOMPARE(system->currentData().toString(), id);
            QCOMPARE(family->currentData().toString(), id);
            QSet<QString> expected, systems;
            for (const auto &other : ids) {
                const auto t = profiles::describe(other);
                if (t.family != info.family)
                    continue;
                systems.insert(t.system);
                if (t.system == info.system)
                    expected.insert(t.id);
            }
            QCOMPARE(system->count(), systems.size());
            QCOMPARE(system->isEnabled(), system->count() > 1);
            for (int i = 0; i < system->count(); ++i) {
                QVERIFY(systems.remove(system->itemText(i)));
                const auto target = profiles::describe(system->itemData(i).toString());
                QCOMPARE(target.family, info.family);
                QCOMPARE(target.system, system->itemText(i));
            }
            QCOMPARE(variant->count(), expected.size());
            for (int i = 0; i < variant->count(); ++i)
                QVERIFY(expected.remove(variant->itemData(i).toString()));
            QCOMPARE(variant->isEnabled(), variant->count() > 1);
        }
        QVERIFY(chosen.isEmpty());
        panel.setTapeProfile(QStringLiteral("PAL_UMATIC_HI"));
        QCOMPARE(variant->itemText(0), QStringLiteral("Lo-band"));
        QCOMPARE(variant->currentText(), QStringLiteral("Hi-band"));
        QCOMPARE(variant->itemText(2), QStringLiteral("Hi-band SP"));
        emit variant->activated(2);
        QCOMPARE(chosen.takeFirst().first().toString(), QStringLiteral("PAL_UMATIC_SP"));
        QCOMPARE(system->count(), 2);
        emit system->activated(system->findText(QStringLiteral("NTSC")));
        QCOMPARE(chosen.takeFirst().first().toString(), QStringLiteral("NTSC_UMATIC"));
        panel.setTapeProfile(QStringLiteral("NTSC_UMATIC"));
        QCOMPARE(variant->count(), 1);
        QCOMPARE(variant->currentText(), QStringLiteral("Lo-band"));
        emit family->activated(family->findText(QStringLiteral("VHS")));
        QCOMPARE(chosen.takeFirst().first().toString(), QStringLiteral("NTSC_VHS"));
        panel.setTapeProfile(QStringLiteral("NTSC_VHS_LP"));
        emit system->activated(system->findText(QStringLiteral("PAL")));
        QCOMPARE(chosen.takeFirst().first().toString(), QStringLiteral("PAL_VHS_LP"));
        emit family->activated(family->findText(QStringLiteral("Video 2000")));
        QCOMPARE(chosen.takeFirst().first().toString(), QStringLiteral("PAL_VIDEO2000"));
        panel.setTapeProfile(QStringLiteral("custom.json"));
        QVERIFY(!system->isEnabled());
        QCOMPARE(system->count(), 0);
        QVERIFY(!variant->isEnabled());
        QCOMPARE(variant->count(), 0);
    }

    void tapeProfileNames()
    {
        struct Case
        {
            const char *id, *system, *format, *family;
        };
        const Case cases[] = {
            {"PAL_VHS", "PAL", "VHS", "VHS"},
            {"PAL_VHS_LP", "PAL", "VHS (LP)", "VHS"},
            {"NTSC_HI8_EP", "NTSC", "Hi8 (EP)", "Hi8"},
            {"PAL_SVHS_ET", "PAL", "S-VHS ET", "S-VHS"},
            {"PAL_UMATIC", "PAL", "U-matic Lo-band", "U-matic"},
            {"PAL_UMATIC_HI", "PAL", "U-matic Hi-band", "U-matic"},
            {"PAL_UMATIC_SP", "PAL", "U-matic Hi-band SP", "U-matic"},
            {"MESECAM_VHS", "MESECAM", "VHS", "VHS"},
            {"MPAL_VHS_EP", "PAL-M", "VHS (EP)", "VHS"},
            {"NLINHA_VHS_LP", "N-Linha", "VHS (LP)", "VHS"},
            {"SECAM_VHS", "SECAM", "VHS", "VHS"},
            {"405_BETAMAX", "405-line", "Betamax", "Betamax"},
            {"819_QUADRUPLEX", "819-line", "Quadruplex", "Quadruplex"},
            {"PAL_VIDEO2000_VP", "PAL", "Video 2000 (VP)", "Video 2000"},
            {"NTSC_BETAMAX_HIFI", "NTSC", "Betamax HiFi", "Betamax"},
            {"NTSC_SUPERBETA", "NTSC", "SuperBeta", "SuperBeta"},
            {"NTSC_VHD", "NTSC", "VHD", "VHD"},
            {"PAL_EIAJ", "PAL", "EIAJ", "EIAJ"},
            {"PAL_VCR_LP", "PAL", "VCR (LP)", "VCR"},
            {"PAL_TYPEB", "PAL", "Type B", "Type B"},
            {"NTSC_TYPEC", "NTSC", "Type C", "Type C"},
        };
        for (const Case &c : cases) {
            const profiles::TapeInfo t = profiles::describe(QString::fromUtf8(c.id));
            QCOMPARE(t.system, QString::fromUtf8(c.system));
            QCOMPARE(t.format, QString::fromUtf8(c.format));
            QCOMPARE(t.family, QString::fromUtf8(c.family));
            QVERIFY2(t.known, c.id);
        }
        // Unknown IDs still get a system and a format.
        const profiles::TapeInfo u = profiles::describe(QStringLiteral("ZZ_NEWTAPE_XP"));
        QCOMPARE(u.system, QStringLiteral("ZZ"));
        QVERIFY(u.format.startsWith(QStringLiteral("Newtape")));
        QVERIFY(!u.known);
        QCOMPARE(profiles::describe(QStringLiteral("WEIRD")).format, QStringLiteral("WEIRD"));
        QCOMPARE(profiles::tapeDisplayName(QStringLiteral("PAL_VHS_LP")), QStringLiteral("PAL VHS (LP)"));
        QCOMPARE(profiles::tapeDisplayName(QStringLiteral("/x/my.json")), QStringLiteral("my.json"));

        // Every built-in profile is recognised and has its own System + Format.
        const QStringList ids = td::profileNames();
        QVERIFY(ids.size() > 20);
        QSet<QString> seen;
        for (const QString &id : ids) {
            const profiles::TapeInfo t = profiles::describe(id);
            QVERIFY2(t.known, qPrintable(id));
            const QString pair = t.system + QLatin1Char('|') + t.format;
            QVERIFY2(!seen.contains(pair), qPrintable(pair));
            seen.insert(pair);
        }
    }
    void presets()
    {
        QDir(profiles::presetDir()).removeRecursively();
        SettingsModel m;
        m.loadBuiltinSchemas();
        QWidget window;
        profiles::PresetController c(&m, &window);
        c.setTapeProfile(QStringLiteral("PAL_VHS"));
        QCOMPARE(c.displayName(), QStringLiteral("Default"));
        m.setValue(QStringLiteral("sharpness"), 20);
        QVERIFY(c.isModified());
        QCOMPARE(c.combo()->currentText(), QStringLiteral("Default (Modified)"));
        m.setValue(QStringLiteral("decode_threads"), 9); // machine-level: no effect on presets
        profiles::Preset p;
        p.base = QStringLiteral("NTSC_VHS");
        p.settings = QJsonObject{{"sharpness", 30}, {"decode_threads", 1}};
        QVERIFY(profiles::savePresetFile(profiles::presetPath(QStringLiteral("Test preset")), p, nullptr));
        QSignalSpy tape(&c, &profiles::PresetController::tapeProfileRequested);
        c.selectPreset(QStringLiteral("Test preset"));
        QCOMPARE(m.value(QStringLiteral("sharpness")).toInt(), 30);
        QCOMPARE(m.value(QStringLiteral("decode_threads")).toInt(), 9);
        QCOMPARE(tape.size(), 1);
        QCOMPARE(tape.first().first().toString(), QStringLiteral("NTSC_VHS"));
        QVERIFY(c.isModified()); // the tape profile is still PAL_VHS
        c.setTapeProfile(QStringLiteral("NTSC_VHS"));
        QVERIFY(!c.isModified());
        QCOMPARE(c.combo()->currentText(), QStringLiteral("Test preset"));
        m.setValue(QStringLiteral("sharpness"), 31);
        QCOMPARE(c.displayName(), QStringLiteral("Test preset (Modified)"));
        c.revertToSaved();
        QCOMPARE(m.value(QStringLiteral("sharpness")).toInt(), 30);
        QVERIFY(!c.isModified());
        c.selectPreset(QString()); // Default: everything at its default
        QVERIFY(m.isDefault(QStringLiteral("sharpness")));
        QVERIFY(!c.isModified());
        QCOMPARE(profiles::legacyPresetName(QStringLiteral("user:Old")), QStringLiteral("Old"));
        QVERIFY(profiles::legacyPresetName(QStringLiteral("PAL_VHS")).isEmpty());
        QDir(profiles::presetDir()).removeRecursively();
    }
};

QTEST_MAIN(SettingsPanelTest)
#include "test_settingspanel.moc"
