#include "app/opendialog.h"

#include "app/profiles.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>

OpenDialog::OpenDialog(QWidget *parent) : QDialog(parent)
{
    setWindowTitle(tr("Open RF capture"));
    auto *form = new QFormLayout;
    m_path = new QLineEdit;
    auto *browse = new QPushButton(tr("Browse…"));
    auto *row = new QHBoxLayout;
    row->addWidget(m_path, 1);
    row->addWidget(browse);
    form->addRow(tr("RF file:"), row);

    m_format = new QComboBox;
    for (auto f : {td::InputFormat::U8, td::InputFormat::S8, td::InputFormat::S16LE, td::InputFormat::U16LE,
                   td::InputFormat::F32LE, td::InputFormat::Flac})
        m_format->addItem(td::formatName(f), int(f));
    m_format->setCurrentIndex(5);
    form->addRow(tr("Input format:"), m_format);

    m_rate = new QDoubleSpinBox;
    m_rate->setRange(1, 200);
    m_rate->setDecimals(4);
    m_rate->setSuffix(tr(" MHz"));
    m_rate->setValue(40);
    form->addRow(tr("RF sample rate:"), m_rate);

    m_profile = new QComboBox;
    profiles::setupCombo(m_profile);
    form->addRow(tr("Tape profile:"), m_profile);
    m_profile->setToolTip(m_profile->toolTip() + tr(" The choice is remembered."));

    m_sidecar = new QLineEdit;
    m_sidecar->setPlaceholderText(tr("optional: same-clock audio (WAV/FLAC)"));
    auto *browseAudio = new QPushButton(tr("Browse…"));
    auto *row2 = new QHBoxLayout;
    row2->addWidget(m_sidecar, 1);
    row2->addWidget(browseAudio);
    form->addRow(tr("Sidecar audio:"), row2);

    m_hifi = new QLineEdit;
    m_hifi->setPlaceholderText(tr("optional: same-clock HiFi RF capture, decoded on the fly"));
    auto *browseHiFi = new QPushButton(tr("Browse…"));
    auto *row3 = new QHBoxLayout;
    row3->addWidget(m_hifi, 1);
    row3->addWidget(browseHiFi);
    form->addRow(tr("HiFi RF:"), row3);

    m_hint = new QLabel;
    m_hint->setWordWrap(true);
    m_hint->setStyleSheet(QStringLiteral("color: gray"));
    form->addRow(m_hint);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Open | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    form->addRow(buttons);
    setLayout(form);
    resize(640, height());

    connect(browse, &QPushButton::clicked, this, &OpenDialog::browse);
    connect(browseAudio, &QPushButton::clicked, this, &OpenDialog::browseSidecar);
    connect(browseHiFi, &QPushButton::clicked, this, &OpenDialog::browseHiFi);
    connect(m_path, &QLineEdit::editingFinished, this, &OpenDialog::guess);

    QSettings s;
    setProfile(s.value(QStringLiteral("profile/last"), s.value(QStringLiteral("open/profile"), QStringLiteral("PAL_VHS"))).toString());
    // The last-used format and rate, unless the file name says otherwise (guess()).
    const int fmt = m_format->findData(s.value(QStringLiteral("open/format"), int(td::InputFormat::Flac)).toInt());
    if (fmt >= 0)
        m_format->setCurrentIndex(fmt);
    m_rate->setValue(s.value(QStringLiteral("open/rateMHz"), 40.0).toDouble());
    connect(this, &QDialog::accepted, this, [this] {
        QSettings st;
        st.setValue(QStringLiteral("open/format"), m_format->currentData().toInt());
        st.setValue(QStringLiteral("open/rateMHz"), m_rate->value());
    });
}

void OpenDialog::setSidecarPath(const QString &path)
{
    m_sidecar->setText(path);
}

void OpenDialog::setHiFiPath(const QString &path)
{
    m_hifi->setText(path);
}

void OpenDialog::setPath(const QString &path)
{
    m_path->setText(path);
    guess();
}

QString OpenDialog::path() const { return m_path->text(); }
td::InputFormat OpenDialog::format() const { return td::InputFormat(m_format->currentData().toInt()); }
double OpenDialog::rfHz() const { return m_rate->value() * 1e6; }
QString OpenDialog::profile() const { return profiles::currentKey(m_profile); }
QString OpenDialog::sidecarPath() const { return m_sidecar->text(); }
QString OpenDialog::hifiPath() const { return m_hifi->text(); }

void OpenDialog::setProfile(const QString &profile)
{
    profiles::selectKey(m_profile, profile);
}

void OpenDialog::browse()
{
    QSettings s;
    const QString dir = s.value(QStringLiteral("open/dir"), QDir::homePath()).toString();
    const QString f = QFileDialog::getOpenFileName(this, tr("Open RF capture"), dir,
        tr("RF captures (*.flac *.u8 *.s8 *.s16 *.u16 *.f32 *.raw *.bin *.lds *.ldf);;All files (*)"));
    if (f.isEmpty())
        return;
    s.setValue(QStringLiteral("open/dir"), QFileInfo(f).absolutePath());
    setPath(f);
}

void OpenDialog::browseSidecar()
{
    const QString f = QFileDialog::getOpenFileName(this, tr("Sidecar audio"), QFileInfo(path()).absolutePath(),
                                                   tr("Audio (*.wav *.flac *.w64 *.aiff *.rf64);;All files (*)"));
    if (!f.isEmpty())
        m_sidecar->setText(f);
}

void OpenDialog::browseHiFi()
{
    const QString f = QFileDialog::getOpenFileName(this, tr("HiFi RF capture"), QFileInfo(path()).absolutePath(),
        tr("RF captures (*.flac *.u8 *.s8 *.s16 *.u16 *.f32 *.raw *.bin);;All files (*)"));
    if (!f.isEmpty())
        m_hifi->setText(f);
}

void OpenDialog::guess()
{
    td::InputFormat fmt = format();
    double hz = rfHz();
    if (td::guessFormat(path(), &fmt, &hz)) {
        m_format->setCurrentIndex(m_format->findData(int(fmt)));
        m_rate->setValue(hz / 1e6);
        m_hint->setText(tr("Format and rate guessed from the file name; check them."));
    } else {
        m_hint->setText(tr("Could not guess the format from the file name."));
    }
    // Suggest a same-clock sidecar next to MISRC captures.
    if (m_sidecar->text().isEmpty()) {
        const QDir dir = QFileInfo(path()).absoluteDir();
        const QStringList wavs = dir.entryList({QStringLiteral("*baseband*.wav"), QStringLiteral("*audio*.wav")}, QDir::Files);
        for (const QString &w : wavs)
            if (!w.contains(QStringLiteral("headswitch"), Qt::CaseInsensitive)) {
                m_sidecar->setText(dir.filePath(w));
                break;
            }
    }
    // ... and a HiFi RF capture (MISRC: "hifi_rf_8-bit_5msps.flac").
    if (m_hifi->text().isEmpty()) {
        const QDir dir = QFileInfo(path()).absoluteDir();
        const QStringList rfs = dir.entryList({QStringLiteral("*hifi*.flac"), QStringLiteral("*hifi*.u8"), QStringLiteral("*hifi*.s8"),
                                               QStringLiteral("*hifi*.s16"), QStringLiteral("*hifi*.u16")},
                                              QDir::Files);
        for (const QString &r : rfs)
            if (QFileInfo(dir.filePath(r)) != QFileInfo(path())) {
                m_hifi->setText(dir.filePath(r));
                break;
            }
    }
}
