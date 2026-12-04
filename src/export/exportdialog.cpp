#include "export/exportdialog.h"

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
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
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtConcurrent>

#include "export/exportplan.h"
#include "export/ffmpegargs.h"
#include "export/ffmpegsink.h"
#include "settings/settingsmodel.h"
#include "settings/stageoptions.h"
#include "widgets/timeline.h"


namespace {

const QStringList kOptionKeys{QStringLiteral("export_profile"), QStringLiteral("export_hwaccel"),
                              QStringLiteral("audio_profile"), QStringLiteral("export_luma_only"),
                              QStringLiteral("export_chapters")};

QString absPath(const QString &p)
{
    return p.isEmpty() ? QString() : QFileInfo(p).absoluteFilePath();
}

// Hide/show a form row (QFormLayout::setRowVisible needs Qt 6.4).
void setFormRowVisible(QFormLayout *form, QWidget *field, bool visible)
{
    if (QWidget *label = form->labelForField(field))
        label->setVisible(visible);
    field->setVisible(visible);
}

} // namespace

ExportDialog::ExportDialog(QWidget *parent) : QDialog(parent)
{
    setWindowTitle(tr("Queue export"));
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
    m_rangeLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(tr("Range:"), m_rangeLabel);
    v->addLayout(form);

    // Key export options, bound to the settings model (see bindSettings()).
    auto *options = new QGroupBox(tr("Options"));
    auto *optForm = new QFormLayout(options);
    m_profile = new QComboBox;
    m_profile->setObjectName(QStringLiteral("export_profile"));
    optForm->addRow(tr("Profile:"), m_profile);
    m_hwaccel = new QComboBox;
    m_hwaccel->setObjectName(QStringLiteral("export_hwaccel"));
    optForm->addRow(tr("Hardware encoder:"), m_hwaccel);
    m_audioProfile = new QComboBox;
    m_audioProfile->setObjectName(QStringLiteral("audio_profile"));
    optForm->addRow(tr("Audio codec:"), m_audioProfile);
    auto *checks = new QHBoxLayout;
    m_lumaOnly = new QCheckBox(tr("Luma only"));
    m_lumaOnly->setObjectName(QStringLiteral("export_luma_only"));
    m_chapters = new QCheckBox(tr("Chapters from markers"));
    m_chapters->setObjectName(QStringLiteral("export_chapters"));
    checks->addWidget(m_lumaOnly);
    checks->addWidget(m_chapters);
    checks->addStretch();
    auto *more = new QPushButton(tr("More export settings…"));
    more->setToolTip(tr("Show all export and audio options in the settings panel"));
    checks->addWidget(more);
    optForm->addRow(checks);
    v->addWidget(options);

    v->addWidget(new QLabel(tr("Audio tracks:")));
    m_tracks = new QTreeWidget;
    m_tracks->setHeaderLabels({tr("Audio track"), tr("Title"), tr("Language"), tr("Offset")});
    m_tracks->setRootIsDecorated(false);
    m_tracks->setMaximumHeight(90);
    m_tracks->hide();
    v->addWidget(m_tracks);
    m_noTracks = new QLabel(tr("No audio tracks — video only"));
    m_noTracks->setEnabled(false); // greyed placeholder
    m_noTracks->setIndent(6);
    v->addWidget(m_noTracks);

    m_queueLabel = new QLabel(tr("Export queue:"));
    v->addWidget(m_queueLabel);
    m_queueTable = new QTableWidget(0, 3);
    m_queueTable->setHorizontalHeaderLabels({tr("Range"), tr("Output"), tr("State")});
    m_queueTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_queueTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_queueTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_queueTable->verticalHeader()->hide();
    m_queueTable->setMaximumHeight(110);
    m_queueTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_queueTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    v->addWidget(m_queueTable);
    m_queueLabel->hide();
    m_queueTable->hide();

    m_progress = new QProgressBar;
    m_progress->setRange(0, 1000);
    m_progress->setFormat(QStringLiteral("%p%"));
    m_progress->hide();
    v->addWidget(m_progress);
    m_status = new QLabel;
    m_status->hide();
    v->addWidget(m_status);

    // ffmpeg command + log, folded away by default.
    m_detailsToggle = new QToolButton;
    m_detailsToggle->setText(tr("Details"));
    m_detailsToggle->setCheckable(true);
    m_detailsToggle->setChecked(false);
    m_detailsToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_detailsToggle->setArrowType(Qt::RightArrow);
    m_detailsToggle->setAutoRaise(true);
    v->addWidget(m_detailsToggle);
    m_details = new QWidget;
    auto *dv = new QVBoxLayout(m_details);
    dv->setContentsMargins(0, 0, 0, 0);
    dv->addWidget(new QLabel(tr("ffmpeg command:")));
    m_command = new QPlainTextEdit;
    m_command->setReadOnly(true);
    m_command->setMaximumHeight(80);
    QFont mono = m_command->font();
    mono.setFamily(QStringLiteral("monospace"));
    mono.setStyleHint(QFont::Monospace);
    m_command->setFont(mono);
    dv->addWidget(m_command);
    dv->addWidget(new QLabel(tr("Log:")));
    m_log = new QPlainTextEdit;
    m_log->setReadOnly(true);
    m_log->setFont(mono);
    m_log->setMinimumHeight(100);
    dv->addWidget(m_log, 1);
    m_details->hide();
    v->addWidget(m_details, 1);
    v->addStretch(0);

    auto *buttons = new QHBoxLayout;
    m_queueAdd = new QPushButton(tr("Add to job queue file"));
    m_queueAdd->setToolTip(tr("Append this export to the job queue file; run it later from the Jobs window or with tape-decode-gui --run-queue"));
    m_addToQueue = new QPushButton(tr("Add to export queue"));
    m_addToQueue->setToolTip(tr("Queue this range and output file in this window; Start runs the queue one export after the other"));
    m_start = new QPushButton(tr("Start"));
    m_start->setToolTip(tr("Run the queued exports (or this one, if nothing is queued) now"));
    m_start->setDefault(true);
    m_cancel = new QPushButton(tr("Cancel export"));
    m_cancel->setEnabled(false);
    auto *close = new QPushButton(tr("Close"));
    buttons->addWidget(m_queueAdd);
    buttons->addStretch();
    buttons->addWidget(m_addToQueue);
    buttons->addWidget(m_start);
    buttons->addWidget(m_cancel);
    buttons->addWidget(close);
    v->addLayout(buttons);
    resize(640, 0); // height: what the (folded) layout needs

    connect(browse, &QPushButton::clicked, this, &ExportDialog::browse);
    connect(more, &QPushButton::clicked, this, &ExportDialog::moreSettingsRequested);
    connect(m_detailsToggle, &QToolButton::toggled, this, [this](bool on) {
        m_detailsToggle->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
        m_details->setVisible(on);
        if (!on)
            resize(width(), sizeHint().height());
    });
    connect(m_queueAdd, &QPushButton::clicked, this, [this] { emit enqueueRequested(m_ctx.range, m_output->text()); });
    connect(m_addToQueue, &QPushButton::clicked, this, &ExportDialog::addToQueue);
    connect(m_start, &QPushButton::clicked, this, &ExportDialog::start);
    connect(m_cancel, &QPushButton::clicked, this, &ExportDialog::cancel);
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    connect(m_output, &QLineEdit::editingFinished, this, &ExportDialog::refresh);
    connect(m_tracks, &QTreeWidget::itemChanged, this, &ExportDialog::refresh);

    auto bindCombo = [this](QComboBox *c) {
        connect(c, qOverload<int>(&QComboBox::activated), this, [this, c](int i) {
            if (m_boundSettings && i >= 0)
                m_boundSettings->setValue(c->objectName(), c->itemData(i).toString());
        });
    };
    bindCombo(m_profile);
    bindCombo(m_hwaccel);
    bindCombo(m_audioProfile);
    for (QCheckBox *c : {m_lumaOnly, m_chapters})
        connect(c, &QCheckBox::toggled, this, [this, c](bool on) {
            if (m_boundSettings)
                m_boundSettings->setValue(c->objectName(), on);
        });
}

ExportDialog::~ExportDialog()
{
    for (const QMetaObject::Connection &c : m_settingsConnections)
        disconnect(c);
    if (m_job)
        m_job->cancel();
}

void ExportDialog::bindSettings(SettingsModel *settings)
{
    if (settings == m_boundSettings)
        return;
    for (const QMetaObject::Connection &c : m_settingsConnections)
        disconnect(c);
    m_settingsConnections.clear();
    m_boundSettings = settings;
    if (settings) {
        m_settingsConnections << connect(settings, &SettingsModel::valueChanged, this, [this](const QString &key, const QString &consumer) {
            if (kOptionKeys.contains(key))
                syncOptions();
            if (consumer == QLatin1String("export") || consumer == QLatin1String("audio") || kOptionKeys.contains(key))
                refresh(); // command preview, container extension
        });
        m_settingsConnections << connect(settings, &SettingsModel::stateChanged, this, &ExportDialog::syncOptions);
        m_settingsConnections << connect(settings, &QObject::destroyed, this, [this] {
            m_boundSettings = nullptr;
            m_settingsConnections.clear();
        });
    }
    syncOptions();
}

void ExportDialog::syncOptions()
{
    SettingsModel *sm = m_boundSettings;
    auto *optForm = qobject_cast<QFormLayout *>(m_profile->parentWidget()->layout());
    auto fillCombo = [sm, optForm](QComboBox *c) {
        const QString key = c->objectName();
        const SettingDef *d = sm ? sm->def(key) : nullptr;
        QSignalBlocker b(c);
        c->clear();
        if (!d) {
            c->setEnabled(false);
            return;
        }
        const QStringList allowed = sm->allowedChoices(key);
        const QString cur = sm->value(key).toString();
        for (int i = 0; i < d->choices.size(); ++i) {
            const QString &choice = d->choices[i];
            if (!allowed.isEmpty() && !allowed.contains(choice) && choice != cur)
                continue;
            c->addItem(i < d->choiceLabels.size() ? d->choiceLabels[i] : choice, choice);
        }
        c->setCurrentIndex(c->findData(cur));
        c->setEnabled(sm->isEnabled(key));
        const QString reason = sm->disabledReason(key);
        c->setToolTip(!sm->isEnabled(key) && !reason.isEmpty() ? reason : d->help);
        if (optForm)
            setFormRowVisible(optForm, c, sm->isVisible(key) && !d->hidden);
    };
    auto syncCheck = [sm](QCheckBox *c) {
        const QString key = c->objectName();
        const SettingDef *d = sm ? sm->def(key) : nullptr;
        QSignalBlocker b(c);
        if (!d) {
            c->setEnabled(false);
            return;
        }
        c->setChecked(sm->flag(key));
        c->setEnabled(sm->isEnabled(key));
        const QString reason = sm->disabledReason(key);
        c->setToolTip(!sm->isEnabled(key) && !reason.isEmpty() ? reason : d->help);
        c->setVisible(sm->isVisible(key) && !d->hidden);
    };
    fillCombo(m_profile);
    fillCombo(m_hwaccel);
    fillCombo(m_audioProfile);
    syncCheck(m_lumaOnly);
    syncCheck(m_chapters);
}

void ExportDialog::setContext(const Context &ctx)
{
    m_ctx = ctx;
    bindSettings(ctx.settings);
    if (!m_running && ctx.spec && ctx.settings) {
        const QString ext = ffmpegargs::containerFor(exportProfilesJson(), ctx.settings->value("export_profile").toString(),
                                                     ctx.spec->videoParams(), ctx.settings->value("export_hwaccel").toString());
        m_output->setText(ctx.suggestedBase + QLatin1Char('.') + (ext.isEmpty() ? QStringLiteral("mkv") : ext));
    }
    {
        QSignalBlocker b(m_tracks);
        m_tracks->clear();
        for (const AudioTrack &t : ctx.tracks) {
            auto *item = new QTreeWidgetItem({QFileInfo(t.path).fileName(), t.title, t.language,
                                              tr("%1 ms").arg(t.offsetSeconds * 1000, 0, 'f', 1)});
            item->setCheckState(0, t.enabled ? Qt::Checked : Qt::Unchecked);
            m_tracks->addTopLevelItem(item);
        }
        m_tracks->setVisible(!ctx.tracks.isEmpty());
        m_noTracks->setVisible(ctx.tracks.isEmpty());
    }
    refresh();
}

QString ExportDialog::outputPath() const
{
    return m_output->text();
}

void ExportDialog::setOutputPath(const QString &path, bool confirmed)
{
    m_output->setText(path);
    if (confirmed)
        m_confirmedPath = absPath(path);
    refresh();
}

bool ExportDialog::outputConfirmed(const QString &path) const
{
    return !m_confirmedPath.isEmpty() && absPath(path) == m_confirmedPath;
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
    if (!m_ctx.spec || !m_ctx.source || !m_ctx.settings)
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
        m_start->setEnabled(!m_running);
        m_addToQueue->setEnabled(true);
        m_queueAdd->setEnabled(!m_running);
        m_start->setToolTip(tr("Run the queued exports (or this one, if nothing is queued) now"));
    } else {
        m_command->setPlainText(tr("Error: %1").arg(err));
        m_start->setEnabled(false);
        m_addToQueue->setEnabled(false);
        m_queueAdd->setEnabled(false);
        m_start->setToolTip(tr("Cannot export: %1").arg(err));
    }
}


void ExportDialog::browse()
{
    const QString ext = QFileInfo(m_output->text()).suffix();
    const QString f = QFileDialog::getSaveFileName(this, tr("Export to"), m_output->text(),
        ext.isEmpty() ? QString() : tr("%1 files (*.%2);;All files (*)").arg(ext.toUpper(), ext));
    if (!f.isEmpty()) {
        QSettings().setValue(QStringLiteral("export/dir"), QFileInfo(f).absolutePath());
        setOutputPath(f, true); // the chooser asked about overwriting
    }
}

void ExportDialog::addToQueue()
{
    const QString output = m_output->text();
    m_queue.push_back({m_ctx.range, output, QStringLiteral("queued"), outputConfirmed(output)});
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
        auto *outItem = new QTableWidgetItem(QFileInfo(q.output).fileName());
        outItem->setToolTip(QDir::toNativeSeparators(q.output));
        m_queueTable->setItem(i, 1, outItem);
        auto *stateItem = new QTableWidgetItem(q.state);
        stateItem->setToolTip(q.state);
        m_queueTable->setItem(i, 2, stateItem);
    }
    const bool any = !m_queue.isEmpty();
    m_queueLabel->setVisible(any);
    m_queueTable->setVisible(any);
}

void ExportDialog::setRunning(bool running)
{
    if (m_running == running)
        return;
    m_running = running;
    m_start->setEnabled(!running);
    m_queueAdd->setEnabled(!running);
    m_cancel->setEnabled(running);
    if (running) {
        m_progress->show();
        m_status->show();
    }
    refresh();
    emit runningChanged(running);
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
    setRunning(true);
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
        setRunning(false);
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
    // Overwriting is asked once: not again for a path the Browse chooser confirmed.
    const bool confirmed = (item.confirmed && absPath(s.outputPath) == absPath(item.output)) || outputConfirmed(s.outputPath);
    if (!confirmed && QFileInfo::exists(s.outputPath)
        && QMessageBox::question(this, tr("Export"), tr("%1 exists. Overwrite?").arg(QDir::toNativeSeparators(s.outputPath)))
               != QMessageBox::Yes) {
        item.state = QStringLiteral("skipped");
        updateQueueTable();
        runNext();
        return;
    }
    item.state = QStringLiteral("running");
    updateQueueTable();
    m_log->appendPlainText(cmd.join(QLatin1Char(' ')));
    m_progress->setValue(0);
    m_status->setText(tr("Starting %1…").arg(QFileInfo(s.outputPath).fileName()));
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
    if (m_job) {
        m_job->cancel();
        m_status->setText(tr("Cancelling…"));
    }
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
    const QString summary = r.ok ? tr("Export finished: %1 frames, %2 audio samples per track in %3 s")
                                       .arg(r.frames).arg(r.audioFrames).arg(r.seconds, 0, 'f', 1)
                                 : tr("Export stopped: %1").arg(r.cancelled ? tr("cancelled") : r.error);
    m_log->appendPlainText(summary);
    m_status->setText(summary);
    if (!r.ok && !r.cancelled && !m_detailsToggle->isChecked())
        m_detailsToggle->setChecked(true); // show the log of a failure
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
