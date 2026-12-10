// Update check: version comparison, the VERSION file and the weekly interval.
#include <QtTest>

#include "app/updatecheck.h"

class TestUpdateCheck : public QObject
{
    Q_OBJECT
private slots:
    void compare()
    {
        QCOMPARE(update::compareVersions("1.0", "1.0.0"), 0);
        QVERIFY(update::compareVersions("1.0", "1.0.1") < 0);
        QVERIFY(update::compareVersions("1.10", "1.9") > 0);
        QVERIFY(update::compareVersions("0.1.0", "1.0") < 0);
    }
    void parse()
    {
        update::Info i;
        QVERIFY(update::parse("{\"version\":\"1.1\",\"notes\":\"n\",\"download_url\":\"https://x.org/d\"}", "1.0", &i));
        QVERIFY(i.available);
        QCOMPARE(i.downloadUrl, QStringLiteral("https://x.org/d"));
        QVERIFY(update::parse("{\"version\":\"1.0\",\"download_url\":\"javascript:x\"}", "1.0", &i));
        QVERIFY(!i.available);
        QCOMPARE(i.downloadUrl, update::defaultDownloadUrl());
        QVERIFY(!update::parse("{\"version\":\"abc\"}", "1.0", &i));
        QVERIFY(!update::parse("not json", "1.0", &i));
    }
    void interval()
    {
        QVERIFY(update::intervalElapsed(0, 1000000));
        QVERIFY(!update::intervalElapsed(1000000, 1000000 + 3600));
        QVERIFY(update::intervalElapsed(1000000, 1000000 + update::kIntervalSeconds));
        QVERIFY(update::intervalElapsed(2000000, 1000000)); // clock set back
    }
};

QTEST_MAIN(TestUpdateCheck)
#include "test_updatecheck.moc"
