// Export window: options bound live to the SettingsModel, empty states
// (no audio tracks, nothing running, details folded) and the one-shot
// export's refusal without a capture. No capture needed, except for
// exportsWithDifferentRanges, which generates a small noise capture
// (no picture: each export writes 0 frames, but ffmpeg runs for real).
#include <QCheckBox>
#include <QFile>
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
    const int idx = audio->findData(QStringLiteral("pcm_16"));
    QVERIFY(idx >= 0);
    audio->setCurrentIndex(idx);
    emit audio->activated(idx);
    QCOMPARE(model.value(QStringLiteral("audio_profile")).toString(), QStringLiteral("pcm_16"));
    luma->setChecked(false);
    QCOMPARE(model.flag(QStringLiteral("export_luma_only")), false);

    // Luma-only decode forces the export luma only: ticked and greyed, the
    // user's own choice (unticked) untouched and back afterwards.
    QVERIFY(!luma->isChecked() && luma->isEnabled());
    model.setValue(QStringLiteral("skip_chroma"), true);
    QVERIFY(luma->isChecked() && !luma->isEnabled());
    QCOMPARE(model.flag(QStringLiteral("export_luma_only")), false);
    model.setValue(QStringLiteral("skip_chroma"), false);
    QVERIFY(!luma->isChecked() && luma->isEnabled());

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

    // "More Export Settings…"
    QSignalSpy more(&d, &ExportDialog::moreSettingsRequested);
    QPushButton *moreButton = nullptr;
    for (QPushButton *b : d.findChildren<QPushButton *>())
        if (b->text().startsWith(QStringLiteral("More Export Settings")))
            moreButton = b;
    QVERIFY(moreButton);
    moreButton->click();
    QCOMPARE(more.count(), 1);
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
        if (b->text() == QStringLiteral("Add to Job Queue File"))
            jobFileButton = b;
    }
    QVERIFY(exportButton && jobFileButton);
    auto reportIn = [](const QString &output) {
        QFile rep(output + QStringLiteral(".report.json"));
        if (!rep.open(QIODevice::ReadOnly))
            return quint64(~0ull);
        return quint64(QJsonDocument::fromJson(rep.readAll()).object()["range"].toObject()["in_sample"].toDouble());
    };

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
    QCOMPARE(reportIn(first), quint64(1'000'000));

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
    QCOMPARE(reportIn(second), quint64(5'000'000));
    timeline.clearInOut();
    QCOMPARE(d.currentRange().in, quint64(0));
    QCOMPARE(d.outputPath(), dir.filePath(QStringLiteral("tape.mkv")));
}

QTEST_MAIN(TestExportDialog)
#include "tst_exportdialog.moc"
