#include "export/quickexport.h"

#include <QCloseEvent>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QThread>
#include <QUrl>
#include <QVBoxLayout>

#include <memory>

#include "export/diskspace.h"

namespace quickexport {
namespace {

// Modal progress window. Esc / the close button mean "Cancel"; the window only
// really closes once the job has ended (finish()).
class ProgressDialog : public QDialog
{
public:
    explicit ProgressDialog(QWidget *parent) : QDialog(parent)
    {
        setWindowTitle(QDialog::tr("Exporting"));
        setModal(true);
        auto *v = new QVBoxLayout(this);
        file = new QLabel;
        file->setTextInteractionFlags(Qt::TextSelectableByMouse);
        file->setWordWrap(true);
        v->addWidget(file);
        bar = new QProgressBar;
        bar->setRange(0, 1000);
        bar->setValue(0);
        bar->setFormat(QStringLiteral("%p%"));
        v->addWidget(bar);
        status = new QLabel(QDialog::tr("Starting…"));
        status->setWordWrap(true);
        v->addWidget(status);
        auto *row = new QHBoxLayout;
        row->addStretch();
        cancel = new QPushButton(QDialog::tr("Cancel"));
        row->addWidget(cancel);
        v->addLayout(row);
        QObject::connect(cancel, &QPushButton::clicked, this, [this] { reject(); });
        setMinimumWidth(460);
    }

    void reject() override
    {
        if (done) {
            QDialog::reject();
            return;
        }
        if (cancelRequested)
            return;
        cancelRequested = true;
        cancel->setEnabled(false);
        status->setText(QDialog::tr("Cancelling…"));
        if (onCancel)
            onCancel();
    }

    void finish()
    {
        done = true;
        QDialog::accept();
    }

    QLabel *file;
    QProgressBar *bar;
    QLabel *status;
    QPushButton *cancel;
    std::function<void()> onCancel;
    bool cancelRequested = false;
    bool paused = false;
    bool done = false;

protected:
    void closeEvent(QCloseEvent *e) override
    {
        if (done) {
            QDialog::closeEvent(e);
            return;
        }
        e->ignore();
        reject();
    }
};

QString formatDuration(double s)
{
    const qint64 t = qRound64(s);
    if (t >= 3600)
        return QStringLiteral("%1:%2:%3").arg(t / 3600).arg(t / 60 % 60, 2, 10, QLatin1Char('0')).arg(t % 60, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2").arg(t / 60).arg(t % 60, 2, 10, QLatin1Char('0'));
}

bool samePath(const QString &a, const QString &b)
{
    return QFileInfo(a).absoluteFilePath() == QFileInfo(b).absoluteFilePath();
}

} // namespace

ExportResult run(QWidget *parent, const ExportContext &ctx, const QString &outputPath,
                 const std::function<void(bool running)> &onRunning, QString *finalPath, const Options &options)
{
    ExportResult res;
    const QString title = QDialog::tr("Export");
    ExportSettings s;
    QStringList cmd;
    QString err;
    if (!ctx.source || !ctx.spec || !ctx.settings) {
        res.error = QDialog::tr("Open an RF capture first.");
    } else if (!prepareExport(ctx, ctx.range, outputPath, {}, &s, &cmd, &err)) {
        res.error = err.isEmpty() ? QDialog::tr("The export could not be prepared.") : err;
    }
    if (!res.error.isEmpty()) {
        if (options.showResult)
            QMessageBox::warning(parent, title, QDialog::tr("Cannot export: %1").arg(res.error));
        return res;
    }
    if (finalPath)
        *finalPath = s.outputPath;
    // The file chooser already confirmed overwriting outputPath; ask again only
    // when the profile changed the file name to one that exists.
    if (!samePath(s.outputPath, outputPath) && QFileInfo::exists(s.outputPath)
        && QMessageBox::question(parent, title,
                                 QDialog::tr("The export profile writes %1, which exists. Overwrite it?")
                                     .arg(QDir::toNativeSeparators(s.outputPath))) != QMessageBox::Yes) {
        res.cancelled = true;
        return res;
    }
    if (options.confirmDiskSpace
        && !diskspace::confirmSpace(parent, s.reportInfo.estimatedBytes, QFileInfo(s.outputPath).absolutePath())) {
        res.cancelled = true;
        return res;
    }

    ProgressDialog dlg(parent);
    dlg.file->setText(QDialog::tr("Exporting to %1").arg(QDir::toNativeSeparators(s.outputPath)));
    auto job = std::make_shared<ExportJob>(ctx.source, ctx.spec, s);
    QStringList log{cmd.join(QLatin1Char(' '))};
    QObject::connect(job.get(), &ExportJob::progress, &dlg, [&dlg](double f, qint64 frames, double fps) {
        dlg.bar->setValue(int(f * 1000));
        if (dlg.cancelRequested || dlg.paused)
            return;
        const double left = f > 0.01 && fps > 0 ? frames / fps * (1 - f) / f : -1;
        dlg.status->setText(QDialog::tr("%1 frames · %2 fps%3")
                                .arg(frames)
                                .arg(fps, 0, 'f', 1)
                                .arg(left >= 0 ? QDialog::tr(" · %1 left").arg(formatDuration(left)) : QString()));
    }, Qt::QueuedConnection);
    QObject::connect(job.get(), &ExportJob::message, &dlg, [&log, &dlg](const QString &m) {
        log << m;
        if (!dlg.cancelRequested && !dlg.paused)
            dlg.status->setText(m);
    }, Qt::QueuedConnection);
    // Low disk space: the job waits (Cancel still works) and resumes by itself.
    QObject::connect(job.get(), &ExportJob::pausedChanged, &dlg, [&dlg](bool paused, const QString &m) {
        dlg.paused = paused;
        dlg.bar->setFormat(paused ? QDialog::tr("Paused – %p%") : QStringLiteral("%p%"));
        if (!dlg.cancelRequested)
            dlg.status->setText(m);
    }, Qt::QueuedConnection);
    dlg.onCancel = [job] { job->cancel(); };

    auto result = std::make_shared<ExportResult>();
    QThread *thread = QThread::create([job, result] { *result = job->run(); });
    // finished is emitted from the worker; queued to the dialog's (GUI) thread.
    QObject::connect(thread, &QThread::finished, &dlg, [&dlg] { dlg.finish(); }, Qt::QueuedConnection);

    if (onRunning)
        onRunning(true);
    thread->start();
    dlg.exec();
    thread->wait();
    delete thread;
    // Deliver progress/message events still queued for the dialog before it goes.
    QCoreApplication::sendPostedEvents(&dlg);
    if (onRunning)
        onRunning(false);

    res = *result;
    if (!options.showResult)
        return res;

    const QString nativePath = QDir::toNativeSeparators(s.outputPath);
    if (res.ok) {
        QMessageBox box(QMessageBox::Information, title, QDialog::tr("Export finished."), QMessageBox::NoButton, parent);
        box.setInformativeText(QDialog::tr("%1 frames in %2 s\n%3").arg(res.frames).arg(res.seconds, 0, 'f', 1).arg(nativePath));
        QPushButton *open = box.addButton(QDialog::tr("Open folder"), QMessageBox::ActionRole);
        box.addButton(QMessageBox::Ok);
        box.setDefaultButton(QMessageBox::Ok);
        box.exec();
        if (box.clickedButton() == open)
            QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(s.outputPath).absolutePath()));
    } else if (res.cancelled) {
        QMessageBox box(QMessageBox::Information, title, QDialog::tr("Export cancelled after %1 frames.").arg(res.frames),
                        QMessageBox::NoButton, parent);
        QPushButton *del = nullptr;
        if (QFileInfo::exists(s.outputPath)) {
            box.setInformativeText(QDialog::tr("The incomplete file %1 was kept.").arg(nativePath));
            del = box.addButton(QDialog::tr("Delete incomplete file"), QMessageBox::DestructiveRole);
        }
        box.addButton(QMessageBox::Ok);
        box.setDefaultButton(QMessageBox::Ok);
        box.exec();
        if (del && box.clickedButton() == del)
            QFile::remove(s.outputPath);
    } else {
        QMessageBox box(QMessageBox::Warning, title, QDialog::tr("Export failed."), QMessageBox::Ok, parent);
        box.setInformativeText(res.error.isEmpty() ? QDialog::tr("Unknown error.") : res.error);
        QStringList details = log;
        if (!res.ffmpegLog.trimmed().isEmpty())
            details << QString() << QDialog::tr("ffmpeg output:") << res.ffmpegLog.right(8000);
        box.setDetailedText(details.join(QLatin1Char('\n')));
        box.exec();
    }
    return res;
}

} // namespace quickexport
