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
#include <QRegularExpression>
#include <QSettings>

namespace {
QString durationText(double seconds)
{
    const qint64 t = qint64(seconds + 0.5);
    return QStringLiteral("%1:%2:%3").arg(t / 3600).arg((t / 60) % 60, 2, 10, QLatin1Char('0')).arg(t % 60, 2, 10, QLatin1Char('0'));
}

int bytesPerSample(td::InputFormat f)
{
    switch (f) {
    case td::InputFormat::U8:
    case td::InputFormat::S8: return 1;
    case td::InputFormat::S16LE:
    case td::InputFormat::U16LE: return 2;
    case td::InputFormat::F32LE: return 4;
    case td::InputFormat::Flac: return 0;
    }
    return 0;
}

// "1.9 GB · 0:00:50 at u8, 40 MHz"; empty when the file does not exist.
// FLAC: the length is the stream's real sample count, and the file is checked
// the way opening it checks it (td::probeFlac): an ordinary FLAC at the RF
// rate, or a MISRC-GUI FLAC (header rate = RF rate / 1000). rfHz 0 = the rate
// the FLAC states.
QString fileSummary(const QString &path, td::InputFormat fmt, double rfHz)
{
    const QFileInfo fi(path);
    if (path.isEmpty() || !fi.isFile())
        return QString();
    const QString size = QLocale().formattedDataSize(fi.size(), 1, QLocale::DataSizeSIFormat);
    if (fmt == td::InputFormat::Flac) {
        td::FlacInfo info;
        QString error;
        switch (td::probeFlac(path, rfHz, &info, &error)) {
        case td::FlacCheck::Unreadable:
            return QObject::tr("%1 · not readable as FLAC: %2").arg(size, error);
        case td::FlacCheck::Rejected:
            return QObject::tr("%1 · cannot be opened: %2").arg(size, error);
        case td::FlacCheck::Ok:
            break;
        }
        const double hz = rfHz > 0 ? rfHz : info.statedRfHz;
        // Untagged kHz-rate FLAC: an unfinalized MISRC-GUI capture or an ld-decode .ldf.
        const QString kind = info.misrc ? (info.misrcTags ? QObject::tr("MISRC-GUI FLAC") : QObject::tr("FLAC, rate stored / 1000"))
                                        : QObject::tr("FLAC");
        return QObject::tr("%1 · %2 (%3, %4-bit, %5 MHz)")
            .arg(size, durationText(double(info.lenSamples) / hz), kind)
            .arg(info.bitsPerSample)
            .arg(hz / 1e6, 0, 'g', 6);
    }
    const int bps = bytesPerSample(fmt);
    if (bps <= 0 || rfHz <= 0)
        return size;
    return QObject::tr("%1 · %2 at %3, %4 MHz").arg(size, durationText(double(fi.size()) / bps / rfHz), td::formatName(fmt))
        .arg(rfHz / 1e6, 0, 'g', 6);
}

// The capture's base name as MISRC-GUI builds it ("rfA_<base>_12-bit.flac",
// "<base>_<tag>_8-bit_20msps.u8"), or empty for other names.
QString misrcBaseName(const QString &rfPath)
{
    static const QRegularExpression rf(QStringLiteral("^(?:rf[ab]_(.+)|(.+)_[^_]+)_(?:8|12|16)-bit(?:_[0-9.]+msps)?\\.[a-z0-9]+$"),
                                       QRegularExpression::CaseInsensitiveOption);
    const auto m = rf.match(QFileInfo(rfPath).fileName());
    if (!m.hasMatch())
        return QString();
    return m.captured(1).isEmpty() ? m.captured(2) : m.captured(1);
}

// A same-clock sidecar next to the capture. MISRC-GUI writes its audio as
// "<base>[_tag]_stereo_ch1_ch2.wav" (the audio pair), "..._stereo_ch3_ch4.wav",
// "..._quad_4ch.wav" and "<base>[_label]_audio_ch<n>.wav"; its clockgen
// profile labels channel 3 "headswitch". Preference: the ch1/ch2 pair, a
// "*baseband*.wav" (a common user tag), then a single "*audio*.wav" channel;
// head-switch files never; files of the same capture (base name) first.
QString guessSidecar(const QString &rfPath)
{
    const QDir dir = QFileInfo(rfPath).absoluteDir();
    const QString base = misrcBaseName(rfPath);
    const QStringList wavs = dir.entryList({QStringLiteral("*.wav")}, QDir::Files, QDir::Name);
    const QStringList patterns{QStringLiteral("*_stereo_ch1_ch2.wav"), QStringLiteral("*baseband*.wav"), QStringLiteral("*audio*.wav")};
    for (const bool sameCapture : {true, false}) {
        if (sameCapture && base.isEmpty())
            continue;
        for (const QString &pattern : patterns) {
            const QRegularExpression re(QRegularExpression::wildcardToRegularExpression(pattern),
                                        QRegularExpression::CaseInsensitiveOption);
            for (const QString &w : wavs) {
                if (w.contains(QStringLiteral("headswitch"), Qt::CaseInsensitive) || !re.match(w).hasMatch())
                    continue;
                if (sameCapture && !w.startsWith(base + QLatin1Char('_'), Qt::CaseInsensitive))
                    continue;
                return dir.filePath(w);
            }
        }
    }
    return QString();
}
} // namespace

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
    m_hint->setForegroundRole(QPalette::PlaceholderText);
    m_info = new QLabel;
    m_info->setWordWrap(true);
    m_info->setToolTip(tr("File size and the length it gives with the chosen format and rate. A wrong rate or format shows up "
                          "as an odd duration."));
    form->addRow(m_info);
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
    connect(m_path, &QLineEdit::textChanged, this, &OpenDialog::updateInfo);
    connect(m_hifi, &QLineEdit::textChanged, this, &OpenDialog::updateInfo);
    connect(m_format, qOverload<int>(&QComboBox::currentIndexChanged), this, &OpenDialog::updateInfo);
    connect(m_rate, qOverload<double>(&QDoubleSpinBox::valueChanged), this, &OpenDialog::updateInfo);

    QSettings s;
    setProfile(s.value(QStringLiteral("profile/last"), s.value(QStringLiteral("open/profile"), QStringLiteral("PAL_VHS"))).toString());
    // The last-used format and rate, unless the file name says otherwise (guess()).
    const int fmt = m_format->findData(s.value(QStringLiteral("open/format"), int(td::InputFormat::Flac)).toInt());
    if (fmt >= 0)
        m_format->setCurrentIndex(fmt);
    m_rate->setValue(s.value(QStringLiteral("open/rateMHz"), 40.0).toDouble());
    setHint();
    updateInfo();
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

void OpenDialog::setHint(bool guessed, bool rateStated, bool rateFromFlac)
{
    const QString fmt = td::formatName(format());
    const QString rate = tr("%1 MHz").arg(m_rate->value(), 0, 'g', 6);
    if (rateFromFlac)
        m_hint->setText(tr("Format from the name, rate from the FLAC file itself: %1 · %2.").arg(fmt, rate));
    else if (!guessed)
        m_hint->setText(path().isEmpty() ? tr("Using the last values: %1 · %2. Check them against the file.").arg(fmt, rate)
                                          : tr("Nothing guessed from the file name; using the last values: %1 · %2. Check them.").arg(fmt, rate));
    else if (rateStated)
        m_hint->setText(tr("Guessed from the name: %1 · %2 — check them.").arg(fmt, rate));
    else
        m_hint->setText(tr("Guessed from the name: %1 (no rate in the name, %2 kept) — check them.").arg(fmt, rate));
}

void OpenDialog::updateInfo()
{
    const QString main = fileSummary(path(), format(), rfHz());
    m_info->setText(main.isEmpty() ? QString() : tr("File: %1").arg(main));
    m_info->setVisible(!main.isEmpty());
    // The HiFi RF capture has its own format and rate: from its name (FLAC: its header).
    QString hifi;
    if (!m_hifi->text().isEmpty() && QFileInfo(m_hifi->text()).isFile()) {
        td::InputFormat hf = td::InputFormat::Flac;
        double hz = 0;
        if (!td::guessStatedFormat(m_hifi->text(), &hf, &hz))
            hifi = tr("HiFi RF: format not recognised from its name");
        else if (hf != td::InputFormat::Flac && hz <= 0) // FLAC: fileSummary uses the rate it states
            hifi = tr("HiFi RF: %1, rate not in its name").arg(td::formatName(hf));
        else
            hifi = tr("HiFi RF: %1").arg(fileSummary(m_hifi->text(), hf, hz));
    }
    if (!hifi.isEmpty())
        m_info->setText(m_info->text().isEmpty() ? hifi : m_info->text() + QLatin1Char('\n') + hifi);
    m_info->setVisible(!m_info->text().isEmpty());
}

void OpenDialog::guess()
{
    td::InputFormat fmt = format();
    double hz = rfHz();
    if (td::guessFormat(path(), &fmt, &hz)) {
        td::InputFormat f2 = fmt;
        double stated = 0;
        td::guessStatedFormat(path(), &f2, &stated);
        m_format->setCurrentIndex(m_format->findData(int(fmt)));
        // A FLAC states its RF rate (MISRC-GUI's RF_SAMPLE_RATE tag or kHz
        // header); that beats the name.
        td::FlacInfo info;
        if (fmt == td::InputFormat::Flac && QFileInfo(path()).isFile()
            && td::probeFlac(path(), 0, &info, nullptr) != td::FlacCheck::Unreadable && info.statedRfHz > 0) {
            m_rate->setValue(info.statedRfHz / 1e6);
            setHint(true, true, true);
        } else {
            m_rate->setValue(hz / 1e6);
            setHint(true, stated > 0);
        }
    } else {
        setHint(false);
    }
    // Suggest a same-clock sidecar next to the capture (MISRC-GUI names).
    if (m_sidecar->text().isEmpty()) {
        const QString w = guessSidecar(path());
        if (!w.isEmpty())
            m_sidecar->setText(w);
    }
    // ... and a HiFi RF capture (MISRC-GUI: "<base>[_tag]_hifi_rf_16-bit_8.000msps.flac"
    // from the SDR HiFi path, or an RF channel tagged "hifi").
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
