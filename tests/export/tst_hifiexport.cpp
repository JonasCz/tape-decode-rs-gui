// Export with a HiFi RF audio track (plan §4.6 R12, §4.9): the HiFi audio is
// trimmed exactly like a sidecar track, so |audio − video| ≤ 1 audio frame
// for in/out ranges in the middle of the capture, and a sidecar track of the
// same export has the same length.
//
// Needs $TDGUI_SAMPLE_DIR with slice_10s_3s.s16 (video RF, seconds 10–13 of
// the capture) and hifi_rf_8-bit_5msps.flac (HiFi RF of the same capture);
// baseband_stereo_ch1_ch2.wav is used as well when present. Exit 77 (ctest
// SKIP) otherwise.
#include <QCoreApplication>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTextStream>

#include <cmath>

#include "audio/hifisource.h"
#include "engine/tdcore.h"
#include "export/exportjob.h"

namespace {

int g_failures = 0;
QTextStream out(stdout);

void check(bool ok, const QString &what)
{
    out << (ok ? "PASS  " : "FAIL  ") << what << "\n";
    out.flush();
    if (!ok)
        ++g_failures;
}

double rms(const QString &s24, int channels)
{
    QFile f(s24);
    if (!f.open(QIODevice::ReadOnly))
        return 0;
    const QByteArray b = f.readAll();
    const auto *p = reinterpret_cast<const unsigned char *>(b.constData());
    const qint64 n = b.size() / 3;
    double sum = 0;
    for (qint64 i = 0; i < n; ++i) {
        qint32 v = qint32(p[3 * i] | (p[3 * i + 1] << 8) | (p[3 * i + 2] << 16));
        if (v & 0x800000)
            v |= ~0xffffff;
        sum += double(v) * v;
    }
    Q_UNUSED(channels);
    return n ? std::sqrt(sum / n) / 8388608.0 : 0;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QString dir = qEnvironmentVariable("TDGUI_SAMPLE_DIR");
    const QString slice = dir + QStringLiteral("/slice_10s_3s.s16");
    const QString hifiPath = dir + QStringLiteral("/hifi_rf_8-bit_5msps.flac");
    const QString wav = dir + QStringLiteral("/baseband_stereo_ch1_ch2.wav");
    if (dir.isEmpty() || !QFileInfo::exists(slice) || !QFileInfo::exists(hifiPath)) {
        out << "SKIP: needs $TDGUI_SAMPLE_DIR with slice_10s_3s.s16 and hifi_rf_8-bit_5msps.flac\n";
        return 77;
    }
    QTemporaryDir work;
    QString err;
    td::SourcePtr source = td::Source::open(slice, td::InputFormat::S16LE, 40e6, &err);
    td::SpecPtr spec = source ? td::Spec::create(source, QStringLiteral("PAL_VHS"), QByteArrayLiteral("{}"), &err) : nullptr;
    if (!spec) {
        out << "cannot open the slice: " << err << "\n";
        return 1;
    }
    HiFiParams hp;
    check(HiFiSource::guess(hifiPath, &hp) && hp.format == td::InputFormat::Flac && hp.rfHz == 5e6,
          "HiFi format and rate guessed from the name (flac, 5 MHz)");
    auto hifi = HiFiSource::open(hifiPath, hp, spec->videoParams().is525, &err);
    check(bool(hifi), "HiFi RF opens: " + err);
    if (!hifi)
        return 1;
    check(hifi->effectiveOptions().value("standard").toString() == QLatin1String("pal"), "standard from the video system: pal");
    auto sidecar = QFileInfo::exists(wav) ? SidecarFileSource::open(wav, &err) : nullptr;

    // The slice starts 10 s into the capture: the same-clock sources are 10 s
    // further in (offset −10 s).
    constexpr double kSliceStart = -10.0;
    const struct { quint64 in, out; } ranges[] = {{40000000, 80000000}, {22000000, 97000000}};
    for (const auto &r : ranges) {
        ExportSettings s;
        s.inSample = r.in;
        s.outSample = r.out;
        s.decodeThreads = 2;
        s.chromaThreads = 2;
        s.chroma.decoder = QStringLiteral("pal2d");
        s.debugY4mPath = work.filePath("v.y4m");
        ExportAudioTrack t;
        t.source = hifi;
        t.offsetSeconds = kSliceStart;
        t.title = QStringLiteral("HiFi");
        s.audio << t;
        s.debugPcmPaths << work.filePath("hifi.s24le");
        if (sidecar) {
            ExportAudioTrack sc;
            sc.source = sidecar;
            sc.offsetSeconds = kSliceStart;
            s.audio << sc;
            s.debugPcmPaths << work.filePath("sidecar.s24le");
        }
        ExportJob job(source, spec, s);
        const ExportResult res = job.run();
        const QString range = QStringLiteral("[%1, %2)").arg(r.in).arg(r.out);
        check(res.ok && res.frames > 0, QStringLiteral("export %1: %2 frames %3").arg(range).arg(res.frames).arg(res.error));
        const qint64 expect = qint64(std::llround(res.frames * 48000.0 / 25.0));
        check(std::llabs(res.audioFrames - expect) <= 1,
              QStringLiteral("%1: audio %2 frames vs video %3 frames x 1920").arg(range).arg(res.audioFrames).arg(res.frames));
        const qint64 hifiBytes = QFileInfo(work.filePath("hifi.s24le")).size();
        check(hifiBytes == res.audioFrames * 2 * 3, QStringLiteral("%1: HiFi PCM holds %2 frames").arg(range).arg(hifiBytes / 6));
        if (sidecar)
            check(QFileInfo(work.filePath("sidecar.s24le")).size() / (3 * sidecar->channels()) == hifiBytes / 6,
                  QStringLiteral("%1: sidecar and HiFi tracks have the same length").arg(range));
        const double level = rms(work.filePath("hifi.s24le"), 2);
        out << "HiFi rms " << level << "\n";
        check(level > 1e-4, QStringLiteral("%1: HiFi audio is not silent").arg(range));
    }
    out << (g_failures ? "FAILED" : "OK") << "\n";
    return g_failures ? 1 : 0;
}
