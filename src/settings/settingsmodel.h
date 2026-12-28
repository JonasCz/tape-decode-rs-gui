// Schema-driven settings (plan §4.7): one model for the decoder options
// (resources/decoder-options.json, generated from tdgui-core) and the GUI-side
// options (resources/settings-schema.json). The panel, the FFI options JSON,
// presets and the project file are all derived from it.
#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QVector>

struct SettingDef
{
    QString key;
    QString label;
    QString group;
    QString type;      // bool | int | float | enum | string
    QJsonValue def;    // null = profile/auto default
    bool nullable = false;
    double min = 0, max = 0;
    bool hasRange = false;
    double step = 0;
    QString unit;
    QStringList choices;
    QStringList choiceLabels;
    QString help;
    QString consumer;  // source | decoder | preview | chroma | dropout | framing | export | audio
    bool hidden = false;
    // A negative option ("no_comb") shown as its positive ("Chroma comb"):
    // the check box is ticked when the value is false. Values are unchanged.
    bool invert = false;
    // Machine-level (schema "scope": "machine"): threads, ffmpeg path, buffers.
    // Edited in Preferences, not in the panel; not part of presets, not reset
    // by Reset All.
    bool machine = false;
    QString cliFlag;   // tape-decode option (decoder options only)
    // Overrides a tape profile parameter (schema "profile_param"): no
    // tape-decode flag, set in a --profile-file on the command line.
    bool profileParam = false;
    // A member of an optional profile parameter group: the member that turns
    // the group on (schema "group_switch"); unused while that reads 0.
    QString groupSwitch;
};

class SettingsModel : public QObject
{
    Q_OBJECT
public:
    explicit SettingsModel(QObject *parent = nullptr);

    // Loads a schema array; returns false on parse errors.
    bool loadSchema(const QByteArray &json, QString *error = nullptr);
    const QVector<SettingDef> &defs() const { return m_defs; }
    const SettingDef *def(const QString &key) const;
    // Group keys in pipeline order (RF & Demodulation ... Export Audio).
    QStringList groups() const;
    static QString groupLabel(const QString &group);
    // Nullable numbers whose null means "not applied" rather than "the tape
    // profile's value" (RF notch, absolute dropout threshold, SECAM LO trim).
    static bool nullMeansOff(const QString &key);
    // A value as the UI shows it: "On"/"Off" (inverted options as shown),
    // choice labels, numbers with their unit, null as "Auto" or "Off".
    static QString valueText(const SettingDef &d, const QJsonValue &v);
    // "Sharpness = 10, Chroma AFC = Off": the keys that differ between two
    // value sets (e.g. the decoder options before and after a rebuild).
    QString changeSummary(const QJsonObject &from, const QJsonObject &to) const;
    // Load the application's schemas (decoder options + GUI settings) from the resources.
    void loadBuiltinSchemas();

    QJsonValue value(const QString &key) const;
    bool isDefault(const QString &key) const;
    void setValue(const QString &key, const QJsonValue &v);
    void reset(const QString &key);
    // Every setting except the machine-level ones (Preferences).
    void resetAll();
    // Only the machine-level ones (Preferences ▸ Restore Defaults).
    void resetMachine();
    bool isMachine(const QString &key) const;
    // MainWindow: machine-level values come from Preferences only, so
    // setValues() (projects, presets, remembered settings) leaves them
    // alone; setValue() still changes them. Off by default (job runner,
    // tests: a project's values apply in full).
    void setMachineValuesLocked(bool locked) { m_machineLocked = locked; }

    // Context for link rules (from the decoder spec).
    void setContext(const QString &system, bool profileHasColour);
    QString system() const { return m_system; }
    bool isEnabled(const QString &key) const { return !m_disabled.contains(key); }
    bool isVisible(const QString &key) const { return !m_hiddenByRule.contains(key); }
    QString disabledReason(const QString &key) const { return m_reasons.value(key); }

    // Resolved defaults of the current tape profile (td::profileDefaultsJson):
    // what "auto (profile)" means for nullable options, plus extra profile facts
    // (e.g. fm_audio_carriers_mhz).
    void setProfileDefaults(const QJsonObject &defaults);
    QJsonObject profileDefaults() const { return m_profileDefaults; }
    QJsonValue profileDefault(const QString &key) const { return m_profileDefaults.value(key); }
    // State decided outside the model (e.g. no markers -> no chapters): a
    // non-empty reason disables the key; an empty one clears it.
    // `forced` (when not undefined) is the value the key effectively has while
    // disabled (see effectiveValue()).
    void setExternalDisabled(const QString &key, const QString &reason, const QJsonValue &forced = QJsonValue::Undefined);
    // A disabled setting can be forced to a value by another one (luma-only
    // decode -> luma-only preview and export). The stored user value is left
    // alone (it returns when the setting is enabled again); UIs show, and
    // consumers use, the effective value.
    bool isForced(const QString &key) const { return m_forced.contains(key); }
    QJsonValue effectiveValue(const QString &key) const { return m_forced.contains(key) ? m_forced.value(key) : value(key); }
    bool effectiveFlag(const QString &key) const { return effectiveValue(key).toBool(); }
    // Enum choices currently allowed (empty = all), e.g. the hardware encoders
    // the selected export profile has.
    void setAllowedChoices(const QString &key, const QStringList &choices);
    QStringList allowedChoices(const QString &key) const { return m_allowed.value(key); }

    // Narrows a number's range to what the open capture allows. The stored
    // value stays (another capture may allow it); editors show it limited.
    void setRange(const QString &key, double min, double max);

    // Only non-default values of one consumer, as a JSON object (e.g. the
    // decoder options JSON passed to tdgui-core).
    QJsonObject changedValues(const QString &consumer) const;
    QJsonObject allValues() const; // every non-default value (project, job spec)
    QJsonObject presetValues() const;  // allValues() without the machine-level ones
    QJsonObject machineValues() const; // only the machine-level ones (Preferences)
    void setValues(const QJsonObject &values); // unknown keys ignored
    // Values saved by older versions mapped to the current ones (setValue()
    // and setValues() apply it): audio_profile "pcm_16"/"pcm_24" -> "pcm" +
    // audio_bits, audio_bits other than 16/24 -> "24".
    static QJsonObject migratedValues(QJsonObject values);

    // Effective boolean for convenience.
    bool flag(const QString &key) const { return value(key).toBool(); }
    // True while resetAll() or setValues() emits valueChanged (a preset, a
    // project or the last session), not for a single edit.
    bool isApplyingMany() const { return m_bulk; }

signals:
    void valueChanged(const QString &key, const QString &consumer);
    void stateChanged(); // enabled/visible sets, choices or ranges changed

private:
    void applyLinks();
    QVector<SettingDef> m_defs;
    QHash<QString, int> m_index;
    QJsonObject m_values; // only explicitly set keys
    QString m_system = QStringLiteral("PAL");
    bool m_colour = true;
    QSet<QString> m_disabled, m_hiddenByRule;
    QHash<QString, QString> m_reasons;
    QHash<QString, QJsonValue> m_forced, m_externalForced;
    QHash<QString, QString> m_external;
    QHash<QString, QStringList> m_allowed;
    QJsonObject m_profileDefaults;
    bool m_machineLocked = false;
    bool m_bulk = false; // isApplyingMany()
};
