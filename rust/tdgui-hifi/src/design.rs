//! IIR filter design: a port of the parts of `scipy.signal` hifi-decode uses
//! (`cheby2`, `butter`, `zpk2sos`, `bilinear`, `freqz`).
//!
//! Ported from SciPy 1.18 `scipy/signal/_filter_design.py` (BSD-3-Clause),
//! as used by vhs-decode's hifi-decode (GPL-3). The arithmetic follows NumPy's
//! complex semantics (real operands promoted to complex, Smith division,
//! principal-branch `sqrt` honouring the sign of a zero imaginary part) so
//! that pole/zero ordering and pairing in [`zpk2sos`] come out the same as
//! SciPy's. Coefficients agree with SciPy to ~1e-12 relative (see tests).
//!
//! Reference values in the tests were generated with SciPy 1.18.1 / NumPy;
//! the generator is in the doc comment of the `tests` module.

use std::f64::consts::PI;
use std::ops::{Add, Div, Mul, Neg, Sub};

/// Minimal complex number (f64) with NumPy-compatible arithmetic.
#[derive(Clone, Copy, Debug, PartialEq, Default)]
pub struct Complex {
    pub re: f64,
    pub im: f64,
}

impl Complex {
    pub const ZERO: Complex = Complex { re: 0.0, im: 0.0 };
    pub const ONE: Complex = Complex { re: 1.0, im: 0.0 };

    pub const fn new(re: f64, im: f64) -> Self {
        Complex { re, im }
    }
    pub const fn real(re: f64) -> Self {
        Complex { re, im: 0.0 }
    }
    pub fn conj(self) -> Self {
        Complex::new(self.re, -self.im)
    }
    /// |z| (hypot, as `np.abs`).
    pub fn abs(self) -> f64 {
        self.re.hypot(self.im)
    }
    pub fn norm_sqr(self) -> f64 {
        self.re * self.re + self.im * self.im
    }
    pub fn arg(self) -> f64 {
        self.im.atan2(self.re)
    }
    /// `np.isreal`: imaginary part exactly zero.
    pub fn is_real(self) -> bool {
        self.im == 0.0
    }
    /// e^{j·theta}.
    pub fn cis(theta: f64) -> Self {
        Complex::new(theta.cos(), theta.sin())
    }
    pub fn exp(self) -> Self {
        let e = self.re.exp();
        Complex::new(e * self.im.cos(), e * self.im.sin())
    }
    /// Complex hyperbolic sine (C99 `csinh` formula).
    pub fn sinh(self) -> Self {
        Complex::new(
            self.re.sinh() * self.im.cos(),
            self.re.cosh() * self.im.sin(),
        )
    }
    /// Principal square root (C99 `csqrt`; the result's imaginary part takes
    /// the sign of the input's, including a signed zero).
    pub fn sqrt(self) -> Self {
        let (a, b) = (self.re, self.im);
        if a == 0.0 && b == 0.0 {
            return Complex::new(0.0, b);
        }
        let t = ((a.abs() + a.hypot(b)) * 0.5).sqrt();
        if a >= 0.0 {
            Complex::new(t, b / (2.0 * t))
        } else {
            Complex::new(b.abs() / (2.0 * t), t.copysign(b))
        }
    }
    /// NumPy `np.square` for complex.
    pub fn square(self) -> Self {
        Complex::new(
            self.re * self.re - self.im * self.im,
            self.re * self.im + self.im * self.re,
        )
    }
}

impl From<f64> for Complex {
    fn from(re: f64) -> Self {
        Complex::real(re)
    }
}

impl Add for Complex {
    type Output = Complex;
    fn add(self, o: Complex) -> Complex {
        Complex::new(self.re + o.re, self.im + o.im)
    }
}
impl Sub for Complex {
    type Output = Complex;
    fn sub(self, o: Complex) -> Complex {
        Complex::new(self.re - o.re, self.im - o.im)
    }
}
impl Mul for Complex {
    type Output = Complex;
    fn mul(self, o: Complex) -> Complex {
        Complex::new(
            self.re * o.re - self.im * o.im,
            self.re * o.im + self.im * o.re,
        )
    }
}
impl Div for Complex {
    type Output = Complex;
    /// Smith's algorithm, exactly as NumPy's complex `true_divide` loop.
    fn div(self, o: Complex) -> Complex {
        let (ar, ai, br, bi) = (self.re, self.im, o.re, o.im);
        if br.abs() >= bi.abs() {
            if br == 0.0 && bi == 0.0 {
                return Complex::new(ar / br.abs(), ai / br.abs());
            }
            let rat = bi / br;
            let scl = 1.0 / (br + bi * rat);
            Complex::new((ar + ai * rat) * scl, (ai - ar * rat) * scl)
        } else {
            let rat = br / bi;
            let scl = 1.0 / (bi + br * rat);
            Complex::new((ar * rat + ai) * scl, (ai * rat - ar) * scl)
        }
    }
}
impl Neg for Complex {
    type Output = Complex;
    fn neg(self) -> Complex {
        Complex::new(-self.re, -self.im)
    }
}
// Mixed real/complex ops promote the real operand to complex first, as NumPy
// does (this matters for signed zeros feeding `sqrt`).
impl Add<f64> for Complex {
    type Output = Complex;
    fn add(self, o: f64) -> Complex {
        self + Complex::real(o)
    }
}
impl Sub<f64> for Complex {
    type Output = Complex;
    fn sub(self, o: f64) -> Complex {
        self - Complex::real(o)
    }
}
impl Mul<f64> for Complex {
    type Output = Complex;
    fn mul(self, o: f64) -> Complex {
        self * Complex::real(o)
    }
}
impl Div<f64> for Complex {
    type Output = Complex;
    fn div(self, o: f64) -> Complex {
        self / Complex::real(o)
    }
}

/// Zeros, poles and gain of a transfer function.
#[derive(Clone, Debug, PartialEq)]
pub struct Zpk {
    pub z: Vec<Complex>,
    pub p: Vec<Complex>,
    pub k: f64,
}

/// Filter band; frequencies in Hz.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Band {
    Lowpass(f64),
    Highpass(f64),
    Bandpass(f64, f64),
}

fn cprod(v: &[Complex]) -> Complex {
    v.iter().fold(Complex::ONE, |acc, &x| acc * x)
}

/// `scipy.signal.buttap`.
fn buttap(n: usize) -> Zpk {
    let jpi = Complex::new(0.0, PI);
    let p = (0..n)
        .map(|i| {
            let m = -(n as f64) + 1.0 + 2.0 * i as f64;
            -((jpi * m) / (2.0 * n as f64)).exp()
        })
        .collect();
    Zpk { z: vec![], p, k: 1.0 }
}

/// `scipy.signal.cheb2ap`.
fn cheb2ap(n: usize, rs: f64) -> Zpk {
    if n == 0 {
        return Zpk { z: vec![], p: vec![], k: 1.0 };
    }
    let nf = n as f64;
    let de = 1.0 / (10f64.powf(0.1 * rs) - 1.0).sqrt();
    let mu = (1.0 / de).asinh() / nf;
    let ms: Vec<f64> = if n % 2 == 1 {
        let mut m: Vec<f64> = (0..)
            .map(|i| -nf + 1.0 + 2.0 * i as f64)
            .take_while(|&m| m < 0.0)
            .collect();
        m.extend((0..).map(|i| 2.0 + 2.0 * i as f64).take_while(|&m| m < nf));
        m
    } else {
        (0..n).map(|i| -nf + 1.0 + 2.0 * i as f64).collect()
    };
    let j = Complex::new(0.0, 1.0);
    let z: Vec<Complex> = ms
        .iter()
        .map(|&m| j / (m * PI / (2.0 * nf)).sin())
        .collect();
    let p: Vec<Complex> = (0..n)
        .map(|i| {
            let m1 = -nf + 1.0 + 2.0 * i as f64;
            let theta1 = PI * m1 / (2.0 * nf);
            let w = Complex::real(mu) + j * theta1;
            Complex::real(-1.0) / w.sinh()
        })
        .collect();
    let negp: Vec<Complex> = p.iter().map(|&x| -x).collect();
    let negz: Vec<Complex> = z.iter().map(|&x| -x).collect();
    let k = (cprod(&negp) / cprod(&negz)).re;
    Zpk { z, p, k }
}

fn relative_degree(zpk: &Zpk) -> usize {
    assert!(
        zpk.p.len() >= zpk.z.len(),
        "improper transfer function: more zeros than poles"
    );
    zpk.p.len() - zpk.z.len()
}

fn lp2lp_zpk(zpk: Zpk, wo: f64) -> Zpk {
    let degree = relative_degree(&zpk);
    Zpk {
        z: zpk.z.iter().map(|&z| Complex::real(wo) * z).collect(),
        p: zpk.p.iter().map(|&p| Complex::real(wo) * p).collect(),
        k: zpk.k * wo.powi(degree as i32),
    }
}

fn lp2hp_zpk(zpk: Zpk, wo: f64) -> Zpk {
    let degree = relative_degree(&zpk);
    let mut z: Vec<Complex> = zpk.z.iter().map(|&z| Complex::real(wo) / z).collect();
    let p: Vec<Complex> = zpk.p.iter().map(|&p| Complex::real(wo) / p).collect();
    z.extend(std::iter::repeat(Complex::ZERO).take(degree));
    let negz: Vec<Complex> = zpk.z.iter().map(|&x| -x).collect();
    let negp: Vec<Complex> = zpk.p.iter().map(|&x| -x).collect();
    let k = zpk.k * (cprod(&negz) / cprod(&negp)).re;
    Zpk { z, p, k }
}

fn lp2bp_zpk(zpk: Zpk, wo: f64, bw: f64) -> Zpk {
    let degree = relative_degree(&zpk);
    let shift = |v: &[Complex]| -> Vec<Complex> {
        let lp: Vec<Complex> = v.iter().map(|&x| (x * bw) / 2.0).collect();
        let wo2 = wo * wo;
        let mut out: Vec<Complex> = lp.iter().map(|&x| x + (x.square() - wo2).sqrt()).collect();
        out.extend(lp.iter().map(|&x| x - (x.square() - wo2).sqrt()));
        out
    };
    let mut z = shift(&zpk.z);
    let p = shift(&zpk.p);
    z.extend(std::iter::repeat(Complex::ZERO).take(degree));
    Zpk { z, p, k: zpk.k * bw.powi(degree as i32) }
}

/// `scipy.signal.bilinear_zpk`.
pub fn bilinear_zpk(zpk: &Zpk, fs: f64) -> Zpk {
    let degree = relative_degree(zpk);
    let fs2 = Complex::real(2.0 * fs);
    let mut z: Vec<Complex> = zpk.z.iter().map(|&z| (fs2 + z) / (fs2 - z)).collect();
    let p: Vec<Complex> = zpk.p.iter().map(|&p| (fs2 + p) / (fs2 - p)).collect();
    z.extend(std::iter::repeat(Complex::real(-1.0)).take(degree));
    let nz: Vec<Complex> = zpk.z.iter().map(|&z| fs2 - z).collect();
    let np_: Vec<Complex> = zpk.p.iter().map(|&p| fs2 - p).collect();
    let k = zpk.k * (cprod(&nz) / cprod(&np_)).re;
    Zpk { z, p, k }
}

/// `scipy.signal.iirfilter(..., analog=False, fs=fs, output="zpk")` given an
/// analog lowpass prototype.
fn iirfilter_digital(proto: Zpk, band: Band, fs: f64) -> Zpk {
    let nyq = fs / 2.0;
    let warp = |f: f64| -> f64 {
        let wn = f / nyq;
        assert!(
            wn > 0.0 && wn < 1.0,
            "digital filter critical frequencies must be 0 < Wn < fs/2 (got {f} Hz at fs={fs})"
        );
        2.0 * 2.0 * (PI * wn / 2.0).tan()
    };
    let analog = match band {
        Band::Lowpass(f) => lp2lp_zpk(proto, warp(f)),
        Band::Highpass(f) => lp2hp_zpk(proto, warp(f)),
        Band::Bandpass(f1, f2) => {
            assert!(f1 < f2, "Wn[0] must be less than Wn[1]");
            let (w1, w2) = (warp(f1), warp(f2));
            lp2bp_zpk(proto, (w1 * w2).sqrt(), w2 - w1)
        }
    };
    bilinear_zpk(&analog, 2.0)
}

/// `scipy.signal.cheby2(order, rs_db, Wn, btype, fs=fs, output="zpk")`.
pub fn cheby2(order: usize, rs_db: f64, band: Band, fs: f64) -> Zpk {
    assert!(rs_db >= 0.0, "stopband attenuation must be positive");
    iirfilter_digital(cheb2ap(order, rs_db), band, fs)
}

/// `scipy.signal.butter(order, Wn, btype, fs=fs, output="zpk")`.
pub fn butter(order: usize, band: Band, fs: f64) -> Zpk {
    iirfilter_digital(buttap(order), band, fs)
}

/// `scipy.signal._filter_design._cplxreal`: returns (complex values with
/// positive imaginary part, one per conjugate pair; real values).
fn cplxreal(z: &[Complex]) -> (Vec<Complex>, Vec<f64>) {
    let tol = 100.0 * f64::EPSILON;
    let mut z = z.to_vec();
    // np.lexsort((abs(imag), real)): stable, primary key real part.
    z.sort_by(|a, b| {
        a.re.partial_cmp(&b.re)
            .unwrap()
            .then(a.im.abs().partial_cmp(&b.im.abs()).unwrap())
    });
    let mut zr = Vec::new();
    let mut zp = Vec::new();
    let mut zn = Vec::new();
    for &v in &z {
        if v.im.abs() <= tol * v.abs() {
            zr.push(v.re);
        } else if v.im > 0.0 {
            zp.push(v);
        } else {
            zn.push(v);
        }
    }
    if zp.is_empty() && zn.is_empty() {
        return (vec![], zr);
    }
    assert!(zp.len() == zn.len(), "complex value with no matching conjugate");
    // Runs of (approximately) the same real part, each sorted by |imag|.
    let n = zp.len();
    let mut start = 0;
    while start < n {
        let mut stop = start + 1;
        while stop < n && zp[stop].re - zp[stop - 1].re <= tol * zp[stop - 1].abs() {
            stop += 1;
        }
        if stop - start > 1 {
            let key = |a: &Complex, b: &Complex| a.im.abs().partial_cmp(&b.im.abs()).unwrap();
            zp[start..stop].sort_by(key);
            zn[start..stop].sort_by(key);
        }
        start = stop;
    }
    for (a, b) in zp.iter().zip(&zn) {
        assert!(
            (*a - b.conj()).abs() <= tol * b.abs(),
            "complex value with no matching conjugate"
        );
    }
    let zc = zp
        .iter()
        .zip(&zn)
        .map(|(&a, &b)| (a + b.conj()) / 2.0)
        .collect();
    (zc, zr)
}

/// `np.poly` (real part; inputs are conjugate pairs or reals).
fn poly(roots: &[Complex]) -> Vec<f64> {
    let mut a = vec![Complex::ONE];
    for &r in roots {
        let mut next = vec![Complex::ZERO; a.len() + 1];
        for (i, &c) in a.iter().enumerate() {
            next[i] = next[i] + c;
            next[i + 1] = next[i + 1] + c * (-r);
        }
        a = next;
    }
    a.into_iter().map(|c| c.re).collect()
}

fn single_zpksos(z: &[Complex], p: &[Complex]) -> [f64; 6] {
    let mut sos = [0.0; 6];
    let b = poly(z);
    let a = poly(p);
    sos[3 - b.len()..3].copy_from_slice(&b);
    sos[6 - a.len()..6].copy_from_slice(&a);
    sos
}

/// Index of the element of `fro` nearest to `to`, restricted to real
/// (`Some(true)`), complex (`Some(false)`) or any (`None`) values.
fn nearest_idx(fro: &[Complex], to: Complex, which: Option<bool>) -> usize {
    let mut order: Vec<usize> = (0..fro.len()).collect();
    order.sort_by(|&a, &b| (fro[a] - to).abs().partial_cmp(&(fro[b] - to).abs()).unwrap());
    *order
        .iter()
        .find(|&&i| which.map_or(true, |real| fro[i].is_real() == real))
        .expect("no zero of the requested kind left")
}

fn idx_worst(p: &[Complex]) -> usize {
    let mut best = 0;
    let mut best_v = f64::INFINITY;
    for (i, v) in p.iter().enumerate() {
        let d = (1.0 - v.abs()).abs();
        if d < best_v {
            best_v = d;
            best = i;
        }
    }
    best
}

/// `scipy.signal.zpk2sos(z, p, k)` for a digital filter (pairing="nearest").
/// Rows are `[b0, b1, b2, a0, a1, a2]`; the gain is folded into section 0.
pub fn zpk2sos(zpk: &Zpk) -> Vec<[f64; 6]> {
    let mut z = zpk.z.clone();
    let mut p = zpk.p.clone();
    if z.is_empty() && p.is_empty() {
        return vec![[zpk.k, 0.0, 0.0, 1.0, 0.0, 0.0]];
    }
    while p.len() < z.len() {
        p.push(Complex::ZERO);
    }
    while z.len() < p.len() {
        z.push(Complex::ZERO);
    }
    let n_sections = (p.len() + 1) / 2;
    if p.len() % 2 == 1 {
        p.push(Complex::ZERO);
        z.push(Complex::ZERO);
    }
    let expand = |v: &[Complex]| -> Vec<Complex> {
        let (c, r) = cplxreal(v);
        c.into_iter().chain(r.into_iter().map(Complex::real)).collect()
    };
    let mut z = expand(&z);
    let mut p = expand(&p);
    let mut sos = vec![[0.0; 6]; n_sections];
    for si in (0..n_sections).rev() {
        let p1 = p.remove(idx_worst(&p));
        let n_real_p = p.iter().filter(|v| v.is_real()).count();
        if p1.is_real() && n_real_p == 0 {
            // Special case (1): last remaining real pole.
            let z1 = z.remove(nearest_idx(&z, p1, Some(true)));
            sos[si] = single_zpksos(&[z1, Complex::ZERO], &[p1, Complex::ZERO]);
        } else if p.len() + 1 == z.len()
            && !p1.is_real()
            && n_real_p == 1
            && z.iter().filter(|v| v.is_real()).count() == 1
        {
            // Special case (2): must pair with a complex zero.
            let z1 = z.remove(nearest_idx(&z, p1, Some(false)));
            sos[si] = single_zpksos(&[z1, z1.conj()], &[p1, p1.conj()]);
        } else {
            let p2 = if p1.is_real() {
                let real_idx: Vec<usize> = (0..p.len()).filter(|&i| p[i].is_real()).collect();
                let reals: Vec<Complex> = real_idx.iter().map(|&i| p[i]).collect();
                p.remove(real_idx[idx_worst(&reals)])
            } else {
                p1.conj()
            };
            if !z.is_empty() {
                let z1 = z.remove(nearest_idx(&z, p1, None));
                if !z1.is_real() {
                    sos[si] = single_zpksos(&[z1, z1.conj()], &[p1, p2]);
                } else if !z.is_empty() {
                    let z2 = z.remove(nearest_idx(&z, p1, Some(true)));
                    sos[si] = single_zpksos(&[z1, z2], &[p1, p2]);
                } else {
                    sos[si] = single_zpksos(&[z1], &[p1, p2]);
                }
            } else {
                sos[si] = single_zpksos(&[], &[p1, p2]);
            }
        }
    }
    debug_assert!(p.is_empty() && z.is_empty());
    for c in &mut sos[0][..3] {
        *c *= zpk.k;
    }
    sos
}

/// H(e^{j2πf/fs}) of a digital zpk filter.
pub fn freqz_zpk(zpk: &Zpk, f_hz: f64, fs: f64) -> Complex {
    let e = Complex::cis(2.0 * PI * f_hz / fs);
    let num = zpk.z.iter().fold(Complex::real(zpk.k), |acc, &z| acc * (e - z));
    let den = zpk.p.iter().fold(Complex::ONE, |acc, &p| acc * (e - p));
    num / den
}

/// H(e^{j2πf/fs}) of a cascade of second-order sections.
pub fn freqz_sos(sos: &[[f64; 6]], f_hz: f64, fs: f64) -> Complex {
    let zi = Complex::cis(-2.0 * PI * f_hz / fs); // z^-1
    let zi2 = zi * zi;
    sos.iter().fold(Complex::ONE, |acc, s| {
        let num = Complex::real(s[0]) + zi * s[1] + zi2 * s[2];
        let den = Complex::real(s[3]) + zi * s[4] + zi2 * s[5];
        acc * (num / den)
    })
}

/// H(e^{j2πf/fs}) of a transfer function `b/a` (descending powers of z).
pub fn freqz_ba(b: &[f64], a: &[f64], f_hz: f64, fs: f64) -> Complex {
    let zi = Complex::cis(-2.0 * PI * f_hz / fs);
    let eval = |c: &[f64]| {
        let mut acc = Complex::ZERO;
        let mut zp = Complex::ONE;
        for &ci in c {
            acc = acc + zp * ci;
            zp = zp * zi;
        }
        acc
    };
    eval(b) / eval(a)
}

// Ascending-order polynomial helpers mirroring numpy.polynomial.
fn trimseq(mut c: Vec<f64>) -> Vec<f64> {
    while c.len() > 1 && *c.last().unwrap() == 0.0 {
        c.pop();
    }
    c
}
fn polymul(a: &[f64], b: &[f64]) -> Vec<f64> {
    let mut out = vec![0.0; a.len() + b.len() - 1];
    for (i, &x) in a.iter().enumerate() {
        for (j, &y) in b.iter().enumerate() {
            out[i + j] += x * y;
        }
    }
    trimseq(out)
}
fn polypow(c: &[f64], n: usize) -> Vec<f64> {
    if n == 0 {
        return vec![1.0];
    }
    let mut prd = c.to_vec();
    for _ in 1..n {
        prd = polymul(&prd, c);
    }
    prd
}
fn polyadd(a: &[f64], b: &[f64]) -> Vec<f64> {
    let mut out = vec![0.0; a.len().max(b.len())];
    for (i, &x) in a.iter().enumerate() {
        out[i] += x;
    }
    for (i, &x) in b.iter().enumerate() {
        out[i] += x;
    }
    trimseq(out)
}

/// `scipy.signal.normalize` for a single numerator.
fn normalize(b: &[f64], a: &[f64]) -> (Vec<f64>, Vec<f64>) {
    let a0 = a.iter().position(|&v| v != 0.0).expect("denominator is all zeros");
    let a = &a[a0..];
    let mut num: Vec<f64> = b.iter().map(|&v| v / a[0]).collect();
    let den: Vec<f64> = a.iter().map(|&v| v / a[0]).collect();
    let mut lead = num.iter().take_while(|v| v.abs() <= 1e-14).count();
    if lead == num.len() {
        lead -= 1;
    }
    num.drain(..lead);
    (num, den)
}

/// `scipy.signal.bilinear(b, a, fs)`: analog transfer function (descending
/// powers of s) to digital (descending powers of z^-1), normalized to a[0]=1.
pub fn bilinear(b: &[f64], a: &[f64], fs: f64) -> (Vec<f64>, Vec<f64>) {
    let trim_f = |v: &[f64]| -> Vec<f64> {
        let i = v.iter().position(|&x| x != 0.0).unwrap_or(v.len());
        v[i..].to_vec()
    };
    let b = trim_f(b);
    let a = trim_f(a);
    let fac = (fs * 2.0).sqrt();
    let zp1 = [1.0 / fac, 1.0 / fac];
    let zm1 = [-1.0 * fac, 1.0 * fac];
    let n = a.len().max(b.len()) - 1;
    let build = |c: &[f64]| -> Vec<f64> {
        let mut sum = vec![0.0];
        for (q, &cq) in c.iter().rev().enumerate() {
            let term = polymul(&polypow(&zp1, n - q), &polypow(&zm1, q));
            let term: Vec<f64> = term.iter().map(|&t| cq * t).collect();
            sum = polyadd(&sum, &trimseq(term));
        }
        sum.reverse();
        sum
    };
    normalize(&build(&b), &build(&a))
}

#[cfg(test)]
mod tests {
    //! Expected values generated with SciPy 1.18.1 by this script, whose
    //! output is pasted verbatim below:
    //!
    //! ```python
    //! import numpy as np, scipy.signal as s
    //! cases = [(22,220,[1.4e6-371506.25,1.4e6+371506.25],'bandpass',5e6),
    //!          (22,220,[1.8e6-371506.25,1.8e6+371506.25],'bandpass',40e6),
    //!          (22,220,[1.4e6-371506.25,1.4e6+371506.25],'bandpass',10e6),
    //!          (22,200,28000,'highpass',192000)]
    //! def arr(name, v):
    //!     print(f"    const {name}: &[f64] = &[" + ", ".join(repr(float(x)) for x in v) + "];")
    //! for i,(N,rs,wn,bt,fs) in enumerate(cases):
    //!     arr(f"REF_SOS_{i}", s.cheby2(N,rs,wn,bt,fs=fs,output='sos').ravel())
    //! arr("REF_BUTTER_LP5", s.butter(5,3000,'lowpass',fs=48000,output='sos').ravel())
    //! arr("REF_BUTTER_BP4", s.butter(4,[1000,4000],'bandpass',fs=48000,output='sos').ravel())
    //! b,a = s.bilinear([1.0,2.0],[3.0,1.0],44100)
    //! arr("REF_BILINEAR", list(b)+list(a))
    //! z,p,k = s.cheby2(22,200,28000,'highpass',fs=192000,output='zpk')
    //! print(f"    const REF_HP_K: f64 = {float(k)!r};")
    //! print(f"    const REF_HP_H20K: f64 = {abs(s.freqz_zpk(z,p,k,worN=[20000.0],fs=192000)[1][0]).item()!r};")
    //! ```
    use super::*;
    const REF_SOS_0: &[f64] = &[3.3358829350094578e-09, -6.5755661241659636e-09, 3.335882935009457e-09, 1.0, 0.2671008703439948, 0.49124236707793106, 1.0, 1.9876477941176158, 0.9999999999999997, 1.0, 0.3593373008919332, 0.49630768684054405, 1.0, -1.7732983752373743, 1.0, 1.0, 0.17988147479258032, 0.5038054266074469, 1.0, 1.9000493076662148, 1.0000000000000002, 1.0, 0.4503098977855812, 0.5181546422180555, 1.0, -1.4955202240160173, 1.0000000000000002, 1.0, 0.10277702661302278, 0.5320633878190453, 1.0, 1.7680316626305115, 0.9999999999999999, 1.0, 0.534665429976234, 0.553498028368755, 1.0, -1.2348581216538985, 1.0000000000000002, 1.0, 0.03840034554534905, 0.5723613371882624, 1.0, 1.6334078889983292, 0.9999999999999999, 1.0, 0.6093371782684828, 0.5980811275557939, 1.0, -1.024789515001954, 0.9999999999999998, 1.0, -0.013009366949089956, 0.6207772942815661, 1.0, 1.5164025382573798, 1.0000000000000002, 1.0, 0.6735272648852454, 0.6480554386121625, 1.0, -0.8654857526654243, 0.9999999999999998, 1.0, -0.05272803122674622, 0.674073934105714, 1.0, 1.4220613755167721, 1.0000000000000002, 1.0, 0.7279504018624385, 0.700622708626581, 1.0, -0.7480928909763244, 0.9999999999999997, 1.0, -0.08269039357555323, 0.7300345143525696, 1.0, 1.3491793471072304, 1.0, 1.0, 0.7740642337502264, 0.7540926679506429, 1.0, -0.6637388535747334, 0.9999999999999999, 1.0, -0.10491215235825747, 0.7874385669217701, 1.0, 1.2949355143315149, 1.0000000000000002, 1.0, 0.8135510288911396, 0.8076986461272959, 1.0, -0.6056596496118299, 0.9999999999999998, 1.0, -0.12116991716447392, 0.8459067121217548, 1.0, 1.2566345688504394, 0.9999999999999999, 1.0, 0.8480312840981694, 0.8613792116357344, 1.0, -0.5692511859965589, 1.0000000000000002, 1.0, -0.13284406856016062, 0.9057351727197516, 1.0, 1.2322154686406857, 1.0000000000000002, 1.0, 0.8789232728403871, 0.9156040603676232, 1.0, -0.551707550540236, 1.0, 1.0, -0.14084061031605064, 0.9677666844890135, 1.0, 1.2203341240087087, 1.0, 1.0, 0.9073760435770711, 0.9712599749625808];
    const REF_SOS_1: &[f64] = &[1.1952773984802897e-11, -3.647550719653479e-12, 1.1952773984802896e-11, 1.0, -1.8484055602650904, 0.9234547136929138, 1.0, -1.5906499625821133, 1.0000000000000002, 1.0, -1.8458982756972937, 0.9246323501947269, 1.0, -1.99795268636138, 0.9999999999999998, 1.0, -1.853705661189176, 0.9252129188304885, 1.0, -1.7673510827538823, 0.9999999999999998, 1.0, -1.846318594291142, 0.9286115555154558, 1.0, -1.9868332346880502, 1.0, 1.0, -1.8612374368222928, 0.9295886770227983, 1.0, -1.8238004643700256, 1.0, 1.0, -1.8493641839184747, 0.9348682391671557, 1.0, -1.9757602555952771, 0.9999999999999999, 1.0, -1.8701969756124976, 0.9359328766440075, 1.0, -1.8497086318333078, 1.0000000000000004, 1.0, -1.8544501022143365, 0.9426887471462371, 1.0, -1.9675817819522443, 0.9999999999999998, 1.0, -1.8797809814337194, 0.9434897083281738, 1.0, -1.863959824672688, 0.9999999999999999, 1.0, -1.8609189689980576, 0.9513829824685055, 1.0, -1.9617916533784994, 0.9999999999999997, 1.0, -1.8893617552196635, 0.9515931661854901, 1.0, -1.9576767964215787, 0.9999999999999998, 1.0, -1.8985473517858897, 0.9597657120545182, 1.0, -1.8726023155518803, 0.9999999999999998, 1.0, -1.8682017111824512, 0.9604186341352683, 1.0, -1.9547381924263734, 0.9999999999999997, 1.0, -1.9071572356661715, 0.9677280362534986, 1.0, -1.878093838300422, 0.9999999999999999, 1.0, -1.8758923387995792, 0.9694618327121238, 1.0, -1.9526571292429307, 1.0000000000000002, 1.0, -1.915163959880519, 0.9753621155270596, 1.0, -1.881589183006978, 0.9999999999999998, 1.0, -1.8837549098048492, 0.9783565124784576, 1.0, -1.9512332682930444, 0.9999999999999998, 1.0, -1.9226352589397793, 0.9826631827604326, 1.0, -1.8836761759561096, 1.0, 1.0, -1.8916962089848317, 0.9870798196004318, 1.0, -1.950342835428533, 1.0000000000000002, 1.0, -1.92969011957685, 0.9896985218905557, 1.0, -1.8846553497737766, 0.9999999999999997, 1.0, -1.8997292819262412, 0.9956966776752895, 1.0, -1.9499141004731133, 0.9999999999999999, 1.0, -1.9364697428195916, 0.9965778758091103];
    const REF_SOS_2: &[f64] = &[1.233016099600642e-10, 2.186298738046267e-10, 1.2330160996006417e-10, 1.0, -1.1091349453808672, 0.7212394034916376, 1.0, 0.7592077221644007, 1.0000000000000002, 1.0, -1.074701567447748, 0.7253528927630364, 1.0, -1.989589836432746, 1.0000000000000002, 1.0, -1.1497833038509437, 0.7270699843947945, 1.0, 0.04989271900708201, 0.9999999999999998, 1.0, -1.0485927121947638, 0.7389499656148573, 1.0, -1.92343390263372, 1.0000000000000002, 1.0, -1.193645796263481, 0.7418697850232951, 1.0, -0.3319344505201246, 0.9999999999999999, 1.0, -1.0315530891557938, 0.7603697383088135, 1.0, -1.8414107995394178, 0.9999999999999999, 1.0, -1.237677509294346, 0.7635816894613083, 1.0, -0.5471766167881332, 1.0000000000000002, 1.0, -1.0230641819388515, 0.7873844291083844, 1.0, -1.7712088131216424, 1.0000000000000002, 1.0, -1.2795260628581597, 0.7897721692837807, 1.0, -0.6776856899291043, 1.0000000000000002, 1.0, -1.021822152610053, 0.8178409848783904, 1.0, -1.7171768545668287, 1.0, 1.0, -1.3178331064307267, 0.8182655892475957, 1.0, -1.676882734560343, 0.9999999999999998, 1.0, -1.3521394297505414, 0.8474710835632613, 1.0, -0.7610814146043636, 1.0, 1.0, -1.0262678389207818, 0.8500602411947918, 1.0, -1.647257079499755, 0.9999999999999998, 1.0, -1.3826120785322968, 0.8764289885224892, 1.0, -0.8157068511788209, 0.9999999999999999, 1.0, -1.0349713775891465, 0.882969205185991, 1.0, -1.6258907700249452, 0.9999999999999996, 1.0, -1.4097697713334465, 0.9047097433013456, 1.0, -0.8511193914404164, 0.9999999999999999, 1.0, -1.0468353669217654, 0.9160600934575274, 1.0, -1.611101970562166, 1.0000000000000002, 1.0, -1.4342794381698007, 0.9322748807714216, 1.0, -0.8724960947265913, 1.0, 1.0, -1.0611647436290852, 0.9492770082304195, 1.0, -1.6017874374262073, 1.0, 1.0, -1.4568285130273353, 0.9593551108795471, 1.0, -0.8825844482659989, 1.0000000000000002, 1.0, -1.0776660484510967, 0.982893339513438, 1.0, -1.5972851216322292, 1.0, 1.0, -1.4780518793152084, 0.9863615488193553];
    const REF_SOS_3: &[f64] = &[0.0003157302519017298, -0.0006298993514481537, 0.0003157302519017297, 1.0, -0.43719385757469564, 0.04962368289155234, 1.0, -1.9565241049140387, 1.0, 1.0, -0.43256167366500786, 0.06330446665826396, 1.0, -1.8846268733008347, 0.9999999999999998, 1.0, -0.42376591981854206, 0.09068106188662933, 1.0, -1.7883941902678957, 0.9999999999999998, 1.0, -0.4117240861285277, 0.13183172295256537, 1.0, -1.6787069049324232, 0.9999999999999998, 1.0, -0.39776968943878405, 0.18699357268541755, 1.0, -1.566345873854291, 1.0000000000000002, 1.0, -0.38361855905237036, 0.2567059572273085, 1.0, -1.4606452358464168, 1.0000000000000004, 1.0, -0.37135070180868934, 0.342006195704206, 1.0, -1.368886093364077, 1.0, 1.0, -0.36342752613330737, 0.4446917227493862, 1.0, -1.2962709249212787, 1.0, 1.0, -0.36276836533532564, 0.567678858681207, 1.0, -1.2462157115260808, 1.0, 1.0, -0.37291815842192577, 0.715515328427397, 1.0, -1.2207292909204073, 1.0, 1.0, -0.39835448912062377, 0.8951488072391292];
    const REF_BUTTER_LP5: &[f64] = &[0.0001641112410449901, 0.0003282224820899802, 0.0001641112410449901, 1.0, -0.6681786379192989, 0.0, 1.0, 2.0, 1.0, 1.0, -1.4109367235083992, 0.5271869046315972, 1.0, 1.0, 0.0, 1.0, -1.6523583035171154, 0.7884997398152979];
    const REF_BUTTER_BP4: &[f64] = &[0.0009334986129548445, 0.001866997225909689, 0.0009334986129548445, 1.0, -1.4898664301055722, 0.6058549186354987, 1.0, 2.0, 1.0, 1.0, -1.7590923021412463, 0.7882947474424179, 1.0, -2.0, 1.0, 1.0, -1.5663049893617946, 0.7934291579247641, 1.0, -2.0, 1.0, 1.0, -1.9207510212497567, 0.9383583030307947];
    const REF_BILINEAR: &[f64] = &[0.333339632125351, -0.33332451502450866, 1.0, -0.9999924414495789];
    const REF_HP_K: f64 = 0.0003157302519017298;
    const REF_HP_H20K: f64 = 5.4487893973191144e-11;

    fn ref_cases() -> Vec<(usize, f64, Band, f64, &'static [f64])> {
        let w = 371506.25;
        vec![
            (22, 220.0, Band::Bandpass(1.4e6 - w, 1.4e6 + w), 5e6, REF_SOS_0),
            (22, 220.0, Band::Bandpass(1.8e6 - w, 1.8e6 + w), 40e6, REF_SOS_1),
            (22, 220.0, Band::Bandpass(1.4e6 - w, 1.4e6 + w), 10e6, REF_SOS_2),
            (22, 200.0, Band::Highpass(28000.0), 192000.0, REF_SOS_3),
        ]
    }

    fn check_sos(got: &[[f64; 6]], want: &[f64], tol: f64) {
        assert_eq!(got.len() * 6, want.len(), "section count");
        for (i, (g, w)) in got.iter().flatten().zip(want).enumerate() {
            let rel = (g - w).abs() / w.abs().max(1e-300);
            assert!(
                rel <= tol || (*w == 0.0 && g.abs() <= 1e-15),
                "coef {i}: got {g:e} want {w:e} (rel {rel:e})"
            );
        }
    }

    #[test]
    fn cheby2_cases_match_scipy() {
        for (n, rs, band, fs, want) in ref_cases() {
            let sos = zpk2sos(&cheby2(n, rs, band, fs));
            check_sos(&sos, want, 1e-11);
        }
    }

    #[test]
    fn butter_matches_scipy() {
        check_sos(&zpk2sos(&butter(5, Band::Lowpass(3000.0), 48000.0)), REF_BUTTER_LP5, 1e-9);
        check_sos(
            &zpk2sos(&butter(4, Band::Bandpass(1000.0, 4000.0), 48000.0)),
            REF_BUTTER_BP4,
            1e-9,
        );
    }

    #[test]
    fn bilinear_matches_scipy() {
        let (b, a) = bilinear(&[1.0, 2.0], &[3.0, 1.0], 44100.0);
        for (g, w) in b.iter().chain(&a).zip(REF_BILINEAR.iter()) {
            assert!((g - w).abs() <= 1e-12 * w.abs(), "{g} vs {w}");
        }
    }

    #[test]
    fn freqz_consistent() {
        let zpk = cheby2(22, 200.0, Band::Highpass(28000.0), 192000.0);
        assert!((zpk.k - REF_HP_K).abs() <= 1e-9 * REF_HP_K.abs());
        let h = freqz_zpk(&zpk, 20000.0, 192000.0).abs();
        assert!((h - REF_HP_H20K).abs() <= 1e-6 * REF_HP_H20K);
        let sos = zpk2sos(&zpk);
        for f in [1000.0, 28000.0, 50000.0, 90000.0] {
            let a = freqz_zpk(&zpk, f, 192000.0);
            let b = freqz_sos(&sos, f, 192000.0);
            assert!((a - b).abs() <= 1e-9 * a.abs().max(1e-12), "{f}: {a:?} {b:?}");
        }
    }

    #[test]
    fn complex_sqrt_branch() {
        let s = Complex::new(-4.0, -0.0).sqrt();
        assert_eq!((s.re, s.im), (0.0, -2.0));
        let s = Complex::new(-4.0, 0.0).sqrt();
        assert_eq!((s.re, s.im), (0.0, 2.0));
    }
}
