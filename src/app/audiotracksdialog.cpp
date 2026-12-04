#include "app/audiotracksdialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include "audio/audioengine.h"

namespace {
enum Col { ColOn, ColKind, ColFile, ColFormat, ColTitle, ColLanguage, ColOffset, ColCount };
const char *const kModes[] = {"s", "ms", "d", "dms", "l", "r", "sum"};
const char *const kModeNames[] = {"Stereo (L, R)", "Stereo (L+R, L−R)", "Dual mono (L) (R)", "Dual mono (L+R) (L−R)",
                                  "Mono L", "Mono R", "Mono sum"};
} // namespace

AudioTracksDialog::AudioTracksDialog(AudioEngine *audio, QWidget *parent) : QDialog(parent), m_audio(audio)
{
    setWindowTitle(tr("Audio tracks"));
    m_defaults = HiFiSource::defaults();
    auto *v = new QVBoxLayout(this);
    m_table = new QTableWidget(0, ColCount);
    m_table->setHorizontalHeaderLabels({tr("On"), tr("Kind"), tr("File"), tr("Format"), tr("Title"), tr("Language"), tr("Offset (ms)")});
    m_table->horizontalHeader()->setSectionResizeMode(ColFile, QHeaderView::Stretch);
    m_table->verticalHeader()->hide();
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    v->addWidget(m_table, 1);
    auto *row = new QHBoxLayout;
    auto *addBtn = new QPushButton(tr("Add…"));
    addBtn->setToolTip(tr("Add a same-clock sidecar audio file"));
    auto *addHiFiBtn = new QPushButton(tr("Add HiFi RF…"));
    addHiFiBtn->setToolTip(tr("Add a same-clock HiFi RF capture, decoded on the fly"));
    auto *removeBtn = new QPushButton(tr("Remove"));
    row->addWidget(addBtn);
    row->addWidget(addHiFiBtn);
    row->addWidget(removeBtn);
    row->addStretch();
    v->addLayout(row);

    // HiFi options of the selected track
    m_hifiBox = new QGroupBox(tr("HiFi decoding (selected track)"));
    auto *grid = new QHBoxLayout(m_hifiBox);
    auto *f1 = new QFormLayout;
    auto *f2 = new QFormLayout;
    grid->addLayout(f1);
    grid->addLayout(f2);
    m_hFormat = new QComboBox;
    for (auto f : {td::InputFormat::U8, td::InputFormat::S8, td::InputFormat::S16LE, td::InputFormat::U16LE,
                   td::InputFormat::F32LE, td::InputFormat::Flac})
        m_hFormat->addItem(td::formatName(f), int(f));
    f1->addRow(tr("RF format:"), m_hFormat);
    m_hRate = new QDoubleSpinBox;
    m_hRate->setRange(1, 200);
    m_hRate->setDecimals(4);
    m_hRate->setSuffix(tr(" MHz"));
    m_hRate->setKeyboardTracking(false);
    f1->addRow(tr("RF sample rate:"), m_hRate);
    m_hStandard = new QComboBox;
    m_hStandard->addItems({tr("Auto (video)"), tr("PAL"), tr("NTSC")});
    m_hStandard->setToolTip(tr("HiFi carrier standard; Auto follows the video system of the profile"));
    f1->addRow(tr("Standard:"), m_hStandard);
    m_hMode = new QComboBox;
    m_hMode->addItem(tr("Default"));
    for (int i = 0; i < 7; ++i)
        m_hMode->addItem(tr(kModeNames[i]), QString::fromLatin1(kModes[i]));
    f1->addRow(tr("Audio mode:"), m_hMode);
    m_hGain = new QDoubleSpinBox;
    m_hGain->setRange(0.0, 100.0);
    m_hGain->setDecimals(3);
    m_hGain->setSingleStep(0.1);
    m_hGain->setKeyboardTracking(false);
    m_hGain->setToolTip(tr("Linear output gain"));
    f2->addRow(tr("Gain:"), m_hGain);
    m_hExpander = new QCheckBox(tr("Noise reduction (expander)"));
    m_hDeemph = new QCheckBox(tr("De-emphasis"));
    m_hHeadSwitch = new QCheckBox(tr("Head-switch interpolation"));
    f2->addRow(m_hExpander);
    f2->addRow(m_hDeemph);
    f2->addRow(m_hHeadSwitch);
    m_hDoc = new QComboBox;
    m_hDoc->addItem(tr("Full"), QStringLiteral("full"));
    m_hDoc->addItem(tr("Mute"), QStringLiteral("mute"));
    m_hDoc->addItem(tr("Off"), QStringLiteral("off"));
    m_hDoc->setToolTip(tr("Dropout compensation"));
    f2->addRow(tr("Dropout comp.:"), m_hDoc);
    m_hInfo = new QLabel;
    m_hInfo->setForegroundRole(QPalette::PlaceholderText);
    m_hInfo->setWordWrap(true);
    f1->addRow(m_hInfo);
    v->addWidget(m_hifiBox);

    auto *close = new QDialogButtonBox(QDialogButtonBox::Close);
    v->addWidget(close);
    resize(820, 460);
    connect(addBtn, &QPushButton::clicked, this, &AudioTracksDialog::add);
    connect(addHiFiBtn, &QPushButton::clicked, this, &AudioTracksDialog::addHiFi);
    connect(removeBtn, &QPushButton::clicked, this, &AudioTracksDialog::remove);
    connect(close, &QDialogButtonBox::rejected, this, &QDialog::accept);
    connect(m_table, &QTableWidget::itemChanged, this, &AudioTracksDialog::apply);
    connect(m_table, &QTableWidget::currentCellChanged, this, &AudioTracksDialog::showHiFi);
    for (QComboBox *c : {m_hFormat, m_hStandard, m_hMode, m_hDoc})
        connect(c, qOverload<int>(&QComboBox::currentIndexChanged), this, &AudioTracksDialog::applyHiFi);
    for (QDoubleSpinBox *s : {m_hRate, m_hGain})
        connect(s, qOverload<double>(&QDoubleSpinBox::valueChanged), this, &AudioTracksDialog::applyHiFi);
    for (QCheckBox *c : {m_hExpander, m_hDeemph, m_hHeadSwitch})
        connect(c, &QCheckBox::toggled, this, &AudioTracksDialog::applyHiFi);
    reload();
    // Start on the first HiFi track, if any.
    for (int i = 0; i < m_audio->tracks().size(); ++i)
        if (m_audio->tracks()[i].isHiFi()) {
            m_table->setCurrentCell(i, ColFile);
            break;
        }
    showHiFi();
}

void AudioTracksDialog::reload()
{
    m_loading = true;
    const int current = m_table->currentRow();
    const auto &tracks = m_audio->tracks();
    m_table->setRowCount(tracks.size());
    auto readOnly = [](const QString &text) {
        auto *it = new QTableWidgetItem(text);
        it->setFlags(it->flags() & ~Qt::ItemIsEditable);
        return it;
    };
    for (int i = 0; i < tracks.size(); ++i) {
        const AudioTrack &t = tracks[i];
        auto *on = new QTableWidgetItem;
        on->setCheckState(t.enabled ? Qt::Checked : Qt::Unchecked);
        m_table->setItem(i, ColOn, on);
        m_table->setItem(i, ColKind, readOnly(t.isHiFi() ? tr("HiFi RF") : tr("Sidecar")));
        auto *file = readOnly(QFileInfo(t.path).fileName());
        file->setToolTip(t.path);
        m_table->setItem(i, ColFile, file);
        QString fmt;
        if (t.source)
            fmt = tr("%1 Hz, %2 ch").arg(t.source->sampleRate()).arg(t.source->channels());
        if (t.isHiFi())
            fmt = tr("%1 %2 MHz → %3").arg(td::formatName(t.hifi.format)).arg(t.hifi.rfHz / 1e6, 0, 'g', 6).arg(fmt);
        m_table->setItem(i, ColFormat, readOnly(fmt));
        m_table->setItem(i, ColTitle, new QTableWidgetItem(t.title));
        m_table->setItem(i, ColLanguage, new QTableWidgetItem(t.language));
        m_table->setItem(i, ColOffset, new QTableWidgetItem(QString::number(t.offsetSeconds * 1000.0, 'f', 2)));
    }
    m_table->resizeColumnToContents(ColKind);
    m_table->resizeColumnToContents(ColFormat);
    if (current >= 0 && current < tracks.size())
        m_table->setCurrentCell(current, ColFile);
    m_loading = false;
}

void AudioTracksDialog::apply()
{
    if (m_loading)
        return;
    auto &tracks = m_audio->tracks();
    for (int i = 0; i < tracks.size() && i < m_table->rowCount(); ++i) {
        AudioTrack &t = tracks[i];
        t.enabled = m_table->item(i, ColOn)->checkState() == Qt::Checked;
        t.title = m_table->item(i, ColTitle)->text();
        t.language = m_table->item(i, ColLanguage)->text();
        bool ok = false;
        const double ms = m_table->item(i, ColOffset)->text().toDouble(&ok);
        if (ok && ms / 1000.0 != t.offsetSeconds)
            m_audio->setOffset(i, ms / 1000.0);
    }
    emit m_audio->tracksChanged();
}

void AudioTracksDialog::add()
{
    const QString f = QFileDialog::getOpenFileName(this, tr("Sidecar audio"), QString(),
                                                   tr("Audio (*.wav *.flac *.w64 *.aiff *.rf64);;All files (*)"));
    if (f.isEmpty())
        return;
    QString err;
    if (!m_audio->addTrack(f, &err))
        QMessageBox::warning(this, tr("Add audio track"), err);
    reload();
}

bool AudioTracksDialog::resolveHiFi(QWidget *parent, const QString &path, HiFiParams *params)
{
    HiFiSource::guess(path, params);
    if (params->rfHz > 0)
        return true;
    bool ok = false;
    const double mhz = QInputDialog::getDouble(parent, tr("HiFi RF sample rate"),
                                               tr("The name of %1 states no sample rate.\nHiFi RF sample rate (MHz):")
                                                   .arg(QFileInfo(path).fileName()),
                                               10.0, 1.0, 200.0, 4, &ok);
    if (!ok)
        return false;
    params->rfHz = mhz * 1e6;
    return true;
}

QString AudioTracksDialog::chooseHiFi(QWidget *parent, const QString &dir, HiFiParams *params)
{
    const QString f = QFileDialog::getOpenFileName(parent, tr("HiFi RF capture"), dir,
        tr("RF captures (*.flac *.u8 *.s8 *.s16 *.u16 *.f32 *.raw *.bin);;All files (*)"));
    if (f.isEmpty() || !resolveHiFi(parent, f, params))
        return {};
    return f;
}

void AudioTracksDialog::addHiFi()
{
    HiFiParams p;
    const QString f = chooseHiFi(this, QString(), &p);
    if (f.isEmpty())
        return;
    AudioTrack t;
    t.kind = AudioTrackKind::HiFi;
    t.path = f;
    t.hifi = p;
    QString err;
    if (!m_audio->addTrack(t, &err))
        QMessageBox::warning(this, tr("Add HiFi RF track"), err);
    reload();
    m_table->setCurrentCell(m_audio->tracks().size() - 1, ColFile);
    showHiFi();
}

void AudioTracksDialog::remove()
{
    const int row = m_table->currentRow();
    if (row >= 0)
        m_audio->removeTrack(row);
    reload();
    showHiFi();
}

void AudioTracksDialog::showHiFi()
{
    const int row = m_table->currentRow();
    const bool hifi = row >= 0 && row < m_audio->tracks().size() && m_audio->tracks()[row].isHiFi();
    m_hifiBox->setEnabled(hifi);
    if (!hifi) {
        m_hInfo->setText(tr("Select a HiFi RF track to edit its decoding."));
        return;
    }
    const AudioTrack &t = m_audio->tracks()[row];
    const QJsonObject &o = t.hifi.options;
    auto val = [&](const char *key) { return o.contains(QLatin1String(key)) ? o.value(QLatin1String(key)) : m_defaults.value(QLatin1String(key)); };
    const bool was = m_loading;
    m_loading = true;
    const QSignalBlocker b1(m_hFormat), b2(m_hRate), b3(m_hStandard), b4(m_hMode), b5(m_hGain), b6(m_hExpander),
        b7(m_hDeemph), b8(m_hHeadSwitch), b9(m_hDoc);
    m_hFormat->setCurrentIndex(m_hFormat->findData(int(t.hifi.format)));
    m_hRate->setValue(t.hifi.rfHz / 1e6);
    const QString standard = o.value(QLatin1String("standard")).toString();
    m_hStandard->setItemText(0, tr("Auto (video: %1)").arg(m_audio->videoIsNtsc() ? tr("NTSC") : tr("PAL")));
    m_hStandard->setCurrentIndex(standard == QLatin1String("pal") ? 1 : standard == QLatin1String("ntsc") ? 2 : 0);
    const int mode = m_hMode->findData(val("audio_mode").toString());
    m_hMode->setCurrentIndex(std::max(0, mode));
    m_hGain->setValue(val("gain").toDouble(1.0));
    m_hExpander->setChecked(val("expander").toBool(true));
    m_hDeemph->setChecked(val("deemphasis").toBool(true));
    m_hHeadSwitch->setChecked(val("head_switch_interpolation").toBool(true));
    m_hDoc->setCurrentIndex(std::max(0, m_hDoc->findData(val("doc").toString())));
    QString info;
    if (auto *src = dynamic_cast<HiFiSource *>(t.source.get())) {
        const QJsonObject i = src->info();
        const QJsonArray c = i.value(QLatin1String("carriers_hz")).toArray();
        info = tr("%1 Hz stereo, %2 standard").arg(src->sampleRate()).arg(src->effectiveOptions().value(QLatin1String("standard")).toString().toUpper());
        if (c.size() == 2)
            info += tr(", carriers %1 / %2 MHz").arg(c[0].toDouble() / 1e6, 0, 'f', 3).arg(c[1].toDouble() / 1e6, 0, 'f', 3);
        if (!i.value(QLatin1String("last_error")).isNull() && i.contains(QLatin1String("last_error")))
            info += tr("\nLast error: %1").arg(i.value(QLatin1String("last_error")).toString());
    } else {
        info = tr("Not open.");
    }
    m_hInfo->setText(info);
    m_loading = was;
}

void AudioTracksDialog::applyHiFi()
{
    if (m_loading)
        return;
    const int row = m_table->currentRow();
    if (row < 0 || row >= m_audio->tracks().size() || !m_audio->tracks()[row].isHiFi())
        return;
    AudioTrack &t = m_audio->tracks()[row];
    const HiFiParams old = t.hifi;
    HiFiParams p = old;
    p.format = td::InputFormat(m_hFormat->currentData().toInt());
    p.rfHz = m_hRate->value() * 1e6;
    // Only what differs from the decoder defaults is stored (other keys, e.g.
    // from --hifi-options, are kept).
    QJsonObject &o = p.options;
    auto setOrDrop = [&](const char *key, const QJsonValue &v) {
        if (v == m_defaults.value(QLatin1String(key)))
            o.remove(QLatin1String(key));
        else
            o.insert(QLatin1String(key), v);
    };
    switch (m_hStandard->currentIndex()) {
    case 1: o.insert(QStringLiteral("standard"), QStringLiteral("pal")); break;
    case 2: o.insert(QStringLiteral("standard"), QStringLiteral("ntsc")); break;
    default: o.remove(QStringLiteral("standard"));
    }
    if (m_hMode->currentIndex() <= 0)
        o.remove(QStringLiteral("audio_mode"));
    else
        o.insert(QStringLiteral("audio_mode"), m_hMode->currentData().toString());
    setOrDrop("gain", m_hGain->value());
    setOrDrop("expander", m_hExpander->isChecked());
    setOrDrop("deemphasis", m_hDeemph->isChecked());
    setOrDrop("head_switch_interpolation", m_hHeadSwitch->isChecked());
    setOrDrop("doc", m_hDoc->currentData().toString());
    if (p == old)
        return;
    t.hifi = p;
    QString err;
    if (!m_audio->reopenTrack(row, &err)) {
        m_audio->tracks()[row].hifi = old;
        QMessageBox::warning(this, tr("HiFi decoding"), tr("Cannot reopen the HiFi RF with these settings: %1").arg(err));
    }
    reload();
    showHiFi();
}
