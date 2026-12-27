// `tape-decode-gui --decode` (jobs/decodecli.cpp), run as a program. The
// argument checks need no sample; the decode needs $TDGUI_SYNTH_SAMPLE (the
// synthetic PAL VHS capture, u8, 20 MHz) and ffmpeg, else it is skipped.
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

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
