// `tape-decode-gui --decode` (jobs/decodecli.cpp), run as a program. The
// argument checks need no sample; the decode needs $TDGUI_SYNTH_SAMPLE (the
// synthetic PAL VHS capture, u8, 20 MHz) and ffmpeg, else it is skipped.
#include <QFile>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>

class DecodeCli : public QObject
{
    Q_OBJECT
    struct Run
    {
        int code = -1;
        QByteArray out, err;
    };
    static Run run(const QStringList &args)
    {
        QProcess p;
        p.start(QStringLiteral(TDGUI_APP), args);
        Run r;
        if (!p.waitForFinished(240000))
            return r;
        r.code = p.exitCode();
        r.out = p.readAllStandardOutput();
        r.err = p.readAllStandardError();
        return r;
    }

    // PAL VHS luma RF (s16, 20 MHz) of `fields` fields, the carrier alone at
    // the blanking level in half lines [blankFrom, blankTo).
    static QByteArray lumaRf(int fields, int blankFrom, int blankTo)
    {
        constexpr int half = 640, field = 625, lead = 40;
        QVector<qint16> out;
        out.reserve(qsizetype(lead + fields * field) * half);
        double phase = 0;
        for (int h = 0; h < lead + fields * field; ++h) {
            const int since = h - lead, at = (since + field) % field;
            const bool onLine = since % 2 == 0, blank = h >= blankFrom && h < blankTo;
            const int sync = blank ? 0 : at < 5 ? 546 : (at < 10 || at >= field - 5) ? 47 : onLine ? 94 : 0;
            const bool picture = !blank && at >= 45 && at < field - 5;
            for (int i = 0; i < half; ++i) {
                const bool active = picture && (onLine ? i >= 210 : i < half - 30);
                const double ire = i < sync ? -43.0 : active ? 40.0 : 0.0;
                phase = std::fmod(phase + 2 * M_PI * (4.1e6 + 7e3 * ire) / 20e6, 2 * M_PI);
                out << qint16(9000.0 * std::sin(phase));
            }
        }
        return QByteArray(reinterpret_cast<const char *>(out.constData()), out.size() * qsizetype(sizeof(qint16)));
    }

private slots:
    void help()
    {
        const Run h = run({"--decode", "--help"});
        QCOMPARE(h.code, 0);
        QVERIFY(h.out.contains("--field-log"));
        QVERIFY(h.out.contains("--options"));
    }
    void badArguments()
    {
        QTemporaryDir dir;
        const QString out = dir.filePath("o.mkv");
        QCOMPARE(run({"--decode", dir.filePath("missing.u8"), "--output", out}).code, 1);
        const QString in = dir.filePath("capture.u8");
        QFile f(in);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QByteArray(1000, '\x80'));
        f.close();
        QCOMPARE(run({"--decode", in}).code, 1); // no --output
        QCOMPARE(run({"--decode", in, "--output", out, "--nonsense"}).code, 1);
        const Run r = run({"--decode", in, "--output", out, "--set", "{\"no_such_key\":1}"});
        QCOMPARE(r.code, 1);
        QVERIFY2(r.err.contains("no_such_key"), r.err.constData());
    }
    // A stretch without sync pulses keeps its length in the export, whether it
    // starts in the first or the second field of a frame: as noise, black, or
    // the last good frame. With fallback_vsync the decoder finds no fields in
    // it (unless it free-runs), without it fields without sync.
    void blankStretch_data()
    {
        QTest::addColumn<int>("startField");
        QTest::addColumn<QString>("mode");
        QTest::addColumn<bool>("gap");
        for (int start : {20, 21}) {
            for (const char *mode : {"noise", "black", "repeat", "skip"})
                QTest::addRow("%s from field %d", mode, start) << start << QString(mode) << true;
            QTest::addRow("repeat without sync from field %d", start) << start << "repeat" << false;
        }
        QTest::addRow("repeat from the start") << -1 << "repeat" << false;
    }
    void blankStretch()
    {
        if (QStandardPaths::findExecutable("ffmpeg").isEmpty())
            QSKIP("needs ffmpeg");
        QFETCH(int, startField);
        QFETCH(QString, mode);
        QFETCH(bool, gap);
        QTemporaryDir dir;
        const QString in = dir.filePath("capture.s16"), out = dir.filePath("o.mkv");
        QFile f(in);
        QVERIFY(f.open(QIODevice::WriteOnly));
        const int from = 40 + startField * 625 + 100;
        f.write(lumaRf(80, from, from + 30 * 625));
        f.close();
        const Run r = run({"--decode", in, "--format", "s16le", "--rate", "20", "--output", out,
                           "--options", gap ? "{\"fallback_vsync\":true}" : "{}",
                           "--set", QStringLiteral("{\"export_no_signal\":\"%1\"}").arg(mode)});
        QVERIFY2(r.code == 0, r.err.constData());
        const auto m = QRegularExpression("done: (\\d+) frames \\((\\d+) black, (\\d+) repeated").match(QString::fromUtf8(r.out));
        QVERIFY2(m.hasMatch(), r.out.constData());
        const int frames = m.captured(1).toInt(), black = m.captured(2).toInt(), repeated = m.captured(3).toInt();
        qInfo("%d frames, %d black, %d repeated", frames, black, repeated);
        if (mode == "skip")
            QVERIFY(frames < 30 && black == 0);
        else
            QVERIFY(frames >= 37 && frames <= 41);
        if (mode == "noise")
            QCOMPARE(black, 0);
        if (mode == "black")
            QVERIFY(black >= 12 && black <= 17);
        if (mode != "repeat") {
            QCOMPARE(repeated, 0);
            return;
        }
        if (startField < 0) { // nothing to repeat yet
            QCOMPARE(repeated, 0);
            QVERIFY(black >= 10);
            return;
        }
        QCOMPARE(black, 0);
        QVERIFY(repeated >= 12 && repeated <= 17);
        // The picture, not black, in the middle of the stretch.
        QProcess ff;
        ff.start("ffmpeg", {"-v", "error", "-i", out, "-vf", "select=eq(n\\,17)", "-frames:v", "1",
                            "-pix_fmt", "gray", "-f", "rawvideo", "-"});
        QVERIFY(ff.waitForFinished(60000));
        const QByteArray gray = ff.readAllStandardOutput();
        QVERIFY(!gray.isEmpty());
        double sum = 0;
        for (char c : gray)
            sum += uchar(c);
        qInfo("mean level %.1f", sum / double(gray.size()));
        QVERIFY(sum / double(gray.size()) > 60);
    }
    void decodeSynth()
    {
        const QString sample = qEnvironmentVariable("TDGUI_SYNTH_SAMPLE");
        if (sample.isEmpty() || !QFile::exists(sample) || QStandardPaths::findExecutable("ffmpeg").isEmpty())
            QSKIP("needs $TDGUI_SYNTH_SAMPLE and ffmpeg");
        QTemporaryDir dir;
        const QString out = dir.filePath("o.mkv"), csv = dir.filePath("fields.csv");
        const Run r = run({"--decode", sample, "--format", "u8", "--rate", "20", "--output", out,
                           "--duration", "1", "--field-log", csv});
        QVERIFY2(r.code == 0, r.err.constData());
        QVERIFY(QFileInfo(out).size() > 0);
        QFile f(csv);
        QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
        const QList<QByteArray> lines = f.readAll().trimmed().split('\n');
        QVERIFY(lines.first().startsWith("index,seq_no,file_loc"));
        QVERIFY2(lines.size() > 40, QByteArray::number(lines.size()).constData());
        QCOMPARE(lines[1].split(',').size(), lines[0].split(',').size());
    }
};

QTEST_GUILESS_MAIN(DecodeCli)
#include "tst_decodecli.moc"
