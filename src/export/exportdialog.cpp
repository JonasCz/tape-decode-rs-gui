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
#include <QStandardPaths>
#include <QTableWidget>
#include <QThread>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtConcurrent>

#include "export/ffmpegargs.h"
#include "export/ffmpegsink.h"
#include "settings/settingsmodel.h"
#include "settings/stageoptions.h"
#include "widgets/timeline.h"

QJsonObject ExportDialog::profilesJson()
{
    static QJsonObject cached;
    if (cached.isEmpty()) {
        QFile f(QStringLiteral(":/export-profiles.json"));
        if (f.open(QIODevice::ReadOnly))
            cached = QJsonDocument::fromJson(f.readAll()).object();
    }
    return cached;
}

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

    v->addWidget(new QLabel(tr("Queue:")));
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
    m_queueAdd = new QPushButton(tr("Add to queue"));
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
    connect(m_queueAdd, &QPushButton::clicked, this, &ExportDialog::addToQueue);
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
    const QString ext = ffmpegargs::containerFor(profilesJson(), ctx.settings->value("export_profile").toString(),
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
    if (prepare(m_ctx, m_ctx.range, m_output->text(), trackEnabled(), &s, &cmd, &err)) {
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

bool ExportDialog::prepare(const Context &ctx, const ExportRange &range, const QString &outputPath,
                           const QVector<bool> &enabled, ExportSettings *s, QStringList *command, QString *error)
{
    const SettingsModel &st = *ctx.settings;
    const VideoParams vp = ctx.spec->videoParams();
    s->inSample = range.in;
    s->outSample = range.out;
    s->decodeThreads = st.value("export_decode_threads").toInt();
    s->distance = st.value("export_mt_distance").toInt();
    s->chromaThreads = st.value("export_chroma_threads").toInt();
    s->chroma = stageoptions::chroma(st, vp, false);
    const bool lumaOnly = st.flag("export_luma_only") || st.flag("skip_chroma")
        || vp.colorSystem.toUpper() == QLatin1String("MONOCHROME");
    if (lumaOnly)
        s->chroma.blackAndWhite = true;
    s->corrector = stageoptions::correctorName(st);
    s->dropout = stageoptions::dropout(st);
    s->luma4fsc = st.flag("export_luma_4fsc");
    s->audioRate = st.value("audio_rate").toInt();
    s->audioBits = st.value("audio_bits").toString().toInt();
    s->writeTbcSideOutputs = st.flag("export_side_tbc");
    s->ffmpeg = findFfmpeg(st.value("export_ffmpeg_path").toString());
    if (s->ffmpeg.isEmpty()) {
        if (error)
            *error = tr("ffmpeg not found (bundled, next to the application, or on PATH)");
        return false;
    }

    // Output geometry / field order from a configured stage.
    ChromaStage probe;
    QString err;
    if (!s->luma4fsc && !probe.configure(vp, s->chroma, &err)) {
        if (error)
            *error = err;
        return false;
    }

    ffmpegargs::Request r;
    r.profile = st.value("export_profile").toString();
    const QString hw = st.value("export_hwaccel").toString();
    r.hwaccel = hw == QLatin1String("none") ? QString() : hw;
    r.outputPath = outputPath;
    r.vp = vp;
    r.lumaOnly = lumaOnly;
    r.luma4fsc = s->luma4fsc;
    r.fullFrame = s->chroma.fullFrame;
    r.fieldOrder = st.value("export_field_order").toString();
    r.topFieldFirst = s->luma4fsc ? true : probe.isTopFieldFirst();
    r.anamorphic = st.flag("export_anamorphic");
    const QString black = st.value("export_black_level").toString();
    r.blackLevel = black == QLatin1String("auto") ? QString() : black;
    const QString filters = st.value("export_extra_filters").toString().trimmed();
    if (!filters.isEmpty())
        r.appendVideoFilters << filters;
    for (const QString &kv : st.value("export_metadata").toString().split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        const int eq = kv.indexOf(QLatin1Char('='));
        if (eq > 0)
            r.metadata.append({kv.left(eq).trimmed(), kv.mid(eq + 1).trimmed()});
    }
    if (st.flag("export_chapters") && !ctx.markers.isEmpty()) {
        // Chapters at markers inside the range, relative to the in-point.
        const double rf = ctx.source->rfHz();
        const quint64 out = range.out ? range.out : ctx.source->lengthSamples();
        QVector<quint64> inside;
        for (quint64 m : ctx.markers)
            if (m > range.in && m < out)
                inside << m;
        quint64 prev = range.in;
        int n = 1;
        inside << out;
        for (quint64 m : inside) {
            r.chapters.push_back({double(prev - range.in) / rf, double(m - range.in) / rf, tr("Chapter %1").arg(n++)});
            prev = m;
        }
        r.ffmetadataPath = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                               .filePath(QStringLiteral("tdgui-%1.ffmetadata").arg(QFileInfo(outputPath).completeBaseName()));
    }
    r.checksum = st.flag("export_checksum");
    r.threads = st.value("export_ffmpeg_threads").toInt();
    const QString ap = st.value("audio_profile").toString();
    r.audioProfileOverride = ap == QLatin1String("auto") ? QString() : ap;
    r.applicationVersion = QStringLiteral(TDGUI_VERSION);
    {
        const QJsonObject vpj = QJsonDocument::fromJson(ctx.spec->tbcJson({})).object().value("videoParameters").toObject();
        r.sourceGitBranch = vpj.value("gitBranch").toString();
        r.sourceGitCommit = vpj.value("gitCommit").toString();
    }
    r.chromaDecoderLabel = s->luma4fsc ? QStringLiteral("none")
        : probe.separateLumaChroma() ? probe.lumaDecoderName() + QLatin1Char('+') + probe.chromaDecoderName()
                                     : probe.chromaDecoderName();
    s->audio.clear();
    for (int i = 0; i < ctx.tracks.size(); ++i) {
        const AudioTrack &t = ctx.tracks[i];
        if (!enabled.value(i, t.enabled) || !t.source)
            continue;
        s->audio.push_back({t.source, t.offsetSeconds, t.title, t.language});
        ffmpegargs::AudioInput ai;
        ai.title = t.title;
        ai.language = t.language;
        ai.channels = t.source->channels();
        ai.rate = int(s->audioRate);
        ai.bits = s->audioBits;
        r.audio.push_back(ai);
    }
    const ffmpegargs::Result res = ffmpegargs::build(profilesJson(), r);
    if (!res.ok()) {
        if (error)
            *error = res.error;
        return false;
    }
    s->ffmpegArgs = res.args;
    s->outputPath = res.outputPath;
    if (command)
        *command = QStringList{s->ffmpeg} + res.args;
    return true;
}

void ExportDialog::browse()
{
    const QString f = QFileDialog::getSaveFileName(this, tr("Export to"), m_output->text());
    if (!f.isEmpty()) {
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
    if (!prepare(m_ctx, item.range, item.output, trackEnabled(), &s, &cmd, &err)) {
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
