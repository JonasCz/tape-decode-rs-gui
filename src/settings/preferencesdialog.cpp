#include "settings/preferencesdialog.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStyle>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include <utility>

#include "settings/settingsmodel.h"
#include "settings/spinboxes.h"

namespace {
// What 0 means, where it is special.
QString zeroText(const QString &key)
{
    if (key == QLatin1String("preview_threads"))
        return QObject::tr("Auto (cores − 1)");
    if (key == QLatin1String("export_decode_threads"))
        return QObject::tr("None (serial decode)");
    if (key == QLatin1String("export_ffmpeg_threads"))
        return QObject::tr("Auto (ffmpeg's default)");
    if (key == QLatin1String("playback_buffer_seconds"))
        return QObject::tr("None (start at once)");
    if (key == QLatin1String("preview_converge_fields"))
        return QObject::tr("Off");
    if (key == QLatin1String("export_min_free_gb"))
        return QObject::tr("Never pause");
    return QString();
}

QString suffixFor(const QString &unit)
{
    if (unit.isEmpty())
        return QString();
    return unit == QStringLiteral("%") ? unit : QLatin1Char(' ') + unit;
}
} // namespace

PreferencesDialog::PreferencesDialog(SettingsModel *model, QWidget *parent) : QDialog(parent), m_model(model)
{
    setWindowTitle(tr("Preferences"));
    auto *outer = new QVBoxLayout(this);
    // One tab per section; the help text and the buttons below are shared.
    auto *tabs = new QTabWidget;
    tabs->setObjectName(QStringLiteral("preferencesTabs"));
    outer->addWidget(tabs, 1);
    auto addPage = [tabs](const QString &name, const QString &title) {
        auto *page = new QWidget;
        page->setObjectName(QStringLiteral("preferencesPage_") + name);
        auto *form = new QFormLayout(page);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setRowWrapPolicy(QFormLayout::DontWrapRows);
        tabs->addTab(page, title);
        return form;
    };
    const struct
    {
        QString name;
        QString title;
        QStringList keys;
    } sections[] = {
        {QStringLiteral("preview"), tr("Preview && Playback"),
         {QStringLiteral("preview_threads"), QStringLiteral("playback_buffer_seconds"), QStringLiteral("preview_converge_fields"),
          QStringLiteral("preview_sequential_read")}},
        {QStringLiteral("cache"), tr("Frame Cache"),
         {QStringLiteral("frame_cache_mode"), QStringLiteral("frame_cache_ram_mb"), QStringLiteral("frame_cache_disk_mb"),
          QStringLiteral("frame_cache_dir")}},
        {QStringLiteral("project"), tr("Project"), {QStringLiteral("autosave_project")}},
        {QStringLiteral("export"), tr("Export"),
         {QStringLiteral("export_ffmpeg_path"), QStringLiteral("export_decode_threads"), QStringLiteral("export_mt_distance"),
          QStringLiteral("export_chroma_threads"), QStringLiteral("export_ffmpeg_threads"), QStringLiteral("export_min_free_gb")}},
        {QStringLiteral("general"), tr("General"), {QStringLiteral("check_for_updates")}},
    };
    QStringList shown;
    for (const auto &sec : sections) {
        QFormLayout *form = addPage(sec.name, sec.title);
        for (const QString &key : sec.keys) {
            const SettingDef *d = m_model->def(key);
            if (!d || !d->machine)
                continue;
            QWidget *editor = makeEditor(key);
            auto *label = new QLabel(d->label);
            label->setBuddy(editor->focusProxy() ? editor->focusProxy() : editor);
            for (QWidget *w : QList<QWidget *>{label, editor}) {
                w->setProperty("tdgui_key", key);
                w->installEventFilter(this);
                for (QWidget *c : w->findChildren<QWidget *>()) {
                    c->setProperty("tdgui_key", key);
                    c->installEventFilter(this);
                }
            }
            form->addRow(label, editor);
            shown << key;
        }
    }
    // Machine-level settings the sections above do not name (new schema entries).
    QFormLayout *other = nullptr;
    for (const SettingDef &d : m_model->defs()) {
        if (!d.machine || shown.contains(d.key))
            continue;
        if (!other)
            other = addPage(QStringLiteral("other"), tr("Other"));
        QWidget *editor = makeEditor(d.key);
        editor->setProperty("tdgui_key", d.key);
        editor->installEventFilter(this);
        other->addRow(d.label, editor);
    }

    m_help = new QLabel;
    m_help->setWordWrap(true);
    m_help->setTextFormat(Qt::RichText);
    m_help->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    m_help->setMinimumHeight(m_help->fontMetrics().lineSpacing() * 10 + 12); // the longest help texts
    m_help->setFrameShape(QFrame::StyledPanel);
    m_help->setMargin(6);
    outer->addWidget(m_help);
    showHelp(QString());

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close | QDialogButtonBox::RestoreDefaults);
    buttons->button(QDialogButtonBox::RestoreDefaults)->setToolTip(tr("Set every preference back to its default"));
    connect(buttons->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, this, [this] { m_model->resetMachine(); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    outer->addWidget(buttons);

    connect(m_model, &SettingsModel::valueChanged, this, [this](const QString &key) {
        if (!m_updating && m_editors.contains(key))
            refresh(key);
    });
    for (auto it = m_editors.begin(); it != m_editors.end(); ++it)
        refresh(it.key());
    // Wide enough for the labels, the editors and a readable help text; as
    // tall as the longest tab needs (plus the help and the buttons).
    setMinimumWidth(520);
    resize(std::max(sizeHint().width(), 600), sizeHint().height());
}

QWidget *PreferencesDialog::makeEditor(const QString &key)
{
    const SettingDef *d = m_model->def(key);
    QWidget *editor = nullptr;
    auto set = [this, key](const QJsonValue &v) {
        if (m_updating)
            return;
        m_updating = true;
        m_model->setValue(key, v);
        m_updating = false;
        showHelp(key);
    };
    if (d->type == QLatin1String("int")) {
        auto *s = new QSpinBox;
        s->setRange(d->hasRange ? int(d->min) : 0, d->hasRange ? int(d->max) : 1000000);
        if (d->step > 0)
            s->setSingleStep(int(d->step));
        s->setSuffix(suffixFor(d->unit));
        s->setSpecialValueText(zeroText(key));
        s->setKeyboardTracking(false);
        connect(s, qOverload<int>(&QSpinBox::valueChanged), this, [set](int v) { set(v); });
        editor = s;
    } else if (d->type == QLatin1String("float")) {
        auto *s = new TrimmedDoubleSpinBox;
        s->setDecimals(TrimmedDoubleSpinBox::decimalsFor(d->step > 0 ? d->step : 0.01, 1));
        s->setRange(d->hasRange ? d->min : 0, d->hasRange ? d->max : 1e9);
        s->setSingleStep(d->step > 0 ? d->step : 0.1);
        s->setSuffix(suffixFor(d->unit));
        s->setSpecialValueText(zeroText(key));
        s->setKeyboardTracking(false);
        connect(s, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [set](double v) { set(v); });
        editor = s;
    } else if (d->type == QLatin1String("bool")) {
        auto *c = new QCheckBox;
        connect(c, &QCheckBox::toggled, this, [set](bool v) { set(v); });
        editor = c;
    } else if (d->type == QLatin1String("enum")) {
        auto *c = new QComboBox;
        for (int i = 0; i < d->choices.size(); ++i)
            c->addItem(d->choiceLabels.value(i, d->choices.at(i)), d->choices.at(i));
        connect(c, qOverload<int>(&QComboBox::activated), this, [set, c](int i) { set(c->itemData(i).toString()); });
        editor = c;
    } else {
        // A path (the ffmpeg executable): typed or chosen.
        auto *w = new QWidget;
        auto *h = new QHBoxLayout(w);
        h->setContentsMargins(0, 0, 0, 0);
        auto *le = new QLineEdit;
        if (key == QLatin1String("export_ffmpeg_path"))
            le->setPlaceholderText(tr("Bundled ffmpeg, else the one on PATH"));
        else if (key == QLatin1String("frame_cache_dir"))
            le->setPlaceholderText(QDir::toNativeSeparators(QStandardPaths::writableLocation(QStandardPaths::TempLocation)));
        le->setClearButtonEnabled(true);
        h->addWidget(le, 1);
        connect(le, &QLineEdit::editingFinished, this, [set, le] { set(QDir::fromNativeSeparators(le->text().trimmed())); });
        const bool folder = key.endsWith(QLatin1String("_dir"));
        if (folder || key.endsWith(QLatin1String("_path"))) {
            auto *b = new QToolButton;
            b->setIcon(QApplication::style()->standardIcon(QStyle::SP_DirOpenIcon));
            b->setAutoRaise(true);
            b->setToolTip(folder ? tr("Choose the folder") : tr("Choose the file"));
            b->setAccessibleName(tr("Choose %1").arg(d->label));
            h->addWidget(b);
            connect(b, &QToolButton::clicked, this, [this, le, set, d, folder] {
                const QString f = folder ? QFileDialog::getExistingDirectory(this, d->label, le->text().isEmpty() ? le->placeholderText() : le->text())
                                         : QFileDialog::getOpenFileName(this, d->label, QFileInfo(le->text()).absolutePath());
                if (f.isEmpty())
                    return;
                le->setText(QDir::toNativeSeparators(f));
                set(f);
            });
        }
        w->setFocusProxy(le);
        w->setProperty("tdgui_line", QVariant::fromValue<QObject *>(le));
        editor = w;
    }
    editor->setAccessibleName(d->label);
    m_editors.insert(key, editor);
    return editor;
}

void PreferencesDialog::refresh(const QString &key)
{
    QWidget *e = m_editors.value(key);
    if (!e)
        return;
    const QJsonValue v = m_model->value(key);
    m_updating = true;
    if (auto *c = qobject_cast<QCheckBox *>(e))
        c->setChecked(v.toBool());
    else if (auto *s = qobject_cast<QSpinBox *>(e))
        s->setValue(v.toInt());
    else if (auto *ds = qobject_cast<QDoubleSpinBox *>(e))
        ds->setValue(v.toDouble());
    else if (auto *cb = qobject_cast<QComboBox *>(e))
        cb->setCurrentIndex(std::max(0, cb->findData(v.toString())));
    else if (auto *le = qobject_cast<QLineEdit *>(e->property("tdgui_line").value<QObject *>()))
        le->setText(QDir::toNativeSeparators(v.toString()));
    m_updating = false;
    if (key == QLatin1String("frame_cache_mode")) {
        // Only the active mode's limit (and folder) apply.
        const bool disk = v.toString() == QLatin1String("disk");
        for (const auto &[k, on] : {std::pair{QStringLiteral("frame_cache_ram_mb"), !disk},
                                    std::pair{QStringLiteral("frame_cache_disk_mb"), disk},
                                    std::pair{QStringLiteral("frame_cache_dir"), disk}}) {
            if (QWidget *w = m_editors.value(k))
                w->setEnabled(on);
            if (auto *form = qobject_cast<QFormLayout *>(m_editors.value(k) ? m_editors.value(k)->parentWidget()->layout() : nullptr))
                if (QWidget *label = form->labelForField(m_editors.value(k)))
                    label->setEnabled(on);
        }
    }
}

void PreferencesDialog::showHelp(const QString &key)
{
    const SettingDef *d = key.isEmpty() ? nullptr : m_model->def(key);
    const QString dim = m_help->palette().color(QPalette::PlaceholderText).name();
    if (!d) {
        m_help->setText(QStringLiteral("<span style='color: %1'>%2</span>")
                            .arg(dim, tr("Settings of this computer: they apply to every capture and project, and are not "
                                         "part of presets. Point at one to see what it does.")));
        return;
    }
    QString text = QStringLiteral("<b>%1</b><br>%2").arg(d->label.toHtmlEscaped(), d->help.toHtmlEscaped());
    if (!m_model->isDefault(key))
        text += QStringLiteral("<br><span style='color: %1'>%2</span>")
                    .arg(dim, tr("Default: %1.").arg(SettingsModel::valueText(*d, d->def).toHtmlEscaped()));
    m_help->setText(text);
}

bool PreferencesDialog::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::Enter || event->type() == QEvent::FocusIn) {
        const QString key = watched->property("tdgui_key").toString();
        if (!key.isEmpty())
            showHelp(key);
    }
    return QDialog::eventFilter(watched, event);
}
