// HiFi decode quality (plan §4.9): our decoder against vhs-decode's
// hifi-decode on 10 s of the sample capture, and against the capture's
// linear audio track as an independent reference.
//
// $TDGUI_SAMPLE_DIR must hold:
//   hifi_rf_8-bit_5msps.flac     HiFi RF (MISRC FLAC, 5 MSps)
//   hifi_ref_default.wav         hifi-decode output for it: `hifi-decode --pal
//                                -f 5 <rf as .s8> out.wav`, float WAV (see
//                                docs/UPSTREAM.md, "HiFi quality")
//   baseband_stereo_ch1_ch2.wav  the linear audio of the same capture
// Exit 77 (ctest SKIP) when one is missing.
//
// Checked:
// - time: hifi-decode's output lags the RF by 132 frames at 48 kHz; ours is
//   aligned to RF time, so the best lag is 132 ± 2 frames;
// - L channel vs hifi-decode: level within 0.25 dB, flat within 0.5 dB in
//   five bands (100 Hz to 10 kHz), residual SNR above 28 dB;
// - R channel: hifi-decode's R is corrupted on this capture (its quadrature
//   demodulator keeps the 2·fc image; it then replaces R by L as a dropout),
//   so R is checked against the linear track's channel 2 instead: ours must
//   correlate at least as well as L does with channel 1, and better than the
//   reference's R.
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QTextStream>

#include <samplerate.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

#include "audio/audiosource.h"
#include "audio/hifisource.h"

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

using Vec = std::vector<double>;

Vec channel(const std::vector<float> &x, int ch, int channels)
{
    Vec v(x.size() / channels);
    for (size_t i = 0; i < v.size(); ++i)
        v[i] = x[i * channels + ch];
    return v;
}

std::vector<float> readFrames(AudioSource &s, qint64 frame, int count)
{
    std::vector<float> buf(size_t(count) * s.channels());
    s.read(frame, count, buf.data());
    return buf;
}

double dot(const Vec &a, const Vec &b, size_t ia, size_t ib, size_t n)
{
    double s = 0;
    for (size_t i = 0; i < n; ++i)
        s += a[ia + i] * b[ib + i];
    return s;
}

double rms(const Vec &a)
{
    return std::sqrt(dot(a, a, 0, 0, a.size()) / double(a.size()));
}

// RBJ band-pass (constant peak gain), applied forwards and backwards.
Vec bandpass(const Vec &x, double fs, double f0, double q)
{
    const double w = 2 * M_PI * f0 / fs, alpha = std::sin(w) / (2 * q);
    const double a0 = 1 + alpha;
    const double b0 = alpha / a0, b2 = -alpha / a0, a1 = -2 * std::cos(w) / a0, a2 = (1 - alpha) / a0;
    auto pass = [&](Vec v) {
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        for (double &s : v) {
            const double y = b0 * s + b2 * x2 - a1 * y1 - a2 * y2;
            x2 = x1, x1 = s, y2 = y1, y1 = y;
            s = y;
        }
        return v;
    };
    Vec y = pass(x);
    std::reverse(y.begin(), y.end());
    y = pass(y);
    std::reverse(y.begin(), y.end());
    return y;
}

// Normalised correlation of a[i] with b[i + lag] over n samples from `start`.
double corr(const Vec &a, const Vec &b, size_t start, long lag, size_t n)
{
    const double ab = dot(a, b, start, size_t(long(start) + lag), n);
    const double aa = dot(a, a, start, start, n), bb = dot(b, b, size_t(long(start) + lag), size_t(long(start) + lag), n);
    return ab / std::sqrt(aa * bb + 1e-30);
}

long bestLag(const Vec &a, const Vec &b, size_t start, size_t n, long lo, long hi, double *value = nullptr)
{
    long best = lo;
    double bv = -2;
    for (long l = lo; l <= hi; ++l) {
        const double c = corr(a, b, start, l, n);
        if (c > bv)
            bv = c, best = l;
    }
    if (value)
        *value = bv;
    return best;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QString dir = qEnvironmentVariable("TDGUI_SAMPLE_DIR");
    const QString rfPath = QDir(dir).filePath(QStringLiteral("hifi_rf_8-bit_5msps.flac"));
    const QString refPath = QDir(dir).filePath(QStringLiteral("hifi_ref_default.wav"));
    const QString linPath = QDir(dir).filePath(QStringLiteral("baseband_stereo_ch1_ch2.wav"));
    if (dir.isEmpty() || !QFileInfo::exists(rfPath) || !QFileInfo::exists(refPath) || !QFileInfo::exists(linPath)) {
        out << "SKIP: needs $TDGUI_SAMPLE_DIR with hifi_rf_8-bit_5msps.flac, hifi_ref_default.wav, baseband_stereo_ch1_ch2.wav\n";
        return 77;
    }
    QString err;
    HiFiParams params;
    params.rfHz = 5e6;
    auto ours = HiFiSource::open(rfPath, params, false, &err);
    auto ref = SidecarFileSource::open(refPath, &err);
    auto lin = SidecarFileSource::open(linPath, &err);
    if (!ours || !ref || !lin) {
        out << "FAIL  open: " << err << "\n";
        return 1;
    }
    const double fs = 48000;
    check(ours->sampleRate() == fs && ref->sampleRate() == fs, QStringLiteral("both at 48 kHz"));

    // 10 s from 20 s into the capture; the reference read with a margin
    const qint64 start = qint64(20 * fs), n = qint64(10 * fs), margin = 600;
    const auto o = readFrames(*ours, start, int(n));
    const auto r = readFrames(*ref, start - margin, int(n + 2 * margin));
    const Vec oL = channel(o, 0, 2), oR = channel(o, 1, 2);
    const Vec rL = channel(r, 0, 2), rR = channel(r, 1, 2);

    // time alignment: ours[i] ~ ref[i + lag]
    Vec oLp(oL.size() + 2 * margin, 0.0);
    std::copy(oL.begin(), oL.end(), oLp.begin() + margin);
    const size_t m = size_t(margin);
    const size_t win = size_t(n) - 2 * m;
    double c = 0;
    const long lag = bestLag(oLp, rL, m + m, win, -long(m) + 1, long(m) - 1, &c);
    out << "lag of hifi-decode behind ours: " << lag << " frames (correlation " << c << ")\n";
    check(std::abs(lag - 132) <= 2, QStringLiteral("hifi-decode lags RF time by 132 ± 2 frames; ours does not"));

    // aligned L
    Vec a(oL.begin(), oL.end());
    Vec b(static_cast<size_t>(n));
    for (qint64 i = 0; i < n; ++i)
        b[size_t(i)] = rL[size_t(i + margin + lag)];
    const double levelDb = 20 * std::log10(rms(a) / rms(b));
    const double g = dot(a, b, 0, 0, a.size()) / dot(a, a, 0, 0, a.size());
    Vec d(a.size());
    for (size_t i = 0; i < a.size(); ++i)
        d[i] = b[i] - g * a[i];
    const double snr = 20 * std::log10(rms(b) / rms(d));
    out << QStringLiteral("L: level ours/ref %1 dB, residual SNR %2 dB\n").arg(levelDb, 0, 'f', 3).arg(snr, 0, 'f', 1);
    check(std::abs(levelDb) < 0.25, QStringLiteral("L level within 0.25 dB of hifi-decode"));
    check(snr > 28, QStringLiteral("L residual SNR vs hifi-decode above 28 dB"));
    for (double f0 : {100.0, 500.0, 1000.0, 5000.0, 10000.0}) {
        const double bd = 20 * std::log10(rms(bandpass(a, fs, f0, 2)) / rms(bandpass(b, fs, f0, 2)));
        out << QStringLiteral("  band %1 Hz: %2 dB\n").arg(f0).arg(bd, 0, 'f', 3);
        check(std::abs(bd) < 0.5, QStringLiteral("L response at %1 Hz within 0.5 dB of hifi-decode").arg(f0));
    }

    // R against the linear track (ch1 ↔ L, ch2 ↔ R), band-limited 300 Hz–3 kHz.
    // The linear WAV started ~0.16 s before the RF capture: find its lag.
    std::vector<float> lraw = readFrames(*lin, 0, int(lin->frames()));
    std::vector<float> l48(size_t(double(lin->frames()) * fs / lin->sampleRate()) * 2 + 16);
    SRC_DATA sd{};
    sd.data_in = lraw.data();
    sd.input_frames = long(lin->frames());
    sd.data_out = l48.data();
    sd.output_frames = long(l48.size() / 2);
    sd.src_ratio = fs / lin->sampleRate();
    src_simple(&sd, SRC_SINC_MEDIUM_QUALITY, 2);
    auto band = [&](const Vec &v) { return bandpass(bandpass(v, fs, 1000, 0.6), fs, 1000, 0.6); };
    const Vec lin1 = band(channel(l48, 0, 2)), lin2 = band(channel(l48, 1, 2));
    const Vec bL = band(oL), bR = band(oR), refR = band(channel(readFrames(*ref, start, int(n)), 1, 2));
    // ours[i] (frame start + i) ~ lin[start + i + lagLin]; search 0 .. +0.3 s
    Vec bLp(size_t(start), 0.0);
    bLp.insert(bLp.end(), bL.begin(), bL.end());
    double cl = 0;
    const long lagLin = bestLag(bLp, lin1, size_t(start), size_t(2 * fs), 0, long(0.3 * fs), &cl);
    out << "linear track lag: " << lagLin << " frames (" << lagLin / fs * 1000 << " ms)\n";
    auto corrLin = [&](const Vec &h, const Vec &l) {
        Vec hp(size_t(start), 0.0);
        hp.insert(hp.end(), h.begin(), h.end());
        return corr(hp, l, size_t(start), lagLin, size_t(n) - size_t(0.3 * fs));
    };
    const double cL1 = corrLin(bL, lin1), cR2 = corrLin(bR, lin2), cRef2 = corrLin(refR, lin2);
    out << QStringLiteral("correlation with linear: ours L~ch1 %1, ours R~ch2 %2, hifi-decode R~ch2 %3\n")
               .arg(cL1, 0, 'f', 3).arg(cR2, 0, 'f', 3).arg(cRef2, 0, 'f', 3);
    check(cL1 > 0.8, QStringLiteral("ours L correlates with linear ch1"));
    check(cR2 > 0.8 && cR2 > cL1 - 0.05, QStringLiteral("ours R correlates with linear ch2 like L with ch1"));
    check(cR2 > cRef2, QStringLiteral("ours R is closer to linear ch2 than hifi-decode's R"));

    out << (g_failures ? "FAILED\n" : "OK\n");
    return g_failures ? 1 : 0;
}
