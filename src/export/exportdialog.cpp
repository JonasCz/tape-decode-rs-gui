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
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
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

    // The export settings (groups Export Video / Export Audio), bound to the
    // settings model (see bindSettings()); the settings panel does not show them.
    auto *groups = new QHBoxLayout;
    auto *video = new QGroupBox(tr("Video"));
    auto *videoForm = new QFormLayout(video);
    addOption(videoForm, QStringLiteral("export_profile"), tr("Profile:"), OptionKind::Combo);
    addOption(videoForm, QStringLiteral("export_hwaccel"), tr("Hardware encoder:"), OptionKind::Combo);
    addOption(videoForm, QStringLiteral("export_field_order"), tr("Field order:"), OptionKind::Combo);
    addOption(videoForm, QStringLiteral("export_black_level"), tr("Black level:"), OptionKind::Combo);
    addOption(videoForm, QStringLiteral("export_luma_only"), tr("Luma only"), OptionKind::Check);
    addOption(videoForm, QStringLiteral("export_luma_4fsc"), tr("Raw 4fsc luma"), OptionKind::Check);
    addOption(videoForm, QStringLiteral("export_anamorphic"), tr("Anamorphic (16:9)"), OptionKind::Check);
    // Markers are hidden for now: keep the option (other code syncs it) but don't show it.
    addOption(nullptr, QStringLiteral("export_chapters"), tr("Chapters from markers"), OptionKind::Check);
    groups->addWidget(video, 1);
    auto *audio = new QGroupBox(tr("Audio"));
    auto *audioForm = new QFormLayout(audio);
    addOption(audioForm, QStringLiteral("audio_profile"), tr("Codec:"), OptionKind::Combo);
    // Shown for FLAC and PCM only (AAC has no bit depth).
    addOption(audioForm, QStringLiteral("audio_bits"), tr("Bit depth:"), OptionKind::Combo);
    addOption(audioForm, QStringLiteral("audio_rate"), tr("Sample rate:"), OptionKind::Spin);
    groups->addWidget(audio, 1);
    v->addLayout(groups);
    auto *output = new QGroupBox(tr("Output"));
    auto *outputForm = new QFormLayout(output);
    addOption(outputForm, QStringLiteral("export_no_signal"), tr("No-signal stretches:"), OptionKind::Combo);
    addOption(outputForm, QStringLiteral("export_extra_filters"), tr("Extra video filters:"), OptionKind::Line);
    addOption(outputForm, QStringLiteral("export_metadata"), tr("Metadata:"), OptionKind::Line);
    addOption(outputForm, QStringLiteral("export_side_tbc"), tr("Also write .tbc + .tbc.json"), OptionKind::Check);
    auto *prefsNote = new QLabel(tr("Threads, the ffmpeg executable and the low-space pause are in Preferences ▸ Export."));
    prefsNote->setWordWrap(true);
    prefsNote->setEnabled(false); // greyed note
    outputForm->addRow(prefsNote);
    v->addWidget(output);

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
    m_queueAdd = new QPushButton(tr("Add to Job Queue"));
    m_queueAdd->setToolTip(tr("Append this export to the job queue file; run it later from the Jobs window or with tape-decode-gui --run-queue"));
    auto *queueView = new QPushButton(tr("View Job Queue"));
    queueView->setToolTip(tr("Open the Jobs window"));
    m_start = new QPushButton(tr("Export"));
    m_start->setToolTip(tr("Run this export now"));
    m_start->setDefault(true);
    m_cancel = new QPushButton(tr("Cancel Export"));
    m_cancel->setEnabled(false);
    auto *close = new QPushButton(tr("Close"));
    buttons->addWidget(m_queueAdd);
    buttons->addWidget(queueView);
    buttons->addStretch();
    buttons->addWidget(m_start);
    buttons->addWidget(m_cancel);
    buttons->addWidget(close);
    v->addLayout(buttons);
    resize(640, 0); // height: what the (folded) layout needs

    connect(browse, &QPushButton::clicked, this, &ExportDialog::browse);
    connect(m_detailsToggle, &QToolButton::toggled, this, [this](bool on) {
        m_detailsToggle->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
        m_details->setVisible(on);
        if (!on)
            resize(width(), sizeHint().height());
    });
    connect(queueView, &QPushButton::clicked, this, &ExportDialog::viewQueueRequested);
    connect(m_queueAdd, &QPushButton::clicked, this, [this] {
        ExportSettings s;
        QString err;
        if (!m_ctx.spec || !prepareExport(m_ctx, m_ctx.range, m_output->text(), trackEnabled(), &s, nullptr, &err))
            return;
        if (!diskspace::confirmSpace(this, s.estimatedBytes, QFileInfo(s.outputPath).absolutePath()))
            return;
        emit enqueueRequested(m_ctx.range, s.outputPath);
        // The next suggestion must not reuse this name.
        m_jobFileOutputs << absPath(s.outputPath);
        if (m_autoOutput)
            refresh();
    });
    connect(m_output, &QLineEdit::textEdited, this, [this] { m_autoOutput = false; });
    connect(m_start, &QPushButton::clicked, this, &ExportDialog::start);
    connect(m_cancel, &QPushButton::clicked, this, &ExportDialog::cancel);
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    connect(m_output, &QLineEdit::editingFinished, this, &ExportDialog::refresh);
    connect(m_tracks, &QTreeWidget::itemChanged, this, &ExportDialog::refresh);
}

void ExportDialog::addOption(QFormLayout *form, const QString &key, const QString &label, OptionKind kind)
{
    QWidget *w = nullptr;
    switch (kind) {
    case OptionKind::Combo: {
        auto *c = new QComboBox;
        connect(c, qOverload<int>(&QComboBox::activated), this, [this, c](int i) {
            if (m_boundSettings && i >= 0)
                m_boundSettings->setValue(c->objectName(), c->itemData(i).toString());
        });
        w = c;
        break;
    }
    case OptionKind::Check: {
        auto *c = new QCheckBox(label);
        connect(c, &QCheckBox::toggled, this, [this, c](bool on) {
            if (m_boundSettings)
                m_boundSettings->setValue(c->objectName(), on);
        });
        w = c;
        break;
    }
    case OptionKind::Line: {
        auto *e = new QLineEdit;
        e->setClearButtonEnabled(true);
        connect(e, &QLineEdit::editingFinished, this, [this, e] {
            if (m_boundSettings && m_boundSettings->value(e->objectName()).toString() != e->text())
                m_boundSettings->setValue(e->objectName(), e->text());
        });
        w = e;
        break;
    }
    case OptionKind::Spin: {
        auto *sp = new QSpinBox;
        sp->setKeyboardTracking(false);
        sp->setRange(0, 1000000);
        connect(sp, qOverload<int>(&QSpinBox::valueChanged), this, [this, sp](int value) {
            if (m_boundSettings)
                m_boundSettings->setValue(sp->objectName(), value);
        });
        w = sp;
        break;
    }
    }
    w->setObjectName(key);
    if (!form) { // kept, never shown
        w->setParent(this);
        w->hide();
    } else if (kind == OptionKind::Check) {
        form->addRow(w);
    } else {
        form->addRow(label, w);
    }
    m_options.push_back({key, kind, w, form});
}

bool ExportDialog::hasOption(const QString &key) const
{
    for (const Option &o : m_options)
        if (o.key == key)
            return true;
    return false;
}

ExportDialog::~ExportDialog()
{
    for (const QMetaObject::Connection &c : m_settingsConnections)
        disconnect(c);
    disconnect(m_timelineConnection);
    // ~QWidget deletes the children after this object's members are gone: a
    // signal they send on the way (the output field's editingFinished on focus
    // loss) must not reach refresh().
    for (QObject *child : findChildren<QObject *>())
        child->disconnect(this);
    if (m_job)
        m_job->cancel();
    if (m_thread)
        m_thread->wait(); // the export thread must not outlive the window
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
            const bool option = hasOption(key);
            if (option)
                syncOptions();
            if (consumer == QLatin1String("export") || consumer == QLatin1String("audio") || option)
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
    // The bit depth applies to FLAC and PCM, not to AAC.
    const QString codec = sm ? exportAudioCodec(*sm) : QString();
    for (const Option &o : std::as_const(m_options)) {
        const SettingDef *d = sm ? sm->def(o.key) : nullptr;
        QSignalBlocker b(o.widget);
        if (!d) {
            if (auto *c = qobject_cast<QComboBox *>(o.widget))
                c->clear();
            o.widget->setEnabled(false);
            continue;
        }
        const bool enabled = sm->isEnabled(o.key);
        const QString reason = sm->disabledReason(o.key);
        o.widget->setEnabled(enabled);
        o.widget->setToolTip(!enabled && !reason.isEmpty() ? reason : d->help);
        switch (o.kind) {
        case OptionKind::Combo: {
            auto *c = static_cast<QComboBox *>(o.widget);
            c->clear();
            const QStringList allowed = sm->allowedChoices(o.key);
            const QString cur = sm->value(o.key).toString();
            for (int i = 0; i < d->choices.size(); ++i) {
                const QString &choice = d->choices[i];
                if (!allowed.isEmpty() && !allowed.contains(choice) && choice != cur)
                    continue;
                c->addItem(i < d->choiceLabels.size() ? d->choiceLabels[i] : choice, choice);
            }
            c->setCurrentIndex(c->findData(cur));
            break;
        }
        case OptionKind::Check:
            static_cast<QCheckBox *>(o.widget)->setChecked(sm->effectiveFlag(o.key));
            break;
        case OptionKind::Line: {
            auto *e = static_cast<QLineEdit *>(o.widget);
            const QString text = sm->value(o.key).toString();
            if (!e->hasFocus() && e->text() != text) // not while the user is typing
                e->setText(text);
            break;
        }
        case OptionKind::Spin: {
            auto *sp = static_cast<QSpinBox *>(o.widget);
            if (d->hasRange)
                sp->setRange(int(d->min), int(d->max));
            sp->setSuffix(d->unit.isEmpty() ? QString() : QString(QLatin1Char(' ') + d->unit));
            sp->setValue(sm->value(o.key).toInt());
            break;
        }
        }
        if (!o.form)
            continue; // never shown
        bool visible = sm->isVisible(o.key) && !d->hidden;
        if (o.key == QLatin1String("audio_bits"))
            visible = visible && (codec == QLatin1String("flac") || codec == QLatin1String("pcm"));
        if (o.kind == OptionKind::Check)
            o.widget->setVisible(visible);
        else
            setFormRowVisible(o.form, o.widget, visible);
    }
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

QString ExportDialog::uniquePath(const QString &path) const
{
    const QFileInfo fi(path);
    const QString dir = fi.absolutePath(), stem = fi.completeBaseName(), ext = fi.suffix();
    auto taken = [this](const QString &p) {
        return m_jobFileOutputs.contains(absPath(p)) || QFileInfo::exists(p);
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
    const QString dir = QFileInfo(currentOutput).absolutePath();
    const qint64 free = diskspace::freeBytes(dir);
    const QString root = diskspace::volumeRoot(dir);
    QString text = current >= 0 ? tr("≈ %1").arg(diskspace::formatBytes(double(current))) : tr("unknown");
    if (free >= 0)
        text += tr(", %1 free on %2").arg(diskspace::formatBytes(double(free)), root);
    const bool tooBig = free >= 0 && current > free;
    if (tooBig)
        text += tr(" — more than the free space");
    m_estimate->setText(text);
    m_estimate->setStyleSheet(tooBig ? QStringLiteral("color: #d03c3c;") : QString());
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
        updateEstimate(s.estimatedBytes, s.outputPath);
        m_start->setEnabled(!m_running);
        m_queueAdd->setEnabled(!m_running);
        m_start->setToolTip(tr("Run this export now"));
    } else {
        m_command->setPlainText(tr("Error: %1").arg(err));
        updateEstimate(-1, m_output->text());
        m_start->setEnabled(false);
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
    if (m_running || !m_ctx.spec || !m_ctx.source || !m_ctx.settings)
        return;
    // The range, options and tracks of this moment.
    ExportSettings s;
    QStringList cmd;
    QString err;
    if (!prepareExport(m_ctx, m_ctx.range, m_output->text(), trackEnabled(), &s, &cmd, &err)) {
        QMessageBox::warning(this, tr("Export"), tr("Cannot export: %1").arg(err));
        return;
    }
    if (!diskspace::confirmSpace(this, s.estimatedBytes, QFileInfo(s.outputPath).absolutePath()))
        return;
    // Overwriting is asked once: not again for a path the Browse chooser confirmed.
    if (!outputConfirmed(s.outputPath) && QFileInfo::exists(s.outputPath)
        && QMessageBox::question(this, tr("Export"), tr("%1 exists. Overwrite?").arg(QDir::toNativeSeparators(s.outputPath)))
               != QMessageBox::Yes)
        return;
    setRunning(true);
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
    connect(m_job.get(), &ExportJob::pausedChanged, this, [this](bool paused, const QString &msg) {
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
    m_thread = thread;
    thread->start();
}

void ExportDialog::cancel()
{
    if (m_job) {
        m_job->cancel();
        m_status->setText(tr("Cancelling…"));
    }
}

void ExportDialog::finished(const ExportResult &r)
{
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
    m_job.reset();
    setRunning(false); // a suggested output name moves on (the file exists now)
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
