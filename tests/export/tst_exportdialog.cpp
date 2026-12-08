// Queue-export window: options bound live to the SettingsModel, empty states
// (no audio tracks, no queue, nothing running, details folded) and the
// one-shot export's refusal without a capture. No capture needed, except for
// queuedExportsWithDifferentRanges, which generates a small noise capture
// (no picture: each export writes 0 frames, but the queue runs for real).
#include <QApplication>
#include <QCheckBox>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QTimer>
#include <QComboBox>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalSpy>
#include <QTableWidget>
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
    void queuedExportsWithDifferentRanges();
};

// Clicks the button whose text starts with `prefix` in the next modal box.
static void clickInNextMessageBox(const QString &prefix)
{
    QTimer::singleShot(0, [prefix] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box) {
            clickInNextMessageBox(prefix); // not shown yet
            return;
        }
        for (QAbstractButton *b : box->buttons())
            if (b->text().startsWith(prefix)) {
                b->click();
                return;
            }
        box->reject();
    });
}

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
    QVERIFY(!d.findChild<QTableWidget *>()->isVisible());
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

void TestExportDialog::queuedExportsWithDifferentRanges()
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

    // First export: 0.025 s – 0.1 s (the window follows the timeline live).
    timeline.setInPoint(1'000'000);
    timeline.setOutPoint(4'000'000);
    QCOMPARE(d.currentRange().in, quint64(1'000'000));
    QCOMPARE(d.currentRange().out, quint64(4'000'000));
    bool rangeShown = false;
    for (QLabel *l : d.findChildren<QLabel *>())
        rangeShown |= l->text().startsWith(QStringLiteral("00:00:00.025 – 00:00:00.100"));
    QVERIFY(rangeShown);
    QCOMPARE(d.outputPath(), dir.filePath(QStringLiteral("tape_00m00s-00m00s.mkv")));
    QVERIFY(d.addToQueue());

    // Second export: another range; the suggested name must not collide.
    timeline.setInPoint(5'000'000);
    timeline.setOutPoint(7'000'000);
    QCOMPARE(d.currentRange().in, quint64(5'000'000));
    QCOMPARE(d.outputPath(), dir.filePath(QStringLiteral("tape_00m00s-00m00s_2.mkv")));
    QVERIFY(d.addToQueue());
    QCOMPARE(d.queueSize(), 2);
    QCOMPARE(d.queueRange(0).in, quint64(1'000'000));
    QCOMPARE(d.queueRange(0).out, quint64(4'000'000));
    QCOMPARE(d.queueRange(1).in, quint64(5'000'000));
    QCOMPARE(d.queueRange(1).out, quint64(7'000'000));
    QVERIFY(d.queueOutput(0) != d.queueOutput(1));
    QCOMPARE(d.outputPath(), dir.filePath(QStringLiteral("tape_00m00s-00m00s_3.mkv")));

    // The table shows each job's range and duration.
    auto *table = d.findChild<QTableWidget *>();
    QVERIFY(table && table->isVisible());
    QCOMPARE(table->rowCount(), 2);
    QCOMPARE(table->item(0, 0)->text(), QStringLiteral("00:00:00.025 – 00:00:00.100"));
    QCOMPARE(table->item(0, 1)->text(), QStringLiteral("00:00:00.075"));
    QCOMPARE(table->item(1, 0)->text(), QStringLiteral("00:00:00.125 – 00:00:00.175"));
    QCOMPARE(table->item(1, 1)->text(), QStringLiteral("00:00:00.050"));
    QVERIFY(estimate->text().contains(QStringLiteral("queued: ≈ ")));

    // A duplicate output typed by hand: refused (Cancel) ...
    d.setOutputPath(d.queueOutput(0), true);
    clickInNextMessageBox(QStringLiteral("Cancel"));
    QVERIFY(!d.addToQueue());
    QCOMPARE(d.queueSize(), 2);
    // ... or renamed on request.
    d.setOutputPath(d.queueOutput(0), true);
    clickInNextMessageBox(QStringLiteral("Rename to"));
    QVERIFY(d.addToQueue());
    QCOMPARE(d.queueSize(), 3);
    QCOMPARE(d.queueOutput(2), dir.filePath(QStringLiteral("tape_00m00s-00m00s_3.mkv")));

    // Changing the range after adding does not change the queued jobs.
    timeline.clearInOut();
    QCOMPARE(d.currentRange().in, quint64(0));
    QCOMPARE(d.queueRange(1).in, quint64(5'000'000));
    QCOMPARE(d.outputPath(), dir.filePath(QStringLiteral("tape.mkv")));

    // Run them: each job exports the range it was added with (the reports say so).
    QPushButton *start = nullptr;
    for (QPushButton *b : d.findChildren<QPushButton *>())
        if (b->text() == QStringLiteral("Start"))
            start = b;
    QVERIFY(start);
    start->click();
    QTRY_VERIFY_WITH_TIMEOUT(!d.isRunning(), 120000);
    const quint64 expectIn[] = {1'000'000, 5'000'000, 5'000'000};
    for (int i = 0; i < 3; ++i) {
        QFile rep(d.queueOutput(i) + QStringLiteral(".report.json"));
        QVERIFY2(rep.open(QIODevice::ReadOnly), qPrintable(rep.fileName() + QStringLiteral(" / ") + d.queueState(i)));
        const QJsonObject o = QJsonDocument::fromJson(rep.readAll()).object();
        QCOMPARE(quint64(o["range"].toObject()["in_sample"].toDouble()), expectIn[i]);
    }
}

QTEST_MAIN(TestExportDialog)
#include "tst_exportdialog.moc"
