#include "app/sourcepanel.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QSettings>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

#include "app/captureguess.h"

namespace {
QLabel *rowLabel(const QString &text, const QString &tip)
{
    auto *l = new QLabel(text);
    l->setToolTip(tip);
    return l;
}

// Long paths show their end (the file name) rather than the folders.
void showPath(QLineEdit *e, const QString &path)
{
    e->setText(QDir::toNativeSeparators(path));
    e->setCursorPosition(e->text().size());
    e->setToolTip(path.isEmpty() ? e->property("tdgui_tip").toString()
                                 : QStringLiteral("%1\n\n%2").arg(QDir::toNativeSeparators(path), e->property("tdgui_tip").toString()));
}

QString pathOf(const QLineEdit *e)
{
    return QDir::fromNativeSeparators(e->text().trimmed());
}
} // namespace

SourcePanel::SourcePanel(QWidget *parent) : QWidget(parent)
{
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(2);

    // --- Source ---
    outer->addWidget(addSection(QStringLiteral("source"), tr("Source"), &m_sourceGrid));
    QGridLayout *g = m_sourceGrid;
    QToolButton *browse = nullptr;
    m_path = addFileRow(g, 0, tr("File"),
                        tr("The RF capture. Choose one with the folder button, File ▸ Open, drag and drop or a click in the empty "
                           "picture: it opens at once with the format and rate guessed from its name. Type a path and press Enter to "
                           "open it."),
                        &browse);
    m_path->setPlaceholderText(tr("no capture open"));
    connect(browse, &QToolButton::clicked, this, &SourcePanel::browseRequested);
    connect(m_path, &QLineEdit::returnPressed, this, [this] {
        if (!pathOf(m_path).isEmpty())
            emit pathEntered(pathOf(m_path));
    });

    const QString formatTip = tr("Sample format of the RF file. Guessed from the file name when it is chosen; changing it reopens "
                                 "the capture (in/out, markers and settings are kept).");
    m_format = new QComboBox;
    for (auto f : {td::InputFormat::U8, td::InputFormat::S8, td::InputFormat::S16LE, td::InputFormat::U16LE,
                   td::InputFormat::F32LE, td::InputFormat::Flac})
        m_format->addItem(td::formatName(f), int(f));
    m_format->setToolTip(formatTip);
    g->addWidget(rowLabel(tr("Format"), formatTip), 1, 0);
    g->addWidget(m_format, 1, 1);

    const QString rateTip = tr("RF sample rate. A FLAC's own stated rate, else guessed from the file name, else the last one used; "
                               "changing it reopens the capture.");
    m_rate = new QDoubleSpinBox;
    m_rate->setRange(1, 200);
    m_rate->setDecimals(4);
    m_rate->setSuffix(tr(" MHz"));
    m_rate->setKeyboardTracking(false); // typed values apply on Enter or leaving the field
    m_rate->setToolTip(rateTip);
    g->addWidget(rowLabel(tr("Sample rate"), rateTip), 2, 0);
    g->addWidget(m_rate, 2, 1);

    m_summary = new QLabel;
    m_summary->setWordWrap(true);
    m_summary->setForegroundRole(QPalette::PlaceholderText);
    m_summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    QFont sf = m_summary->font();
    sf.setPointSizeF(sf.pointSizeF() * 0.92);
    m_summary->setFont(sf);
    m_summary->setToolTip(tr("File size and the length it gives with the chosen format and rate: a wrong rate or format shows up as "
                             "an odd duration."));
    g->addWidget(m_summary, 4, 1, 1, 2); // row 3: the tape profile (setProfileWidgets)

    // --- Audio ---
    QGridLayout *a = nullptr;
    outer->addWidget(addSection(QStringLiteral("audio"), tr("Audio"), &a));
    m_sidecar = addFileRow(a, 0, tr("Sidecar"),
                           tr("Same-clock audio file (WAV/FLAC) recorded with the capture; guessed from MISRC-GUI names next to "
                              "it. Enter applies a typed path; clearing the field removes the track."),
                           &m_sidecarButton);
    m_sidecar->setPlaceholderText(tr("none"));
    m_sidecar->setClearButtonEnabled(true);
    connect(m_sidecarButton, &QToolButton::clicked, this, &SourcePanel::browseSidecar);
    connect(m_sidecar, &QLineEdit::returnPressed, this, [this] {
        if (pathOf(m_sidecar) != m_sidecarShown)
            emit sidecarChosen(pathOf(m_sidecar));
    });
    connect(m_sidecar, &QLineEdit::textChanged, this, [this](const QString &t) {
        if (!m_updating && t.isEmpty() && !m_sidecarShown.isEmpty())
            emit sidecarChosen(QString()); // the clear button
    });

    m_hifi = addFileRow(a, 1, tr("HiFi RF"),
                        tr("Same-clock HiFi RF capture, decoded on the fly into an audio track; guessed from \"hifi\" in a name "
                           "next to the capture. Enter applies a typed path; clearing the field removes the track."),
                        &m_hifiButton);
    m_hifi->setPlaceholderText(tr("none"));
    m_hifi->setClearButtonEnabled(true);
    connect(m_hifiButton, &QToolButton::clicked, this, &SourcePanel::browseHiFi);
    connect(m_hifi, &QLineEdit::returnPressed, this, [this] {
        if (pathOf(m_hifi) != m_hifiShown)
            emit hifiChosen(pathOf(m_hifi));
    });
    connect(m_hifi, &QLineEdit::textChanged, this, [this](const QString &t) {
        if (!m_updating && t.isEmpty() && !m_hifiShown.isEmpty())
            emit hifiChosen(QString());
    });
    m_hifiSummary = new QLabel;
    m_hifiSummary->setWordWrap(true);
    m_hifiSummary->setForegroundRole(QPalette::PlaceholderText);
    m_hifiSummary->setFont(sf);
    m_hifiSummary->hide();
    a->addWidget(m_hifiSummary, 2, 1, 1, 2);

    m_offsetLabel = rowLabel(tr("A/V offset"), QString());
    m_offset = new QDoubleSpinBox;
    m_offset->setRange(-2000, 2000);
    m_offset->setDecimals(1);
    m_offset->setSingleStep(1);
    m_offset->setSuffix(tr(" ms"));
    a->addWidget(m_offsetLabel, 3, 0);
    a->addWidget(m_offset, 3, 1);

    // The same label column width in both sections.
    int labelW = 0;
    for (QLabel *l : findChildren<QLabel *>())
        if (l != m_summary && l != m_hifiSummary)
            labelW = std::max(labelW, l->sizeHint().width());
    m_sourceGrid->setColumnMinimumWidth(0, labelW);
    a->setColumnMinimumWidth(0, labelW);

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
    updateSummary();
    setCaptureOpen(false);
}

QWidget *SourcePanel::addSection(const QString &key, const QString &title, QGridLayout **grid)
{
    // Collapsible like the settings groups below; the state is remembered.
    auto *box = new QWidget;
    auto *bl = new QVBoxLayout(box);
    bl->setContentsMargins(0, 0, 0, 0);
    bl->setSpacing(2);
    auto *header = new QToolButton;
    header->setText(title);
    header->setCheckable(true);
    const QString stateKey = QStringLiteral("sourcePanel/expanded/") + key;
    header->setChecked(QSettings().value(stateKey, true).toBool());
    header->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    header->setArrowType(header->isChecked() ? Qt::DownArrow : Qt::RightArrow);
    header->setAutoRaise(true);
    header->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    QFont f = header->font();
    f.setBold(true);
    header->setFont(f);
    auto *body = new QWidget;
    auto *gl = new QGridLayout(body);
    gl->setContentsMargins(14, 0, 0, 4);
    gl->setHorizontalSpacing(6);
    gl->setVerticalSpacing(3);
    gl->setColumnStretch(1, 1);
    body->setVisible(header->isChecked());
    connect(header, &QToolButton::toggled, body, [header, body, stateKey](bool on) {
        QSettings().setValue(stateKey, on);
        body->setVisible(on);
        header->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
    });
    bl->addWidget(header);
    bl->addWidget(body);
    if (key == QLatin1String("source"))
        m_sourceHeader = header;
    *grid = gl;
    return box;
}

QLineEdit *SourcePanel::addFileRow(QGridLayout *grid, int row, const QString &label, const QString &tip, QToolButton **button)
{
    auto *edit = new QLineEdit;
    edit->setProperty("tdgui_tip", tip);
    edit->setToolTip(tip);
    auto *b = new QToolButton;
    b->setIcon(QApplication::style()->standardIcon(QStyle::SP_DirOpenIcon));
    b->setToolTip(tr("Choose a file"));
    b->setAutoRaise(true);
    grid->addWidget(rowLabel(label, tip), row, 0);
    grid->addWidget(edit, row, 1);
    grid->addWidget(b, row, 2);
    *button = b;
    return edit;
}

void SourcePanel::setProfileWidgets(QComboBox *combo, QToolButton *menuButton)
{
    const QString tip = combo->toolTip();
    m_sourceGrid->addWidget(rowLabel(tr("Tape profile"), tip), 3, 0);
    m_sourceGrid->addWidget(combo, 3, 1);
    m_sourceGrid->addWidget(menuButton, 3, 2);
    int labelW = m_sourceGrid->columnMinimumWidth(0);
    if (auto *item = m_sourceGrid->itemAtPosition(3, 0))
        labelW = std::max(labelW, item->widget()->sizeHint().width());
    m_sourceGrid->setColumnMinimumWidth(0, labelW);
    if (auto *audio = m_offsetLabel->parentWidget()->layout())
        static_cast<QGridLayout *>(audio)->setColumnMinimumWidth(0, labelW);
}

void SourcePanel::setInput(const QString &path, td::InputFormat format, double rfHz)
{
    m_updating = true;
    m_inputTimer.stop();
    showPath(m_path, path);
    const int i = m_format->findData(int(format));
    if (i >= 0)
        m_format->setCurrentIndex(i);
    m_rate->setValue(rfHz / 1e6);
    m_updating = false;
    updateSummary();
}

QString SourcePanel::path() const { return pathOf(m_path); }
td::InputFormat SourcePanel::format() const { return td::InputFormat(m_format->currentData().toInt()); }
double SourcePanel::rfHz() const { return m_rate->value() * 1e6; }

void SourcePanel::setHint(const QString &hint)
{
    m_hint = hint;
    updateSummary();
}

void SourcePanel::updateSummary()
{
    QStringList lines;
    const QString main = captureguess::fileSummary(path(), format(), rfHz());
    if (!main.isEmpty())
        lines << main;
    if (!m_hint.isEmpty())
        lines << m_hint;
    m_summary->setText(lines.join(QLatin1Char('\n')));
    m_summary->setVisible(!lines.isEmpty());
}

void SourcePanel::setSidecarPath(const QString &path)
{
    m_updating = true;
    m_sidecarShown = path;
    showPath(m_sidecar, path);
    m_updating = false;
}

void SourcePanel::setHiFiPath(const QString &path)
{
    m_updating = true;
    m_hifiShown = path;
    showPath(m_hifi, path);
    m_updating = false;
    const QString s = captureguess::hifiSummary(path);
    m_hifiSummary->setText(s);
    m_hifiSummary->setVisible(!s.isEmpty());
}

void SourcePanel::setCaptureOpen(bool open)
{
    // Audio tracks belong to an open capture.
    for (QWidget *w : {static_cast<QWidget *>(m_sidecar), static_cast<QWidget *>(m_hifi), static_cast<QWidget *>(m_sidecarButton),
                       static_cast<QWidget *>(m_hifiButton)})
        w->setEnabled(open);
}

void SourcePanel::reveal()
{
    m_sourceHeader->setChecked(true);
    m_format->setFocus();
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
    const QString f = QFileDialog::getOpenFileName(this, tr("Sidecar audio"), dir, tr("Audio (*.wav *.flac *.w64 *.aiff *.rf64);;All files (*)"));
    if (f.isEmpty())
        return;
    s.setValue(QStringLiteral("audio/dir"), QFileInfo(f).absolutePath());
    emit sidecarChosen(f);
}

void SourcePanel::browseHiFi()
{
    const QString f = QFileDialog::getOpenFileName(this, tr("HiFi RF capture"), QFileInfo(path()).absolutePath(),
                                                   tr("RF captures (*.flac *.u8 *.s8 *.s16 *.u16 *.f32 *.raw *.bin);;All files (*)"));
    if (!f.isEmpty())
        emit hifiChosen(f);
}
