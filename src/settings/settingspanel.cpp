#include "settings/settingspanel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QScrollArea>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>

#include <cmath>

namespace {
constexpr int kAutoIndex = 0; // nullable combos: "auto" first
}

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
    auto *inner = new QWidget;
    m_groupsLayout = new QVBoxLayout(inner);
    m_groupsLayout->setContentsMargins(6, 0, 6, 6);
    m_groupsLayout->setSpacing(4);
    scroll->setWidget(inner);
    outer->addWidget(scroll, 1);
    connect(m_filter, &QLineEdit::textChanged, this, &SettingsPanel::applyFilter);
    connect(m_model, &SettingsModel::valueChanged, this, [this](const QString &key) {
        if (!m_updating)
            refreshValue(key);
    });
    connect(m_model, &SettingsModel::stateChanged, this, &SettingsPanel::refreshState);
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
        header->setChecked(group != QLatin1String("export") && group != QLatin1String("audio"));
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
        body->setVisible(header->isChecked());
        connect(header, &QToolButton::toggled, body, [header, body](bool on) {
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
            const QString tip = QStringLiteral("<b>%1</b> <code>%2</code><br>%3").arg(d.label, d.key, d.help.toHtmlEscaped());
            label->setToolTip(tip);
            editor->setToolTip(tip);
            form->addRow(label, editor);
            m_rows.insert(d.key, Row{label, editor, body});
            refreshValue(d.key);
        }
        m_groupsLayout->addWidget(box);
        m_groupBoxes.insert(group, box);
    }
    m_groupsLayout->addStretch(1);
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
        QStringList choices = d.choices, labels = d.choiceLabels;
        if (d.type == QLatin1String("bool")) {
            choices = {QStringLiteral("true"), QStringLiteral("false")};
            labels = {tr("on"), tr("off")};
        }
        if (d.nullable)
            combo->addItem(tr("auto (profile)"), QString());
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
            autoBox = new QCheckBox(tr("auto"));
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
        h->addWidget(spin, 1);
        auto commit = [this, key, spin, autoBox, isInt] {
            if (m_updating)
                return;
            m_updating = true;
            if (autoBox && autoBox->isChecked())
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
            connect(autoBox, &QCheckBox::toggled, spin, [spin](bool on) { spin->setEnabled(!on); });
            connect(autoBox, &QCheckBox::toggled, this, commit);
        }
        w->setProperty("tdgui_spin", QVariant::fromValue<QObject *>(spin));
        w->setProperty("tdgui_auto", QVariant::fromValue<QObject *>(autoBox));
        return w;
    }
    auto *le = new QLineEdit;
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
            autoBox->setChecked(isAuto);
            spin->setEnabled(!isAuto);
        }
        if (!isAuto) {
            if (auto *s = qobject_cast<QSpinBox *>(spin))
                s->setValue(v.toInt());
            else if (auto *ds = qobject_cast<QDoubleSpinBox *>(spin))
                ds->setValue(v.toDouble());
        }
    }
    // Italic label when changed from the default.
    QFont f = it->label->font();
    f.setItalic(!m_model->isDefault(key));
    it->label->setFont(f);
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
        if (!enabled && !reason.isEmpty())
            it->label->setStatusTip(reason);
    }
    applyFilter(m_filter->text());
}

void SettingsPanel::applyFilter(const QString &text)
{
    for (auto it = m_rows.begin(); it != m_rows.end(); ++it) {
        const SettingDef *d = m_model->def(it.key());
        const bool match = text.isEmpty() || d->label.contains(text, Qt::CaseInsensitive)
            || d->key.contains(text, Qt::CaseInsensitive) || d->help.contains(text, Qt::CaseInsensitive);
        const bool visible = match && m_model->isVisible(it.key());
        it->editor->setVisible(visible);
        it->label->setVisible(visible);
        if (!text.isEmpty() && match)
            it->container->setVisible(true);
    }
}
