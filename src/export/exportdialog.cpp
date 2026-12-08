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
#include <QMap>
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

#include "export/diskspace.h"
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

// File-name-safe range timecode: 01m02s, 1h01m02s.
QString fileTimecode(quint64 sample, double rf)
{
    const qint64 t = rf > 0 ? qint64(double(sample) / rf) : 0;
    const qint64 h = t / 3600, m = t / 60 % 60, sec = t % 60;
    const QString ms = QStringLiteral("%1m%2s").arg(m, 2, 10, QLatin1Char('0')).arg(sec, 2, 10, QLatin1Char('0'));
    return h > 0 ? QStringLiteral("%1h").arg(h) + ms : ms;
}

bool isFinalState(const QString &state)
{
    return !(state == QLatin1String("queued") || state == QLatin1String("running") || state.startsWith(QLatin1String("paused")));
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
    m_rangeLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(tr("Range:"), m_rangeLabel);
    m_estimate = new QLabel;
    m_estimate->setObjectName(QStringLiteral("estimate"));
    m_estimate->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_estimate->setWordWrap(true);
    m_estimate->setToolTip(tr("Rough estimate of the output size (frames × picture size × a typical rate of the codec, "
                              "plus audio) and the free space on the output disk"));
    form->addRow(tr("Estimated size:"), m_estimate);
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
    auto *more = new QPushButton(tr("More Export Settings…"));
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
    m_queueTable = new QTableWidget(0, 5);
    m_queueTable->setHorizontalHeaderLabels({tr("Range"), tr("Duration"), tr("Output"), tr("Size (est.)"), tr("State")});
    for (int c : {0, 1, 3, 4})
        m_queueTable->horizontalHeader()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
    m_queueTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_queueTable->verticalHeader()->hide();
    m_queueTable->verticalHeader()->setDefaultSectionSize(m_queueTable->fontMetrics().height() + 8);
    m_queueTable->setMaximumHeight(m_queueTable->fontMetrics().height() * 9);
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
    m_status->setWordWrap(true);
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
    m_queueAdd = new QPushButton(tr("Add to Job Queue File"));
    m_queueAdd->setToolTip(tr("Append this export to the job queue file; run it later from the Jobs window or with tape-decode-gui --run-queue"));
    m_addToQueue = new QPushButton(tr("Add to Export Queue"));
    m_addToQueue->setToolTip(tr("Queue this range and output file in this window; Start runs the queue one export after the other"));
    m_start = new QPushButton(tr("Start"));
    m_start->setToolTip(tr("Run the queued exports (or this one, if nothing is queued) now"));
    m_start->setDefault(true);
    m_cancel = new QPushButton(tr("Cancel Export"));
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
    connect(m_queueAdd, &QPushButton::clicked, this, [this] {
        ExportSettings s;
        QString err;
        if (!m_ctx.spec || !prepareExport(m_ctx, m_ctx.range, m_output->text(), trackEnabled(), &s, nullptr, &err))
            return;
        if (!diskspace::confirmSpace(this, s.reportInfo.estimatedBytes, QFileInfo(s.outputPath).absolutePath()))
            return;
        emit enqueueRequested(m_ctx.range, s.outputPath);
        // The next suggestion must not reuse this name.
        m_jobFileOutputs << absPath(s.outputPath);
        if (m_autoOutput)
            refresh();
    });
    connect(m_addToQueue, &QPushButton::clicked, this, [this] { addToQueue(); });
    connect(m_output, &QLineEdit::textEdited, this, [this] { m_autoOutput = false; });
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
    disconnect(m_timelineConnection);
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
        c->setChecked(sm->effectiveFlag(key));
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
    if (m_timeline != ctx.timeline) {
        disconnect(m_timelineConnection);
        m_timeline = ctx.timeline;
        if (m_timeline)
            m_timelineConnection = connect(m_timeline, &Timeline::inOutChanged, this, &ExportDialog::followTimeline);
    }
    if (m_timeline) {
        m_ctx.range.in = m_timeline->hasIn() ? m_timeline->inPoint() : 0;
        m_ctx.range.out = m_timeline->hasOut() ? m_timeline->outPoint() : 0;
    }
    bindSettings(ctx.settings);
    if (!m_running && ctx.spec && ctx.settings) {
        m_autoOutput = true;
        m_output->setText(suggestOutput(QFileInfo(ctx.suggestedBase).absolutePath()));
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
    m_autoOutput = !confirmed;
    if (confirmed)
        m_confirmedPath = absPath(path);
    refresh();
}

void ExportDialog::followTimeline()
{
    if (!m_timeline)
        return;
    m_ctx.range.in = m_timeline->hasIn() ? m_timeline->inPoint() : 0;
    m_ctx.range.out = m_timeline->hasOut() ? m_timeline->outPoint() : 0;
    refresh();
}

int ExportDialog::queueIndexOf(const QString &path) const
{
    const QString a = absPath(path);
    for (int i = 0; i < m_queue.size(); ++i)
        if (absPath(m_queue[i].output) == a)
            return i;
    return -1;
}

QString ExportDialog::uniquePath(const QString &path) const
{
    const QFileInfo fi(path);
    const QString dir = fi.absolutePath(), stem = fi.completeBaseName(), ext = fi.suffix();
    auto taken = [this](const QString &p) {
        return queueIndexOf(p) >= 0 || m_jobFileOutputs.contains(absPath(p)) || QFileInfo::exists(p);
    };
    QString candidate = fi.absoluteFilePath();
    for (int n = 2; taken(candidate) && n < 10000; ++n)
        candidate = QDir(dir).filePath(QStringLiteral("%1_%2%3").arg(stem).arg(n).arg(ext.isEmpty() ? QString() : QLatin1Char('.') + ext));
    return candidate;
}

QString ExportDialog::suggestOutput(const QString &dir) const
{
    if (!m_ctx.spec || !m_ctx.settings || !m_ctx.source)
        return m_output->text();
    const QString ext = ffmpegargs::containerFor(exportProfilesJson(), m_ctx.settings->value("export_profile").toString(),
                                                 m_ctx.spec->videoParams(), m_ctx.settings->value("export_hwaccel").toString());
    QString stem = QFileInfo(m_ctx.suggestedBase).fileName();
    if (stem.isEmpty())
        stem = QStringLiteral("export");
    if (m_ctx.range.in || m_ctx.range.out) {
        const double rf = m_ctx.source->rfHz();
        const quint64 out = m_ctx.range.out ? m_ctx.range.out : m_ctx.source->lengthSamples();
        stem += QLatin1Char('_') + fileTimecode(m_ctx.range.in, rf) + QLatin1Char('-') + fileTimecode(out, rf);
    }
    const QString d = dir.isEmpty() ? QFileInfo(m_ctx.suggestedBase).absolutePath() : dir;
    return uniquePath(QDir(d).filePath(stem + QLatin1Char('.') + (ext.isEmpty() ? QStringLiteral("mkv") : ext)));
}

void ExportDialog::updateEstimate(qint64 current, const QString &currentOutput)
{
    // This export, plus what is still queued (per output volume).
    const QString dir = QFileInfo(currentOutput).absolutePath();
    const qint64 free = diskspace::freeBytes(dir);
    const QString root = diskspace::volumeRoot(dir);
    QString text = current >= 0 ? tr("≈ %1").arg(diskspace::formatBytes(double(current))) : tr("unknown");
    if (free >= 0)
        text += tr(", %1 free on %2").arg(diskspace::formatBytes(double(free)), root);
    qint64 queued = 0;
    int n = 0;
    for (const QueueItem &q : m_queue)
        if (q.state == QLatin1String("queued")) {
            queued += q.settings.reportInfo.estimatedBytes;
            ++n;
        }
    bool tooBig = free >= 0 && current > free;
    if (n > 0) {
        text += tr(" · queued: ≈ %1 for %n export(s)", nullptr, n).arg(diskspace::formatBytes(double(queued)));
        tooBig |= free >= 0 && queued > free;
    }
    if (tooBig)
        text += tr(" — more than the free space");
    m_estimate->setText(text);
    m_estimate->setStyleSheet(tooBig ? QStringLiteral("color: #d03c3c;") : QString());
}

bool ExportDialog::confirmQueueSpace()
{
    // Total of the queued exports per output volume.
    QMap<QString, QPair<qint64, int>> perVolume; // root -> (bytes, count)
    QMap<QString, QString> dirOf;
    for (const QueueItem &q : m_queue) {
        if (q.state != QLatin1String("queued"))
            continue;
        const QString dir = QFileInfo(q.settings.outputPath).absolutePath();
        const QString root = diskspace::volumeRoot(dir);
        perVolume[root].first += q.settings.reportInfo.estimatedBytes;
        perVolume[root].second += 1;
        dirOf[root] = dir;
    }
    for (auto it = perVolume.cbegin(); it != perVolume.cend(); ++it)
        if (!diskspace::confirmSpace(this, it.value().first, dirOf[it.key()],
                                     tr("The %n queued export(s)", nullptr, it.value().second)))
            return false;
    return true;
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
    if (m_autoOutput) // follow the range / profile, avoid collisions
        m_output->setText(suggestOutput(QFileInfo(m_output->text()).absolutePath()));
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
        updateEstimate(s.reportInfo.estimatedBytes, s.outputPath);
        m_start->setEnabled(!m_running);
        m_addToQueue->setEnabled(true);
        m_queueAdd->setEnabled(!m_running);
        m_start->setToolTip(tr("Run the queued exports (or this one, if nothing is queued) now"));
    } else {
        m_command->setPlainText(tr("Error: %1").arg(err));
        updateEstimate(-1, m_output->text());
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

bool ExportDialog::addToQueue()
{
    if (!m_ctx.spec || !m_ctx.source || !m_ctx.settings)
        return false;
    const QString output = m_output->text();
    ExportSettings s;
    QStringList cmd;
    QString err;
    if (!prepareExport(m_ctx, m_ctx.range, output, trackEnabled(), &s, &cmd, &err)) {
        QMessageBox::warning(this, tr("Add to Export Queue"), tr("Cannot export: %1").arg(err));
        return false;
    }
    const int dup = queueIndexOf(s.outputPath);
    if (dup >= 0) {
        // Same output as a queued export: rename (our suggestion) or ask.
        const QString alt = uniquePath(s.outputPath);
        if (!m_autoOutput) {
            QMessageBox box(QMessageBox::Warning, tr("Add to Export Queue"),
                            tr("Export %1 in the queue already writes %2.").arg(dup + 1).arg(QDir::toNativeSeparators(s.outputPath)),
                            QMessageBox::NoButton, this);
            box.setInformativeText(tr("Two exports cannot write the same file. Add this one as %1 instead?")
                                       .arg(QFileInfo(alt).fileName()));
            QPushButton *rename = box.addButton(tr("Rename to %1").arg(QFileInfo(alt).fileName()), QMessageBox::AcceptRole);
            QPushButton *cancel = box.addButton(QMessageBox::Cancel);
            box.setDefaultButton(rename);
            box.setEscapeButton(cancel);
            box.exec();
            if (box.clickedButton() != rename) {
                m_status->setText(tr("Not added: %1 is already in the export queue.").arg(QFileInfo(s.outputPath).fileName()));
                m_status->show();
                return false;
            }
        }
        if (!prepareExport(m_ctx, m_ctx.range, alt, trackEnabled(), &s, &cmd, &err)) {
            QMessageBox::warning(this, tr("Add to Export Queue"), tr("Cannot export: %1").arg(err));
            return false;
        }
        m_status->setText(tr("Output renamed to %1: the queue already writes %2.")
                              .arg(QFileInfo(s.outputPath).fileName(), QFileInfo(output).fileName()));
        m_status->show();
    }
    QueueItem item;
    item.range = m_ctx.range;
    item.output = s.outputPath;
    item.state = QStringLiteral("queued");
    item.confirmed = outputConfirmed(s.outputPath);
    item.settings = s;
    item.command = cmd;
    m_queue.push_back(item);
    updateQueueTable();
    // Next suggestion: a fresh name (the range may change before the next add).
    m_autoOutput = true;
    refresh();
    return true;
}

void ExportDialog::updateQueueTable()
{
    m_queueTable->setRowCount(m_queue.size());
    const double rf = m_ctx.source ? m_ctx.source->rfHz() : 40e6;
    for (int i = 0; i < m_queue.size(); ++i) {
        const QueueItem &q = m_queue[i];
        const quint64 out = q.range.out ? q.range.out : (m_ctx.source ? m_ctx.source->lengthSamples() : 0);
        m_queueTable->setItem(i, 0, new QTableWidgetItem(tr("%1 – %2").arg(Timeline::formatTime(q.range.in, rf),
                                                                                q.range.out ? Timeline::formatTime(q.range.out, rf) : tr("end"))));
        m_queueTable->setItem(i, 1, new QTableWidgetItem(out > q.range.in ? Timeline::formatTime(out - q.range.in, rf) : QString()));
        auto *outItem = new QTableWidgetItem(QFileInfo(q.output).fileName());
        outItem->setToolTip(QDir::toNativeSeparators(q.output));
        m_queueTable->setItem(i, 2, outItem);
        m_queueTable->setItem(i, 3, new QTableWidgetItem(tr("≈ %1").arg(diskspace::formatBytes(double(q.settings.reportInfo.estimatedBytes)))));
        auto *stateItem = new QTableWidgetItem(q.state);
        stateItem->setToolTip(q.state);
        m_queueTable->setItem(i, 4, stateItem);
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
    if (!anyQueued && !addToQueue())
        return;
    if (!confirmQueueSpace())
        return;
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
    // Prepared when added: the range, options and tracks of that moment.
    const ExportSettings s = item.settings;
    const QStringList cmd = item.command;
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
    m_progress->setFormat(QStringLiteral("%p%"));
    connect(m_job.get(), &ExportJob::progress, this, [this](double f, qint64 frames, double fps) {
        m_progress->setValue(int(f * 1000));
        const double left = f > 0.01 && fps > 0 ? frames / fps * (1 - f) / f : -1;
        m_status->setText(tr("%1 frames · %2 fps%3").arg(frames).arg(fps, 0, 'f', 1)
                              .arg(left >= 0 ? tr(" · ~%1 s left").arg(left, 0, 'f', 0) : QString()));
    }, Qt::QueuedConnection);
    connect(m_job.get(), &ExportJob::message, m_log, &QPlainTextEdit::appendPlainText, Qt::QueuedConnection);
    const int index = m_current;
    connect(m_job.get(), &ExportJob::pausedChanged, this, [this, index](bool paused, const QString &msg) {
        if (index < m_queue.size() && !isFinalState(m_queue[index].state)) {
            m_queue[index].state = paused ? tr("paused (low disk space)") : QStringLiteral("running");
            updateQueueTable();
        }
        m_progress->setFormat(paused ? tr("Paused – %p%") : QStringLiteral("%p%"));
        m_status->setText(msg);
    }, Qt::QueuedConnection);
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
    m_progress->setFormat(QStringLiteral("%p%"));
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
