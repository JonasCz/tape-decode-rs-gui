#include "export/exportdialog.h"

#include <QCloseEvent>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTableWidget>
#include <QThread>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtConcurrent>

#include "export/exportplan.h"
#include "export/ffmpegargs.h"
#include "export/ffmpegsink.h"
#include "settings/settingsmodel.h"
#include "settings/stageoptions.h"
#include "widgets/timeline.h"


ExportDialog::ExportDialog(QWidget *parent) : QDialog(parent)
{
    setWindowTitle(tr("Export"));
    setModal(false);
    auto *v = new QVBoxLayout(this);
    auto *form = new QFormLayout;
    m_output = new QLineEdit;
    auto *browse = new QPushButton(tr("Browse…"));
    auto *row = new QHBoxLayout;
    row->addWidget(m_output, 1);
    row->addWidget(browse);
    form->addRow(tr("Output file:"), row);
    m_rangeLabel = new QLabel;
    form->addRow(tr("Range:"), m_rangeLabel);
    m_profileLabel = new QLabel;
    m_profileLabel->setWordWrap(true);
    form->addRow(tr("Profile:"), m_profileLabel);
    v->addLayout(form);

    m_tracks = new QTreeWidget;
    m_tracks->setHeaderLabels({tr("Audio track"), tr("Title"), tr("Language"), tr("Offset")});
    m_tracks->setRootIsDecorated(false);
    m_tracks->setMaximumHeight(90);
    v->addWidget(m_tracks);

    v->addWidget(new QLabel(tr("ffmpeg command:")));
    m_command = new QPlainTextEdit;
    m_command->setReadOnly(true);
    m_command->setMaximumHeight(90);
    QFont mono = m_command->font();
    mono.setFamily(QStringLiteral("monospace"));
    mono.setStyleHint(QFont::Monospace);
    m_command->setFont(mono);
    v->addWidget(m_command);

    v->addWidget(new QLabel(tr("Exports run in this window:")));
    m_queueTable = new QTableWidget(0, 3);
    m_queueTable->setHorizontalHeaderLabels({tr("Range"), tr("Output"), tr("State")});
    m_queueTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_queueTable->verticalHeader()->hide();
    m_queueTable->setMaximumHeight(110);
    m_queueTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    v->addWidget(m_queueTable);

    m_progress = new QProgressBar;
    m_progress->setRange(0, 1000);
    v->addWidget(m_progress);
    m_status = new QLabel;
    v->addWidget(m_status);
    m_log = new QPlainTextEdit;
    m_log->setReadOnly(true);
    m_log->setFont(mono);
    v->addWidget(m_log, 1);

    auto *buttons = new QHBoxLayout;
    m_queueAdd = new QPushButton(tr("Add to job queue"));
    m_queueAdd->setToolTip(tr("Append this export to the job queue file; run it from the Jobs window or with tape-decode-gui --run-queue"));
    m_start = new QPushButton(tr("Export"));
    m_start->setDefault(true);
    m_cancel = new QPushButton(tr("Cancel export"));
    m_cancel->setEnabled(false);
    auto *close = new QPushButton(tr("Close"));
    buttons->addWidget(m_queueAdd);
    buttons->addStretch();
    buttons->addWidget(m_start);
    buttons->addWidget(m_cancel);
    buttons->addWidget(close);
    v->addLayout(buttons);
    resize(820, 680);

    connect(browse, &QPushButton::clicked, this, &ExportDialog::browse);
    connect(m_queueAdd, &QPushButton::clicked, this, [this] { emit enqueueRequested(m_ctx.range, m_output->text()); });
    connect(m_start, &QPushButton::clicked, this, &ExportDialog::start);
    connect(m_cancel, &QPushButton::clicked, this, &ExportDialog::cancel);
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    connect(m_output, &QLineEdit::editingFinished, this, &ExportDialog::refresh);
    connect(m_tracks, &QTreeWidget::itemChanged, this, &ExportDialog::refresh);
}

ExportDialog::~ExportDialog()
{
    if (m_job)
        m_job->cancel();
}

void ExportDialog::setContext(const Context &ctx)
{
    m_ctx = ctx;
    const QString ext = ffmpegargs::containerFor(exportProfilesJson(), ctx.settings->value("export_profile").toString(),
                                                 ctx.spec->videoParams(), ctx.settings->value("export_hwaccel").toString());
    if (m_output->text().isEmpty() || !m_running)
        m_output->setText(ctx.suggestedBase + QLatin1Char('.') + (ext.isEmpty() ? QStringLiteral("mkv") : ext));
    {
        QSignalBlocker b(m_tracks);
        m_tracks->clear();
        for (const AudioTrack &t : ctx.tracks) {
            auto *item = new QTreeWidgetItem({QFileInfo(t.path).fileName(), t.title, t.language,
                                              tr("%1 ms").arg(t.offsetSeconds * 1000, 0, 'f', 1)});
            item->setCheckState(0, t.enabled ? Qt::Checked : Qt::Unchecked);
            m_tracks->addTopLevelItem(item);
        }
    }
    refresh();
}

QString ExportDialog::outputPath() const
{
    return m_output->text();
}

void ExportDialog::setOutputPath(const QString &path)
{
    m_output->setText(path);
    refresh();
}

QVector<bool> ExportDialog::trackEnabled() const
{
    QVector<bool> out;
    for (int i = 0; i < m_tracks->topLevelItemCount(); ++i)
        out << (m_tracks->topLevelItem(i)->checkState(0) == Qt::Checked);
    return out;
}

void ExportDialog::refresh()
{
    if (!m_ctx.spec)
        return;
    const double rf = m_ctx.source->rfHz();
    const quint64 out = m_ctx.range.out ? m_ctx.range.out : m_ctx.source->lengthSamples();
    m_rangeLabel->setText(tr("%1 – %2  (%3 s, ≈%4 frames)")
                              .arg(Timeline::formatTime(m_ctx.range.in, rf), Timeline::formatTime(out, rf))
                              .arg(double(out - m_ctx.range.in) / rf, 0, 'f', 2)
                              .arg(qRound64(double(out - m_ctx.range.in) / (2 * m_ctx.spec->videoParams().rfSamplesPerField))));
    ExportSettings s;
    QStringList cmd;
    QString err;
    if (prepareExport(m_ctx, m_ctx.range, m_output->text(), trackEnabled(), &s, &cmd, &err)) {
        if (s.outputPath != m_output->text())
            m_output->setText(s.outputPath); // the profile decides the container extension
        m_command->setPlainText(cmd.join(QLatin1Char(' ')));
        m_profileLabel->setText(m_ctx.settings->value("export_profile").toString());
        m_start->setEnabled(!m_running);
    } else {
        m_command->setPlainText(tr("Error: %1").arg(err));
        m_start->setEnabled(false);
    }
}


void ExportDialog::browse()
{
    const QString f = QFileDialog::getSaveFileName(this, tr("Export to"), m_output->text());
    if (!f.isEmpty()) {
        QSettings().setValue(QStringLiteral("export/dir"), QFileInfo(f).absolutePath());
        m_output->setText(f);
        refresh();
    }
}

void ExportDialog::addToQueue()
{
    m_queue.push_back({m_ctx.range, m_output->text(), QStringLiteral("queued")});
    updateQueueTable();
}

void ExportDialog::updateQueueTable()
{
    m_queueTable->setRowCount(m_queue.size());
    const double rf = m_ctx.source ? m_ctx.source->rfHz() : 40e6;
    for (int i = 0; i < m_queue.size(); ++i) {
        const QueueItem &q = m_queue[i];
        m_queueTable->setItem(i, 0, new QTableWidgetItem(tr("%1 – %2").arg(Timeline::formatTime(q.range.in, rf),
                                                                                q.range.out ? Timeline::formatTime(q.range.out, rf) : tr("end"))));
        m_queueTable->setItem(i, 1, new QTableWidgetItem(q.output));
        m_queueTable->setItem(i, 2, new QTableWidgetItem(q.state));
    }
}

void ExportDialog::start()
{
    if (m_running)
        return;
    bool anyQueued = false;
    for (const QueueItem &q : m_queue)
        anyQueued |= q.state == QLatin1String("queued");
    if (!anyQueued)
        addToQueue();
    m_running = true;
    emit runningChanged(true);
    m_start->setEnabled(false);
    m_queueAdd->setEnabled(false);
    m_cancel->setEnabled(true);
    runNext();
}

void ExportDialog::runNext()
{
    m_current = -1;
    for (int i = 0; i < m_queue.size(); ++i)
        if (m_queue[i].state == QLatin1String("queued")) {
            m_current = i;
            break;
        }
    if (m_current < 0) {
        m_running = false;
        emit runningChanged(false);
        m_start->setEnabled(true);
        m_queueAdd->setEnabled(true);
        m_cancel->setEnabled(false);
        return;
    }
    QueueItem &item = m_queue[m_current];
    ExportSettings s;
    QStringList cmd;
    QString err;
    if (!prepareExport(m_ctx, item.range, item.output, trackEnabled(), &s, &cmd, &err)) {
        item.state = tr("failed: %1").arg(err);
        updateQueueTable();
        runNext();
        return;
    }
    if (QFileInfo::exists(s.outputPath)
        && QMessageBox::question(this, tr("Export"), tr("%1 exists. Overwrite?").arg(s.outputPath)) != QMessageBox::Yes) {
        item.state = QStringLiteral("skipped");
        updateQueueTable();
        runNext();
        return;
    }
    item.state = QStringLiteral("running");
    updateQueueTable();
    m_log->appendPlainText(cmd.join(QLatin1Char(' ')));
    m_progress->setValue(0);
    m_job = std::make_shared<ExportJob>(m_ctx.source, m_ctx.spec, s);
    connect(m_job.get(), &ExportJob::progress, this, [this](double f, qint64 frames, double fps) {
        m_progress->setValue(int(f * 1000));
        const double left = f > 0.01 && fps > 0 ? frames / fps * (1 - f) / f : -1;
        m_status->setText(tr("%1 frames · %2 fps%3").arg(frames).arg(fps, 0, 'f', 1)
                              .arg(left >= 0 ? tr(" · ~%1 s left").arg(left, 0, 'f', 0) : QString()));
    }, Qt::QueuedConnection);
    connect(m_job.get(), &ExportJob::message, m_log, &QPlainTextEdit::appendPlainText, Qt::QueuedConnection);
    std::shared_ptr<ExportJob> job = m_job;
    QPointer<ExportDialog> self(this);
    QThread *thread = QThread::create([job, self] {
        const ExportResult r = job->run();
        QMetaObject::invokeMethod(qApp, [self, r] {
            if (self)
                self->finished(r);
        }, Qt::QueuedConnection);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void ExportDialog::cancel()
{
    if (m_job)
        m_job->cancel();
    for (QueueItem &q : m_queue)
        if (q.state == QLatin1String("queued"))
            q.state = QStringLiteral("cancelled");
    updateQueueTable();
}

void ExportDialog::finished(const ExportResult &r)
{
    if (m_current >= 0 && m_current < m_queue.size()) {
        QueueItem &item = m_queue[m_current];
        if (r.ok)
            item.state = tr("done (%1 frames, %2 s)").arg(r.frames).arg(r.seconds, 0, 'f', 1);
        else if (r.cancelled)
            item.state = QStringLiteral("cancelled");
        else
            item.state = tr("failed: %1").arg(r.error);
    }
    if (!r.ffmpegLog.trimmed().isEmpty())
        m_log->appendPlainText(r.ffmpegLog.right(4000));
    m_log->appendPlainText(r.ok ? tr("Export finished: %1 frames, %2 audio samples per track in %3 s")
                                      .arg(r.frames).arg(r.audioFrames).arg(r.seconds, 0, 'f', 1)
                                : tr("Export stopped: %1").arg(r.cancelled ? tr("cancelled") : r.error));
    m_progress->setValue(r.ok ? 1000 : m_progress->value());
    updateQueueTable();
    m_job.reset();
    runNext();
}

void ExportDialog::closeEvent(QCloseEvent *e)
{
    if (m_running
        && QMessageBox::question(this, tr("Export"), tr("An export is running. Cancel it?")) != QMessageBox::Yes) {
        e->ignore();
        return;
    }
    cancel();
    QDialog::closeEvent(e);
}
