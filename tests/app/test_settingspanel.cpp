// Settings panel: changed count, "Changed only" filter, copy text / command line.
#include <QtTest>
#include <QToolButton>

#include "settings/settingsmodel.h"
#include "settings/settingspanel.h"

class SettingsPanelTest : public QObject
{
    Q_OBJECT
private slots:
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
    }
};

QTEST_MAIN(SettingsPanelTest)
#include "test_settingspanel.moc"
