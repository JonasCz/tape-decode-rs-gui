// UPSTREAM-PROVENANCE (tdgui; stripped by scripts/upstream-diff.sh)
// Upstream: third_party/vhs-decode/vhsdecode/hifi/HiFiDecode.py
// Upstream commit: a80106300e175387124634e21e833aa4e57c0738
// Local changes (see the module docs, `LOCAL:` notes):
//   DERIVED: FMDiscriminator.demod_quadrature. Input is the analytic signal
//   of the band (fir.rs), so the conjugate product is rotated by the carrier's
//   phase step instead of mixing the real RF with an I/Q oscillator (D9).
//   The Hilbert demodulator (--demod hilbert) is not ported (D12).
// See docs/UPSTREAM.md (D9-D12).
// END-PROVENANCE
//! FM discriminator.
//!
//! Ported from vhs-decode `vhsdecode/hifi/HiFiDecode.py`
//! (`FMDiscriminator.demod_quadrature`, upstream commit a801063).
//!
//! LOCAL: upstream mixes the real, band-passed RF with a cos/−sin oscillator
//! at the carrier (no low-pass, so the 2·fc image stays in) and takes the
//! angle of the conjugate product of consecutive samples. Here the input is
//! already the analytic signal of the band, decimated (fir.rs), so the
//! conjugate product is rotated back by the carrier's phase step instead;
//! the output scaling `rate / (2π·deviation)` is upstream's: 0 at the
//! carrier, ±1 at full deviation.

/// `re`/`im`: analytic signal at `rate`; returns `re.len() - 1` samples,
/// sample i being the frequency between inputs i and i + 1.
pub fn demod(re: &[f32], im: &[f32], rate: f64, carrier: f64, deviation: f64) -> Vec<f32> {
    let step = -2.0 * std::f64::consts::PI * carrier / rate;
    let (rc, rs) = (step.cos() as f32, step.sin() as f32);
    let scale = (rate / (2.0 * std::f64::consts::PI * deviation)) as f32;
    let n = re.len().min(im.len());
    let mut out = Vec::with_capacity(n.saturating_sub(1));
    for i in 1..n {
        // z[i]·conj(z[i-1])
        let (a, b) = (re[i], im[i]);
        let (c, d) = (re[i - 1], -im[i - 1]);
        let pr = a * c - b * d;
        let pi = a * d + b * c;
        // rotate by −2π·fc/rate
        let qr = pr * rc - pi * rs;
        let qi = pr * rs + pi * rc;
        out.push(qi.atan2(qr) * scale);
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn constant_offset() {
        let rate = 1.0e6;
        let fc = 1.4e6; // aliased: only the phase step matters
        let f = fc + 75e3;
        let n = 1000;
        let (re, im): (Vec<f32>, Vec<f32>) = (0..n)
            .map(|i| {
                let ph = 2.0 * std::f64::consts::PI * f * i as f64 / rate;
                (ph.cos() as f32, ph.sin() as f32)
            })
            .unzip();
        let out = demod(&re, &im, rate, fc, 150e3);
        assert!(out.iter().all(|v| (v - 0.5).abs() < 1e-3), "{:?}", &out[..4]);
    }
}
