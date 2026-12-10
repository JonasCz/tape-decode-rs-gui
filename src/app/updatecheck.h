// Update check: downloads the published VERSION file (the one in the repository
// root: {"version": "...", "notes": "...", "download_url": "..."}), compares it with
// this build's version and tells MainWindow when a newer release exists. Modelled on
// MarvinCapture's check. The startup check runs at most once a week; every failure
// is silent there (Help ▸ Check for Updates reports them).
#pragma once

#include <QDateTime>
#include <QObject>
#include <QString>

class QNetworkAccessManager;
class QNetworkReply;

namespace update {

struct Info
{
    QString latest;
    QString notes;
    QString downloadUrl;
    bool available = false;
};

// Dotted numeric versions ("1.0" == "1.0.0" < "1.0.1" < "1.10"): <0, 0, >0.
// Non-digits inside a part are ignored.
int compareVersions(const QString &a, const QString &b);

// Parses the VERSION JSON. False when "version" is missing or not a dotted number.
// download_url must be http(s), else the default release page is used.
bool parse(const QByteArray &json, const QString &current, Info *out);

// The startup check is due when the last check (seconds since epoch, 0 = never) is at
// least a week old. A last check in the future (clock set back) counts as due.
constexpr qint64 kIntervalSeconds = 7 * 24 * 60 * 60;
bool intervalElapsed(qint64 last, qint64 now);

QString defaultDownloadUrl();
// The VERSION file's address; TDGUI_UPDATE_URL overrides it (testing; file:// works).
QString versionUrl();

} // namespace update

class UpdateChecker : public QObject
{
    Q_OBJECT
public:
    explicit UpdateChecker(QObject *parent = nullptr);
    // Starts the download; finished() follows exactly once.
    void start();

signals:
    // ok = the file was downloaded and valid; info is meaningful only then.
    void finished(bool ok, const update::Info &info);

private:
    QNetworkAccessManager *m_net;
};
