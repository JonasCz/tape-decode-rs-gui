//! Peak finding: a port of the subset of `scipy.signal.find_peaks` used by
//! hifi-decode's head-switch detector (vhs-decode, GPL-3).
//!
//! Ported from SciPy 1.18 `scipy/signal/_peak_finding.py` and
//! `_peak_finding_utils.pyx` (BSD-3-Clause). As SciPy does, the input is
//! converted to float64 first and all comparisons are made in f64. Filters
//! run in SciPy's order: local maxima → threshold → distance → prominence →
//! width. Only lower bounds are supported for each condition; `wlen` is
//! `None` and `rel_height` is 0.5.

/// Conditions for [`find_peaks`] (lower bounds; `None` = not applied).
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct PeakOptions {
    /// Minimum vertical distance to both neighbouring samples.
    pub threshold: Option<f64>,
    /// Minimum horizontal distance between peaks (samples, >= 1).
    pub distance: Option<f64>,
    /// Minimum prominence.
    pub prominence: Option<f64>,
    /// Minimum width at half prominence (samples).
    pub width: Option<f64>,
}

/// One detected peak. `prominence`, `left_ips`, `right_ips` and `width` are
/// filled whenever `prominence` or `width` was requested (SciPy only returns
/// widths when `width` is given; they are computed here either way) and are
/// NaN otherwise.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Peak {
    pub index: usize,
    pub prominence: f64,
    pub left_ips: f64,
    pub right_ips: f64,
    pub width: f64,
}

/// `_local_maxima_1d`: indices of local maxima; flat plateaus give their
/// middle sample (rounded down).
fn local_maxima_1d(x: &[f64]) -> Vec<usize> {
    let mut out = Vec::new();
    if x.len() < 3 {
        return out;
    }
    let i_max = x.len() - 1;
    let mut i = 1;
    while i < i_max {
        if x[i - 1] < x[i] {
            let mut ahead = i + 1;
            while ahead < i_max && x[ahead] == x[i] {
                ahead += 1;
            }
            if x[ahead] < x[i] {
                out.push((i + ahead - 1) / 2);
                i = ahead;
            }
        }
        i += 1;
    }
    out
}

/// `_select_by_peak_distance`: keep the highest peaks first, discarding
/// lower ones closer than `ceil(distance)`.
///
/// SciPy orders by `np.argsort(priority)` (an unstable sort); a stable sort
/// is used here, so exact ties in height within `distance` of each other may
/// resolve differently from SciPy.
fn select_by_peak_distance(peaks: &[usize], x: &[f64], distance: f64) -> Vec<bool> {
    let n = peaks.len();
    let dist = distance.ceil();
    let mut keep = vec![true; n];
    let mut order: Vec<usize> = (0..n).collect();
    order.sort_by(|&a, &b| x[peaks[a]].partial_cmp(&x[peaks[b]]).unwrap_or(std::cmp::Ordering::Equal));
    for &j in order.iter().rev() {
        if !keep[j] {
            continue;
        }
        let mut k = j;
        while k > 0 && ((peaks[j] - peaks[k - 1]) as f64) < dist {
            keep[k - 1] = false;
            k -= 1;
        }
        let mut k = j + 1;
        while k < n && ((peaks[k] - peaks[j]) as f64) < dist {
            keep[k] = false;
            k += 1;
        }
    }
    keep
}

/// `_peak_prominences` with `wlen=None`: (prominence, left_base, right_base).
fn peak_prominence(x: &[f64], peak: usize) -> (f64, usize, usize) {
    let xp = x[peak];
    let mut left_base = peak;
    let mut left_min = xp;
    let mut i = peak as isize;
    while i >= 0 && x[i as usize] <= xp {
        if x[i as usize] < left_min {
            left_min = x[i as usize];
            left_base = i as usize;
        }
        i -= 1;
    }
    let mut right_base = peak;
    let mut right_min = xp;
    let mut i = peak;
    while i < x.len() && x[i] <= xp {
        if x[i] < right_min {
            right_min = x[i];
            right_base = i;
        }
        i += 1;
    }
    (xp - left_min.max(right_min), left_base, right_base)
}

/// `_peak_widths` at `rel_height = 0.5`: (width, left_ips, right_ips).
fn peak_width(x: &[f64], peak: usize, prominence: f64, left_base: usize, right_base: usize) -> (f64, f64, f64) {
    let height = x[peak] - prominence * 0.5;
    let mut i = peak;
    while left_base < i && height < x[i] {
        i -= 1;
    }
    let mut left_ip = i as f64;
    if x[i] < height {
        left_ip += (height - x[i]) / (x[i + 1] - x[i]);
    }
    let mut i = peak;
    while i < right_base && height < x[i] {
        i += 1;
    }
    let mut right_ip = i as f64;
    if x[i] < height {
        right_ip -= (height - x[i]) / (x[i - 1] - x[i]);
    }
    (right_ip - left_ip, left_ip, right_ip)
}

/// `scipy.signal.find_peaks(x, threshold=, distance=, prominence=, width=)`
/// (lower bounds only), returning peaks in ascending index order.
pub fn find_peaks(x: &[f32], opts: &PeakOptions) -> Vec<Peak> {
    let x: Vec<f64> = x.iter().map(|&v| v as f64).collect();
    if let Some(d) = opts.distance {
        assert!(d >= 1.0, "`distance` must be greater or equal to 1");
    }
    let mut peaks = local_maxima_1d(&x);

    if let Some(tmin) = opts.threshold {
        peaks.retain(|&p| {
            let l = x[p] - x[p - 1];
            let r = x[p] - x[p + 1];
            tmin <= l.min(r)
        });
    }
    if let Some(d) = opts.distance {
        let keep = select_by_peak_distance(&peaks, &x, d);
        let mut it = keep.iter();
        peaks.retain(|_| *it.next().unwrap());
    }
    let mut out: Vec<Peak> = peaks
        .iter()
        .map(|&index| Peak { index, prominence: f64::NAN, left_ips: f64::NAN, right_ips: f64::NAN, width: f64::NAN })
        .collect();
    if opts.prominence.is_none() && opts.width.is_none() {
        return out;
    }
    let mut bases = Vec::with_capacity(out.len());
    for pk in &mut out {
        let (prom, lb, rb) = peak_prominence(&x, pk.index);
        pk.prominence = prom;
        bases.push((lb, rb));
    }
    let mut result = Vec::with_capacity(out.len());
    for (mut pk, (lb, rb)) in out.into_iter().zip(bases) {
        if let Some(pmin) = opts.prominence {
            if !(pmin <= pk.prominence) {
                continue;
            }
        }
        let (w, l, r) = peak_width(&x, pk.index, pk.prominence, lb, rb);
        pk.width = w;
        pk.left_ips = l;
        pk.right_ips = r;
        if let Some(wmin) = opts.width {
            if !(wmin <= w) {
                continue;
            }
        }
        result.push(pk);
    }
    result
}

#[cfg(test)]
mod tests {
    //! Expected values generated with SciPy 1.18.1 by this script, whose
    //! output is pasted verbatim below:
    //!
    //! ```python
    //! import numpy as np, scipy.signal as s
    //! from math import floor, ceil
    //! f32 = np.float32
    //! M = (1 << 64) - 1
    //! def noise(n, seed):
    //!     # SplitMix64 -> f32 uniform in [-1, 1), mirrored by `noise()` in iir.rs.
    //!     st, out = seed, np.empty(n, np.float32)
    //!     for i in range(n):
    //!         st = (st + 0x9E3779B97F4A7C15) & M
    //!         z = st
    //!         z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & M
    //!         z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & M
    //!         z ^= z >> 31
    //!         out[i] = np.float32((z >> 40) / 16777216.0 * 2.0 - 1.0)
    //!     return out
    //! def signal(n):
    //!     # f32 one-pole smoothed noise + head-switch-like spike bursts, abs().
    //!     # Every op is a single f32 op, mirrored exactly by `signal()` in Rust.
    //!     u = noise(n, 7)
    //!     y = np.empty(n, f32); acc = f32(0)
    //!     for i in range(n):
    //!         acc = f32(f32(f32(0.75) * acc) + f32(f32(0.25) * u[i]))
    //!         y[i] = acc
    //!     j = noise(64, 8)
    //!     for k in range(int(n // 3491)):
    //!         p = 1000 + k * 3491 + int(f32(j[k]) * f32(40))
    //!         for d, a in ((0, 1.5), (1, -1.1), (2, 0.6), (9, 0.45), (-14, -0.5), (31, 0.38)):
    //!             y[p + d] = f32(y[p + d] + f32(a))
    //!     return np.abs(y)
    //! x = signal(100000)
    //! pk, pr = s.find_peaks(x, distance=192000 / 55, width=1)
    //! print(f"    const REF_P1: &[(usize, f64, f64, f64, f64)] = &[")
    //! for i in range(len(pk)):
    //!     print(f"        ({pk[i]}, {float(pr['prominences'][i])!r}, {float(pr['left_ips'][i])!r}, {float(pr['right_ips'][i])!r}, {float(pr['widths'][i])!r}),")
    //! print("    ];")
    //! m = np.mean(x); sd = np.sqrt(np.mean(np.abs(x - m) ** 2)); thr = float(m + sd)
    //! print(f"    const REF_THR: f64 = {thr!r};")
    //! cnt, isum, psum, full = 0, 0, 0.0, []
    //! for i in range(len(pk)):
    //!     a = max(0, floor(pr['left_ips'][i] - 38)); b = min(ceil(pr['right_ips'][i] + 38), len(x))
    //!     q, qp = s.find_peaks(x[a:b], threshold=thr, prominence=0.25, distance=1, width=1)
    //!     cnt += len(q); isum += int(q.sum()) + a * len(q); psum += float(qp['prominences'].sum() + qp['left_ips'].sum() + qp['right_ips'].sum())
    //!     if i < 3:
    //!         full += [(a, b, int(q[t]), qp['prominences'][t], qp['left_ips'][t], qp['right_ips'][t], qp['widths'][t]) for t in range(len(q))]
    //! print(f"    const REF_P2_SUMMARY: (usize, usize, f64) = ({cnt}, {isum}, {psum!r});")
    //! print("    const REF_P2: &[(usize, usize, usize, f64, f64, f64, f64)] = &[")
    //! for r in full:
    //!     print("        (" + ", ".join(repr(v if isinstance(v, int) else float(v)) for v in r) + "),")
    //! print("    ];")
    //! ```
    use super::*;
    use crate::iir::tests::noise;

    const REF_P1: &[(usize, f64, f64, f64, f64)] = &[
        (1009, 1.4392140582203865, 1008.4514500420715, 1010.8317310817864, 2.3802810397148733),
        (4503, 0.12730193138122559, 4502.259402021188, 4503.324668156307, 1.0652661351186907),
        (7997, 1.433959424495697, 7996.4579630101, 7998.726388293612, 2.2684252835124425),
        (14930, 1.853060632944107, 14929.429331540114, 14930.848751585001, 1.4194200448873744),
        (18445, 1.4474900737404823, 18444.448603900255, 18446.993590848422, 2.5449869481672067),
        (21982, 2.0930201411247253, 21981.335679309912, 21982.68456281989, 1.3488835099778953),
        (28895, 1.4515329450368881, 28894.412592519755, 28896.559639597846, 2.1470470780914184),
        (32414, 1.485197827219963, 32413.462643917115, 32415.639052870698, 2.1764089535827225),
        (35920, 1.1717424541711807, 35919.37245908925, 35922.180646711124, 2.808187621871184),
        (42888, 1.4701623246073723, 42887.499247388456, 42890.30681931292, 2.807571924466174),
        (46389, 0.36913999915122986, 46386.73559416569, 46389.54041713875, 2.804822973055707),
        (49889, 1.1528007350862026, 49887.37374348532, 49890.3425228487, 2.9687793633856927),
        (56817, 1.6456374675035477, 56816.36234130976, 56818.26489220274, 1.9025508929771604),
        (60312, 1.7982394993305206, 60311.34629614904, 60313.40378334332, 2.0574871942808386),
        (63813, 0.4915104806423187, 63810.97921972297, 63814.17572454253, 3.1965048195634154),
        (67322, 1.4420450329780579, 67320.5487943434, 67322.57211623786, 2.0233218944631517),
        (70847, 1.6346285343170166, 70846.4862537434, 70849.05427794525, 2.5680242018570425),
        (77792, 1.421125814318657, 77790.44401976033, 77792.74680423537, 2.302784475046792),
        (81286, 1.8582386821508408, 81285.44046755688, 81287.56680952731, 2.126341970433714),
        (88256, 1.897195391356945, 88255.35302453669, 88256.99541711883, 1.642392582143657),
        (95236, 1.417849525809288, 95235.45984500939, 95238.25553517682, 2.7956901674333494),
        (98931, 0.5882928147912025, 98928.2402417935, 98932.24205154351, 4.001809750014218),
    ];
    const REF_THR: f64 = 0.3086731433868408;
    const REF_P2_SUMMARY: (usize, usize, f64) = (33, 1471102, 2666.3277484617906);
    const REF_P2: &[(usize, usize, usize, f64, f64, f64, f64)] = &[
        (970, 1049, 25, 0.8753632977604866, 24.261633315924303, 25.548694446596873, 1.2870611306725692),
        (970, 1049, 48, 0.6450509279966354, 47.42073472956946, 48.94085602123372, 1.5201212916642604),
        (4464, 4542, 21, 0.8614335730671883, 20.288894178086423, 21.74120661075688, 1.4523124326704568),
        (7958, 8037, 25, 0.610898032784462, 24.44251404631855, 25.615501301035128, 1.1729872547165776),
        (7958, 8037, 39, 1.4272216707468033, 38.46050988255546, 40.72021642087263, 2.259706538317168),
    ];

    /// Mirrors `signal()` in the generator (single f32 ops throughout).
    fn signal(n: usize) -> Vec<f32> {
        let u = noise(n, 7);
        let mut y = vec![0f32; n];
        let mut acc = 0f32;
        for i in 0..n {
            acc = 0.75f32 * acc + 0.25f32 * u[i];
            y[i] = acc;
        }
        let j = noise(64, 8);
        for k in 0..n / 3491 {
            let p = (1000 + k * 3491) as i64 + (j[k] * 40f32) as i64;
            for (d, a) in [(0i64, 1.5f64), (1, -1.1), (2, 0.6), (9, 0.45), (-14, -0.5), (31, 0.38)] {
                let i = (p + d) as usize;
                y[i] += a as f32;
            }
        }
        y.iter().map(|v| v.abs()).collect()
    }

    fn close(a: f64, b: f64) -> bool {
        (a - b).abs() <= 1e-9 * b.abs().max(1.0)
    }

    #[test]
    fn headswitch_center_peaks_match_scipy() {
        let x = signal(100000);
        let opts = PeakOptions { distance: Some(192000.0 / 55.0), width: Some(1.0), ..Default::default() };
        let got = find_peaks(&x, &opts);
        assert_eq!(got.len(), REF_P1.len());
        for (g, w) in got.iter().zip(REF_P1) {
            assert_eq!(g.index, w.0);
            assert!(close(g.prominence, w.1) && close(g.left_ips, w.2), "{g:?} vs {w:?}");
            assert!(close(g.right_ips, w.3) && close(g.width, w.4), "{g:?} vs {w:?}");
        }
    }

    #[test]
    fn headswitch_neighbor_peaks_match_scipy() {
        let x = signal(100000);
        let opts = PeakOptions { distance: Some(192000.0 / 55.0), width: Some(1.0), ..Default::default() };
        let centers = find_peaks(&x, &opts);
        let nopts = PeakOptions {
            threshold: Some(REF_THR),
            prominence: Some(0.25),
            distance: Some(1.0),
            width: Some(1.0),
        };
        let (mut cnt, mut isum, mut psum) = (0usize, 0usize, 0f64);
        let mut full = Vec::new();
        for (i, c) in centers.iter().enumerate() {
            let a = (c.left_ips - 38.0).floor().max(0.0) as usize;
            let b = ((c.right_ips + 38.0).ceil() as usize).min(x.len());
            let q = find_peaks(&x[a..b], &nopts);
            cnt += q.len();
            for p in &q {
                isum += p.index + a;
                psum += p.prominence + p.left_ips + p.right_ips;
                if i < 3 {
                    full.push((a, b, *p));
                }
            }
        }
        assert_eq!((cnt, isum), (REF_P2_SUMMARY.0, REF_P2_SUMMARY.1));
        assert!((psum - REF_P2_SUMMARY.2).abs() <= 1e-9 * REF_P2_SUMMARY.2);
        assert_eq!(full.len(), REF_P2.len());
        for ((a, b, g), w) in full.iter().zip(REF_P2) {
            assert_eq!((*a, *b, g.index), (w.0, w.1, w.2));
            assert!(close(g.prominence, w.3) && close(g.left_ips, w.4), "{g:?} vs {w:?}");
            assert!(close(g.right_ips, w.5) && close(g.width, w.6), "{g:?} vs {w:?}");
        }
    }

    #[test]
    fn plateaus_and_edges() {
        // scipy: find_peaks([0,1,1,1,0,2,2,0,3]) -> [2, 5]; no peak at the ends.
        let x = [0.0f32, 1.0, 1.0, 1.0, 0.0, 2.0, 2.0, 0.0, 3.0];
        let got: Vec<usize> = find_peaks(&x, &PeakOptions::default()).iter().map(|p| p.index).collect();
        assert_eq!(got, vec![2, 5]);
        let p = find_peaks(&x, &PeakOptions { prominence: Some(0.0), ..Default::default() });
        assert_eq!((p[0].prominence, p[1].prominence), (1.0, 2.0));
        assert_eq!((p[0].left_ips, p[0].right_ips), (0.5, 3.5));
        assert!(find_peaks(&[1.0f32, 2.0], &PeakOptions::default()).is_empty());
    }
}
