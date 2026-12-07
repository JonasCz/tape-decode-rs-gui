#include "settings/settingspanel.h"
#include <algorithm>

#include "widgets/icons.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyle>
#include <QSettings>
#include <QStandardItemModel>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>

#include <QEvent>
#include <QSet>
#include <QJsonArray>
#include <QRegularExpression>

#include <cmath>

namespace {
constexpr int kAutoIndex = 0; // nullable combos: "auto" first

// Nullable numbers whose null means "not applied" rather than "the profile's value".
bool nullMeansOff(const QString &key)
{
    return key == QLatin1String("notch") || key == QLatin1String("dod_threshold_a")
        || key == QLatin1String("secam_lo_trim");
}

QString formatValue(const QJsonValue &v)
{
    if (v.isBool())
        return v.toBool() ? QObject::tr("on") : QObject::tr("off");
    if (v.isDouble())
        return QString::number(v.toDouble(), 'g', 6);
    return v.toVariant().toString();
}
} // namespace

SettingsPanel::SettingsPanel(SettingsModel *model, QWidget *parent) : QWidget(parent), m_model(model)
{
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    m_headerLayout = new QVBoxLayout;
    m_headerLayout->setContentsMargins(6, 6, 6, 0);
    outer->addLayout(m_headerLayout);
    m_filter = new QLineEdit;
    m_filter->setPlaceholderText(tr("Filter settings…"));
    m_filter->setClearButtonEnabled(true);
    auto *fl = new QHBoxLayout;
    fl->setContentsMargins(6, 4, 6, 4);
    fl->addWidget(m_filter, 1);
    m_changedOnly = new QToolButton;
    m_changedOnly->setText(tr("Changed"));
    m_changedOnly->setCheckable(true);
    m_changedOnly->setChecked(QSettings().value(QStringLiteral("settingsPanel/changedOnly"), false).toBool());
    m_changedOnly->setToolTip(tr("Show only the settings that differ from their defaults (combines with the filter text)"));
    fl->addWidget(m_changedOnly);
    auto *more = new QToolButton;
    more->setText(QStringLiteral("⋯"));
    more->setToolTip(tr("Copy the changed settings as text or as a tape-decode command line"));
    more->setPopupMode(QToolButton::InstantPopup);
    more->setStyleSheet(QStringLiteral("QToolButton::menu-indicator { image: none; width: 0; }"));
    more->setMenu(makeCopyMenu(more));
    fl->addWidget(more);
    outer->addLayout(fl);
    m_badge = new QLabel;
    m_badge->setForegroundRole(QPalette::PlaceholderText);
    m_badge->setContentsMargins(8, 0, 6, 2);
    outer->addWidget(m_badge);
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    // Rows wrap (label above the field) instead of widening the dock.
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *inner = new QWidget;
    m_groupsLayout = new QVBoxLayout(inner);
    // Overlay (transient) scroll bars, as on macOS, are drawn over the content:
    // keep a strip free at the right so they do not cover the spin box buttons.
    int overlayMargin = 0;
    if (scroll->style()->styleHint(QStyle::SH_ScrollBar_Transient, nullptr, scroll->verticalScrollBar()))
        overlayMargin = std::max(14, scroll->style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, scroll->verticalScrollBar())) + 2;
    m_groupsLayout->setContentsMargins(6, 0, 6 + overlayMargin, 6);
    m_groupsLayout->setSpacing(4);
    scroll->setWidget(inner);
    outer->addWidget(scroll, 1);
    m_help = new QLabel;
    m_help->setWordWrap(true);
    m_help->setTextFormat(Qt::RichText);
    m_help->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    m_help->setMargin(6);
    m_help->setContentsMargins(0, 0, overlayMargin, 0); // the help box scrolls too
    m_help->setTextInteractionFlags(Qt::TextSelectableByMouse);
    QFont hf = m_help->font();
    hf.setPointSizeF(hf.pointSizeF() * 0.92);
    m_help->setFont(hf);
    // A fixed-height box that scrolls for the longer descriptions.
    auto *helpScroll = new QScrollArea;
    helpScroll->setWidget(m_help);
    helpScroll->setWidgetResizable(true);
    helpScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    helpScroll->setFrameShape(QFrame::StyledPanel);
    helpScroll->setFixedHeight(m_help->fontMetrics().lineSpacing() * 5 + 16);
    auto *hl = new QHBoxLayout;
    hl->setContentsMargins(6, 2, 6, 6);
    hl->addWidget(helpScroll);
    outer->addLayout(hl);
    showHelp(QString());
    connect(m_filter, &QLineEdit::textChanged, this, &SettingsPanel::applyFilter);
    connect(m_changedOnly, &QToolButton::toggled, this, [this](bool on) {
        QSettings().setValue(QStringLiteral("settingsPanel/changedOnly"), on);
        applyFilter(m_filter->text());
    });
    // Unlike refreshValue(), this also runs for edits made in the panel itself.
    connect(m_model, &SettingsModel::valueChanged, this, [this](const QString &key) {
        auto it = m_rows.find(key);
        if (it != m_rows.end()) {
            QFont f = it->label->font();
            f.setItalic(!m_model->isDefault(key));
            it->label->setFont(f);
        }
        refreshReset(key);
        updateChanged();
        if (m_changedOnly->isChecked())
            applyFilter(m_filter->text());
    });
    connect(m_model, &SettingsModel::valueChanged, this, [this](const QString &key) {
        if (!m_updating)
            refreshValue(key);
    });
    connect(m_model, &SettingsModel::stateChanged, this, &SettingsPanel::refreshState);
    setMinimumWidth(220);
    rebuild();
}

void SettingsPanel::setHeader(QWidget *w)
{
    m_headerLayout->addWidget(w);
}

void SettingsPanel::rebuild()
{
    while (QLayoutItem *it = m_groupsLayout->takeAt(0)) {
        delete it->widget();
        delete it;
    }
    m_rows.clear();
    m_groupBoxes.clear();
    m_groupParts.clear();
    for (const QString &group : m_model->groups()) {
        bool any = false;
        for (const auto &d : m_model->defs())
            any |= d.group == group && !d.hidden;
        if (!any)
            continue;
        auto *box = new QWidget;
        auto *bl = new QVBoxLayout(box);
        bl->setContentsMargins(0, 0, 0, 0);
        bl->setSpacing(2);
        auto *header = new QToolButton;
        header->setText(SettingsModel::groupLabel(group));
        header->setCheckable(true);
        const QString stateKey = QStringLiteral("settingsPanel/expanded/") + group;
        header->setChecked(QSettings().value(stateKey, group != QLatin1String("export") && group != QLatin1String("audio")).toBool());
        header->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        header->setArrowType(header->isChecked() ? Qt::DownArrow : Qt::RightArrow);
        header->setAutoRaise(true);
        header->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        QFont f = header->font();
        f.setBold(true);
        header->setFont(f);
        auto *body = new QWidget;
        auto *form = new QFormLayout(body);
        form->setContentsMargins(14, 0, 0, 6);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        body->setVisible(header->isChecked());
        connect(header, &QToolButton::toggled, body, [header, body, stateKey](bool on) {
            QSettings().setValue(stateKey, on);
            body->setVisible(on);
            header->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
        });
        bl->addWidget(header);
        bl->addWidget(body);
        for (const auto &d : m_model->defs()) {
            if (d.group != group || d.hidden)
                continue;
            QWidget *editor = makeEditor(d);
            auto *label = new QLabel(d.label + (d.unit.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(d.unit)));
            // The description goes to the help box (no tooltip repeating it over the rows below).
            // Always present (rows keep their layout), enabled only for a changed value.
            auto *reset = new QToolButton;
            reset->setIcon(icons::reset());
            reset->setIconSize(QSize(16, 16));
            reset->setAutoRaise(true);
            reset->setFocusPolicy(Qt::NoFocus);
            reset->setEnabled(false);
            connect(reset, &QToolButton::clicked, this, [this, key = d.key] { m_model->reset(key); });
            auto *field = new QWidget;
            auto *fh = new QHBoxLayout(field);
            fh->setContentsMargins(0, 0, 0, 0);
            fh->setSpacing(2);
            fh->addWidget(editor, 1);
            fh->addWidget(reset, 0, Qt::AlignVCenter);
            for (QWidget *w : QList<QWidget *>{label, editor, reset}) {
                w->setProperty("tdgui_key", d.key);
                w->installEventFilter(this);
                for (QWidget *c : w->findChildren<QWidget *>()) {
                    c->setProperty("tdgui_key", d.key);
                    c->installEventFilter(this);
                }
            }
            form->addRow(label, field);
            m_rows.insert(d.key, Row{label, editor, body, field, reset, group});
            refreshValue(d.key);
        }
        m_groupsLayout->addWidget(box);
        m_groupBoxes.insert(group, box);
        m_groupParts.insert(group, {header, body});
    }
    m_noMatch = new QLabel;
    m_noMatch->setForegroundRole(QPalette::PlaceholderText);
    m_noMatch->setMargin(8);
    m_noMatch->hide();
    m_groupsLayout->addWidget(m_noMatch);
    m_groupsLayout->addStretch(1);
    // One value column for all groups: the labels share a width (capped; longer
    // labels wrap their row).
    int labelW = 0;
    for (const Row &r : std::as_const(m_rows))
        labelW = std::max(labelW, r.label->sizeHint().width());
    labelW = std::min(labelW, fontMetrics().averageCharWidth() * 19);
    for (const Row &r : std::as_const(m_rows))
        r.label->setMinimumWidth(labelW);
    refreshState();
    updateChanged();
}

QWidget *SettingsPanel::makeEditor(const SettingDef &d)
{
    const QString key = d.key;
    if (d.type == QLatin1String("bool") && !d.nullable) {
        auto *cb = new QCheckBox;
        connect(cb, &QCheckBox::toggled, this, [this, key](bool on) {
            if (m_updating)
                return;
            m_updating = true;
            m_model->setValue(key, on);
            m_updating = false;
        });
        return cb;
    }
    if (d.type == QLatin1String("enum") || (d.type == QLatin1String("bool") && d.nullable)) {
        auto *combo = new QComboBox;
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(8);
        QStringList choices = d.choices, labels = d.choiceLabels;
        if (d.type == QLatin1String("bool")) {
            choices = {QStringLiteral("true"), QStringLiteral("false")};
            labels = {tr("on"), tr("off")};
        }
        if (d.nullable)
            combo->addItem(tr("auto"), QString());
        for (int i = 0; i < choices.size(); ++i)
            combo->addItem(labels.value(i, choices[i]), choices[i]);
        const bool isBool = d.type == QLatin1String("bool");
        connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, key, combo, isBool](int) {
            if (m_updating)
                return;
            const QString v = combo->currentData().toString();
            m_updating = true;
            if (v.isEmpty())
                m_model->setValue(key, QJsonValue());
            else if (isBool)
                m_model->setValue(key, v == QLatin1String("true"));
            else
                m_model->setValue(key, v);
            m_updating = false;
        });
        return combo;
    }
    if (d.type == QLatin1String("int") || d.type == QLatin1String("float")) {
        auto *w = new QWidget;
        auto *h = new QHBoxLayout(w);
        h->setContentsMargins(0, 0, 0, 0);
        QCheckBox *autoBox = nullptr;
        if (d.nullable) {
            // "auto": ticked = the profile's value. For options whose null means
            // "not applied" the box reads "on" instead: ticked = applied.
            autoBox = new QCheckBox(nullMeansOff(d.key) ? tr("on") : tr("auto"));
            autoBox->setProperty("tdgui_inverted", nullMeansOff(d.key));
            autoBox->setToolTip(nullMeansOff(d.key) ? tr("Apply this filter") : tr("Use the tape profile's value"));
            h->addWidget(autoBox);
        }
        QAbstractSpinBox *spin;
        const bool isInt = d.type == QLatin1String("int");
        if (isInt) {
            auto *s = new QSpinBox;
            s->setRange(d.hasRange ? int(d.min) : -1000000, d.hasRange ? int(d.max) : 1000000);
            if (d.step > 0)
                s->setSingleStep(int(d.step));
            spin = s;
        } else {
            auto *s = new QDoubleSpinBox;
            s->setDecimals(3);
            s->setRange(d.hasRange ? d.min : -1e9, d.hasRange ? d.max : 1e9);
            s->setSingleStep(d.step > 0 ? d.step : 0.01);
            spin = s;
        }
        spin->setKeyboardTracking(false);
        spin->setMinimumWidth(fontMetrics().averageCharWidth() * 9);
        spin->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        h->addWidget(spin, 1);
        QToolButton *presets = nullptr;
        if (d.key == QLatin1String("notch")) {
            // Typical notch frequencies: the tape profile's HiFi audio carriers.
            presets = new QToolButton;
            presets->setText(tr("…"));
            presets->setToolTip(tr("Pick a frequency: the HiFi audio carriers of the tape profile"));
            presets->setPopupMode(QToolButton::InstantPopup);
            presets->setStyleSheet(QStringLiteral("QToolButton::menu-indicator { image: none; width: 0; }"));
            auto *menu = new QMenu(presets);
            presets->setMenu(menu);
            h->addWidget(presets);
        }
        auto commit = [this, key, spin, autoBox, isInt] {
            if (m_updating)
                return;
            m_updating = true;
            if (autoBox && autoBox->isChecked() != autoBox->property("tdgui_inverted").toBool())
                m_model->setValue(key, QJsonValue());
            else if (isInt)
                m_model->setValue(key, static_cast<QSpinBox *>(spin)->value());
            else
                m_model->setValue(key, static_cast<QDoubleSpinBox *>(spin)->value());
            m_updating = false;
        };
        if (isInt)
            connect(static_cast<QSpinBox *>(spin), qOverload<int>(&QSpinBox::valueChanged), this, commit);
        else
            connect(static_cast<QDoubleSpinBox *>(spin), qOverload<double>(&QDoubleSpinBox::valueChanged), this, commit);
        if (autoBox) {
            const bool inverted = autoBox->property("tdgui_inverted").toBool();
            connect(autoBox, &QCheckBox::toggled, spin, [spin, inverted](bool on) { spin->setEnabled(on == inverted); });
            connect(autoBox, &QCheckBox::toggled, this, commit);
        }
        if (presets) {
            QMenu *menu = presets->menu();
            connect(menu, &QMenu::aboutToShow, this, [this, menu, key] {
                menu->clear();
                const QJsonArray carriers = m_model->profileDefault(QStringLiteral("fm_audio_carriers_mhz")).toArray();
                const QStringList names{tr("HiFi audio left carrier"), tr("HiFi audio right carrier")};
                for (int i = 0; i < carriers.size(); ++i) {
                    const double mhz = carriers[i].toDouble();
                    menu->addAction(tr("%1 — %2 MHz").arg(names.value(i, tr("HiFi audio carrier"))).arg(mhz, 0, 'g', 6), this,
                                    [this, key, mhz] { m_model->setValue(key, mhz); });
                }
                if (carriers.isEmpty())
                    menu->addAction(tr("The tape profile has no HiFi audio carriers"))->setEnabled(false);
                menu->addSeparator();
                menu->addAction(tr("Off (no notch)"), this, [this, key] { m_model->setValue(key, QJsonValue()); });
            });
        }
        w->setProperty("tdgui_spin", QVariant::fromValue<QObject *>(spin));
        w->setProperty("tdgui_auto", QVariant::fromValue<QObject *>(autoBox));
        return w;
    }
    auto *le = new QLineEdit;
    le->setMinimumWidth(fontMetrics().averageCharWidth() * 8);
    connect(le, &QLineEdit::editingFinished, this, [this, key, le] {
        if (m_updating)
            return;
        m_updating = true;
        m_model->setValue(key, le->text());
        m_updating = false;
    });
    return le;
}

void SettingsPanel::refreshValue(const QString &key)
{
    auto it = m_rows.find(key);
    if (it == m_rows.end())
        return;
    const SettingDef *d = m_model->def(key);
    const QJsonValue v = m_model->value(key);
    const bool wasUpdating = m_updating;
    m_updating = true;
    QWidget *e = it->editor;
    if (auto *cb = qobject_cast<QCheckBox *>(e)) {
        cb->setChecked(v.toBool());
    } else if (auto *combo = qobject_cast<QComboBox *>(e)) {
        QString s;
        if (v.isBool())
            s = v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
        else if (!v.isNull() && !v.isUndefined())
            s = v.toVariant().toString();
        const int idx = combo->findData(s);
        combo->setCurrentIndex(idx >= 0 ? idx : kAutoIndex);
    } else if (auto *le = qobject_cast<QLineEdit *>(e)) {
        le->setText(v.toVariant().toString());
    } else {
        auto *spin = qobject_cast<QAbstractSpinBox *>(e->property("tdgui_spin").value<QObject *>());
        auto *autoBox = qobject_cast<QCheckBox *>(e->property("tdgui_auto").value<QObject *>());
        const bool isAuto = v.isNull() || v.isUndefined();
        if (autoBox) {
            autoBox->setChecked(isAuto != autoBox->property("tdgui_inverted").toBool());
            spin->setEnabled(!isAuto);
        }
        if (!isAuto) {
            if (auto *s = qobject_cast<QSpinBox *>(spin))
                s->setValue(v.toInt());
            else if (auto *ds = qobject_cast<QDoubleSpinBox *>(spin))
                ds->setValue(v.toDouble());
        }
    }
    m_updating = true;
    refreshAutoDisplay(key);
    // Italic label when changed from the default.
    QFont f = it->label->font();
    f.setItalic(!m_model->isDefault(key));
    it->label->setFont(f);
    refreshReset(key);
    if (key == m_helpKey)
        showHelp(key);
    Q_UNUSED(d);
    m_updating = wasUpdating;
}

void SettingsPanel::refreshState()
{
    for (auto it = m_rows.begin(); it != m_rows.end(); ++it) {
        const bool enabled = m_model->isEnabled(it.key());
        const bool visible = m_model->isVisible(it.key());
        it->editor->setEnabled(enabled);
        it->label->setEnabled(enabled);
        it->field->setVisible(visible);
        it->label->setVisible(visible);
        const QString reason = m_model->disabledReason(it.key());
        it->label->setStatusTip(!enabled ? reason : QString());
        if (auto *combo = qobject_cast<QComboBox *>(it->editor)) {
            const QStringList allowed = m_model->allowedChoices(it.key());
            auto *model = qobject_cast<QStandardItemModel *>(combo->model());
            auto *view = qobject_cast<QListView *>(combo->view());
            for (int i = 0; i < combo->count(); ++i) {
                const QString v = combo->itemData(i).toString();
                const bool ok = allowed.isEmpty() || v.isEmpty() || allowed.contains(v);
                if (model && model->item(i))
                    model->item(i)->setEnabled(ok);
                if (view)
                    view->setRowHidden(i, !ok);
            }
        }
        refreshAutoDisplay(it.key());
    }
    applyFilter(m_filter->text());
    if (!m_helpKey.isEmpty())
        showHelp(m_helpKey);

}

void SettingsPanel::applyFilter(const QString &text)
{
    // Match label, key and group title first; the help text only when nothing else matches.
    auto matches = [&](const QString &key, const Row &row, bool useHelp) {
        const SettingDef *d = m_model->def(key);
        if (m_changedOnly->isChecked() && m_model->isDefault(key))
            return false;
        if (text.isEmpty())
            return true;
        if (d->label.contains(text, Qt::CaseInsensitive) || d->key.contains(text, Qt::CaseInsensitive)
            || SettingsModel::groupLabel(row.group).contains(text, Qt::CaseInsensitive))
            return true;
        return useHelp && d->help.contains(text, Qt::CaseInsensitive);
    };
    bool any = false;
    for (auto it = m_rows.begin(); it != m_rows.end(); ++it)
        any |= m_model->isVisible(it.key()) && matches(it.key(), *it, false);
    const bool useHelp = !any;
    const bool narrowed = !text.isEmpty() || m_changedOnly->isChecked();
    QSet<QString> groupsWithMatches;
    int shown = 0;
    for (auto it = m_rows.begin(); it != m_rows.end(); ++it) {
        const bool visible = matches(it.key(), *it, useHelp) && m_model->isVisible(it.key());
        it->field->setVisible(visible);
        it->label->setVisible(visible);
        if (visible) {
            groupsWithMatches.insert(it->group);
            ++shown;
        }
    }
    for (auto it = m_groupParts.begin(); it != m_groupParts.end(); ++it) {
        QWidget *box = m_groupBoxes.value(it.key());
        if (!narrowed) {
            // Back to the user's expanded/collapsed state.
            box->setVisible(true);
            it->body->setVisible(it->header->isChecked());
            it->header->setArrowType(it->header->isChecked() ? Qt::DownArrow : Qt::RightArrow);
        } else {
            const bool has = groupsWithMatches.contains(it.key());
            box->setVisible(has);
            it->body->setVisible(has);
            it->header->setArrowType(has ? Qt::DownArrow : Qt::RightArrow);
        }
    }
    m_noMatch->setText(m_changedOnly->isChecked() && text.isEmpty() ? tr("No settings differ from their defaults.")
                                                                     : tr("No settings match."));
    m_noMatch->setVisible(narrowed && shown == 0);
}

QList<const SettingDef *> SettingsPanel::changedDefs() const
{
    QList<const SettingDef *> out;
    for (const SettingDef &d : m_model->defs())
        if (!d.hidden && !m_model->isDefault(d.key))
            out << &d;
    return out;
}

int SettingsPanel::changedCount() const
{
    return int(changedDefs().size());
}

void SettingsPanel::updateChanged()
{
    const int n = changedCount();
    m_badge->setText(n == 0 ? tr("No changes") : tr("%n changed", nullptr, n));
    // Normal text colour when there is something to look at.
    m_badge->setForegroundRole(n == 0 ? QPalette::PlaceholderText : QPalette::WindowText);
}

QString SettingsPanel::changedSettingsText() const
{
    QStringList lines;
    for (const SettingDef *d : changedDefs()) {
        QString label = d->label;
        if (!d->unit.isEmpty())
            label += QStringLiteral(" (%1)").arg(d->unit);
        QJsonValue v = m_model->value(d->key);
        QString text = formatValue(v);
        if (d->type == QLatin1String("enum")) {
            const int i = d->choices.indexOf(v.toVariant().toString());
            if (i >= 0 && d->choiceLabels.value(i) != d->choices[i] && !d->choiceLabels.value(i).isEmpty())
                text = d->choiceLabels[i];
        }
        lines << QStringLiteral("%1 / %2: %3").arg(SettingsModel::groupLabel(d->group), label, text);
    }
    return lines.join(QLatin1Char('\n'));
}

void SettingsPanel::setCommandContext(const QString &profile, const QString &inputFormat, double rfMHz, const QString &inputPath)
{
    m_cmdProfile = profile;
    m_cmdFormat = inputFormat;
    m_cmdRateMHz = rfMHz;
    m_cmdInput = inputPath;
}

QString SettingsPanel::commandLineText() const
{
    auto quote = [](const QString &s) {
        static const QRegularExpression safe(QStringLiteral("^[A-Za-z0-9_./:=,+@%-]+$"));
        if (safe.match(s).hasMatch())
            return s;
        QString q = s;
        q.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
        return QLatin1Char('\'') + q + QLatin1Char('\'');
    };
    QStringList args{QStringLiteral("tape-decode decode")};
    // Profile: a built-in name, or a file path. User profiles live in presets,
    // which the CLI does not read.
    QStringList comments;
    if (m_cmdProfile.isEmpty())
        args << QStringLiteral("--profile <profile>");
    else if (m_cmdProfile.startsWith(QLatin1String("user:"))) {
        args << QStringLiteral("--profile <base profile>");
        comments << tr("Tape profile: user profile “%1”, a base profile with changed settings; pass its base profile").arg(m_cmdProfile.mid(5));
    } else if (m_cmdProfile.contains(QLatin1Char('/')) || m_cmdProfile.contains(QLatin1Char('\\')))
        args << QStringLiteral("--profile-file ") + quote(m_cmdProfile);
    else
        args << QStringLiteral("--profile ") + quote(m_cmdProfile);
    const SettingDef *fmtDef = m_model->def(QStringLiteral("input_format"));
    const SettingDef *freqDef = m_model->def(QStringLiteral("frequency"));
    QString fmt = m_cmdFormat;
    if (fmt.isEmpty() && fmtDef && !m_model->isDefault(fmtDef->key))
        fmt = m_model->value(fmtDef->key).toString();
    args << QStringLiteral("--input-format ") + (fmt.isEmpty() ? QStringLiteral("<format>") : fmt);
    double mhz = m_cmdRateMHz;
    if (mhz <= 0 && freqDef && !m_model->isDefault(freqDef->key))
        mhz = m_model->value(freqDef->key).toDouble();
    args << QStringLiteral("--frequency ") + (mhz > 0 ? QString::number(mhz, 'g', 10) : QStringLiteral("<MHz>"));
    for (const SettingDef &d : m_model->defs()) {
        if (m_model->isDefault(d.key) || d.key == QLatin1String("input_format") || d.key == QLatin1String("frequency"))
            continue;
        const QJsonValue v = m_model->value(d.key);
        if (d.consumer == QLatin1String("source"))
            continue;
        if (d.consumer != QLatin1String("decoder")) {
            if (!d.hidden)
                comments << tr("%1 / %2 = %3: GUI setting, no tape-decode option")
                                .arg(SettingsModel::groupLabel(d.group), d.label, formatValue(v));
            continue;
        }
        if (d.key == QLatin1String("skip_chroma")) {
            comments << tr("Luma only (skip chroma): tape-decode skips chroma when --chroma-out is left out");
            continue;
        }
        QString flag = QStringLiteral("--") + QString(d.key).replace(QLatin1Char('_'), QLatin1Char('-'));
        if (v.isNull() || v.isUndefined())
            continue; // "auto" is the CLI default
        if (v.isBool()) {
            if (d.nullable)
                args << flag + (v.toBool() ? QStringLiteral("=true") : QStringLiteral("=false")); // require_equals
            else if (v.toBool())
                args << flag;
            else
                comments << tr("%1 / %2 = off: no way to switch this off on the command line").arg(SettingsModel::groupLabel(d.group), d.label);
            continue;
        }
        const QString val = v.isDouble() ? QString::number(v.toDouble(), 'g', 10) : v.toVariant().toString();
        args << (val.startsWith(QLatin1Char('-')) ? flag + QLatin1Char('=') + val : flag + QLatin1Char(' ') + quote(val));
    }
    args << QStringLiteral("--luma-out <luma.tbc> --chroma-out <chroma.tbc> --metadata-out <metadata.db>");
    args << (m_cmdInput.isEmpty() ? QStringLiteral("<input>") : quote(m_cmdInput));
    QString out = args.join(QStringLiteral(" \\\n  "));
    for (const QString &c : comments)
        out += QStringLiteral("\n# ") + c;
    return out;
}

QMenu *SettingsPanel::makeCopyMenu(QWidget *parent) const
{
    auto *menu = new QMenu(parent);
    auto *self = const_cast<SettingsPanel *>(this);
    QAction *text = menu->addAction(tr("Copy changed settings"), self,
                                    [self] { QApplication::clipboard()->setText(self->changedSettingsText()); });
    QAction *cmd = menu->addAction(tr("Copy as command line"), self,
                                   [self] { QApplication::clipboard()->setText(self->commandLineText()); });
    connect(menu, &QMenu::aboutToShow, menu, [self, text, cmd] {
        const bool any = self->changedCount() > 0;
        text->setEnabled(any);
        cmd->setEnabled(any);
    });
    return menu;
}

void SettingsPanel::setHasCapture(bool open)
{
    if (m_hasCapture == open)
        return;
    m_hasCapture = open;
    if (m_helpKey.isEmpty())
        showHelp(QString());
}

void SettingsPanel::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange && m_help)
        showHelp(m_helpKey);
}

void SettingsPanel::refreshReset(const QString &key)
{
    auto it = m_rows.find(key);
    const SettingDef *d = m_model->def(key);
    if (it == m_rows.end() || !it->reset || !d)
        return;
    const bool isDefault = m_model->isDefault(key);
    it->reset->setEnabled(!isDefault);
    if (isDefault) {
        it->reset->setToolTip(tr("At the default"));
    } else {
        const QJsonValue def = d->def.isNull() ? QJsonValue(tr("auto")) : d->def;
        it->reset->setToolTip(tr("Reset to the default (%1)").arg(formatValue(def)));
    }
}

void SettingsPanel::revealGroup(const QString &group)
{
    m_filter->clear();
    auto it = m_groupParts.find(group);
    if (it == m_groupParts.end())
        return;
    it->header->setChecked(true);
    if (auto *scroll = findChild<QScrollArea *>())
        scroll->ensureWidgetVisible(m_groupBoxes.value(group), 0, 0);
}

// What "auto" stands for: the profile's value in the disabled spin box (so
// unticking "auto" starts from it) or in the "auto (profile)" combo entry.
void SettingsPanel::refreshAutoDisplay(const QString &key)
{
    auto it = m_rows.find(key);
    const SettingDef *d = m_model->def(key);
    if (it == m_rows.end() || !d || !d->nullable)
        return;
    const QJsonValue v = m_model->value(key);
    const bool isAuto = v.isNull() || v.isUndefined();
    QJsonValue shown = m_model->profileDefault(key);
    if (key == QLatin1String("notch") && !shown.isDouble()) {
        const QJsonArray carriers = m_model->profileDefault(QStringLiteral("fm_audio_carriers_mhz")).toArray();
        if (!carriers.isEmpty())
            shown = carriers.first();
    } else if (key == QLatin1String("frequency")) {
        shown = 40.0;
    }
    const bool wasUpdating = m_updating;
    m_updating = true;
    if (auto *combo = qobject_cast<QComboBox *>(it->editor)) {
        const bool known = !shown.isNull() && !shown.isUndefined();
        // Short, so it fits; the help box explains "auto" = the tape profile's value.
        combo->setItemText(kAutoIndex, known ? tr("auto: %1").arg(formatValue(shown)) : tr("auto"));
        combo->setItemData(kAutoIndex, known ? tr("The tape profile's value: %1").arg(formatValue(shown)) : tr("The tape profile's value"),
                           Qt::ToolTipRole);
    } else if (auto *spin = qobject_cast<QAbstractSpinBox *>(it->editor->property("tdgui_spin").value<QObject *>())) {
        if (isAuto && shown.isDouble()) {
            if (auto *s = qobject_cast<QSpinBox *>(spin))
                s->setValue(int(std::lround(shown.toDouble())));
            else if (auto *ds = qobject_cast<QDoubleSpinBox *>(spin))
                ds->setValue(shown.toDouble());
        }
        if (auto *box = qobject_cast<QCheckBox *>(it->editor->property("tdgui_auto").value<QObject *>()))
            box->setToolTip(nullMeansOff(key)        ? tr("Not applied")
                                : shown.isDouble() ? tr("Use the tape profile's value (%1)").arg(formatValue(shown))
                                                   : tr("Use the tape profile's value"));
    }
    m_updating = wasUpdating;
}

void SettingsPanel::showHelp(const QString &key)
{
    m_helpKey = key;
    const SettingDef *d = key.isEmpty() ? nullptr : m_model->def(key);
    const QString dim = m_help->palette().color(QPalette::PlaceholderText).name();
    if (!d) {
        QString t = tr("Point at a setting to see what it does. <i>Italic</i> labels are changed from the default.");
        if (!m_hasCapture)
            t += QStringLiteral("<br>") + tr("No capture is open: settings apply to the next capture you open.");
        m_help->setText(QStringLiteral("<span style='color: %1'>%2</span>").arg(dim, t));
        return;
    }
    QString text = QStringLiteral("<b>%1</b> <span style='color: %4'>%2</span><br>%3")
                       .arg(d->label.toHtmlEscaped(), d->key, d->help.toHtmlEscaped(), dim);
    if (!m_model->isDefault(key)) {
        const QJsonValue def = d->def.isNull() ? QJsonValue(tr("auto")) : d->def;
        text += QStringLiteral("<br><i>%1</i>").arg(tr("Changed; default: %1 (use the reset button to restore it)").arg(formatValue(def).toHtmlEscaped()));
    }
    if (!m_model->isEnabled(key) && !m_model->disabledReason(key).isEmpty())
        text += QStringLiteral("<br><i>%1</i>").arg(tr("Unavailable: %1").arg(m_model->disabledReason(key).toHtmlEscaped()));
    m_help->setText(text);
}

bool SettingsPanel::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::Enter || event->type() == QEvent::FocusIn) {
        const QString key = watched->property("tdgui_key").toString();
        if (!key.isEmpty())
            showHelp(key);
    }
    return QWidget::eventFilter(watched, event);
}
