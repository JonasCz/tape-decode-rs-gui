//! Second-order-section IIR filtering: ports of `scipy.signal.sosfilt`,
//! `sosfilt_zi` and `sosfiltfilt` (SciPy 1.18, BSD-3-Clause), as used by
//! vhs-decode's hifi-decode (GPL-3) through its Rust `sosfiltfilt_rust`.
//!
//! Sections are `[b0, b1, b2, a0, a1, a2]` with `a0 == 1` (as SciPy requires).
//! The arithmetic is the transposed direct form II of SciPy's `_sosfilt`,
//! operation for operation, so results agree with SciPy to rounding.

/// Filter `x` in place through the cascade `sos` (transposed direct form II,
/// as `scipy.signal.sosfilt`). `zi` holds one `[z0, z1]` state per section and
/// is updated to the final state.
pub fn sosfilt(sos: &[[f64; 6]], x: &mut [f64], zi: &mut [[f64; 2]]) {
    assert_eq!(sos.len(), zi.len(), "zi must have one state per section");
    for s in sos {
        assert!(s[3] == 1.0, "sos[:, 3] should be all ones");
    }
    // Monomorphise the common section counts so the inner loop is unrolled
    // and the state lives in registers.
    macro_rules! fixed {
        ($($n:literal)*) => {
            match sos.len() {
                $($n => sosfilt_fixed::<$n>(sos.try_into().unwrap(), x, zi.try_into().unwrap()),)*
                _ => sosfilt_dyn(sos, x, zi),
            }
        };
    }
    fixed!(1 2 3 4 5 6 7 8 9 10 11 12 16 22 23 24);
}

#[inline(always)]
fn section(s: &[f64; 6], z: &mut [f64; 2], x: f64) -> f64 {
    let y = s[0] * x + z[0];
    z[0] = s[1] * x - s[4] * y + z[1];
    z[1] = s[2] * x - s[5] * y;
    y
}

fn sosfilt_fixed<const N: usize>(sos: &[[f64; 6]; N], x: &mut [f64], zi: &mut [[f64; 2]; N]) {
    let sos = *sos;
    let mut z = *zi;
    for v in x.iter_mut() {
        let mut cur = *v;
        for k in 0..N {
            cur = section(&sos[k], &mut z[k], cur);
        }
        *v = cur;
    }
    *zi = z;
}

fn sosfilt_dyn(sos: &[[f64; 6]], x: &mut [f64], zi: &mut [[f64; 2]]) {
    for v in x.iter_mut() {
        let mut cur = *v;
        for (s, z) in sos.iter().zip(zi.iter_mut()) {
            cur = section(s, z, cur);
        }
        *v = cur;
    }
}

/// `scipy.signal.lfilter_zi` for one section (SciPy ≥ 1.15 formulation).
fn lfilter_zi2(s: &[f64; 6]) -> [f64; 2] {
    let (mut b, mut a) = ([s[0], s[1], s[2]], [s[3], s[4], s[5]]);
    assert!(a[0] != 0.0, "first coefficient of a must be non-zero");
    if a[0] != 1.0 {
        let a0 = a[0];
        b.iter_mut().for_each(|v| *v /= a0);
        a.iter_mut().for_each(|v| *v /= a0);
    }
    let sum_a = a[0] + a[1] + a[2];
    assert!(sum_a != 0.0, "filter has a pole at z = 1");
    let y_inf = (b[0] + b[1] + b[2]) / sum_a;
    let d1 = b[1] - y_inf * a[1];
    let d2 = b[2] - y_inf * a[2];
    [d2 + d1, d2]
}

/// `scipy.signal.sosfilt_zi`: step-response steady state per section.
pub fn sosfilt_zi(sos: &[[f64; 6]]) -> Vec<[f64; 2]> {
    let mut scale = 1.0;
    sos.iter()
        .map(|s| {
            let z = lfilter_zi2(s);
            let out = [scale * z[0], scale * z[1]];
            scale *= (s[0] + s[1] + s[2]) / (s[3] + s[4] + s[5]);
            out
        })
        .collect()
}

/// Default pad length of `scipy.signal.sosfiltfilt` (padtype="odd").
pub fn sosfiltfilt_padlen(sos: &[[f64; 6]]) -> usize {
    let zb = sos.iter().filter(|s| s[2] == 0.0).count();
    let za = sos.iter().filter(|s| s[5] == 0.0).count();
    3 * (2 * sos.len() + 1 - zb.min(za))
}

/// `scipy.signal.sosfiltfilt(sos, x)` with SciPy's defaults, returning the
/// float64 result SciPy returns for a float32 input. The odd extension is
/// formed in f32 (as NumPy does on the float32 array); filtering is in f64.
///
/// Panics if `x.len() <= padlen` (SciPy raises `ValueError`).
pub fn sosfiltfilt_to_f64(sos: &[[f64; 6]], x: &[f32]) -> Vec<f64> {
    let n = x.len();
    let edge = sosfiltfilt_padlen(sos);
    assert!(
        n > edge,
        "the length of the input vector x must be greater than padlen, which is {edge}"
    );
    // odd_ext in f32
    let mut ext = Vec::with_capacity(n + 2 * edge);
    let (x0, xl) = (x[0], x[n - 1]);
    ext.extend((1..=edge).rev().map(|i| (2.0f32 * x0 - x[i]) as f64));
    ext.extend(x.iter().map(|&v| v as f64));
    ext.extend((1..=edge).map(|i| (2.0f32 * xl - x[n - 1 - i]) as f64));

    let zi = sosfilt_zi(sos);
    let scaled = |c: f64| -> Vec<[f64; 2]> { zi.iter().map(|z| [z[0] * c, z[1] * c]).collect() };

    let mut z = scaled(ext[0]);
    sosfilt(sos, &mut ext, &mut z);
    ext.reverse();
    let mut z = scaled(ext[0]);
    sosfilt(sos, &mut ext, &mut z);
    ext.reverse();
    ext.truncate(edge + n);
    ext.drain(..edge);
    ext
}

/// `scipy.signal.sosfiltfilt(sos, x)` (padtype="odd", default padlen),
/// computed in f64 and returned as f32.
pub fn sosfiltfilt(sos: &[[f64; 6]], x: &[f32]) -> Vec<f32> {
    sosfiltfilt_to_f64(sos, x).into_iter().map(|v| v as f32).collect()
}

#[cfg(test)]
pub(crate) mod tests {
    //! Expected values generated with SciPy 1.18.1 by this script, whose
    //! output is pasted verbatim below:
    //!
    //! ```python
    //! import numpy as np, scipy.signal as s
    //! M = (1 << 64) - 1
    //! def noise(n, seed):
    //!     # SplitMix64 -> f32 uniform in [-1, 1), mirrored by `noise()` in Rust.
    //!     st, out = seed, np.empty(n, np.float32)
    //!     for i in range(n):
    //!         st = (st + 0x9E3779B97F4A7C15) & M
    //!         z = st
    //!         z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & M
    //!         z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & M
    //!         z ^= z >> 31
    //!         out[i] = np.float32((z >> 40) / 16777216.0 * 2.0 - 1.0)
    //!     return out
    //! IDX = lambda n: [0, 1, 2, 3, 17, 100, 1234, n // 2, n - 3, n - 2, n - 1]
    //! def emit(name, y):
    //!     y = np.asarray(y, np.float64)
    //!     v = [y[i] for i in IDX(len(y))] + [y.sum(), (y * y).sum()]
    //!     print(f"    const {name}: [f64; 13] = [" + ", ".join(repr(float(t)) for t in v) + "];")
    //! hp = s.cheby2(22, 200, 28000, 'highpass', fs=192000, output='sos')
    //! bp = s.cheby2(22, 220, [1.4e6 - 371506.25, 1.4e6 + 371506.25], 'bandpass', fs=5e6, output='sos')
    //! x = noise(30000, 1)
    //! emit("REF_FF_HP", s.sosfiltfilt(hp, x))
    //! x = noise(20000, 2)
    //! emit("REF_FF_BP", s.sosfiltfilt(bp, x))
    //! xd = x.astype(np.float64)
    //! emit("REF_FILT_BP", s.sosfilt(bp, xd, zi=s.sosfilt_zi(bp) * xd[0])[0])
    //! print("    const REF_ZI_HP: &[f64] = &[" + ", ".join(repr(float(t)) for t in s.sosfilt_zi(hp).ravel()) + "];")
    //! ```
    use super::*;
    use crate::design::{cheby2, zpk2sos, Band};

    const REF_FF_HP: [f64; 13] = [0.00014973441635829018, -0.05449821074311609, 0.3895869014536426, -0.35926937658807956, 0.04851507074713865, 0.4409596443649064, 0.05939218709618667, 0.174478078915343, -0.6459319820452962, 0.8441167747583294, 0.002025063281422254, 0.34850545951605005, 5590.598699343856];
    const REF_FF_BP: [f64; 13] = [0.00024017869486556327, -0.2682566445209928, 0.13267110508603402, 0.20049545626672582, 0.17910611362068413, 0.36015886083644905, 0.37667281188009893, -0.3438897472810589, -0.10033140689224351, 0.19817933348080968, 0.036833100698603044, -0.001169277880282038, 1169.630479321773];
    const REF_FILT_BP: [f64; 13] = [1.823793649673412e-12, 1.055695914825639e-09, -2.53963299039072e-09, -7.112093247756648e-09, -2.998595543154829e-06, 0.3177292642495845, 0.19977891349520244, -0.08024475773826323, -0.09058281473131458, -0.07316370912979618, 0.2234396866356781, 0.0955859529830578, 1186.0644064971302];
    const REF_ZI_HP: &[f64] = &[-0.0003131811396756914, 0.00031560375556496977, -2.3734067928051977e-06, 2.5379892872985917e-06, -1.45309234479495e-07, 1.729490736528783e-07, -2.146418370324131e-08, 2.921867582014632e-08, -5.295791132660083e-09, 8.252064548972754e-09, -1.8301464176009193e-09, 3.1725930642721307e-09, -8.025118579124951e-10, 1.4628518327300795e-09, -4.1780294427174547e-10, 7.430818189746542e-10, -2.436474587713078e-10, 3.915511094563182e-10, -1.5003894267412304e-10, 2.0468170481574612e-10, -9.207629655250654e-11, 1.0256141582859409e-10];

    /// SplitMix64 -> f32 uniform in [-1, 1) (mirrors `noise()` above).
    pub(crate) fn noise(n: usize, seed: u64) -> Vec<f32> {
        let mut st = seed;
        (0..n)
            .map(|_| {
                st = st.wrapping_add(0x9E3779B97F4A7C15);
                let mut z = st;
                z = (z ^ (z >> 30)).wrapping_mul(0xBF58476D1CE4E5B9);
                z = (z ^ (z >> 27)).wrapping_mul(0x94D049BB133111EB);
                z ^= z >> 31;
                ((z >> 40) as f64 / 16777216.0 * 2.0 - 1.0) as f32
            })
            .collect()
    }

    fn hp() -> Vec<[f64; 6]> {
        zpk2sos(&cheby2(22, 200.0, Band::Highpass(28000.0), 192000.0))
    }
    fn bp() -> Vec<[f64; 6]> {
        let w = 371506.25;
        zpk2sos(&cheby2(22, 220.0, Band::Bandpass(1.4e6 - w, 1.4e6 + w), 5e6))
    }

    fn check(y: &[f64], want: &[f64; 13]) {
        let n = y.len();
        let idx = [0, 1, 2, 3, 17, 100, 1234, n / 2, n - 3, n - 2, n - 1];
        let peak = y.iter().fold(0f64, |m, v| m.max(v.abs()));
        for (k, &i) in idx.iter().enumerate() {
            assert!(
                (y[i] - want[k]).abs() <= 1e-9 * peak,
                "y[{i}] = {:e}, scipy {:e}",
                y[i],
                want[k]
            );
        }
        let sum: f64 = y.iter().sum();
        let sq: f64 = y.iter().map(|v| v * v).sum();
        assert!((sum - want[11]).abs() <= 1e-9 * peak * n as f64);
        assert!((sq - want[12]).abs() <= 1e-9 * want[12]);
    }

    #[test]
    fn sosfilt_zi_matches_scipy() {
        let zi = sosfilt_zi(&hp());
        for (g, w) in zi.iter().flatten().zip(REF_ZI_HP) {
            assert!((g - w).abs() <= 1e-10 * w.abs(), "{g:e} vs {w:e}");
        }
    }

    #[test]
    fn sosfilt_matches_scipy() {
        let sos = bp();
        let mut x: Vec<f64> = noise(20000, 2).iter().map(|&v| v as f64).collect();
        let mut zi: Vec<[f64; 2]> = sosfilt_zi(&sos).iter().map(|z| [z[0] * x[0], z[1] * x[0]]).collect();
        sosfilt(&sos, &mut x, &mut zi);
        check(&x, &REF_FILT_BP);
    }

    #[test]
    fn sosfiltfilt_matches_scipy() {
        check(&sosfiltfilt_to_f64(&hp(), &noise(30000, 1)), &REF_FF_HP);
        check(&sosfiltfilt_to_f64(&bp(), &noise(20000, 2)), &REF_FF_BP);
        let y32 = sosfiltfilt(&hp(), &noise(30000, 1));
        assert_eq!(y32[17], REF_FF_HP[4] as f32);
        assert_eq!(sosfiltfilt_padlen(&hp()), 69);
    }

    #[test]
    #[ignore = "benchmark; run with --ignored --nocapture"]
    fn bench_sosfiltfilt() {
        let sos = hp();
        let x = noise(1 << 20, 3);
        let t = std::time::Instant::now();
        let reps = 10;
        for _ in 0..reps {
            std::hint::black_box(sosfiltfilt(&sos, &x));
        }
        let dt = t.elapsed().as_secs_f64();
        println!("sosfiltfilt {} sections: {:.1} Msamples/s", sos.len(), (reps * x.len()) as f64 / dt / 1e6);
    }
}
