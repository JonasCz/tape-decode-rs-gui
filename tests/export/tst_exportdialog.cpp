// Queue-export window: options bound live to the SettingsModel, empty states
// (no audio tracks, no queue, nothing running, details folded) and the
// one-shot export's refusal without a capture. No capture needed.
#include <QCheckBox>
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
#include "settings/settingsmodel.h"

class TestExportDialog : public QObject
{
    Q_OBJECT
private slots:
    void optionsBoundToSettings();
    void emptyStates();
    void quickExportWithoutCapture();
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

    // Allowed choices and external disabling.
    model.setAllowedChoices(QStringLiteral("export_hwaccel"), {QStringLiteral("none"), QStringLiteral("vaapi")});
    QCOMPARE(hw->count(), 2);
    model.setExternalDisabled(QStringLiteral("export_chapters"), QStringLiteral("No markers"));
    QVERIFY(!chapters->isEnabled());
    QCOMPARE(chapters->toolTip(), QStringLiteral("No markers"));
    model.setExternalDisabled(QStringLiteral("export_chapters"), QString());
    QVERIFY(chapters->isEnabled());

    // "More export settings…"
    QSignalSpy more(&d, &ExportDialog::moreSettingsRequested);
    QPushButton *moreButton = nullptr;
    for (QPushButton *b : d.findChildren<QPushButton *>())
        if (b->text().startsWith(QStringLiteral("More export settings")))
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

QTEST_MAIN(TestExportDialog)
#include "tst_exportdialog.moc"
