// Export window: options bound live to the SettingsModel, empty states
// (no audio tracks, nothing running, details folded) and the one-shot
// export's refusal without a capture. No capture needed, except for
// exportsWithDifferentRanges, which generates a small noise capture
// (no picture: each export writes 0 frames, but ffmpeg runs for real).
#include <QCheckBox>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QComboBox>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalSpy>
#include <QTest>
#include <QToolButton>
#include <QTreeWidget>

#include "export/exportdialog.h"
#include "export/exportplan.h"
#include "export/quickexport.h"
#include "export/ffmpegsink.h"
#include "settings/settingsmodel.h"
#include "widgets/timeline.h"

class TestExportDialog : public QObject
{
    Q_OBJECT
private slots:
    void optionsBoundToSettings();
    void emptyStates();
    void quickExportWithoutCapture();
    void exportsWithDifferentRanges();
};

static QLabel *labelWithText(QWidget *w, const QString &text)
{
    for (QLabel *l : w->findChildren<QLabel *>())
        if (l->text() == text)
            return l;
    return nullptr;
}

void TestExportDialog::optionsBoundToSettings()
{
    SettingsModel model;
    model.loadBuiltinSchemas();
    QVERIFY(model.def(QStringLiteral("export_profile")));
    ExportDialog d;
    ExportContext ctx;
    ctx.settings = &model;
    d.setContext(ctx);

    auto *profile = d.findChild<QComboBox *>(QStringLiteral("export_profile"));
    auto *hw = d.findChild<QComboBox *>(QStringLiteral("export_hwaccel"));
    auto *audio = d.findChild<QComboBox *>(QStringLiteral("audio_profile"));
    auto *luma = d.findChild<QCheckBox *>(QStringLiteral("export_luma_only"));
    auto *chapters = d.findChild<QCheckBox *>(QStringLiteral("export_chapters"));
    QVERIFY(profile && hw && audio && luma && chapters);
    QCOMPARE(profile->count(), model.def(QStringLiteral("export_profile"))->choices.size());
    QCOMPARE(profile->currentData().toString(), model.value(QStringLiteral("export_profile")).toString());

    // Model -> widgets.
    model.setValue(QStringLiteral("export_profile"), QStringLiteral("prores_hq"));
    QCOMPARE(profile->currentData().toString(), QStringLiteral("prores_hq"));
    model.setValue(QStringLiteral("export_luma_only"), true);
    QVERIFY(luma->isChecked());

    // Widgets -> model.
    const int idx = audio->findData(QStringLiteral("pcm"));
    QVERIFY(idx >= 0);
    audio->setCurrentIndex(idx);
    emit audio->activated(idx);
    QCOMPARE(model.value(QStringLiteral("audio_profile")).toString(), QStringLiteral("pcm"));

    // Bit depth: one control, for FLAC and PCM only; PCM at 16 bit is pcm_16.
    auto *bits = d.findChild<QComboBox *>(QStringLiteral("audio_bits"));
    QVERIFY(bits);
    QVERIFY(!bits->isHidden());
    const int b16 = bits->findData(QStringLiteral("16"));
    QVERIFY(b16 >= 0);
    bits->setCurrentIndex(b16);
    emit bits->activated(b16);
    QCOMPARE(exportAudioProfile(model), QStringLiteral("pcm_16"));
    QCOMPARE(exportAudioBits(model), 16);
    model.setValue(QStringLiteral("audio_profile"), QStringLiteral("aac"));
    QVERIFY(bits->isHidden());
    QCOMPARE(exportAudioProfile(model), QStringLiteral("aac"));
    model.setValue(QStringLiteral("audio_profile"), QStringLiteral("auto")); // prores_hq: PCM
    QVERIFY(!bits->isHidden());
    QCOMPARE(exportAudioProfile(model), QStringLiteral("pcm_16"));
    // Old values: PCM 24-bit and the 32-bit depth.
    model.setValues(QJsonObject{{"audio_profile", "pcm_24"}, {"audio_bits", "32"}});
    QCOMPARE(model.value(QStringLiteral("audio_profile")).toString(), QStringLiteral("pcm"));
    QCOMPARE(model.value(QStringLiteral("audio_bits")).toString(), QStringLiteral("24"));
    model.setValue(QStringLiteral("audio_profile"), QStringLiteral("pcm_16"));
    QCOMPARE(exportAudioProfile(model), QStringLiteral("pcm_16"));
    model.setValues(QJsonObject{{"audio_bits", "32"}, {"audio_profile", "flac"}});
    QCOMPARE(exportAudioBits(model), 24);
    QCOMPARE(bits->currentData().toString(), QStringLiteral("24"));

    // The other export settings are in this window too.
    for (const char *key : {"export_field_order", "export_black_level", "export_no_signal", "audio_rate"})
        QVERIFY2(d.findChild<QWidget *>(QLatin1String(key)), key);
    auto *side = d.findChild<QCheckBox *>(QStringLiteral("export_side_tbc"));
    QVERIFY(side);
    side->setChecked(true);
    QVERIFY(model.flag(QStringLiteral("export_side_tbc")));
    luma->setChecked(false);
    QCOMPARE(model.flag(QStringLiteral("export_luma_only")), false);

    // A profile without colour forces the export luma only: ticked and
    // greyed, the user's own choice (unticked) untouched and back afterwards.
    QVERIFY(!luma->isChecked() && luma->isEnabled());
    model.setContext(QStringLiteral("PAL"), false);
    QVERIFY(luma->isChecked() && !luma->isEnabled());
    QCOMPARE(model.flag(QStringLiteral("export_luma_only")), false);
    model.setContext(QStringLiteral("PAL"), true);
    QVERIFY(!luma->isChecked() && luma->isEnabled());
    // The old Luma-only decode (skip_chroma) now means luma-only preview and export.
    model.setValue(QStringLiteral("skip_chroma"), true);
    QVERIFY(luma->isChecked() && luma->isEnabled());
    QVERIFY(model.flag(QStringLiteral("preview_luma_only")));
    luma->setChecked(false);
    model.reset(QStringLiteral("preview_luma_only"));

    // Allowed choices and external disabling.
    model.setAllowedChoices(QStringLiteral("export_hwaccel"), {QStringLiteral("none"), QStringLiteral("vaapi")});
    QCOMPARE(hw->count(), 2);
    model.setValue(QStringLiteral("export_chapters"), true);
    model.setExternalDisabled(QStringLiteral("export_chapters"), QStringLiteral("No markers"), false);
    QVERIFY(!chapters->isEnabled());
    QVERIFY(!chapters->isChecked()); // forced off while there are no markers
    QCOMPARE(chapters->toolTip(), QStringLiteral("No markers"));
    model.setExternalDisabled(QStringLiteral("export_chapters"), QString());
    QVERIFY(chapters->isEnabled() && chapters->isChecked());
}

void TestExportDialog::emptyStates()
{
    SettingsModel model;
    model.loadBuiltinSchemas();
    ExportDialog d;
    ExportContext ctx;
    ctx.settings = &model;
    d.setContext(ctx);
    d.show();
    QVERIFY(QTest::qWaitForWindowExposed(&d));

    QLabel *noTracks = labelWithText(&d, QStringLiteral("No audio tracks — video only"));
    QVERIFY(noTracks && noTracks->isVisible());
    QVERIFY(!d.findChild<QTreeWidget *>()->isVisible());
    QProgressBar *bar = d.findChild<QProgressBar *>();
    QVERIFY(!bar->isVisible());
    QCOMPARE(bar->format(), QStringLiteral("%p%"));
    for (QPlainTextEdit *e : d.findChildren<QPlainTextEdit *>())
        QVERIFY(!e->isVisible()); // command + log folded under "Details"
    QToolButton *details = d.findChild<QToolButton *>();
    QVERIFY(details && details->isCheckable() && !details->isChecked());
    details->setChecked(true);
    for (QPlainTextEdit *e : d.findChildren<QPlainTextEdit *>())
        QVERIFY(e->isVisible());
    QVERIFY(!d.isRunning());
    d.setOutputPath(QStringLiteral("/tmp/x.mkv"), true);
    QCOMPARE(d.outputPath(), QStringLiteral("/tmp/x.mkv"));
}

void TestExportDialog::quickExportWithoutCapture()
{
    ExportContext ctx;
    int calls = 0;
    quickexport::Options o;
    o.showResult = false;
    const ExportResult r = quickexport::run(nullptr, ctx, QStringLiteral("/tmp/x.mkv"), [&calls](bool) { ++calls; }, nullptr, o);
    QVERIFY(!r.ok);
    QVERIFY(!r.error.isEmpty());
    QCOMPARE(calls, 0);
}

void TestExportDialog::exportsWithDifferentRanges()
{
    if (findFfmpeg(QString()).isEmpty())
        QSKIP("ffmpeg not found");
    QTemporaryDir dir;
    const QString rf = dir.filePath(QStringLiteral("tape.u8"));
    {
        QFile f(rf);
        QVERIFY(f.open(QIODevice::WriteOnly));
        QByteArray block(1 << 20, Qt::Uninitialized);
        QRandomGenerator rng(7);
        for (int i = 0; i < 8; ++i) {
            rng.fillRange(reinterpret_cast<quint32 *>(block.data()), block.size() / 4);
            f.write(block);
        }
    }
    QString err;
    td::SourcePtr source = td::Source::open(rf, td::InputFormat::U8, 40e6, &err);
    td::SpecPtr spec = source ? td::Spec::create(source, QStringLiteral("PAL_VHS"), QByteArrayLiteral("{}"), &err) : nullptr;
    QVERIFY2(spec, qPrintable(err));
    SettingsModel model;
    model.loadBuiltinSchemas();
    const VideoParams vp = spec->videoParams();
    model.setContext(vp.colorSystem, true);
    model.setValue(QStringLiteral("export_decode_threads"), 0);

    Timeline timeline;
    ExportDialog d;
    ExportContext ctx;
    ctx.source = source;
    ctx.spec = spec;
    ctx.settings = &model;
    ctx.suggestedBase = dir.filePath(QStringLiteral("tape"));
    ctx.timeline = &timeline;
    d.setContext(ctx);
    d.show();
    QVERIFY(QTest::qWaitForWindowExposed(&d));
    QCOMPARE(d.outputPath(), dir.filePath(QStringLiteral("tape.mkv")));
    auto *estimate = d.findChild<QLabel *>(QStringLiteral("estimate"));
    QVERIFY(estimate && estimate->text().startsWith(QStringLiteral("≈ ")));
    QVERIFY(estimate->text().contains(QStringLiteral(" free on ")));

    QPushButton *exportButton = nullptr, *jobFileButton = nullptr;
    for (QPushButton *b : d.findChildren<QPushButton *>()) {
        if (b->text() == QStringLiteral("Export"))
            exportButton = b;
        if (b->text() == QStringLiteral("Add to Job Queue"))
            jobFileButton = b;
    }
    QVERIFY(exportButton && jobFileButton);

    // First export: 0.025 s – 0.1 s (the window follows the timeline live).
    timeline.setInPoint(1'000'000);
    timeline.setOutPoint(4'000'000);
    QCOMPARE(d.currentRange().in, quint64(1'000'000));
    QCOMPARE(d.currentRange().out, quint64(4'000'000));
    bool rangeShown = false;
    for (QLabel *l : d.findChildren<QLabel *>())
        rangeShown |= l->text().startsWith(QStringLiteral("00:00:00.025 – 00:00:00.100"));
    QVERIFY(rangeShown);
    const QString first = dir.filePath(QStringLiteral("tape_00m00s-00m00s.mkv"));
    QCOMPARE(d.outputPath(), first);
    exportButton->click();
    QTRY_VERIFY_WITH_TIMEOUT(!d.isRunning(), 120000);
    QVERIFY(QFileInfo::exists(first));

    // The output exists now: the suggestion moves on.
    QCOMPARE(d.outputPath(), dir.filePath(QStringLiteral("tape_00m00s-00m00s_2.mkv")));

    // Job queue file: the request carries the range, and the next suggestion
    // does not reuse that output.
    timeline.setInPoint(5'000'000);
    timeline.setOutPoint(7'000'000);
    int enqueued = 0;
    ExportRange enqueuedRange;
    QString enqueuedOutput;
    connect(&d, &ExportDialog::enqueueRequested, this, [&](ExportRange range, QString output) {
        ++enqueued;
        enqueuedRange = range;
        enqueuedOutput = output;
    });
    jobFileButton->click();
    QCOMPARE(enqueued, 1);
    QCOMPARE(enqueuedRange.in, quint64(5'000'000));
    QCOMPARE(enqueuedOutput, dir.filePath(QStringLiteral("tape_00m00s-00m00s_2.mkv")));
    QCOMPARE(d.outputPath(), dir.filePath(QStringLiteral("tape_00m00s-00m00s_3.mkv")));

    // Second export: another range.
    const QString second = d.outputPath();
    exportButton->click();
    QTRY_VERIFY_WITH_TIMEOUT(!d.isRunning(), 120000);
    QVERIFY(QFileInfo::exists(second));
    timeline.clearInOut();
    QCOMPARE(d.currentRange().in, quint64(0));
    QCOMPARE(d.outputPath(), dir.filePath(QStringLiteral("tape.mkv")));
}

QTEST_MAIN(TestExportDialog)
#include "tst_exportdialog.moc"
