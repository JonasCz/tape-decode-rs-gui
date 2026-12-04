// Helpers for the stage tests: locating the generated test TBCs and reading a
// .tbc/.tbc.json pair into our in-memory FieldData / VideoParams (the way the
// engine fills them from td_field handles), plus running the reference tools.
#pragma once

#include "engine/fielddata.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QVector>

#include <cmath>
#include <memory>

namespace StagesTest {

// Where make_testdata put the TBCs (ctest sets TDGUI_STAGES_TESTDATA).
inline QString testDataDir()
{
    const QString env = qEnvironmentVariable("TDGUI_STAGES_TESTDATA");
    return env.isEmpty() ? QStringLiteral(TDGUI_STAGES_TESTDATA_DEFAULT) : env;
}

inline QString lumaTbc() { return testDataDir() + QStringLiteral("/pal_vhs.tbc"); }
inline QString chromaTbc() { return testDataDir() + QStringLiteral("/pal_vhs_chroma.tbc"); }
inline QString metadataJson() { return testDataDir() + QStringLiteral("/pal_vhs.tbc.json"); }

inline bool haveTestData()
{
    return QFileInfo::exists(lumaTbc()) && QFileInfo::exists(chromaTbc()) && QFileInfo::exists(metadataJson());
}

inline double numOr(const QJsonValue &v, double def)
{
    return v.isDouble() ? v.toDouble() : def;
}

inline VideoParams readVideoParams(const QJsonObject &root, bool hasChroma)
{
    const QJsonObject p = root.value(QLatin1String("videoParameters")).toObject();
    VideoParams vp;
    vp.system = p.value(QLatin1String("system")).toString();
    vp.fieldWidth = p.value(QLatin1String("fieldWidth")).toInt();
    vp.fieldHeight = p.value(QLatin1String("fieldHeight")).toInt();
    vp.sampleRate = numOr(p.value(QLatin1String("sampleRate")), 0);
    vp.black16bIre = numOr(p.value(QLatin1String("black16bIre")), 0);
    vp.white16bIre = numOr(p.value(QLatin1String("white16bIre")), 0);
    vp.blanking16bIre = numOr(p.value(QLatin1String("blanking16bIre")), vp.black16bIre);
    vp.colourBurstStart = p.value(QLatin1String("colourBurstStart")).toInt();
    vp.colourBurstEnd = p.value(QLatin1String("colourBurstEnd")).toInt();
    vp.activeVideoStart = p.value(QLatin1String("activeVideoStart")).toInt();
    vp.activeVideoEnd = p.value(QLatin1String("activeVideoEnd")).toInt();
    vp.isSubcarrierLocked = p.value(QLatin1String("isSubcarrierLocked")).toBool();
    vp.isWidescreen = p.value(QLatin1String("isWidescreen")).toBool();
    vp.tapeFormat = p.value(QLatin1String("tapeFormat")).toString();
    vp.hasChroma = hasChroma;
    return vp;
}

// Read all fields of a capture. chromaPath may be empty (no chroma plane).
inline bool readCapture(const QString &lumaPath, const QString &chromaPath, const QString &jsonPath,
                        VideoParams &vp, QVector<FieldPtr> &fields, QString *error = nullptr)
{
    QFile jf(jsonPath);
    if (!jf.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("cannot open ") + jsonPath;
        return false;
    }
    const QJsonObject root = QJsonDocument::fromJson(jf.readAll()).object();
    vp = readVideoParams(root, !chromaPath.isEmpty());
    const qint64 fieldLength = qint64(vp.fieldWidth) * vp.fieldHeight;

    QFile lf(lumaPath), cf(chromaPath);
    if (!lf.open(QIODevice::ReadOnly) || (!chromaPath.isEmpty() && !cf.open(QIODevice::ReadOnly))) {
        if (error) *error = QStringLiteral("cannot open TBC");
        return false;
    }

    auto readPlane = [&](QFile &f, int seq) {
        QVector<quint16> v(fieldLength);
        f.seek((seq - 1) * fieldLength * 2);
        f.read(reinterpret_cast<char *>(v.data()), fieldLength * 2);
        return v;
    };

    fields.clear();
    const QJsonArray arr = root.value(QLatin1String("fields")).toArray();
    for (const QJsonValue &fv : arr) {
        const QJsonObject o = fv.toObject();
        auto f = std::make_shared<FieldData>();
        f->seqNo = o.value(QLatin1String("seqNo")).toInt();
        f->isFirstField = o.value(QLatin1String("isFirstField")).toBool();
        f->isDuplicateField = o.value(QLatin1String("isDuplicateField")).toBool();
        f->syncConf = o.value(QLatin1String("syncConf")).toInt();
        f->fieldPhaseId = o.value(QLatin1String("fieldPhaseID")).toInt(-1);
        f->burstStartLine = o.value(QLatin1String("burstStartLine")).toInt();
        f->fileLoc = static_cast<quint64>(o.value(QLatin1String("fileLoc")).toDouble());
        f->decodeFaults = o.value(QLatin1String("decodeFaults")).toInt(-1);
        const QJsonObject vits = o.value(QLatin1String("vitsMetrics")).toObject();
        if (vits.contains(QLatin1String("bPSNR")))
            f->bPsnr = vits.value(QLatin1String("bPSNR")).toDouble();
        if (vits.contains(QLatin1String("wSNR")))
            f->wSnr = vits.value(QLatin1String("wSNR")).toDouble();
        if (!vits.isEmpty() && std::isnan(f->bPsnr))
            f->bPsnr = 0.0;
        const QJsonObject d = o.value(QLatin1String("dropOuts")).toObject();
        const QJsonArray sx = d.value(QLatin1String("startx")).toArray();
        const QJsonArray ex = d.value(QLatin1String("endx")).toArray();
        const QJsonArray fl = d.value(QLatin1String("fieldLine")).toArray();
        for (int i = 0; i < sx.size(); ++i)
            f->dropouts.append(DropoutSpan { fl.at(i).toInt(), sx.at(i).toInt(), ex.at(i).toInt() });
        f->infoJson = QJsonDocument(o).toJson(QJsonDocument::Compact);
        f->luma = readPlane(lf, f->seqNo);
        if (!chromaPath.isEmpty())
            f->chroma = readPlane(cf, f->seqNo);
        fields.append(f);
    }
    return true;
}

// Read the y4m written by a reference tool: header line, then frames.
struct Y4m
{
    QByteArray header;
    QVector<QByteArray> frames; // payload bytes (16-bit native endian)
};

inline bool readY4m(const QString &path, qint64 frameBytes, Y4m &out)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QByteArray all = f.readAll();
    int pos = all.indexOf('\n');
    if (pos < 0)
        return false;
    out.header = all.left(pos + 1);
    pos += 1;
    out.frames.clear();
    while (pos < all.size()) {
        if (!all.mid(pos, 6).startsWith("FRAME"))
            return false;
        const int nl = all.indexOf('\n', pos);
        pos = nl + 1;
        if (pos + frameBytes > all.size())
            return false;
        out.frames.append(all.mid(pos, frameBytes));
        pos += frameBytes;
    }
    return true;
}

inline bool runTool(const QString &program, const QStringList &args, QString *log = nullptr, int timeoutMs = 600000)
{
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(program, args);
    if (!p.waitForStarted()) {
        if (log) *log = QStringLiteral("failed to start ") + program;
        return false;
    }
    p.waitForFinished(timeoutMs);
    const QByteArray o = p.readAll();
    if (log) *log = QString::fromLocal8Bit(o.right(4000));
    return p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
}

} // namespace StagesTest
