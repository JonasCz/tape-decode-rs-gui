#include "settings/settingsmodel.h"

#include "stages/chromastage.h"

#include <QFile>
#include <QJsonDocument>
#include <QScopedValueRollback>
#include <QLocale>

#include <algorithm>

SettingsModel::SettingsModel(QObject *parent) : QObject(parent) {}

static QString labelFromKey(const QString &key)
{
    QString s = key;
    s.replace(QLatin1Char('_'), QLatin1Char(' '));
    if (!s.isEmpty())
        s[0] = s[0].toUpper();
    return s;
}

bool SettingsModel::loadSchema(const QByteArray &json, QString *error)
{
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    if (!doc.isArray()) {
        if (error)
            *error = pe.errorString();
        return false;
    }
    for (const QJsonValue &v : doc.array()) {
        const QJsonObject o = v.toObject();
        SettingDef d;
        d.key = o.value("key").toString();
        if (d.key.isEmpty() || m_index.contains(d.key))
            continue;
        d.label = o.contains("label") ? o.value("label").toString() : labelFromKey(d.key);
        d.group = o.value("group").toString();
        d.type = o.value("type").toString();
        d.def = o.value("default");
        d.nullable = o.value("nullable").toBool();
        if (o.contains("min") && o.contains("max")) {
            d.hasRange = true;
            d.min = o.value("min").toDouble();
            d.max = o.value("max").toDouble();
        }
        d.step = o.value("step").toDouble();
        d.unit = o.value("unit").toString();
        for (const QJsonValue &c : o.value("choices").toArray())
            d.choices << c.toString();
        const QJsonObject cl = o.value("choice_labels").toObject();
        for (const QString &c : d.choices)
            d.choiceLabels << (cl.contains(c) ? cl.value(c).toString() : c);
        d.help = o.value("help").toString();
        d.consumer = o.value("consumer").toString();
        d.hidden = o.value("hidden").toBool() || d.consumer == QLatin1String("source");
        d.invert = o.value("invert").toBool() && d.type == QLatin1String("bool") && !d.nullable;
        d.machine = o.value("scope").toString() == QLatin1String("machine");
        d.cliFlag = o.value("cli_flag").toString();
        d.profileParam = o.value("profile_param").toBool();
        d.groupSwitch = o.value("group_switch").toString();
        m_index.insert(d.key, m_defs.size());
        m_defs.push_back(d);
    }
    applyLinks();
    return true;
}

const SettingDef *SettingsModel::def(const QString &key) const
{
    auto it = m_index.find(key);
    return it == m_index.end() ? nullptr : &m_defs[*it];
}

namespace {
// Pipeline order: demodulation, time base, chroma, dropouts, decoding, output.
const QStringList kGroupOrder{
    QStringLiteral("input"),          QStringLiteral("rf_demod"),       QStringLiteral("profile_rf"),
    QStringLiteral("profile_luma"),   QStringLiteral("profile_chroma"), QStringLiteral("profile_levels"),
    QStringLiteral("sync_tbc"),
    QStringLiteral("chroma_decode"),  QStringLiteral("dropouts"),       QStringLiteral("dropout_correction"),
    QStringLiteral("chroma_decoder"), QStringLiteral("framing"),        QStringLiteral("output"),
    QStringLiteral("preview"),        QStringLiteral("export"),         QStringLiteral("audio"),
};
} // namespace

// Values saved by older versions (projects, presets, job specs, remembered
// settings, scripts): the audio codecs "pcm_16" / "pcm_24" became "pcm" plus
// the Bit depth (audio_bits); the 32-bit depth is gone (only FLAC could use
// it, and ffmpeg writes FLAC at 24 bits at most without -strict experimental).
QJsonObject SettingsModel::migratedValues(QJsonObject values)
{
    const QJsonValue bits = values.value(QStringLiteral("audio_bits"));
    if (bits.isDouble())
        values.insert(QStringLiteral("audio_bits"), bits.toInt() == 16 ? QStringLiteral("16") : QStringLiteral("24"));
    else if (bits.isString() && bits.toString() != QLatin1String("16") && bits.toString() != QLatin1String("24"))
        values.insert(QStringLiteral("audio_bits"), QStringLiteral("24"));
    // "Luma-only decode" (skip_chroma, Decode Output) merged into Luma-only
    // preview & decode plus the export's Luma only.
    if (values.value(QStringLiteral("skip_chroma")).toBool()) {
        values.insert(QStringLiteral("preview_luma_only"), true);
        values.insert(QStringLiteral("export_luma_only"), true);
    }
    values.remove(QStringLiteral("skip_chroma"));
    const QString ap = values.value(QStringLiteral("audio_profile")).toString();
    if (ap == QLatin1String("pcm_16") || ap == QLatin1String("pcm_24")) {
        values.insert(QStringLiteral("audio_profile"), QStringLiteral("pcm"));
        values.insert(QStringLiteral("audio_bits"), ap.mid(4));
    }
    return values;
}

QStringList SettingsModel::groups() const
{
    QStringList out;
    for (const auto &d : m_defs)
        if (!out.contains(d.group))
            out << d.group;
    std::stable_sort(out.begin(), out.end(), [](const QString &a, const QString &b) {
        const auto rank = [](const QString &g) {
            const int i = kGroupOrder.indexOf(g);
            return i < 0 ? int(kGroupOrder.size()) : i;
        };
        return rank(a) < rank(b);
    });
    return out;
}

QString SettingsModel::groupLabel(const QString &g)
{
    static const QHash<QString, QString> labels{
        {"input", tr("Input")},
        {"rf_demod", tr("RF & Demodulation")},
        {"profile_rf", tr("Profile: RF Filters")},
        {"profile_luma", tr("Profile: Luma & De-emphasis")},
        {"profile_chroma", tr("Profile: Chroma")},
        {"profile_levels", tr("Profile: Levels")},
        {"sync_tbc", tr("Sync & Time Base")},
        {"chroma_decode", tr("Chroma Demodulation")},
        {"dropouts", tr("Dropout Detection")},
        {"dropout_correction", tr("Dropout Correction")},
        {"chroma_decoder", tr("Colour Decoding")},
        {"framing", tr("Framing & Cropping")},
        {"output", tr("Decode Output")},
        {"preview", tr("Preview")},
        {"export", tr("Export Video")},
        {"audio", tr("Export Audio")},
    };
    return labels.value(g, labelFromKey(g));
}

bool SettingsModel::nullMeansOff(const QString &key)
{
    return key == QLatin1String("notch") || key == QLatin1String("dod_threshold_a") || key == QLatin1String("secam_lo_trim");
}

QString SettingsModel::valueText(const SettingDef &d, const QJsonValue &v)
{
    if (v.isNull() || v.isUndefined())
        return nullMeansOff(d.key) ? tr("Off") : tr("Auto");
    if (v.isBool())
        return v.toBool() != d.invert ? tr("On") : tr("Off");
    if (v.isDouble()) {
        const QString n = QLocale().toString(v.toDouble(), 'g', 6);
        return d.unit.isEmpty() ? n : (d.unit == QStringLiteral("°") || d.unit == QStringLiteral("%") ? n + d.unit : n + QLatin1Char(' ') + d.unit);
    }
    if (v.isArray()) {
        QStringList parts;
        for (const QJsonValue &e : v.toArray())
            parts << valueText(d, e);
        return parts.join(QStringLiteral(" + "));
    }
    const QString s = v.toVariant().toString();
    const int i = d.choices.indexOf(s);
    if (i >= 0 && i < d.choiceLabels.size() && !d.choiceLabels[i].isEmpty())
        return d.choiceLabels[i];
    if (d.type == QLatin1String("string") && s.isEmpty())
        return tr("None");
    return s;
}

QString SettingsModel::changeSummary(const QJsonObject &from, const QJsonObject &to) const
{
    QStringList parts;
    for (const SettingDef &d : m_defs) {
        const QJsonValue a = from.contains(d.key) ? from.value(d.key) : d.def;
        const QJsonValue b = to.contains(d.key) ? to.value(d.key) : d.def;
        if (a != b)
            parts << QStringLiteral("%1 = %2").arg(d.label, valueText(d, b));
    }
    return parts.join(QStringLiteral(", "));
}

QJsonValue SettingsModel::value(const QString &key) const
{
    if (m_values.contains(key))
        return m_values.value(key);
    const SettingDef *d = def(key);
    return d ? d->def : QJsonValue();
}

bool SettingsModel::isDefault(const QString &key) const
{
    return !m_values.contains(key);
}

void SettingsModel::setValue(const QString &key, const QJsonValue &v)
{
    const SettingDef *d = def(key);
    if (!d)
        return;
    if (key == QLatin1String("audio_profile") || key == QLatin1String("audio_bits") || key == QLatin1String("skip_chroma")) {
        const QJsonObject in{{key, v}};
        const QJsonObject m = migratedValues(in);
        if (m != in) { // an old value: set what it stands for now
            for (auto it = m.begin(); it != m.end(); ++it)
                setValue(it.key(), it.value());
            return;
        }
    }
    const QJsonValue old = value(key);
    if (v == d->def)
        m_values.remove(key);
    else
        m_values.insert(key, v);
    if (old != value(key)) {
        applyLinks();
        emit valueChanged(key, d->consumer);
    }
}

void SettingsModel::reset(const QString &key)
{
    const SettingDef *d = def(key);
    if (d)
        setValue(key, d->def);
}

void SettingsModel::resetAll()
{
    const QScopedValueRollback<bool> bulk(m_bulk, true);
    const QStringList keys = m_values.keys();
    for (const QString &k : keys)
        if (!isMachine(k))
            reset(k);
}

void SettingsModel::resetMachine()
{
    const QStringList keys = m_values.keys();
    for (const QString &k : keys)
        if (isMachine(k))
            reset(k);
}

bool SettingsModel::isMachine(const QString &key) const
{
    const SettingDef *d = def(key);
    return d && d->machine;
}

void SettingsModel::setContext(const QString &system, bool profileHasColour)
{
    m_system = system;
    m_colour = profileHasColour;
    applyLinks();
}

QJsonObject SettingsModel::changedValues(const QString &consumer) const
{
    QJsonObject out;
    for (auto it = m_values.begin(); it != m_values.end(); ++it) {
        const SettingDef *d = def(it.key());
        if (d && d->consumer == consumer)
            out.insert(it.key(), it.value());
    }
    return out;
}

QJsonObject SettingsModel::allValues() const
{
    return m_values;
}

QJsonObject SettingsModel::presetValues() const
{
    QJsonObject out;
    for (auto it = m_values.begin(); it != m_values.end(); ++it)
        if (!isMachine(it.key()))
            out.insert(it.key(), it.value());
    return out;
}

QJsonObject SettingsModel::machineValues() const
{
    QJsonObject out;
    for (auto it = m_values.begin(); it != m_values.end(); ++it)
        if (isMachine(it.key()))
            out.insert(it.key(), it.value());
    return out;
}

void SettingsModel::setValues(const QJsonObject &stored)
{
    const QJsonObject values = migratedValues(stored);
    auto accepted = [this](const QString &key) {
        const SettingDef *d = def(key);
        return d && !(m_machineLocked && d->machine);
    };
    QStringList changed;
    for (auto it = values.begin(); it != values.end(); ++it) {
        if (!accepted(it.key()))
            continue;
        const SettingDef *d = def(it.key());
        if (it.value() == d->def)
            m_values.remove(it.key());
        else
            m_values.insert(it.key(), it.value());
        changed << it.key();
    }
    applyLinks();
    const QScopedValueRollback<bool> bulk(m_bulk, true);
    for (const QString &k : std::as_const(changed))
        emit valueChanged(k, def(k)->consumer);
}

// Link rules (plan §4.7 table).
void SettingsModel::applyLinks()
{
    QSet<QString> disabled, hidden;
    QHash<QString, QString> reasons;
    QHash<QString, QJsonValue> forced;
    auto disable = [&](const QString &key, const QString &why, const QJsonValue &force = QJsonValue::Undefined) {
        if (def(key)) {
            disabled.insert(key);
            reasons.insert(key, why);
            if (!force.isUndefined())
                forced.insert(key, force);
        }
    };
    auto disableGroup = [&](const QString &group, const QString &why, const QStringList &except = {}) {
        for (const auto &d : m_defs)
            if (d.group == group && !except.contains(d.key))
                disable(d.key, why);
    };
    const QString sys = m_system.toUpper();
    const bool isNtsc = sys.startsWith(QLatin1String("NTSC")) || sys == QLatin1String("PAL-M");
    const bool isSecam = sys.contains(QLatin1String("SECAM"));
    if (!m_colour) {
        const QString why = tr("Profile has no colour");
        disableGroup(QStringLiteral("chroma_decode"), why);
        disableGroup(QStringLiteral("chroma_decoder"), why);
        // No chroma: the preview and export are luma only.
        disable(QStringLiteral("export_luma_only"), why + tr(" — the export is luma only"), true);
        disable(QStringLiteral("preview_luma_only"), why + tr(" — the preview is luma only"), true);
    }
    // System-specific options.
    for (const QString &k : {QStringLiteral("ntscj"), QStringLiteral("ntsc_phase_comp")})
        if (!isNtsc)
            hidden.insert(k);
    for (const auto &d : m_defs)
        if (!isSecam && d.key.startsWith(QLatin1String("secam")))
            hidden.insert(d.key);
    // Dropout detection off -> nothing to correct.
    if (flag(QStringLiteral("no_dod"))) {
        const QString why = tr("Dropout detection is off");
        for (const auto &d : m_defs)
            if ((d.group == QLatin1String("dropouts") && d.key != QLatin1String("no_dod"))
                || d.group == QLatin1String("dropout_correction"))
                disable(d.key, why);
    }
    // Raw 4fsc luma export bypasses chroma decoding and dropout correction.
    if (value(QStringLiteral("export_luma_4fsc")).toBool()) {
        const QString why = tr("Export is raw 4fsc luma");
        disableGroup(QStringLiteral("dropout_correction"), why);
        disableGroup(QStringLiteral("chroma_decoder"), why);
    }
    // The tape profile's own sub de-emphasis switch (or its override) is ORed
    // with the Sub de-emphasis option: while it is on, the option is on too.
    {
        const QJsonValue own = value(QStringLiteral("use_sub_deemphasis"));
        const bool profileSubdeemp = own.isBool() ? own.toBool() : m_profileDefaults.value(QStringLiteral("use_sub_deemphasis")).toBool();
        if (profileSubdeemp)
            disable(QStringLiteral("subdeemp"),
                    own.isBool() ? tr("On while Profile: Luma & De-emphasis ▸ Sub de-emphasis in profile is On")
                                 : tr("The tape profile turns sub de-emphasis on (turn it off with Profile: Luma & De-emphasis ▸ "
                                      "Sub de-emphasis in profile)"),
                    true);
    }
    // Members of a profile parameter group that is off (its switch reads 0,
    // set or the profile's value): the decoder ignores them.
    for (const auto &d : m_defs) {
        if (d.groupSwitch.isEmpty())
            continue;
        QJsonValue sw = value(d.groupSwitch);
        if (sw.isNull() || sw.isUndefined())
            sw = m_profileDefaults.value(d.groupSwitch);
        if (sw.isDouble() && sw.toDouble() == 0.0)
            if (const SettingDef *s = def(d.groupSwitch))
                disable(d.key, tr("Unused while %1 is 0").arg(s->label));
    }
    for (auto it = m_external.begin(); it != m_external.end(); ++it)
        if (!disabled.contains(it.key()))
            disable(it.key(), it.value(), m_externalForced.value(it.key(), QJsonValue::Undefined));
    if (disabled != m_disabled || hidden != m_hiddenByRule || reasons != m_reasons || forced != m_forced) {
        m_forced = forced;
        m_disabled = disabled;
        m_hiddenByRule = hidden;
        m_reasons = reasons;
        emit stateChanged();
    }
    m_reasons = reasons;
}

void SettingsModel::setProfileDefaults(const QJsonObject &defaults)
{
    if (defaults == m_profileDefaults)
        return;
    m_profileDefaults = defaults;
    applyLinks(); // rules that read the profile's values
    emit stateChanged();
}

void SettingsModel::setExternalDisabled(const QString &key, const QString &reason, const QJsonValue &forced)
{
    const QJsonValue f = reason.isEmpty() ? QJsonValue(QJsonValue::Undefined) : forced;
    if (m_external.value(key) == reason && m_externalForced.value(key, QJsonValue::Undefined) == f)
        return;
    if (reason.isEmpty()) {
        m_external.remove(key);
        m_externalForced.remove(key);
    } else {
        m_external.insert(key, reason);
        if (f.isUndefined())
            m_externalForced.remove(key);
        else
            m_externalForced.insert(key, f);
    }
    applyLinks();
}

void SettingsModel::setAllowedChoices(const QString &key, const QStringList &choices)
{
    if (m_allowed.value(key) == choices)
        return;
    if (choices.isEmpty())
        m_allowed.remove(key);
    else
        m_allowed.insert(key, choices);
    emit stateChanged();
}

void SettingsModel::setRange(const QString &key, double min, double max)
{
    const auto it = m_index.constFind(key);
    if (it == m_index.cend())
        return;
    SettingDef &d = m_defs[*it];
    if (d.hasRange && d.min == min && d.max == max)
        return;
    d.hasRange = true;
    d.min = min;
    d.max = max;
    emit stateChanged();
}

void SettingsModel::loadBuiltinSchemas()
{
    for (const QString &res : {QStringLiteral(":/decoder-options.json"), QStringLiteral(":/settings-schema.json")}) {
        QFile f(res);
        if (f.open(QIODevice::ReadOnly))
            loadSchema(f.readAll());
    }
    // Chroma decoders this build does not have (NN Transform 3D without ONNX
    // Runtime) are not offered; the help says why.
    for (SettingDef &d : m_defs) {
        if (d.key != QLatin1String("chroma_decoder"))
            continue;
        for (int i = d.choices.size() - 1; i >= 0; --i) {
            QString reason;
            if (d.choices[i] == QLatin1String("auto") || ChromaStage::isDecoderAvailable(d.choices[i], &reason))
                continue;
            d.help += QStringLiteral(" Not available in this build: %1.").arg(reason);
            d.choices.removeAt(i);
            if (i < d.choiceLabels.size())
                d.choiceLabels.removeAt(i);
        }
    }
}
