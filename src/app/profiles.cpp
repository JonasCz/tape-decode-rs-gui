#include "app/profiles.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QCompleter>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLineEdit>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardItemModel>
#include <QStandardPaths>

#include "engine/tdcore.h"

namespace profiles {

namespace {
const QString kUserPrefix = QStringLiteral("user:");
constexpr int kKeyRole = Qt::UserRole;

QString displayName(const UserProfile &p)
{
    return QStringLiteral("%1  (user · %2)").arg(p.name, QFileInfo(p.base).fileName());
}
} // namespace

QString userKey(const QString &name)
{
    return kUserPrefix + name;
}

bool isUserKey(const QString &key)
{
    return key.startsWith(kUserPrefix);
}

QString presetDir()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/presets");
}

bool loadPreset(const QString &path, UserProfile *out, QString *error)
{
    QFile in(path);
    if (!in.open(QIODevice::ReadOnly)) {
        if (error)
            *error = in.errorString();
        return false;
    }
    const QJsonObject o = QJsonDocument::fromJson(in.readAll()).object();
    if (o.value("tdpreset").toInt() != 1) {
        if (error)
            *error = QObject::tr("%1 is not a preset file.").arg(path);
        return false;
    }
    out->name = QFileInfo(path).completeBaseName();
    out->base = o.value("profile").toString();
    out->settings = o.value("settings").toObject();
    out->path = path;
    return true;
}

bool savePreset(const QString &path, const UserProfile &p, QString *error)
{
    const QJsonObject o{{"tdpreset", 1}, {"profile", p.base}, {"settings", p.settings}};
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly) || out.write(QJsonDocument(o).toJson()) < 0 || !out.commit()) {
        if (error)
            *error = out.errorString();
        return false;
    }
    return true;
}

bool saveUserProfile(UserProfile p, QString *error)
{
    QDir().mkpath(presetDir());
    QString safe = p.name;
    safe.replace(QRegularExpression(QStringLiteral(R"([\\/:*?"<>|])")), QStringLiteral("_"));
    p.path = presetDir() + QLatin1Char('/') + safe + QStringLiteral(".tdpreset");
    return savePreset(p.path, p, error);
}

QVector<UserProfile> userProfiles()
{
    QVector<UserProfile> out;
    const QDir dir(presetDir());
    for (const QFileInfo &fi : dir.entryInfoList({QStringLiteral("*.tdpreset")}, QDir::Files, QDir::Name | QDir::IgnoreCase)) {
        UserProfile p;
        if (loadPreset(fi.absoluteFilePath(), &p, nullptr) && !p.base.isEmpty())
            out << p;
    }
    return out;
}

bool findUserProfile(const QString &key, UserProfile *out)
{
    if (!isUserKey(key))
        return false;
    const QString name = key.mid(kUserPrefix.size());
    for (const UserProfile &p : userProfiles())
        if (p.name == name) {
            *out = p;
            return true;
        }
    return false;
}

void refillCombo(QComboBox *combo)
{
    const QString key = currentKey(combo);
    QSignalBlocker b(combo);
    combo->clear();
    for (const QString &n : td::profileNames())
        combo->addItem(n, n);
    const QVector<UserProfile> users = userProfiles();
    if (!users.isEmpty()) {
        combo->insertSeparator(combo->count());
        for (const UserProfile &p : users) {
            combo->addItem(displayName(p), userKey(p.name));
            combo->setItemData(combo->count() - 1, QObject::tr("User profile based on %1 (%2)").arg(p.base, p.path),
                               Qt::ToolTipRole);
        }
    }
    if (!key.isEmpty())
        selectKey(combo, key);
}

void setupCombo(QComboBox *combo)
{
    combo->setEditable(true);
    combo->setInsertPolicy(QComboBox::NoInsert);
    combo->setMaxVisibleItems(25);
    combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    combo->setMinimumContentsLength(12);
    refillCombo(combo);
    auto *completer = new QCompleter(combo->model(), combo);
    completer->setCaseSensitivity(Qt::CaseInsensitive);
    completer->setFilterMode(Qt::MatchContains);
    completer->setCompletionMode(QCompleter::PopupCompletion);
    completer->setMaxVisibleItems(20);
    combo->setCompleter(completer);
    combo->lineEdit()->setPlaceholderText(QObject::tr("Type to filter…"));
    combo->setToolTip(QObject::tr("Tape format profile. Type to filter the list; a path to a custom profile file is accepted "
                                  "too. User profiles (saved from the current settings) are listed at the end."));
}

QString currentKey(const QComboBox *combo)
{
    const QString text = combo->currentText().trimmed();
    if (text.isEmpty())
        return QString();
    const int i = combo->findText(text, Qt::MatchFixedString);
    if (i >= 0)
        return combo->itemData(i, kKeyRole).toString();
    return text;
}

void selectKey(QComboBox *combo, const QString &key)
{
    const int i = combo->findData(key, kKeyRole);
    if (i >= 0)
        combo->setCurrentIndex(i);
    else
        combo->setEditText(key);
}

} // namespace profiles
