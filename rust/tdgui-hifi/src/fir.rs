//! Linear-phase FIR stages evaluated on absolute sample grids, so that any
//! output sample can be computed from the input around it (random access).
//!
//! New code (no upstream counterpart). Upstream hifi-decode band-passes the RF
//! with a 22nd-order Chebyshev II IIR run forwards and backwards
//! (`AFEFilterable`, `sosfiltfilt`) and resamples with soxr; here the same
//! magnitude response is realised as a complex FIR (see
//! [`ComplexDecimator::from_response`]) and resampling uses a Kaiser-windowed
//! sinc ([`Resampler`]). See docs/UPSTREAM.md (D9).

use std::f64::consts::PI;

/// Modified Bessel function of the first kind, order 0.
pub fn bessel_i0(x: f64) -> f64 {
    let mut sum = 1.0;
    let mut term = 1.0;
    let q = x * x / 4.0;
    for k in 1..500 {
        term *= q / (k as f64 * k as f64);
        sum += term;
        if term < sum * 1e-17 {
            break;
        }
    }
    sum
}

/// Kaiser β for a stopband attenuation of `atten_db` (Kaiser's formula).
pub fn kaiser_beta(atten_db: f64) -> f64 {
    if atten_db > 50.0 {
        0.1102 * (atten_db - 8.7)
    } else if atten_db >= 21.0 {
        0.5842 * (atten_db - 21.0).powf(0.4) + 0.07886 * (atten_db - 21.0)
    } else {
        0.0
    }
}

/// Kaiser window value at `t` in [-1, 1].
pub fn kaiser(t: f64, beta: f64) -> f64 {
    if t.abs() > 1.0 {
        return 0.0;
    }
    bessel_i0(beta * (1.0 - t * t).max(0.0).sqrt()) / bessel_i0(beta)
}

/// Half length (taps each side of the centre) for a Kaiser-windowed design
/// with transition width `transition` (fraction of the sample rate).
pub fn kaiser_half_len(atten_db: f64, transition: f64) -> usize {
    let n = (atten_db - 7.95) / (2.285 * 2.0 * PI * transition);
    (n / 2.0).ceil().max(1.0) as usize
}

fn sinc(x: f64) -> f64 {
    if x.abs() < 1e-12 {
        1.0
    } else {
        (PI * x).sin() / (PI * x)
    }
}

/// Dot product of two equal-length slices (the hot loop of every FIR here).
#[inline]
pub fn dot(a: &[f32], b: &[f32]) -> f32 {
    let n = a.len().min(b.len());
    #[cfg(target_arch = "x86_64")]
    {
        if avx2_fma() {
            // SAFETY: the CPU supports AVX2 and FMA (checked at run time).
            return unsafe { dot_avx2(&a[..n], &b[..n]) };
        }
    }
    dot_portable(&a[..n], &b[..n])
}

#[cfg(target_arch = "x86_64")]
fn avx2_fma() -> bool {
    use std::sync::OnceLock;
    static HAS: OnceLock<bool> = OnceLock::new();
    *HAS.get_or_init(|| is_x86_feature_detected!("avx2") && is_x86_feature_detected!("fma"))
}

#[cfg(target_arch = "x86_64")]
#[target_feature(enable = "avx2,fma")]
unsafe fn dot_avx2(a: &[f32], b: &[f32]) -> f32 {
    use std::arch::x86_64::*;
    let n = a.len();
    let (pa, pb) = (a.as_ptr(), b.as_ptr());
    let mut acc = [_mm256_setzero_ps(); 4];
    let mut i = 0;
    while i + 32 <= n {
        for (j, acc) in acc.iter_mut().enumerate() {
            let x = _mm256_loadu_ps(pa.add(i + 8 * j));
            let y = _mm256_loadu_ps(pb.add(i + 8 * j));
            *acc = _mm256_fmadd_ps(x, y, *acc);
        }
        i += 32;
    }
    while i + 8 <= n {
        acc[0] = _mm256_fmadd_ps(_mm256_loadu_ps(pa.add(i)), _mm256_loadu_ps(pb.add(i)), acc[0]);
        i += 8;
    }
    let s = _mm256_add_ps(_mm256_add_ps(acc[0], acc[1]), _mm256_add_ps(acc[2], acc[3]));
    let lo = _mm256_castps256_ps128(s);
    let hi = _mm256_extractf128_ps(s, 1);
    let q = _mm_add_ps(lo, hi);
    let q = _mm_add_ps(q, _mm_movehl_ps(q, q));
    let q = _mm_add_ss(q, _mm_shuffle_ps(q, q, 1));
    let mut sum = _mm_cvtss_f32(q);
    while i < n {
        sum += a[i] * b[i];
        i += 1;
    }
    sum
}

/// Two dot products sharing one input: (Σ a·x, Σ b·x).
#[inline]
pub fn dot2(a: &[f32], b: &[f32], x: &[f32]) -> (f32, f32) {
    let n = a.len().min(b.len()).min(x.len());
    #[cfg(target_arch = "x86_64")]
    {
        if avx2_fma() {
            // SAFETY: the CPU supports AVX2 and FMA (checked at run time).
            return unsafe { dot2_avx2(&a[..n], &b[..n], &x[..n]) };
        }
    }
    (dot_portable(&a[..n], &x[..n]), dot_portable(&b[..n], &x[..n]))
}

#[cfg(target_arch = "x86_64")]
#[target_feature(enable = "avx2,fma")]
unsafe fn dot2_avx2(a: &[f32], b: &[f32], x: &[f32]) -> (f32, f32) {
    use std::arch::x86_64::*;
    unsafe fn hsum(v: __m256) -> f32 {
        let q = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1));
        let q = _mm_add_ps(q, _mm_movehl_ps(q, q));
        _mm_cvtss_f32(_mm_add_ss(q, _mm_shuffle_ps(q, q, 1)))
    }
    let n = a.len();
    let (pa, pb, px) = (a.as_ptr(), b.as_ptr(), x.as_ptr());
    let mut ra = [_mm256_setzero_ps(); 2];
    let mut rb = [_mm256_setzero_ps(); 2];
    let mut i = 0;
    while i + 16 <= n {
        for j in 0..2 {
            let v = _mm256_loadu_ps(px.add(i + 8 * j));
            ra[j] = _mm256_fmadd_ps(_mm256_loadu_ps(pa.add(i + 8 * j)), v, ra[j]);
            rb[j] = _mm256_fmadd_ps(_mm256_loadu_ps(pb.add(i + 8 * j)), v, rb[j]);
        }
        i += 16;
    }
    let mut sa = hsum(_mm256_add_ps(ra[0], ra[1]));
    let mut sb = hsum(_mm256_add_ps(rb[0], rb[1]));
    while i < n {
        sa += a[i] * x[i];
        sb += b[i] * x[i];
        i += 1;
    }
    (sa, sb)
}

/// Portable version: 16 independent lanes, which LLVM vectorises.
fn dot_portable(a: &[f32], b: &[f32]) -> f32 {
    let mut acc = [0.0f32; 16];
    let ca = a.chunks_exact(16);
    let cb = b.chunks_exact(16);
    let (ra, rb) = (ca.remainder(), cb.remainder());
    for (x, y) in ca.zip(cb) {
        for i in 0..16 {
            acc[i] += x[i] * y[i];
        }
    }
    let mut s = 0.0f32;
    for (x, y) in ra.iter().zip(rb) {
        s += x * y;
    }
    s + acc.iter().sum::<f32>()
}

/// Real low-pass FIR decimating by `factor`: `y[m] = Σ_k h[k]·x[m·factor + k]`,
/// k in [-half, half] (zero phase, so output sample m is at input time
/// m·factor exactly).
pub struct Decimator {
    pub factor: usize,
    pub half: usize,
    taps: Vec<f32>,
}

impl Decimator {
    /// Windowed-sinc low-pass with cutoff `cutoff` (fraction of the input
    /// rate, −6 dB point), transition width `transition`, attenuation
    /// `atten_db`.
    pub fn lowpass(factor: usize, cutoff: f64, transition: f64, atten_db: f64) -> Self {
        let half = kaiser_half_len(atten_db, transition);
        let beta = kaiser_beta(atten_db);
        let mut taps: Vec<f64> = (-(half as i64)..=half as i64)
            .map(|k| 2.0 * cutoff * sinc(2.0 * cutoff * k as f64) * kaiser(k as f64 / (half as f64 + 1.0), beta))
            .collect();
        let sum: f64 = taps.iter().sum();
        taps.iter_mut().for_each(|t| *t /= sum);
        Self { factor, half, taps: taps.into_iter().map(|t| t as f32).collect() }
    }

    /// Input samples needed for outputs `[first, first + len)`: (start, len).
    pub fn input_range(&self, first: i64, len: usize) -> (i64, usize) {
        let start = first * self.factor as i64 - self.half as i64;
        let n = (len.max(1) - 1) * self.factor + 2 * self.half + 1;
        (start, n)
    }

    /// `x` holds input samples from absolute index `x_start`.
    pub fn process(&self, x: &[f32], x_start: i64, first: i64, len: usize) -> Vec<f32> {
        (0..len)
            .map(|i| {
                let c = (first + i as i64) * self.factor as i64 - self.half as i64 - x_start;
                dot(&self.taps, &x[c as usize..c as usize + self.taps.len()])
            })
            .collect()
    }
}

/// Complex band-pass FIR on a real input, decimating by `factor`:
/// `z[m] = Σ_k g[k]·x[m·factor + k]`, k in [-half, half], with complex `g`.
/// Its response is designed to follow an arbitrary magnitude on positive
/// frequencies and to reject negative ones, so `z` is the analytic signal of
/// the band.
pub struct ComplexDecimator {
    pub factor: usize,
    pub half: usize,
    re: Vec<f32>,
    im: Vec<f32>,
}

impl ComplexDecimator {
    /// Frequency-sampling design: `target(f_hz)` (linear magnitude, zero
    /// phase) on `bins` points over [0, fs/2], zero on negative frequencies,
    /// windowed to `2·half + 1` taps with a Kaiser window of `beta`.
    pub fn from_response(
        fs: f64,
        factor: usize,
        half: usize,
        beta: f64,
        bins: usize,
        target: impl Fn(f64) -> f64,
    ) -> Self {
        // h[n] = 1/N Σ_i T(f_i) e^{+j2π f_i n / fs} over a full circle of N
        // bins; only positive-frequency bins are non-zero.
        let n_fft = bins * 2;
        let mut active: Vec<(f64, f64)> = Vec::new(); // (omega, T)
        for i in 0..=bins {
            let f = i as f64 * fs / n_fft as f64;
            let t = target(f);
            if t > 1e-12 {
                // half weight at DC and Nyquist (shared with the negative side)
                let w = if i == 0 || i == bins { 0.5 } else { 1.0 };
                active.push((2.0 * PI * i as f64 / n_fft as f64, t * w));
            }
        }
        // g[k] = h[-k] = 1/N Σ_i T_i e^{-jω_i k}, k in [-half, half];
        // accumulate per bin with a rotating phasor.
        let taps = 2 * half + 1;
        let mut acc_re = vec![0.0f64; taps];
        let mut acc_im = vec![0.0f64; taps];
        for &(w, t) in &active {
            let (sr, si) = ((-w).cos(), (-w).sin());
            // phasor at k = -half
            let start = w * half as f64;
            let (mut pr, mut pi) = (t * start.cos(), t * start.sin());
            for j in 0..taps {
                acc_re[j] += pr;
                acc_im[j] += pi;
                let nr = pr * sr - pi * si;
                pi = pr * si + pi * sr;
                pr = nr;
            }
        }
        let mut re = Vec::with_capacity(taps);
        let mut im = Vec::with_capacity(taps);
        for (j, k) in (-(half as i64)..=half as i64).enumerate() {
            let win = kaiser(k as f64 / (half as f64 + 1.0), beta) / n_fft as f64;
            re.push((acc_re[j] * win) as f32);
            im.push((acc_im[j] * win) as f32);
        }
        Self { factor, half, re, im }
    }

    /// Input samples needed for outputs `[first, first + len)`: (start, len).
    pub fn input_range(&self, first: i64, len: usize) -> (i64, usize) {
        let start = first * self.factor as i64 - self.half as i64;
        let n = (len.max(1) - 1) * self.factor + 2 * self.half + 1;
        (start, n)
    }

    /// Returns (re, im). `x` holds input samples from absolute index `x_start`.
    pub fn process(&self, x: &[f32], x_start: i64, first: i64, len: usize) -> (Vec<f32>, Vec<f32>) {
        let mut out_re = Vec::with_capacity(len);
        let mut out_im = Vec::with_capacity(len);
        let taps = self.re.len();
        for i in 0..len {
            let c = ((first + i as i64) * self.factor as i64 - self.half as i64 - x_start) as usize;
            let w = &x[c..c + taps];
            let (r, i) = dot2(&self.re, &self.im, w);
            out_re.push(r);
            out_im.push(i);
        }
        (out_re, out_im)
    }

    /// Magnitude response at `f_hz` (for tests and documentation).
    pub fn response(&self, f_hz: f64, fs: f64) -> f64 {
        let (mut sr, mut si) = (0.0, 0.0);
        for (i, k) in (-(self.half as i64)..=self.half as i64).enumerate() {
            // Σ g[k] e^{+jωk}
            let w = 2.0 * PI * f_hz / fs * k as f64;
            let (c, s) = (w.cos(), w.sin());
            let (gr, gi) = (f64::from(self.re[i]), f64::from(self.im[i]));
            sr += gr * c - gi * s;
            si += gr * s + gi * c;
        }
        (sr * sr + si * si).sqrt()
    }
}

/// Band-limited resampler between two rates on absolute grids: output sample
/// `n` is at input position `n · in_rate / out_rate`. Kaiser-windowed sinc,
/// stored as a polyphase table (exact phases when the rate ratio is a small
/// fraction, otherwise interpolated between 1024 phases).
pub struct Resampler {
    in_rate: f64,
    out_rate: f64,
    half: usize,
    /// Exact rational step: position = n·num/den (in input samples).
    exact: Option<(i64, i64)>,
    phases: usize,
    /// `phases + 1` rows of `2·half` taps; row p is for fractional offset p/phases.
    table: Vec<f32>,
}

fn gcd(a: i64, b: i64) -> i64 {
    if b == 0 { a.abs() } else { gcd(b, a % b) }
}

impl Resampler {
    /// `passband` and `stopband` are fractions of the lower Nyquist rate.
    pub fn new(in_rate: f64, out_rate: f64, passband: f64, stopband: f64, atten_db: f64) -> Self {
        let nyq = in_rate.min(out_rate) / 2.0;
        let cutoff = nyq * (passband + stopband) / 2.0 / in_rate; // fraction of in_rate
        let transition = nyq * (stopband - passband) / in_rate;
        let half = kaiser_half_len(atten_db, transition);
        let beta = kaiser_beta(atten_db);
        // exact rational ratio when both rates are integral and the
        // denominator is small
        let exact = if in_rate.fract() == 0.0 && out_rate.fract() == 0.0 {
            let (a, b) = (in_rate as i64, out_rate as i64);
            let g = gcd(a, b);
            let (num, den) = (a / g, b / g);
            (den <= 4096).then_some((num, den))
        } else {
            None
        };
        let phases = exact.map_or(1024, |(_, den)| den as usize);
        let width = 2 * half;
        let mut table = vec![0.0f32; (phases + 1) * width];
        let gain = 2.0 * cutoff;
        for p in 0..=phases {
            let frac = p as f64 / phases as f64;
            // taps for input samples floor(pos) - half + 1 + j, j in 0..width,
            // at distance d = (floor(pos) - half + 1 + j) - pos
            let row = &mut table[p * width..(p + 1) * width];
            let mut sum = 0.0;
            let mut tmp = vec![0.0f64; width];
            for (j, t) in tmp.iter_mut().enumerate() {
                let d = (j as f64 - half as f64 + 1.0) - frac;
                *t = gain * sinc(2.0 * cutoff * d) * kaiser(d / half as f64, beta);
                sum += *t;
            }
            for (r, t) in row.iter_mut().zip(&tmp) {
                // normalise DC gain to exactly 1 per phase
                *r = (t / sum) as f32;
            }
        }
        Self { in_rate, out_rate, half, exact, phases, table }
    }

    fn position(&self, n: i64) -> (i64, f64, usize) {
        match self.exact {
            Some((num, den)) => {
                let p = n * num;
                let base = p.div_euclid(den);
                let ph = p.rem_euclid(den) as usize;
                (base, 0.0, ph)
            }
            None => {
                let pos = n as f64 * self.in_rate / self.out_rate;
                let base = pos.floor();
                let f = (pos - base) * self.phases as f64;
                let ph = (f.floor() as usize).min(self.phases - 1);
                (base as i64, f - ph as f64, ph)
            }
        }
    }

    /// Input samples needed for outputs `[first, first + len)`: (start, len).
    pub fn input_range(&self, first: i64, len: usize) -> (i64, usize) {
        let (b0, _, _) = self.position(first);
        let (b1, _, _) = self.position(first + len.max(1) as i64 - 1);
        let start = b0 - self.half as i64 + 1;
        (start, (b1 - b0) as usize + 2 * self.half)
    }

    /// `x` holds input samples from absolute index `x_start`.
    pub fn process(&self, x: &[f32], x_start: i64, first: i64, len: usize) -> Vec<f32> {
        let width = 2 * self.half;
        (0..len)
            .map(|i| {
                let (base, frac, ph) = self.position(first + i as i64);
                let s = (base - self.half as i64 + 1 - x_start) as usize;
                let w = &x[s..s + width];
                let a = dot(&self.table[ph * width..(ph + 1) * width], w);
                if self.exact.is_some() || frac == 0.0 {
                    a
                } else {
                    let b = dot(&self.table[(ph + 1) * width..(ph + 2) * width], w);
                    a + (b - a) * frac as f32
                }
            })
            .collect()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tone(rate: f64, f: f64, start: i64, n: usize) -> Vec<f32> {
        (0..n)
            .map(|i| (2.0 * PI * f * (start + i as i64) as f64 / rate).sin() as f32)
            .collect()
    }

    #[test]
    fn dot_paths_agree() {
        let a: Vec<f32> = (0..1001).map(|i| ((i * 7919) % 1000) as f32 / 1000.0 - 0.5).collect();
        let b: Vec<f32> = (0..1001).map(|i| ((i * 104729) % 997) as f32 / 997.0 - 0.5).collect();
        let exact: f64 = a.iter().zip(&b).map(|(x, y)| f64::from(*x) * f64::from(*y)).sum();
        assert!((f64::from(dot(&a, &b)) - exact).abs() < 1e-3);
        assert!((f64::from(dot_portable(&a, &b)) - exact).abs() < 1e-3);
    }

    #[test]
    fn resampler_tone_in_tone_out() {
        for (fi, fo, f) in [(1.0e6, 192000.0, 5000.0), (192000.0, 48000.0, 1000.0), (1142857.142857, 192000.0, 7000.0)] {
            let r = Resampler::new(fi, fo, 0.85, 1.0, 120.0);
            let first = 12345;
            let (s, n) = r.input_range(first, 2000);
            let x = tone(fi, f, s, n);
            let y = r.process(&x, s, first, 2000);
            let want = tone(fo, f, first, 2000);
            let err = y.iter().zip(&want).map(|(a, b)| (a - b).abs()).fold(0.0, f32::max);
            assert!(err < 2e-4, "{fi}->{fo}: err {err}");
        }
    }

    #[test]
    fn resampler_rejects_alias() {
        let r = Resampler::new(192000.0, 48000.0, 0.9, 1.0, 120.0);
        let (s, n) = r.input_range(0, 4000);
        let x = tone(192000.0, 30000.0, s, n);
        let y = r.process(&x, s, 0, 4000);
        let peak = y.iter().fold(0.0f32, |m, v| m.max(v.abs()));
        assert!(peak < 1e-5, "alias leak {peak}");
    }

    #[test]
    fn decimator_passes_and_stops() {
        let d = Decimator::lowpass(4, 0.15, 0.05, 100.0);
        let (s, n) = d.input_range(100, 500);
        let pass = d.process(&tone(1.0, 0.05, s, n), s, 100, 500);
        let want = tone(0.25, 0.05, 100, 500);
        let err = pass.iter().zip(&want).map(|(a, b)| (a - b).abs()).fold(0.0, f32::max);
        assert!(err < 1e-4, "{err}");
        let stop = d.process(&tone(1.0, 0.3, s, n), s, 100, 500);
        assert!(stop.iter().all(|v| v.abs() < 1e-4));
    }

    #[test]
    fn complex_decimator_is_analytic() {
        let fs = 5e6;
        let cd = ComplexDecimator::from_response(fs, 5, 400, kaiser_beta(100.0), 8192, |f| {
            if (f - 1.4e6).abs() < 250e3 { 1.0 } else { 0.0 }
        });
        assert!((cd.response(1.4e6, fs) - 1.0).abs() < 1e-3);
        assert!(cd.response(-1.4e6, fs) < 1e-4);
        assert!(cd.response(2.2e6, fs) < 1e-4);
        // a tone at 1.45 MHz comes out as a complex exponential of unit size
        let (s, n) = cd.input_range(10, 200);
        let x = tone(fs, 1.45e6, s, n);
        let (re, im) = cd.process(&x, s, 10, 200);
        for (a, b) in re.iter().zip(&im) {
            let m = (a * a + b * b).sqrt();
            assert!((m - 0.5).abs() < 1e-3, "{m}");
        }
    }
}
