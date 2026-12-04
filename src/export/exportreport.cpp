#include "export/exportreport.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QMutex>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTextStream>

#include <cmath>

namespace {

QString iso(const QDateTime &t)
{
    return t.isValid() ? t.toString(Qt::ISODateWithMs) : QString();
}

QString duration(double s)
{
    const qint64 ms = qint64(std::llround(std::max(0.0, s) * 1000));
    return QStringLiteral("%1:%2:%3.%4")
        .arg(ms / 3600000)
        .arg(ms / 60000 % 60, 2, 10, QLatin1Char('0'))
        .arg(ms / 1000 % 60, 2, 10, QLatin1Char('0'))
        .arg(ms % 1000, 3, 10, QLatin1Char('0'));
}

QString quoteArg(const QString &a)
{
    if (!a.isEmpty() && !a.contains(QRegularExpression(QStringLiteral("[\\s\"'\\\\;&|<>()$`*?\\[\\]{}]"))))
        return a;
    QString q = a;
    q.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + q + QLatin1Char('\'');
}

} // namespace

QString reportTimecode(quint64 sample, double rfHz)
{
    // Truncated to the millisecond, like the timeline's display.
    const qint64 ms = rfHz > 0 ? qint64(std::floor(double(sample) / rfHz * 1000.0 + 1e-6)) : 0;
    return duration(ms / 1000.0);
}

double ExportReport::averageFps() const
{
    const double active = wallSeconds - pausedSeconds;
    return active > 1e-3 ? frames / active : 0;
}

QJsonObject ExportReport::toJson() const
{
    const ExportReportInfo &i = info;
    QJsonObject tool{{"name", "tape-decode-gui"}, {"version", i.appVersion}, {"tdgui_core", i.coreVersion},
                     {"ffmpeg", ffmpeg}, {"ffmpeg_version", ffmpegVersion}};
    QJsonObject source{{"path", i.sourcePath}, {"format", i.sourceFormat}, {"rf_hz", i.rfHz},
                       {"tape_profile", i.tapeProfile}, {"video_system", i.videoSystem}};
    if (i.sourceBytes >= 0)
        source["size_bytes"] = double(i.sourceBytes);
    const double dur = i.rfHz > 0 && i.outSample > i.inSample ? double(i.outSample - i.inSample) / i.rfHz : 0;
    QJsonObject range{{"in_sample", double(i.inSample)}, {"out_sample", double(i.outSample)},
                      {"in", reportTimecode(i.inSample, i.rfHz)}, {"out", reportTimecode(i.outSample, i.rfHz)},
                      {"duration_s", dur}, {"duration", duration(dur)}};
    QJsonObject frameStats{{"frames", double(frames)}, {"fields", double(fields)}, {"black_filled", double(blackFrames)},
                           {"dropped_incomplete", double(droppedFrames)}, {"with_dropouts", double(framesWithDropouts)},
                           {"dropouts", double(dropouts)}, {"audio_samples_per_track", double(audioFrames)},
                           {"estimated", double(i.estimatedFrames)}};
    QJsonArray pauseArr;
    for (const LowSpaceGuard::Event &e : pauses) {
        QJsonObject p{{"at", iso(e.at)}, {"event", e.paused ? "paused" : "resumed"}, {"free_bytes", double(e.freeBytes)}};
        if (!e.paused)
            p["paused_s"] = e.pausedSeconds;
        pauseArr << p;
    }
    QJsonObject output{{"path", outputPath}, {"estimated_bytes", double(i.estimatedBytes)},
                       {"width", i.width}, {"height", i.height}, {"frame_rate", i.frameRate}};
    if (outputBytes >= 0)
        output["size_bytes"] = double(outputBytes);
    if (!sha256.isEmpty())
        output["sha256"] = sha256;
    if (!sha256Note.isEmpty())
        output["sha256_note"] = sha256Note;
    return QJsonObject{
        {"report", 1},
        {"tool", tool},
        {"source", source},
        {"audio_tracks", i.audioTracks},
        {"export", QJsonObject{{"profile", i.exportProfile}, {"video_profile", i.videoProfile}, {"audio_profile", i.audioProfile},
                               {"command", commandLine.join(QLatin1Char(' '))}, {"args", QJsonArray::fromStringList(commandLine)}}},
        {"settings_changed", i.changedSettings},
        {"range", range},
        {"frames", frameStats},
        {"output", output},
        {"time", QJsonObject{{"started", iso(started)}, {"finished", iso(finished)}, {"wall_s", wallSeconds},
                             {"paused_s", pausedSeconds}, {"average_fps", averageFps()}}},
        {"low_disk_space", QJsonObject{{"min_free_bytes", i.minFreeBytes}, {"events", pauseArr}}},
        {"result", QJsonObject{{"status", result}, {"message", message}}},
    };
}

QString ExportReport::toText() const
{
    const ExportReportInfo &i = info;
    QString s;
    QTextStream t(&s);
    const double dur = i.rfHz > 0 && i.outSample > i.inSample ? double(i.outSample - i.inSample) / i.rfHz : 0;
    t << "tape-decode-gui export report\n\n";
    t << "Result:    " << result << (message.isEmpty() ? QString() : QStringLiteral(" (") + message + QLatin1Char(')')) << "\n";
    t << "Output:    " << QDir::toNativeSeparators(outputPath) << "\n";
    if (outputBytes >= 0)
        t << "Size:      " << diskspace::formatBytes(double(outputBytes)) << " (" << outputBytes << " bytes; estimated "
          << diskspace::formatBytes(double(i.estimatedBytes)) << ")\n";
    t << "SHA-256:   " << (sha256.isEmpty() ? sha256Note : sha256) << "\n";
    t << "Source:    " << QDir::toNativeSeparators(i.sourcePath) << " (" << i.sourceFormat << ", "
      << QString::number(i.rfHz / 1e6, 'f', 3) << " MHz";
    if (i.sourceBytes >= 0)
        t << ", " << diskspace::formatBytes(double(i.sourceBytes));
    t << ")\n";
    t << "Tape:      " << i.tapeProfile << (i.videoSystem.isEmpty() ? QString() : QStringLiteral(" / ") + i.videoSystem) << "\n";
    for (const QJsonValue &v : i.audioTracks) {
        const QJsonObject a = v.toObject();
        t << "Audio:     " << a["kind"].toString() << " " << QDir::toNativeSeparators(a["path"].toString())
          << (a["enabled"].toBool() ? QString() : QStringLiteral(" (disabled)")) << "\n";
    }
    t << "Range:     " << reportTimecode(i.inSample, i.rfHz) << " – " << reportTimecode(i.outSample, i.rfHz) << " ("
      << duration(dur) << ")\n";
    t << "Profile:   " << i.exportProfile << " (video " << i.videoProfile << ", audio " << i.audioProfile << ")\n";
    t << "Frames:    " << frames << " (black-filled " << blackFrames << ", dropped incomplete " << droppedFrames
      << ", with dropouts " << framesWithDropouts << ", " << dropouts << " dropouts)\n";
    t << "Time:      " << iso(started) << " → " << iso(finished) << ", " << duration(wallSeconds) << " wall, "
      << QString::number(averageFps(), 'f', 1) << " fps average\n";
    if (!pauses.isEmpty() || pausedSeconds > 0) {
        t << "Paused:    " << duration(pausedSeconds) << " for low disk space\n";
        for (const LowSpaceGuard::Event &e : pauses)
            t << "           " << iso(e.at) << (e.paused ? " paused, " : " resumed, ")
              << diskspace::formatBytes(double(e.freeBytes)) << " free\n";
    }
    if (!i.changedSettings.isEmpty()) {
        t << "Settings:  ";
        QStringList kv;
        for (auto it = i.changedSettings.begin(); it != i.changedSettings.end(); ++it)
            kv << it.key() + QLatin1Char('=') + it.value().toVariant().toString();
        t << kv.join(QStringLiteral(", ")) << "\n";
    }
    t << "Versions:  tape-decode-gui " << i.appVersion << ", tdgui-core " << i.coreVersion << ", "
      << (ffmpegVersion.isEmpty() ? QStringLiteral("ffmpeg (unknown version)") : ffmpegVersion) << "\n";
    QStringList quoted;
    for (const QString &a : commandLine)
        quoted << quoteArg(a);
    t << "Command:   " << quoted.join(QLatin1Char(' ')) << "\n";
    return s;
}

bool ExportReport::write(QString *error) const
{
    auto save = [error](const QString &path, const QByteArray &data) {
        QSaveFile f(path);
        if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size() || !f.commit()) {
            if (error)
                *error = QStringLiteral("%1: %2").arg(QDir::toNativeSeparators(path), f.errorString());
            return false;
        }
        return true;
    };
    return save(jsonPath(outputPath), QJsonDocument(toJson()).toJson(QJsonDocument::Indented))
        && save(textPath(outputPath), toText().toUtf8());
}

QString sha256OfFile(const QString &path, const std::function<bool()> &cancelled, QString *error)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error)
            *error = f.errorString();
        return {};
    }
    QCryptographicHash h(QCryptographicHash::Sha256);
    QByteArray buf(4 << 20, Qt::Uninitialized);
    for (;;) {
        if (cancelled && cancelled()) {
            if (error)
                *error = QStringLiteral("cancelled");
            return {};
        }
        const qint64 n = f.read(buf.data(), buf.size());
        if (n < 0) {
            if (error)
                *error = f.errorString();
            return {};
        }
        if (n == 0)
            break;
        h.addData(QByteArray::fromRawData(buf.constData(), int(n)));
    }
    return QString::fromLatin1(h.result().toHex());
}

QString ffmpegVersionString(const QString &ffmpeg)
{
    static QMutex mutex;
    static QHash<QString, QString> cache;
    if (ffmpeg.isEmpty())
        return {};
    {
        QMutexLocker l(&mutex);
        auto it = cache.constFind(ffmpeg);
        if (it != cache.constEnd())
            return *it;
    }
    QProcess p;
    p.start(ffmpeg, {QStringLiteral("-hide_banner"), QStringLiteral("-version")});
    QString line;
    if (p.waitForStarted(3000) && p.waitForFinished(5000))
        line = QString::fromLocal8Bit(p.readAllStandardOutput()).section(QLatin1Char('\n'), 0, 0).trimmed();
    else
        p.kill();
    QMutexLocker l(&mutex);
    cache.insert(ffmpeg, line);
    return line;
}
