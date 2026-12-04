// ctest fixture: produce the PAL_VHS test TBCs with the upstream tape-decode CLI
// from $TDGUI_SAMPLE_DIR/slice_10s_3s.s16 into $TDGUI_STAGES_TESTDATA (build
// tree). Does nothing if they exist; exits 0 with a SKIP note when the sample
// or the CLI is missing (the dependent tests then skip as well).
#include "stagestestutil.h"

#include <QCoreApplication>
#include <QDebug>

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    using namespace StagesTest;

    if (haveTestData()) {
        qInfo().noquote() << "test data present in" << testDataDir();
        return 0;
    }

    const QString sampleDir = qEnvironmentVariable("TDGUI_SAMPLE_DIR");
    const QString sample = sampleDir + QStringLiteral("/slice_10s_3s.s16");
    if (sampleDir.isEmpty() || !QFileInfo::exists(sample)) {
        qInfo().noquote() << "SKIP: set TDGUI_SAMPLE_DIR to the directory holding slice_10s_3s.s16";
        return 0;
    }
    QString cli = qEnvironmentVariable("TDGUI_TAPE_DECODE");
    if (cli.isEmpty())
        cli = QStringLiteral(TDGUI_TAPE_DECODE_DEFAULT);
    if (cli.isEmpty() || !QFileInfo(cli).isExecutable()) {
        qInfo().noquote() << "SKIP: tape-decode CLI not found; set TDGUI_TAPE_DECODE "
                             "(build: cd third_party/tape-decode-rs && cargo build --release)";
        return 0;
    }

    QDir().mkpath(testDataDir());
    const QString tmp = testDataDir() + QStringLiteral("/tmp_pal_vhs");
    QStringList args { QStringLiteral("decode"), QStringLiteral("--overwrite"),
                       QStringLiteral("--input-format"), QStringLiteral("s16le"),
                       QStringLiteral("--frequency"), QStringLiteral("40"),
                       QStringLiteral("--profile"), QStringLiteral("PAL_VHS"),
                       QStringLiteral("--luma-out"), tmp + QStringLiteral(".tbc"),
                       QStringLiteral("--chroma-out"), tmp + QStringLiteral("_chroma.tbc"),
                       QStringLiteral("--metadata-out"), tmp + QStringLiteral(".tbc.json"),
                       sample };
    QString log;
    qInfo().noquote() << "running" << cli << args.join(QLatin1Char(' '));
    if (!runTool(cli, args, &log)) {
        qCritical().noquote() << "tape-decode failed:\n" << log;
        return 1;
    }
    QFile::remove(lumaTbc());
    QFile::remove(chromaTbc());
    QFile::remove(metadataJson());
    // Metadata last: haveTestData() keys on all three.
    if (!QFile::rename(tmp + QStringLiteral(".tbc"), lumaTbc())
        || !QFile::rename(tmp + QStringLiteral("_chroma.tbc"), chromaTbc())
        || !QFile::rename(tmp + QStringLiteral(".tbc.json"), metadataJson())) {
        qCritical() << "rename failed";
        return 1;
    }
    qInfo().noquote() << "test data written to" << testDataDir();
    return 0;
}
