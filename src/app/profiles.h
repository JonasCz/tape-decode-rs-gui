// Tape profiles as the user picks them: the built-in tape-decode profiles plus
// user profiles (a base profile and changed settings, saved from the current
// options; the same .tdpreset files as Settings ▸ Save preset). Also the
// shared type-to-filter profile combo box of the main window and Open dialog.
#pragma once

#include <QJsonObject>
#include <QString>
#include <QVector>

class QComboBox;

namespace profiles {

struct UserProfile
{
    QString name;          // shown in the list; the file's base name
    QString base;          // built-in profile name or profile file path
    QJsonObject settings;  // SettingsModel::allValues()
    QString path;          // the .tdpreset file
};

// Key of a user profile in a combo box ("user:<name>"); built-ins are their name.
QString userKey(const QString &name);
bool isUserKey(const QString &key);

QString presetDir();
QVector<UserProfile> userProfiles();
bool findUserProfile(const QString &key, UserProfile *out);
bool savePreset(const QString &path, const UserProfile &p, QString *error);
bool loadPreset(const QString &path, UserProfile *out, QString *error);
// Saves into presetDir() as <name>.tdpreset.
bool saveUserProfile(UserProfile p, QString *error);

// Make `combo` an editable, type-to-filter list of the built-in and user
// profiles (typing filters by substring; a profile file path can be typed).
void setupCombo(QComboBox *combo);
// Re-reads the user profiles, keeping the selection.
void refillCombo(QComboBox *combo);
// The selected entry's key: a built-in name, userKey(name), or the typed text.
QString currentKey(const QComboBox *combo);
void selectKey(QComboBox *combo, const QString &key);

} // namespace profiles
