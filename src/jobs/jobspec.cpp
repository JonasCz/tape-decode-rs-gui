#include "jobs/jobspec.h"

#include <QJsonDocument>

QJsonObject makeJobSpec(const Project &project, const ExportRange &range, const QString &outputPath, quint64 captureSamples)
{
    QJsonObject r;
    r["in"] = double(range.in);
    if (range.out)
        r["out"] = double(range.out);
    if (const quint64 end = range.out ? range.out : captureSamples; end > range.in)
        r["length"] = double(end - range.in);
    return QJsonObject{{"project", project.toJson()}, {"range", r}, {"output", outputPath}};
}

double jobSeconds(const QJsonObject &spec)
{
    const QJsonObject r = spec["range"].toObject();
    // Jobs of older versions have no length; without an out point it is unknown.
    const double samples = r["length"].toDouble(r["out"].toDouble() - r["in"].toDouble());
    const double rate = spec["project"].toObject()["rf"].toObject()["rate_hz"].toDouble();
    return samples > 0 && rate > 0 ? samples / rate : 0;
}

bool openJobContext(const QJsonObject &spec, JobContext *ctx, QString *error)
{
    const Project p = Project::fromJson(spec["project"].toObject(), QString());
    td::InputFormat fmt;
    if (!td::formatFromName(p.format, &fmt)) {
        if (error)
            *error = QStringLiteral("unknown input format %1").arg(p.format);
        return false;
    }
    QString err;
    td::SourcePtr source = td::Source::open(p.rfPath, fmt, p.rfHz, &err);
    if (!source) {
        if (error)
            *error = QStringLiteral("cannot open %1: %2").arg(p.rfPath, err);
        return false;
    }
    ctx->settings = std::make_unique<SettingsModel>();
    ctx->settings->loadBuiltinSchemas();
    ctx->settings->setValues(p.settings);
    const QByteArray options = QJsonDocument(ctx->settings->changedValues(QStringLiteral("decoder"))).toJson(QJsonDocument::Compact);
    td::SpecPtr tdspec = td::Spec::create(source, p.profile, options, &err);
    if (!tdspec) {
        if (error)
            *error = QStringLiteral("decoder settings: %1").arg(err);
        return false;
    }
    const VideoParams vp = tdspec->videoParams();
    ctx->settings->setContext(vp.colorSystem, vp.colorSystem.toUpper() != QLatin1String("MONOCHROME"));
    ExportContext &e = ctx->export_;
    e.source = source;
    e.spec = tdspec;
    e.settings = ctx->settings.get();
    for (const ProjectTrack &t : p.tracks) {
        AudioTrack at;
        if (!t.toAudioTrack(&at, &err)) {
            if (error)
                *error = QStringLiteral("audio track %1: %2").arg(t.path, err);
            return false;
        }
        if (t.enabled && !openTrackSource(at, vp.is525, &err)) {
            if (error)
                *error = QStringLiteral("cannot open audio %1: %2").arg(t.path, err);
            return false;
        }
        e.tracks.push_back(at);
    }
    e.markers = p.markers;
    const QJsonObject r = spec["range"].toObject();
    e.range.in = quint64(r["in"].toDouble());
    e.range.out = quint64(r["out"].toDouble());
    ctx->output = spec["output"].toString();
    return true;
}
