#include "app/sourcepanel.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QAbstractItemView>
#include <QFile>
#include <QMouseEvent>
#include <QPainter>
#include <QStyledItemDelegate>
#include <QMessageBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFocusEvent>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QSet>
#include <QSettings>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

#include "app/captureguess.h"
#include "app/profiles.h"
#include "settings/spinboxes.h"
#include "widgets/icons.h"

// A file field that shows the file name (elided in the middle when it does
// not fit) and the full path in its tooltip; while it has the focus it holds
// the full path for editing. Enter applies a typed path.
class PathField : public QLineEdit
{
public:
    explicit PathField(const QString &tip) : m_tip(tip)
    {
        setToolTip(tip);
        connect(this, &QLineEdit::textEdited, this, [this] { m_edited = true; });
    }
    void setPath(const QString &path)
    {
        m_path = path;
        m_edited = false;
        setToolTip(path.isEmpty() ? m_tip : QStringLiteral("%1\n\n%2").arg(QDir::toNativeSeparators(path), m_tip));
        showPath();
    }
    // The shown file, or the path typed into the field.
    QString path() const { return m_edited ? QDir::fromNativeSeparators(text().trimmed()) : m_path; }

protected:
    void focusInEvent(QFocusEvent *e) override
    {
        QLineEdit::focusInEvent(e);
        if (!m_edited) {
            setShown(QDir::toNativeSeparators(m_path));
            setCursorPosition(text().size());
        }
    }
    void focusOutEvent(QFocusEvent *e) override
    {
        QLineEdit::focusOutEvent(e);
        if (!m_edited || path() == m_path) {
            m_edited = false;
            showPath();
        }
    }
    void resizeEvent(QResizeEvent *e) override
    {
        QLineEdit::resizeEvent(e);
        if (!m_edited && !hasFocus())
            showPath();
    }

private:
    void showPath()
    {
        if (hasFocus()) {
            setShown(QDir::toNativeSeparators(m_path));
            return;
        }
        const QString name = QFileInfo(m_path).fileName();
        // The width left for text: the frame, margins and clear button take some.
        const int avail = std::max(20, width() - 12 - (isClearButtonEnabled() && !m_path.isEmpty() ? 20 : 0));
        setShown(fontMetrics().elidedText(name, Qt::ElideMiddle, avail));
        setCursorPosition(0);
    }
    void setShown(const QString &t)
    {
        QSignalBlocker b(this);
        setText(t);
    }
    QString m_path, m_tip;
    bool m_edited = false;
};

namespace {
const QString kChooseFile = QStringLiteral("\x01choose");
const QString kCurrentFile = QStringLiteral("\x01file");

// Keep the remove target inside the visible popup, even when the file name is wider.
constexpr int importedRole = Qt::UserRole + 1;
class FormatDelegate final : public QStyledItemDelegate
{
public:
    explicit FormatDelegate(QAbstractItemView *view) : QStyledItemDelegate(view), m_view(view)
    {
        view->viewport()->setMouseTracking(true);
        view->viewport()->installEventFilter(this);
    }

    static QRect crossRect(QRect row, int width)
    {
        row.setRight(qMin(row.right(), width - 1));
        row.setLeft(row.right() - row.height() + 1);
        return row;
    }

    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (watched != m_view->viewport())
            return QStyledItemDelegate::eventFilter(watched, event);
        QModelIndex next;
        if (event->type() == QEvent::MouseMove) {
            const auto pos = static_cast<QMouseEvent *>(event)->position().toPoint();
            const auto index = m_view->indexAt(pos);
            if (index.data(importedRole).toBool() &&
                crossRect(m_view->visualRect(index), m_view->viewport()->width()).contains(pos))
                next = index;
        } else if (event->type() != QEvent::Leave && event->type() != QEvent::Hide) {
            return false;
        }
        if (next != m_hovered) {
            m_hovered = next;
            if (next.isValid())
                m_view->viewport()->setCursor(Qt::PointingHandCursor);
            else
                m_view->viewport()->unsetCursor();
            m_view->viewport()->update();
        }
        return false;
    }

private:
    QAbstractItemView *m_view;
    QPersistentModelIndex m_hovered;

    void paint(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &idx) const override
    {
        if (idx.data(Qt::AccessibleDescriptionRole).toString() == QLatin1String("separator")) {
            p->save();
            p->setPen(opt.palette.mid().color());
            p->drawLine(opt.rect.left(), opt.rect.center().y(), opt.rect.right(), opt.rect.center().y());
            p->restore();
            return;
        }
        if (!idx.data(importedRole).toBool()) {
            QStyledItemDelegate::paint(p, opt, idx);
            return;
        }
        auto item = opt;
        const QRect cross = crossRect(item.rect, m_view->viewport()->width());
        initStyleOption(&item, idx);
        // Paint one native row, reserving space for the transparent remove target.
        auto *style = m_view->style();
        const int margin = style->pixelMetric(QStyle::PM_FocusFrameHMargin, &item, m_view) + 1;
        const int width = qMax(0, cross.left() - item.rect.left() - 2 * margin);
        item.text = item.fontMetrics.elidedText(item.text, item.textElideMode, width);
        style->drawControl(QStyle::CE_ItemViewItem, &item, p, m_view);
        p->save();
        if (idx == m_hovered) {
            p->setRenderHint(QPainter::Antialiasing);
            p->setPen(Qt::NoPen);
            p->setBrush(QColor(192, 45, 54));
            p->drawRoundedRect(cross.adjusted(1, 1, -1, -1), 3, 3);
            p->setPen(Qt::white);
        } else {
            // Windows can paint a pale selection even when HighlightedText is white.
            p->setPen(item.palette.base().color().lightness() >= 128 ? Qt::black : Qt::white);
        }
        p->drawText(cross, Qt::AlignCenter, QStringLiteral("×"));
        p->restore();
    }
};

QLabel *noteLabel()
{
    auto *l = new QLabel;
    l->setWordWrap(true);
    l->setForegroundRole(QPalette::PlaceholderText);
    l->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return l;
}
} // namespace

SourcePanel::SourcePanel(QWidget *parent) : QWidget(parent)
{
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(2);

    // --- Preset (filled by setPresetWidgets) ---
    m_presetRow = new QWidget;
    m_presetGrid = rowlayout::makeGrid(m_presetRow, true);
    m_presetRow->hide();
    outer->addWidget(m_presetRow);

    // --- Source ---
    m_sourceSection = rowlayout::makeSection(tr("Source"), QStringLiteral("sourcePanel/expanded/source"), true);
    outer->addWidget(m_sourceSection.box);
    QGridLayout *g = m_sourceSection.grid;
    m_path = new PathField(tr("The RF capture. Choose one with the folder button, File ▸ Open RF Capture, drag and drop or a "
                              "click in the empty picture: it opens at once with the format and rate guessed from its name. "
                              "Type a path and press Enter to open it."));
    m_path->setPlaceholderText(tr("No capture open"));
    auto *browse = rowlayout::accessoryButton();
    browse->setIcon(QApplication::style()->standardIcon(QStyle::SP_DirOpenIcon));
    browse->setToolTip(tr("Open an RF capture"));
    browse->setAccessibleName(tr("Open RF capture"));
    rowlayout::addRow(g, rowlayout::makeLabel(tr("File"), m_path), m_path, browse);
    connect(browse, &QToolButton::clicked, this, &SourcePanel::browseRequested);
    connect(m_path, &QLineEdit::returnPressed, this, [this] {
        if (!path().isEmpty())
            emit pathEntered(path());
    });

    const QString formatTip = tr("Sample format of the RF file. Guessed from the file name when it is chosen; changing it reopens "
                                 "the capture (in/out, markers and settings are kept).");
    m_format = new QComboBox;
    const QStringList formatTips{tr("Unsigned 8-bit samples"), tr("Signed 8-bit samples"), tr("Signed little-endian 16-bit samples"),
                                 tr("Unsigned little-endian 16-bit samples"), tr("Little-endian 32-bit float samples"),
                                 tr("FLAC (its own bit depth; the rate it states)")};
    int fi = 0;
    for (auto f : {td::InputFormat::U8, td::InputFormat::S8, td::InputFormat::S16LE, td::InputFormat::U16LE,
                   td::InputFormat::F32LE, td::InputFormat::Flac}) {
        m_format->addItem(f == td::InputFormat::Flac ? QStringLiteral("FLAC") : td::formatName(f), int(f));
        m_format->setItemData(m_format->count() - 1, formatTips.value(fi++), Qt::ToolTipRole);
    }
    m_format->setToolTip(formatTip);
    QLabel *formatLabel = rowlayout::makeLabel(tr("Sample format"), m_format);
    formatLabel->setToolTip(formatTip);
    rowlayout::addRow(g, formatLabel, m_format);

    const QString rateTip = tr("RF sample rate. A FLAC's own stated rate, else guessed from the file name, else the last one used; "
                               "changing it reopens the capture.");
    auto *rate = new TrimmedDoubleSpinBox;
    m_rate = rate;
    m_rate->setRange(1, 200);
    m_rate->setDecimals(4);
    m_rate->setSuffix(tr(" MHz"));
    m_rate->setKeyboardTracking(false); // typed values apply on Enter or leaving the field
    m_rate->setToolTip(rateTip);
    QLabel *rateLabel = rowlayout::makeLabel(tr("Sample rate"), m_rate);
    rateLabel->setToolTip(rateTip);
    rowlayout::addRow(g, rateLabel, m_rate);
    m_inputRow = {formatLabel, m_format, rateLabel, m_rate};

    m_summary = noteLabel();
    m_summary->setToolTip(tr("File size and the length it gives with the chosen format and rate: a wrong rate or format shows up as "
                             "an odd length."));
    g->addWidget(m_summary, g->rowCount(), 1, 1, 2);
    m_hintLabel = new QLabel;
    m_hintLabel->setWordWrap(true);
    m_hintLabel->setTextFormat(Qt::RichText);
    m_hintLabel->hide();
    g->addWidget(m_hintLabel, g->rowCount(), 1, 1, 2);

    // Recording format determines the available systems, then variants.
    m_tapeFormat = new QComboBox;
    m_tapeFormat->setItemDelegate(new FormatDelegate(m_tapeFormat->view()));
    m_tapeFormat->view()->viewport()->installEventFilter(this);
    m_system = new QComboBox;
    m_variant = new QComboBox;
    m_system->setObjectName(QStringLiteral("tapeSystem"));
    m_tapeFormat->setObjectName(QStringLiteral("tapeFormat"));
    m_variant->setObjectName(QStringLiteral("tapeVariant"));
    for (QComboBox *c : {m_tapeFormat, m_system, m_variant}) {
        c->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        c->setMinimumContentsLength(6);
        c->setMaxVisibleItems(30);
    }
    rowlayout::addRow(g, rowlayout::makeLabel(tr("Recording format"), m_tapeFormat), m_tapeFormat);
    rowlayout::addRow(g, rowlayout::makeLabel(tr("System"), m_system), m_system);
    rowlayout::addRow(g, rowlayout::makeLabel(tr("Variant"), m_variant), m_variant);
    m_override = new QCheckBox(tr("Override"));
    m_override->setObjectName(QStringLiteral("overrideSystem"));
    m_override->setToolTip(tr("Disable compatibility filtering to select the recording format, system and variant independently. "
                              "Experimental combinations may not decode correctly."));
    g->addWidget(m_override, g->rowCount(), 1, 1, 2);
    connect(m_override, &QCheckBox::toggled, this, [this](bool on) {
        if (!on && m_tape.contains('+'))
            chooseTape(m_tape.section('+', 0, 0));
        else
            fillTapeCombos();
    });
    connect(m_tapeFormat, qOverload<int>(&QComboBox::activated), this, &SourcePanel::formatActivated);
    for (QComboBox *combo : {m_system, m_variant})
        connect(combo, qOverload<int>(&QComboBox::activated), this, [this, combo](int index) {
            chooseTape(combo->itemData(index).toString());
        });
    m_tape = QStringLiteral("PAL_VHS");

    // --- Audio Tracks ---
    m_audioSection = rowlayout::makeSection(tr("Audio Tracks"), QString(), false);
    outer->addWidget(m_audioSection.box);
    QGridLayout *a = m_audioSection.grid;
    m_sidecar = new PathField(tr("Same-clock audio file (WAV/FLAC) recorded with the capture; guessed from MISRC-GUI names next to "
                                 "it. Enter applies a typed path; clearing the field removes the track."));
    m_sidecar->setPlaceholderText(tr("None"));
    m_sidecar->setClearButtonEnabled(true);
    m_sidecarButton = rowlayout::accessoryButton();
    m_sidecarButton->setIcon(QApplication::style()->standardIcon(QStyle::SP_DirOpenIcon));
    m_sidecarButton->setToolTip(tr("Choose a sidecar audio file"));
    m_sidecarButton->setAccessibleName(tr("Choose sidecar audio file"));
    rowlayout::addRow(a, rowlayout::makeLabel(tr("Sidecar audio"), m_sidecar), m_sidecar, m_sidecarButton);
    connect(m_sidecarButton, &QToolButton::clicked, this, &SourcePanel::browseSidecar);
    connect(m_sidecar, &QLineEdit::returnPressed, this, [this] {
        if (m_sidecar->path() != m_sidecarShown)
            emit sidecarChosen(m_sidecar->path());
    });
    connect(m_sidecar, &QLineEdit::textChanged, this, [this](const QString &t) {
        if (!m_updating && t.isEmpty() && !m_sidecarShown.isEmpty())
            emit sidecarChosen(QString()); // the clear button
    });

    m_hifi = new PathField(tr("Same-clock HiFi RF capture, decoded on the fly into an audio track; guessed from \"hifi\" in a name "
                              "next to the capture. Enter applies a typed path; clearing the field removes the track."));
    m_hifi->setPlaceholderText(tr("None"));
    m_hifi->setClearButtonEnabled(true);
    m_hifiButton = rowlayout::accessoryButton();
    m_hifiButton->setIcon(QApplication::style()->standardIcon(QStyle::SP_DirOpenIcon));
    m_hifiButton->setToolTip(tr("Choose a HiFi RF capture"));
    m_hifiButton->setAccessibleName(tr("Choose HiFi RF capture"));
    rowlayout::addRow(a, rowlayout::makeLabel(tr("HiFi RF"), m_hifi), m_hifi, m_hifiButton);
    connect(m_hifiButton, &QToolButton::clicked, this, &SourcePanel::browseHiFi);
    connect(m_hifi, &QLineEdit::returnPressed, this, [this] {
        if (m_hifi->path() != m_hifiShown)
            emit hifiChosen(m_hifi->path());
    });
    connect(m_hifi, &QLineEdit::textChanged, this, [this](const QString &t) {
        if (!m_updating && t.isEmpty() && !m_hifiShown.isEmpty())
            emit hifiChosen(QString());
    });
    m_hifiSummary = noteLabel();
    m_hifiSummary->hide();
    a->addWidget(m_hifiSummary, a->rowCount(), 1, 1, 2);

    auto *offset = new TrimmedDoubleSpinBox;
    m_offset = offset;
    m_offset->setRange(-2000, 2000);
    m_offset->setDecimals(1);
    m_offset->setSingleStep(1);
    m_offset->setSuffix(tr(" ms"));
    m_offsetLabel = rowlayout::makeLabel(tr("A/V offset"), m_offset);
    // Back to no offset; usable whenever the offset is (with an audio track).
    m_offsetReset = rowlayout::accessoryButton();
    m_offsetReset->setIcon(icons::revert());
    m_offsetReset->setToolTip(tr("Reset the A/V offset to its default (0 ms)"));
    m_offsetReset->setAccessibleName(tr("Reset A/V offset"));
    m_offsetReset->setEnabled(false);
    rowlayout::addRow(a, m_offsetLabel, m_offset, m_offsetReset);
    connect(m_offsetReset, &QToolButton::clicked, this, [this] { m_offset->setValue(0); });
    m_offset->installEventFilter(this); // the button follows its enabled state

    // The last-used format and rate, until a file name says otherwise.
    QSettings s;
    const int fmt = m_format->findData(s.value(QStringLiteral("open/format"), int(td::InputFormat::Flac)).toInt());
    m_format->setCurrentIndex(fmt >= 0 ? fmt : m_format->count() - 1);
    m_rate->setValue(s.value(QStringLiteral("open/rateMHz"), 40.0).toDouble());

    m_inputTimer.setSingleShot(true);
    m_inputTimer.setInterval(400);
    connect(&m_inputTimer, &QTimer::timeout, this, &SourcePanel::inputChanged);
    connect(m_format, &QComboBox::activated, this, [this] {
        updateSummary();
        m_inputTimer.stop();
        emit inputChanged();
    });
    connect(m_rate, &QDoubleSpinBox::valueChanged, this, [this] {
        if (m_updating)
            return;
        updateSummary();
        m_inputTimer.start(); // arrow steps: reopen once they pause
    });
    fillTapeCombos();
    updateSummary();
    setCaptureOpen(false);
}

void SourcePanel::setPresetWidgets(QComboBox *combo, QToolButton *menuButton)
{
    QLabel *label = rowlayout::makeLabel(tr("Preset"), combo);
    QFont f = label->font();
    f.setBold(true);
    label->setFont(f);
    label->setToolTip(combo->toolTip());
    rowlayout::addRow(m_presetGrid, label, combo, menuButton);
    m_presetRow->show();
}

void SourcePanel::setInput(const QString &path, td::InputFormat format, double rfHz)
{
    m_updating = true;
    m_inputTimer.stop();
    m_path->setPath(path);
    const int i = m_format->findData(int(format));
    if (i >= 0)
        m_format->setCurrentIndex(i);
    m_rate->setValue(rfHz / 1e6);
    m_updating = false;
    updateRowsVisible();
    updateSummary();
}

QString SourcePanel::path() const { return m_path->path(); }
td::InputFormat SourcePanel::format() const { return td::InputFormat(m_format->currentData().toInt()); }
double SourcePanel::rfHz() const { return m_rate->value() * 1e6; }

void SourcePanel::setHint(const QString &hint)
{
    m_hint = hint;
    updateSummary();
}

void SourcePanel::updateRowsVisible()
{
    // Format and rate belong to a file: with none, they would show arbitrary values.
    const bool file = !m_path->path().isEmpty();
    for (QWidget *w : std::as_const(m_inputRow))
        w->setVisible(file);
}

void SourcePanel::updateSummary()
{
    QStringList lines;
    if (path().isEmpty()) {
        lines << tr("Settings below apply to the next capture you open.");
    } else {
        const QString main = captureguess::fileSummary(path(), format(), rfHz());
        if (!main.isEmpty())
            lines << main;
    }
    m_summary->setText(lines.join(QLatin1Char('\n')));
    m_summary->setVisible(!lines.isEmpty());
    // A guess to check: amber with a warning sign, not the grey of the notes.
    if (m_hint.isEmpty()) {
        m_hintLabel->hide();
    } else {
        const bool dark = palette().color(QPalette::Window).lightness() < 128;
        m_hintLabel->setText(QStringLiteral("<span style='color:%1'>⚠ %2</span>")
                                 .arg(dark ? QStringLiteral("#f0b040") : QStringLiteral("#a86400"), m_hint.toHtmlEscaped()));
        m_hintLabel->show();
    }
}

void SourcePanel::setTapeProfile(const QString &key)
{
    if (key.isEmpty())
        return;
    if (profiles::isProfileFile(key) || key.contains('+')) {
        QSignalBlocker block(m_override);
        m_override->setChecked(!profiles::isProfileFile(key) && key.contains('+'));
    }
    m_tape = key;
    fillTapeCombos();
}

void SourcePanel::fillTapeCombos()
{
    const QStringList ids = td::profileNames();
    const bool file = profiles::isProfileFile(m_tape);
    const QString base = file ? m_tape : m_tape.section('+', 0, 0);
    const profiles::TapeInfo info = profiles::describe(base);
    QSignalBlocker b1(m_tapeFormat), b2(m_system), b3(m_variant);
    m_tapeFormat->clear();
    m_system->clear();
    m_variant->clear();
    m_system->setEnabled(false);
    m_variant->setEnabled(false);
    m_tapeFormat->setToolTip(file ? QDir::toNativeSeparators(m_tape) : tr("Tape profile: %1").arg(m_tape));
    m_system->setToolTip(tr("Television systems supported by the selected recording format."));
    m_variant->setToolTip(tr("Recording speed or format variant."));

    // Store a valid target profile on each option. Prefer the current system
    // across formats and the current variant across systems.
    const auto list = profiles::orderedProfiles(ids);
    m_override->setEnabled(!file && ids.contains(base));
    const bool unlocked = !file && m_override->isChecked();
    const bool mono = unlocked && m_tape.endsWith(QLatin1String("+MONO"));
    const QString sources = mono ? m_tape.chopped(5) : m_tape;
    const QString selected = unlocked && sources.contains('+')
        ? profiles::describe(sources.section('+', 1, 1)).system : info.system;
    if (unlocked) {
        const auto suffix = mono ? QStringLiteral("+MONO") : QString();
        const auto variant = sources.count('+') == 2 ? profiles::describe(sources.section('+', 2)).variant : info.variant;
        for (const auto &t : list) {
            if (m_tapeFormat->findText(t.family) < 0)
                m_tapeFormat->addItem(t.family, profiles::combination(list, t.family, selected, variant) + suffix);
            if (m_system->findText(t.system) < 0)
                m_system->addItem(t.system, profiles::combination(list, info.family, t.system, variant));
            if (m_variant->findText(t.variant) < 0)
                m_variant->addItem(t.variant, profiles::combination(list, info.family, selected, t.variant) + suffix);
        }
        appendProfileFiles();
        m_tapeFormat->setCurrentText(info.family);
        m_system->addItem(tr("Monochrome"), sources + QStringLiteral("+MONO"));
        if (mono)
            m_system->setCurrentIndex(m_system->count() - 1);
        else
            m_system->setCurrentText(selected);
        m_variant->setCurrentText(variant);
        m_system->setEnabled(true);
        m_variant->setEnabled(true);
        for (auto *combo : {m_tapeFormat, m_system, m_variant}) {
            combo->setToolTip(tr("Profile sources (RF + system + optional variant): %1").arg(m_tape));
            for (int i = 0; i < combo->count(); ++i)
                combo->setItemData(i, combo->itemData(i), Qt::ToolTipRole);
        }
        const auto tip = tr("Disable colour decoding and keep %1 timing.").arg(selected);
        m_system->setItemData(m_system->count() - 1, tip, Qt::ToolTipRole);
        if (mono)
            m_system->setToolTip(tip);
        return;
    }
    QSet<QString> preferred;
    for (const auto &t : list) {
        if (m_tapeFormat->findText(t.family) < 0)
            m_tapeFormat->addItem(t.family, t.id);
        if (!file && t.system == selected && !preferred.contains(t.family)) {
            m_tapeFormat->setItemData(m_tapeFormat->findText(t.family), t.id);
            preferred.insert(t.family);
        }
        if (file || t.family != info.family)
            continue;
        const int system = m_system->findText(t.system);
        if (system < 0)
            m_system->addItem(t.system, t.id);
        else if (t.variant == info.variant)
            m_system->setItemData(system, t.id);
        if (t.system == info.system) {
            m_variant->addItem(t.variant, t.id);
            m_variant->setItemData(m_variant->count() - 1, t.id, Qt::ToolTipRole);
        }
    }
    appendProfileFiles();
    if (file)
        return;

    const int variant = m_variant->findData(base);
    if (variant < 0) {
        m_tapeFormat->setPlaceholderText(tr("%1 (unavailable)").arg(m_tape));
        m_tapeFormat->setCurrentIndex(-1);
        m_system->clear();
        m_variant->clear();
        return;
    }
    m_tapeFormat->setCurrentText(info.family);
    m_tapeFormat->setItemData(m_tapeFormat->currentIndex(), base);
    m_system->setCurrentText(selected);
    m_system->setEnabled(m_system->count() > 1);
    m_variant->setCurrentIndex(variant);
    m_variant->setEnabled(m_variant->count() > 1);
}

void SourcePanel::appendProfileFiles()
{
    const QDir dir(profiles::rfProfileDir());
    const int firstFile = m_tapeFormat->count();
    m_tapeFormat->insertSeparator(firstFile);
    const auto files = dir.entryInfoList({"*.json"}, QDir::Files | QDir::Readable, QDir::Name | QDir::IgnoreCase);
    for (const auto &f : files) {
        const auto path = f.absoluteFilePath();
        if (QFileInfo::exists(path + ".removed"))
            continue;
        const int row = m_tapeFormat->count();
        m_tapeFormat->addItem(f.completeBaseName(), path);
        m_tapeFormat->setItemData(row, true, importedRole);
        m_tapeFormat->setItemData(row, f.fileName(), Qt::ToolTipRole);
    }
    if (profiles::isProfileFile(m_tape)) {
        int row = m_tapeFormat->findData(m_tape);
        if (row < 0) {
            row = m_tapeFormat->count();
            m_tapeFormat->addItem(tr("File: %1").arg(QFileInfo(m_tape).fileName()), kCurrentFile);
        }
        m_tapeFormat->setCurrentIndex(row);
    }

    if (m_tapeFormat->count() > firstFile + 1)
        m_tapeFormat->insertSeparator(m_tapeFormat->count());
    m_tapeFormat->addItem(tr("Import profile…"), kChooseFile);
}

void SourcePanel::formatActivated(int index)
{
    const QString data = m_tapeFormat->itemData(index).toString();
    if (profiles::isProfileFile(data)) {
        emit importedRfChosen(data);
        return;
    }
    if (data == kCurrentFile)
        return;
    if (data == kChooseFile) {
        QSettings s;
        const QString dir = s.value(QStringLiteral("profile/fileDir"), QDir::homePath()).toString();
        const QString f = QFileDialog::getOpenFileName(this, tr("Import profile"), dir, tr("JSON files (*.json)"));
        if (f.isEmpty()) {
            fillTapeCombos(); // back to the current one
            return;
        }
        s.setValue(QStringLiteral("profile/fileDir"), QFileInfo(f).absolutePath());
        importProfile(f);
        return;
    }
    chooseTape(data);
}

void SourcePanel::importProfile(const QString &file)
{
    QString error;
    const auto path = profiles::importRfProfile(file, &error);
    if (path.isEmpty()) {
        fillTapeCombos();
        QMessageBox::warning(this, tr("Import profile"), error);
        return;
    }
    emit importedRfChosen(path);
}

void SourcePanel::chooseTape(const QString &id)
{
    if (id.isEmpty())
        return;
    if (id != m_tape)
        emit tapeProfileChosen(id);
}

void SourcePanel::setSidecarPath(const QString &path)
{
    m_updating = true;
    m_sidecarShown = path;
    m_sidecar->setPath(path);
    m_updating = false;
    updateAudioSection();
}

void SourcePanel::setHiFiPath(const QString &path)
{
    m_updating = true;
    m_hifiShown = path;
    m_hifi->setPath(path);
    m_updating = false;
    const QString s = captureguess::hifiSummary(path);
    m_hifiSummary->setText(s);
    m_hifiSummary->setVisible(!s.isEmpty());
    updateAudioSection();
}

void SourcePanel::updateAudioSection()
{
    // Collapsed while there is no track; opens when one is added.
    const bool tracks = !m_sidecarShown.isEmpty() || !m_hifiShown.isEmpty();
    m_audioSection.header->setText(tracks ? tr("Audio Tracks") : tr("Audio Tracks — None"));
    if (tracks != m_hadTracks)
        rowlayout::setExpanded(m_audioSection, tracks);
    m_hadTracks = tracks;
}

void SourcePanel::setCaptureOpen(bool open)
{
    // Audio tracks belong to an open capture.
    m_captureOpen = open;
    m_audioSection.box->setVisible(open);
    for (QWidget *w : {static_cast<QWidget *>(m_sidecar), static_cast<QWidget *>(m_hifi), static_cast<QWidget *>(m_sidecarButton),
                       static_cast<QWidget *>(m_hifiButton)})
        w->setEnabled(open);
    updateRowsVisible();
    updateSummary();
}

bool SourcePanel::eventFilter(QObject *watched, QEvent *event)
{
    if ((event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonRelease)
        && watched == m_tapeFormat->view()->viewport()) {
        auto *mouse = static_cast<QMouseEvent *>(event);
        auto *view = m_tapeFormat->view();
        const auto pos = mouse->position().toPoint();
        const auto index = view->indexAt(pos);
        const auto rect = FormatDelegate::crossRect(view->visualRect(index), view->viewport()->width());
        const bool cross = index.data(importedRole).toBool() && rect.contains(pos);
        if (mouse->button() == Qt::LeftButton && event->type() == QEvent::MouseButtonPress) {
            m_removePath = cross ? index.data(Qt::UserRole).toString() : QString();
            if (cross)
                return true;
        } else if (mouse->button() == Qt::LeftButton && (!m_removePath.isEmpty() || cross)) {
            const QString path = m_removePath;
            m_removePath.clear();
            if (cross && !path.isEmpty() && path == index.data(Qt::UserRole).toString()) {
                m_tapeFormat->hidePopup();
                // Projects, presets and queued jobs keep the original path.
                QFile marker(path + ".removed");
                if (!marker.open(QIODevice::WriteOnly | QIODevice::NewOnly))
                    QMessageBox::warning(this, tr("Remove profile"), marker.errorString());
                else if (m_tape == path)
                    chooseTape(QStringLiteral("PAL_VHS"));
                else
                    fillTapeCombos();
            }
            return true;
        }
    }
    if (watched == m_offset && event->type() == QEvent::EnabledChange)
        m_offsetReset->setEnabled(m_offset->isEnabled());
    return QWidget::eventFilter(watched, event);
}

void SourcePanel::reveal()
{
    rowlayout::setExpanded(m_sourceSection, true);
    if (m_format->isVisible())
        m_format->setFocus();
    else
        m_path->setFocus();
}

void SourcePanel::rememberInput() const
{
    QSettings s;
    s.setValue(QStringLiteral("open/format"), int(format()));
    s.setValue(QStringLiteral("open/rateMHz"), m_rate->value());
}

void SourcePanel::browseSidecar()
{
    QSettings s;
    const QString dir = s.value(QStringLiteral("audio/dir"), QFileInfo(path()).absolutePath()).toString();
    const QString f = QFileDialog::getOpenFileName(this, tr("Add Sidecar Audio"), dir, tr("Audio (*.wav *.flac *.w64 *.aiff *.rf64);;All files (*)"));
    if (f.isEmpty())
        return;
    s.setValue(QStringLiteral("audio/dir"), QFileInfo(f).absolutePath());
    emit sidecarChosen(f);
}

void SourcePanel::browseHiFi()
{
    const QString f = QFileDialog::getOpenFileName(this, tr("Add HiFi RF Capture"), QFileInfo(path()).absolutePath(),
                                                   tr("RF captures (*.flac *.u8 *.s8 *.s16 *.u16 *.f32 *.raw *.bin);;All files (*)"));
    if (!f.isEmpty())
        emit hifiChosen(f);
}
