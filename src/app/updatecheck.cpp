#include "app/updatecheck.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QUrl>

namespace update {

int compareVersions(const QString &a, const QString &b)
{
    auto parts = [](const QString &v) {
        QList<qint64> out;
        for (const QString &p : v.split(QLatin1Char('.'))) {
            QString digits;
            for (QChar c : p)
                if (c.isDigit())
                    digits += c;
            out << digits.toLongLong();
        }
        return out;
    };
    const QList<qint64> x = parts(a), y = parts(b);
    const int n = int(std::max(x.size(), y.size()));
    for (int i = 0; i < n; ++i) {
        const qint64 p = i < x.size() ? x[i] : 0, q = i < y.size() ? y[i] : 0;
        if (p != q)
            return p < q ? -1 : 1;
    }
    return 0;
}

QString defaultDownloadUrl()
{
    return QStringLiteral("https://github.com/JonasCz/tape-decode-rs-gui/releases/latest");
}

QString versionUrl()
{
    const QString env = qEnvironmentVariable("TDGUI_UPDATE_URL");
    return env.isEmpty() ? QStringLiteral("https://raw.githubusercontent.com/JonasCz/tape-decode-rs-gui/main/VERSION") : env;
}

bool parse(const QByteArray &json, const QString &current, Info *out)
{
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    const QString version = o.value(QStringLiteral("version")).toString().trimmed();
    static const QRegularExpression dotted(QStringLiteral("^[0-9]+([.][0-9]+)*$"));
    if (!dotted.match(version).hasMatch())
        return false;
    Info i;
    i.latest = version;
    i.notes = o.value(QStringLiteral("notes")).toString().trimmed();
    const QString url = o.value(QStringLiteral("download_url")).toString().trimmed();
    const QString scheme = QUrl(url).scheme();
    i.downloadUrl = (scheme == QLatin1String("https") || scheme == QLatin1String("http")) ? url : defaultDownloadUrl();
    i.available = compareVersions(version, current) > 0;
    *out = i;
    return true;
}

bool intervalElapsed(qint64 last, qint64 now)
{
    if (last <= 0 || last > now)
        return true;
    return now - last >= kIntervalSeconds;
}

} // namespace update

UpdateChecker::UpdateChecker(QObject *parent) : QObject(parent), m_net(new QNetworkAccessManager(this)) {}

void UpdateChecker::start()
{
    QNetworkRequest req{QUrl(update::versionUrl())};
    req.setTransferTimeout(10000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("tape-decode-gui/%1").arg(QStringLiteral(TDGUI_VERSION)));
    QNetworkReply *reply = m_net->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        update::Info info;
        const QByteArray body = reply->error() == QNetworkReply::NoError ? reply->read(64 * 1024) : QByteArray();
        const bool ok = !body.isEmpty() && update::parse(body, QStringLiteral(TDGUI_VERSION), &info);
        emit finished(ok, info);
    });
}
