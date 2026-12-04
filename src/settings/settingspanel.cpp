#include "settings/settingspanel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QScrollArea>
#include <QSettings>
#include <QStandardItemModel>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>

#include <QEvent>
#include <QSet>
#include <QJsonArray>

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
    fl->addWidget(m_filter);
    outer->addLayout(fl);
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    // Rows wrap (label above the field) instead of widening the dock.
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *inner = new QWidget;
    m_groupsLayout = new QVBoxLayout(inner);
    m_groupsLayout->setContentsMargins(6, 0, 6, 6);
    m_groupsLayout->setSpacing(4);
    scroll->setWidget(inner);
    outer->addWidget(scroll, 1);
    m_help = new QLabel;
    m_help->setWordWrap(true);
    m_help->setTextFormat(Qt::RichText);
    m_help->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    m_help->setMargin(6);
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
            label->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(label, &QWidget::customContextMenuRequested, this, [this, label, key = d.key](const QPoint &pos) {
                showResetMenu(key, label->mapToGlobal(pos));
            });
            for (QWidget *w : QList<QWidget *>{label, editor}) {
                w->setProperty("tdgui_key", d.key);
                w->installEventFilter(this);
                for (QWidget *c : w->findChildren<QWidget *>()) {
                    c->setProperty("tdgui_key", d.key);
                    c->installEventFilter(this);
                }
            }
            form->addRow(label, editor);
            m_rows.insert(d.key, Row{label, editor, body, group});
            refreshValue(d.key);
        }
        m_groupsLayout->addWidget(box);
        m_groupBoxes.insert(group, box);
        m_groupParts.insert(group, {header, body});
    }
    m_noMatch = new QLabel(tr("No settings match."));
    m_noMatch->setStyleSheet(QStringLiteral("color: gray; padding: 8px"));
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
        it->editor->setVisible(visible);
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
    QSet<QString> groupsWithMatches;
    int shown = 0;
    for (auto it = m_rows.begin(); it != m_rows.end(); ++it) {
        const bool visible = matches(it.key(), *it, useHelp) && m_model->isVisible(it.key());
        it->editor->setVisible(visible);
        it->label->setVisible(visible);
        if (visible) {
            groupsWithMatches.insert(it->group);
            ++shown;
        }
    }
    for (auto it = m_groupParts.begin(); it != m_groupParts.end(); ++it) {
        QWidget *box = m_groupBoxes.value(it.key());
        if (text.isEmpty()) {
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
    m_noMatch->setVisible(!text.isEmpty() && shown == 0);
}

void SettingsPanel::showResetMenu(const QString &key, const QPoint &globalPos)
{
    const SettingDef *d = m_model->def(key);
    if (!d)
        return;
    QMenu menu(this);
    const QJsonValue def = d->def.isNull() ? QJsonValue(tr("auto")) : d->def;
    QAction *reset = menu.addAction(tr("Reset “%1” to default (%2)").arg(d->label, formatValue(def)), this,
                                    [this, key] { m_model->reset(key); });
    reset->setEnabled(!m_model->isDefault(key));
    QString group;
    for (auto it = m_rows.begin(); it != m_rows.end(); ++it)
        if (it.key() == key)
            group = it->group;
    menu.addAction(tr("Reset all in “%1”").arg(SettingsModel::groupLabel(group)), this, [this, group] {
        for (auto it = m_rows.begin(); it != m_rows.end(); ++it)
            if (it->group == group)
                m_model->reset(it.key());
    });
    menu.exec(globalPos);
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
    if (!d) {
        m_help->setText(tr("<span style='color: gray'>Point at a setting to see what it does. "
                           "<i>Italic</i> labels are changed from the default.</span>"));
        return;
    }
    QString text = QStringLiteral("<b>%1</b> <span style='color: gray'>%2</span><br>%3")
                       .arg(d->label.toHtmlEscaped(), d->key, d->help.toHtmlEscaped());
    if (!m_model->isDefault(key)) {
        const QJsonValue def = d->def.isNull() ? QJsonValue(tr("auto")) : d->def;
        text += QStringLiteral("<br><i>%1</i>").arg(tr("Changed; default: %1 (right-click the label to reset)").arg(formatValue(def).toHtmlEscaped()));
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
