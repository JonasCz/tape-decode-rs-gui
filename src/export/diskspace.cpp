#include "export/diskspace.h"

#include <QDir>
#include <QFileInfo>
#include <QMessageBox>
#include <QPushButton>
#include <QStorageInfo>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <utility>

namespace diskspace {
namespace {

// Nearest existing directory for `dir` (the output folder may not exist yet).
QString existingDir(const QString &dir)
{
    QFileInfo fi(dir.isEmpty() ? QDir::currentPath() : dir);
    QString p = fi.absoluteFilePath();
    for (int i = 0; i < 64 && !p.isEmpty(); ++i) {
        if (QFileInfo(p).isDir())
            return p;
        const QString parent = QFileInfo(p).absolutePath();
        if (parent == p)
            break;
        p = parent;
    }
    return p;
}

// ---------------------------------------------------------------------------
// OUTPUT SIZE ESTIMATE TABLE.
//
// ROUGH PLACEHOLDERS, NOT MEASURED: average output bytes per pixel and frame
// for each video profile of resources/export-profiles.json (matched by name
// prefix, first match wins, so keep the longer prefixes first). The numbers
// assume a typical noisy SD tape capture; lossy codecs vary a lot with the
// content. Calibrate them later against real exports (export reports carry
// both the estimate and the actual size).
// ---------------------------------------------------------------------------
struct VideoRate
{
    const char *prefix;
    double bytesPerPixel;
};
const VideoRate kVideoRates[] = {
    {"ffv1", 1.30},             // lossless 4:2:2 10-bit; raw would be 2.5 B/px
    {"v210", 8.0 / 3.0},        // uncompressed 4:2:2 10-bit: exactly 16 bytes per 6 pixels
    {"v410", 4.0},              // uncompressed 4:4:4 10-bit: 4 bytes per pixel
    {"prores_4444_xq", 1.00},   // ~500 Mbit/s at 1080p30 scaled to SD
    {"prores_422_hq", 0.45},    // ~220 Mbit/s at 1080p30
    {"j2k", 0.40},              // lossy JPEG 2000 (-q:v 18)
    {"d10_mpeg2", 0.57},        // 50 Mbit/s CBR (MPEG IMX)
    {"x264_lossless", 1.10},
    {"x265_lossless", 1.00},
    {"av1_lossless", 1.00},
    {"x264_web", 0.06},
    {"x265_web", 0.035},
    {"x264", 0.08},             // CRF 18, interlaced
    {"x265", 0.045},            // CRF 23
    {"h264_", 0.10},            // hardware H.264 encoders (constant QP)
    {"h265_", 0.06},            // hardware HEVC encoders
    {"av1", 0.04},              // SVT-AV1 CRF 24
};
const double kUnknownVideoBytesPerPixel = 1.30; // unknown profile: assume lossless
// Luma only: the chroma planes are gone (roughly half of a 4:2:2 picture).
const double kLumaOnlyFactor = 0.5;

// Audio: output bytes per second and channel relative to uncompressed PCM, or
// a fixed bitrate per track (AAC). Also rough placeholders.
const double kFlacRatio = 0.6;
const double kAacBytesPerSecond = 320000.0 / 8; // -b:a 320K per track

} // namespace

qint64 freeBytes(const QString &dir)
{
    QStorageInfo si(existingDir(dir));
    if (!si.isValid() || !si.isReady())
        return -1;
    return si.bytesAvailable();
}

QString volumeRoot(const QString &dir)
{
    QStorageInfo si(existingDir(dir));
    return si.isValid() ? QDir::toNativeSeparators(si.rootPath()) : QDir::toNativeSeparators(dir);
}

QString formatBytes(double bytes)
{
    const double a = std::abs(bytes);
    auto num = [](double v, int decimals) {
        QString s = QString::number(v, 'f', decimals);
        if (s.endsWith(QLatin1String(".0")))
            s.chop(2);
        return s;
    };
    if (a >= 1e12)
        return QStringLiteral("%1 TB").arg(num(bytes / 1e12, a >= 1e14 ? 0 : 1));
    if (a >= 1e9)
        return QStringLiteral("%1 GB").arg(num(bytes / 1e9, a >= 1e11 ? 0 : 1));
    if (a >= 1e6)
        return QStringLiteral("%1 MB").arg(bytes / 1e6, 0, 'f', 0);
    if (a >= 1e3)
        return QStringLiteral("%1 kB").arg(bytes / 1e3, 0, 'f', 0);
    return QStringLiteral("%1 B").arg(qint64(bytes));
}

double videoBytesPerPixel(const QString &videoProfile, bool lumaOnly)
{
    double bpp = kUnknownVideoBytesPerPixel;
    for (const VideoRate &r : kVideoRates)
        if (videoProfile.startsWith(QLatin1String(r.prefix))) {
            bpp = r.bytesPerPixel;
            break;
        }
    return lumaOnly ? bpp * kLumaOnlyFactor : bpp;
}

double audioBytesPerSecond(const QString &audioProfile, const AudioShape &a)
{
    const double pcm24 = a.rate * a.channels * 3;
    if (audioProfile == QLatin1String("pcm_16"))
        return a.rate * a.channels * 2;
    if (audioProfile == QLatin1String("pcm_24"))
        return pcm24;
    if (audioProfile == QLatin1String("aac"))
        return kAacBytesPerSecond;
    if (audioProfile == QLatin1String("flac"))
        return a.rate * a.channels * (a.bits / 8.0) * kFlacRatio;
    return pcm24;
}

qint64 estimateBytes(const EstimateInput &in)
{
    double bytes = double(std::max<qint64>(0, in.frames)) * std::max(0, in.width) * std::max(0, in.height)
        * videoBytesPerPixel(in.videoProfile, in.lumaOnly);
    for (const AudioShape &a : in.audio)
        bytes += audioBytesPerSecond(in.audioProfile, a) * std::max(0.0, in.seconds);
    return qint64(bytes);
}

bool confirmSpace(QWidget *parent, qint64 estimate, const QString &outputDir, const QString &what)
{
    const qint64 free = freeBytes(outputDir);
    if (free < 0 || estimate <= free)
        return true;
    QMessageBox box(QMessageBox::Warning, QMessageBox::tr("Not enough disk space?"),
                    QMessageBox::tr("%1: about %2 needed, but only %3 free on %4.")
                        .arg(what.isEmpty() ? QMessageBox::tr("This export") : what, formatBytes(double(estimate)),
                             formatBytes(double(free)), volumeRoot(outputDir)),
                    QMessageBox::NoButton, parent);
    box.setInformativeText(QMessageBox::tr("The estimate is approximate. If the disk fills up, the export pauses "
                                           "until space is freed."));
    QPushButton *anyway = box.addButton(QMessageBox::tr("Export anyway"), QMessageBox::AcceptRole);
    QPushButton *cancel = box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(cancel);
    box.setEscapeButton(cancel);
    box.exec();
    return box.clickedButton() == anyway;
}

} // namespace diskspace

LowSpaceGuard::LowSpaceGuard(Options options) : m_o(std::move(options))
{
    m_clock.start();
    if (enabled())
        m_root = diskspace::volumeRoot(m_o.dir);
}

qint64 LowSpaceGuard::query() const
{
    return m_o.freeSpace ? m_o.freeSpace(m_o.dir) : diskspace::freeBytes(m_o.dir);
}

double LowSpaceGuard::pausedSeconds() const
{
    return m_pausedTotal + (m_paused ? (m_clock.elapsed() - m_pauseStartMs) / 1000.0 : 0);
}

QString LowSpaceGuard::pausedMessage(qint64 freeBytes) const
{
    return QObject::tr("Paused: only %1 free on %2 (needs %3). Free up space to continue.")
        .arg(diskspace::formatBytes(double(freeBytes)), m_root, diskspace::formatBytes(m_o.minFreeBytes));
}

bool LowSpaceGuard::poll(const std::function<bool()> &cancelled)
{
    if (!enabled())
        return true;
    const qint64 now = m_clock.elapsed();
    if (m_checked && now - m_lastCheckMs < m_o.checkMs)
        return true;
    m_checked = true;
    m_lastCheckMs = now;
    qint64 free = query();
    if (free < 0 || double(free) > m_o.minFreeBytes)
        return true;

    // Low: pause until free > min + hysteresis (or cancelled).
    m_paused = true;
    m_pauseStartMs = m_clock.elapsed();
    m_events.push_back({QDateTime::currentDateTime(), true, free, 0});
    if (onChange)
        onChange(true, free, pausedMessage(free));
    qint64 lastPoll = m_clock.elapsed();
    for (;;) {
        if (cancelled && cancelled()) {
            m_pausedTotal += (m_clock.elapsed() - m_pauseStartMs) / 1000.0;
            m_paused = false; // ends with the export; no "resumed" event
            return false;
        }
        QThread::msleep(std::min(50, std::max(1, m_o.pausedPollMs)));
        if (m_clock.elapsed() - lastPoll < m_o.pausedPollMs)
            continue;
        lastPoll = m_clock.elapsed();
        const qint64 f = query();
        if (f < 0 || double(f) > m_o.minFreeBytes + m_o.hysteresisBytes) {
            free = f;
            break;
        }
        if (f != free) {
            free = f;
            if (onChange)
                onChange(true, free, pausedMessage(free)); // updated figure
        }
    }
    const double lasted = (m_clock.elapsed() - m_pauseStartMs) / 1000.0;
    m_pausedTotal += lasted;
    m_paused = false;
    m_lastCheckMs = m_clock.elapsed();
    m_events.push_back({QDateTime::currentDateTime(), false, free, lasted});
    if (onChange)
        onChange(false, free, QObject::tr("Resumed: %1 free on %2.").arg(diskspace::formatBytes(double(free)), m_root));
    return true;
}
