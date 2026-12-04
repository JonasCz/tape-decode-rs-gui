#include "app/audiotracksdialog.h"

#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include "audio/audioengine.h"

AudioTracksDialog::AudioTracksDialog(AudioEngine *audio, QWidget *parent) : QDialog(parent), m_audio(audio)
{
    setWindowTitle(tr("Audio tracks"));
    auto *v = new QVBoxLayout(this);
    m_table = new QTableWidget(0, 6);
    m_table->setHorizontalHeaderLabels({tr("On"), tr("File"), tr("Format"), tr("Title"), tr("Language"), tr("Offset (ms)")});
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_table->verticalHeader()->hide();
    v->addWidget(m_table);
    auto *row = new QHBoxLayout;
    auto *addBtn = new QPushButton(tr("Add…"));
    auto *removeBtn = new QPushButton(tr("Remove"));
    row->addWidget(addBtn);
    row->addWidget(removeBtn);
    row->addStretch();
    auto *close = new QDialogButtonBox(QDialogButtonBox::Close);
    row->addWidget(close);
    v->addLayout(row);
    resize(760, 260);
    connect(addBtn, &QPushButton::clicked, this, &AudioTracksDialog::add);
    connect(removeBtn, &QPushButton::clicked, this, &AudioTracksDialog::remove);
    connect(close, &QDialogButtonBox::rejected, this, &QDialog::accept);
    connect(m_table, &QTableWidget::itemChanged, this, &AudioTracksDialog::apply);
    reload();
}

void AudioTracksDialog::reload()
{
    m_loading = true;
    const auto &tracks = m_audio->tracks();
    m_table->setRowCount(tracks.size());
    for (int i = 0; i < tracks.size(); ++i) {
        const AudioTrack &t = tracks[i];
        auto *on = new QTableWidgetItem;
        on->setCheckState(t.enabled ? Qt::Checked : Qt::Unchecked);
        m_table->setItem(i, 0, on);
        auto *file = new QTableWidgetItem(QFileInfo(t.path).fileName());
        file->setToolTip(t.path);
        file->setFlags(file->flags() & ~Qt::ItemIsEditable);
        m_table->setItem(i, 1, file);
        auto *fmt = new QTableWidgetItem(t.source ? tr("%1 Hz, %2 ch").arg(t.source->sampleRate()).arg(t.source->channels()) : QString());
        fmt->setFlags(fmt->flags() & ~Qt::ItemIsEditable);
        m_table->setItem(i, 2, fmt);
        m_table->setItem(i, 3, new QTableWidgetItem(t.title));
        m_table->setItem(i, 4, new QTableWidgetItem(t.language));
        m_table->setItem(i, 5, new QTableWidgetItem(QString::number(t.offsetSeconds * 1000.0, 'f', 2)));
    }
    m_loading = false;
}

void AudioTracksDialog::apply()
{
    if (m_loading)
        return;
    auto &tracks = m_audio->tracks();
    for (int i = 0; i < tracks.size() && i < m_table->rowCount(); ++i) {
        AudioTrack &t = tracks[i];
        t.enabled = m_table->item(i, 0)->checkState() == Qt::Checked;
        t.title = m_table->item(i, 3)->text();
        t.language = m_table->item(i, 4)->text();
        bool ok = false;
        const double ms = m_table->item(i, 5)->text().toDouble(&ok);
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

void AudioTracksDialog::remove()
{
    const int row = m_table->currentRow();
    if (row >= 0)
        m_audio->removeTrack(row);
    reload();
}
