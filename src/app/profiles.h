// Tape profiles and presets.
//
// Tape profiles are tape-decode's built-in profiles ("PAL_VHS_LP") or a
// profile file. The GUI shows a built-in ID as Recording format, System and
// Variant ("VHS", "PAL", "LP"): describe() parses any ID, unknown ones included.
//
// A preset is a base tape profile plus changed settings, saved as a
// .tdpreset file in presetDir() (the former "user profiles" and exported
// settings files are presets too). PresetController runs the Preset combo
// of the Decode Settings dock and the Preset menu.
#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

class QAction;
class QComboBox;
class QMenu;
class QWidget;
class SettingsModel;

namespace profiles {

// --- Tape profiles ---

struct TapeInfo
{
    QString id;         // e.g. "PAL_VHS_LP"
    QString system;     // display: "PAL", "PAL-M", "405-line", ...
    QString format;     // display: "VHS (LP)", "U-matic Hi-band", ...
    QString family;     // the format without its speed: "VHS", "Hi8", ...
    QString variant;    // selector label: "Lo-band", "Hi-band", "SP", "LP", ...
    int systemRank = 0; // list order
    int formatRank = 0;
    bool known = false; // system and format both recognised
};

// A path rather than a built-in name (Custom Profile File…).
bool isProfileFile(const QString &key);
TapeInfo describe(const QString &id);
// "PAL VHS (LP)"; a profile file: its file name.
QString tapeDisplayName(const QString &key);
// Group by system in display order, with base profiles before variants.
QVector<TapeInfo> orderedProfiles(const QStringList &ids);
QString combination(const QVector<TapeInfo> &list, const QString &family, const QString &system, const QString &variant);

QString rfProfileDir();
QString importRfProfile(const QString &source, QString *error);
void exportRfProfile(QWidget *parent, const QString &tape, const SettingsModel &settings, double rfHz);

// --- Presets ---

struct Preset
{
    QString name;          // shown in the list; the file's base name
    QString base;          // tape profile: built-in name or profile file path (may be empty)
    QJsonObject settings;  // SettingsModel::presetValues()
    QString path;          // the .tdpreset file
};

QString presetDir();
QVector<Preset> presets();
bool findPreset(const QString &name, Preset *out);
QString presetPath(const QString &name); // presetDir()/<name>.tdpreset (unsafe characters replaced)
bool savePresetFile(const QString &path, const Preset &p, QString *error);
bool loadPresetFile(const QString &path, Preset *out, QString *error);
// Former QSettings "profile/last" values: "user:<name>" was a user profile,
// now the preset <name>. Empty for other keys.
QString legacyPresetName(const QString &key);

// A vhs-decode parameters file ({"rf_params": {...}, "sys_params": {...}})
// as settings: the Profile settings it names (vhs-decode's parameter
// names), null for every other Profile setting (the tape profile's value).
// `ignored` gets the parameters that have no setting. False (with `error`)
// when a section is not an object.
bool vhsDecodeParamsToSettings(const QJsonObject &file, const SettingsModel &model, QJsonObject *settings,
                               QStringList *ignored, QString *error);

class PresetController : public QObject
{
    Q_OBJECT
public:
    PresetController(SettingsModel *model, QWidget *window);

    // Default, the saved presets, Load Preset from File…
    QComboBox *combo() const { return m_combo; }
    // Save Preset, Save Preset As…, Delete Preset…, Revert to Saved, Reset All
    // to Defaults, Load Preset from File…, Export Preset to File…, Show
    // Presets Folder.
    void populateMenu(QMenu *menu) const;
    QAction *resetAllAction() const { return m_resetAll; }

    // The selected preset: empty = Default.
    QString currentName() const { return m_name; }
    QJsonObject savedSettings() const { return m_saved.settings; }
    // "Default", "<name>", with " (Modified)" when the settings or the tape
    // profile differ from it.
    QString displayName() const;
    bool isModified() const;
    // The tape profile in use (for "Modified" and as the base of a saved preset).
    void setTapeProfile(const QString &key);
    // Keep current values but stop restoring the previous preset's RF filters.
    void detachPreset() { setCurrent(QString()); }
    // The preset selected last time (QSettings "preset/last"; former user
    // profiles migrate from "profile/last"). Applies nothing.
    void restore(const QString &legacyProfileKey = QString());

    // Menu actions (also usable from scripts and tests).
    void selectPreset(const QString &name); // applies it (empty = Default: Reset All)
    void savePreset();
    void savePresetAs();
    void deletePreset();
    void revertToSaved();
    void resetAllToDefaults();
    void loadFromFile();
    void importVhsDecodeParams();
    void exportToFile();
    void showFolder();

signals:
    void exportRfRequested();
    void tapeProfileRequested(const QString &key); // a preset's base profile
    void message(const QString &text);              // a transient status message
    void stateChanged();                             // name or Modified changed

private:
    void refill();
    void updateState();
    QJsonObject normalized(const QJsonObject &settings) const;
    void setCurrent(const QString &name);
    bool writeCurrent(const QString &path, const QString &name, QString *error);

    SettingsModel *m_model;
    QWidget *m_window;
    QComboBox *m_combo = nullptr;
    QString m_name;
    Preset m_saved; // the selected preset as saved (Default: empty)
    QString m_tape;
    bool m_modified = false;
    QAction *m_save = nullptr, *m_saveAs = nullptr, *m_delete = nullptr, *m_revert = nullptr, *m_resetAll = nullptr,
            *m_load = nullptr, *m_export = nullptr, *m_folder = nullptr, *m_importVhs = nullptr, *m_exportRf = nullptr;
};

} // namespace profiles
