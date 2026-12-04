#include "jobs/jobspec.h"

#include <QJsonDocument>

QJsonObject makeJobSpec(const Project &project, const ExportRange &range, const QString &outputPath)
{
    QJsonObject r;
    r["in"] = double(range.in);
    if (range.out)
        r["out"] = double(range.out);
    return QJsonObject{{"project", project.toJson()}, {"range", r}, {"output", outputPath}};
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
        at.path = t.path;
        at.title = t.title;
        at.language = t.language;
        at.enabled = t.enabled;
        at.offsetSeconds = t.offsetSeconds;
        if (t.enabled) {
            at.source = SidecarFileSource::open(t.path, &err);
            if (!at.source) {
                if (error)
                    *error = QStringLiteral("cannot open audio %1: %2").arg(t.path, err);
                return false;
            }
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
