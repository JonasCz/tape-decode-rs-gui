// UPSTREAM-PROVENANCE (tdgui; stripped by scripts/upstream-diff.sh)
// Upstream: third_party/vhs-decode/vhsdecode/hifi/HiFiDecode.py
// Upstream commit: a80106300e175387124634e21e833aa4e57c0738
// Local changes (see the module docs, `LOCAL:` notes):
//   DERIVED: headswitch_detect_peaks, headswitch_calc_boundaries,
//   merge_boundaries, smooth, headswitch_interpolate_boundaries,
//   headswitch_remove_noise. Python slice semantics at block edges are
//   clamped (D10).
// See docs/UPSTREAM.md (D9-D12).
// END-PROVENANCE
//! Head-switching spike interpolation.
//!
//! Ported from vhs-decode `vhsdecode/hifi/HiFiDecode.py`
//! (`headswitch_detect_peaks`, `headswitch_calc_boundaries`,
//! `merge_boundaries`, `smooth`, `headswitch_interpolate_boundaries`,
//! `headswitch_remove_noise`; upstream commit a801063). Parameters as in
//! `HiFiDecode.__init__`.
//!
//! LOCAL: Python slice semantics at the block edges (negative starts) are
//! clamped; with the front end's margins these cases never reach output.

use crate::design::{cheby2, zpk2sos, Band};
use crate::iir::sosfiltfilt;
use crate::peaks::{find_peaks, PeakOptions};

const CUTOFF_HZ: f64 = 28000.0;
const PROMINENCE_LIMIT: f64 = 3.0;
const PADDING_S: f64 = 35e-6;
const NEIGHBOR_RANGE_S: f64 = 200e-6;

pub struct HeadSwitch {
    sos: Vec<[f64; 6]>,
    rate: f64,
    distance: f64,
}

impl HeadSwitch {
    pub fn new(rate: f64, field_rate: f64) -> Self {
        let sos = zpk2sos(&cheby2(22, 200.0, Band::Highpass(CUTOFF_HZ), rate));
        let drift = field_rate * 0.1;
        Self { sos, rate, distance: rate / (field_rate + drift) }
    }

    /// Interpolate over head-switching spikes in `audio` (in place).
    pub fn process(&self, audio: &mut [f32]) {
        if audio.len() < 64 {
            return;
        }
        let filtered = sosfiltfilt(&self.sos, audio);
        let n = filtered.len() as f64;
        let mean = filtered.iter().map(|&v| f64::from(v)).sum::<f64>() / n;
        let var = filtered.iter().map(|&v| (f64::from(v) - mean).powi(2)).sum::<f64>() / n;
        let abs: Vec<f32> = filtered.iter().map(|v| v.abs()).collect();
        let neighbor_threshold = mean + var.sqrt();
        let nsw = (NEIGHBOR_RANGE_S * self.rate).round();

        let clamp_prom = |p: f64| p.min(PROMINENCE_LIMIT).max(0.0);
        let mut peaks: Vec<(f64, f64, f64)> = Vec::new(); // left_ips, right_ips, prominence
        let centers = find_peaks(
            &abs,
            &PeakOptions { distance: Some(self.distance), width: Some(1.0), ..Default::default() },
        );
        for c in &centers {
            peaks.push((c.left_ips, c.right_ips, clamp_prom(c.prominence)));
            let s = (c.left_ips - nsw).floor().max(0.0) as usize;
            let e = ((c.right_ips + nsw).ceil() as usize).min(abs.len());
            if s >= e {
                continue;
            }
            let nb = find_peaks(
                &abs[s..e],
                &PeakOptions {
                    threshold: Some(neighbor_threshold),
                    prominence: Some(0.25),
                    distance: Some(1.0),
                    width: Some(1.0),
                },
            );
            for p in nb {
                peaks.push((p.left_ips + s as f64, p.right_ips + s as f64, clamp_prom(p.prominence)));
            }
        }
        // headswitch_calc_boundaries
        let padding = (PADDING_S * self.rate).round();
        let mut bounds: Vec<(i64, i64)> = peaks
            .iter()
            .map(|&(l, r, p)| ((l - p * padding).floor() as i64, (r + p * padding).ceil() as i64))
            .collect();
        bounds.sort_by_key(|b| b.0);
        let mut merged: Vec<(i64, i64)> = Vec::new();
        for b in bounds {
            match merged.last_mut() {
                Some(m) if m.1 >= b.0 => m.1 = m.1.max(b.1),
                _ => merged.push(b),
            }
        }
        interpolate(audio, &merged);
    }
}

/// `headswitch_interpolate_boundaries`.
fn interpolate(audio: &mut [f32], bounds: &[(i64, i64)]) {
    if bounds.is_empty() {
        return;
    }
    let len = audio.len() as i64;
    let orig = audio.to_vec();
    // valid (non-removed) sample flags for the linear interpolator
    let mut valid = vec![true; audio.len()];
    for &(s, e) in bounds {
        for i in s.max(0)..e.min(len) {
            valid[i as usize] = false;
        }
    }
    let valid_idx: Vec<usize> = (0..audio.len()).filter(|&i| valid[i]).collect();
    if valid_idx.len() < 2 {
        return;
    }
    // interp1d(kind="linear", fill_value="extrapolate") at integer x
    let interp = |x: usize| -> f32 {
        let pos = valid_idx.partition_point(|&v| v < x);
        let (i0, i1) = if pos == 0 {
            (0, 1)
        } else if pos >= valid_idx.len() {
            (valid_idx.len() - 2, valid_idx.len() - 1)
        } else {
            (pos - 1, pos)
        };
        let (x0, x1) = (valid_idx[i0] as f64, valid_idx[i1] as f64);
        let (y0, y1) = (f64::from(orig[valid_idx[i0]]), f64::from(orig[valid_idx[i1]]));
        (y0 + (y1 - y0) * (x as f64 - x0) / (x1 - x0)) as f32
    };
    for &(start, end) in bounds {
        let smoothing = 1 + end - start;
        if start < 0 {
            let e = end.clamp(0, len - 1) as usize;
            let v = audio[e];
            audio[..e].fill(v);
        } else if end > len {
            let s = start.min(len - 1) as usize;
            let v = audio[s];
            audio[s..].fill(v);
        } else {
            for i in start..end {
                audio[i as usize] = interp(i as usize);
            }
            let a = (start - smoothing).max(0) as usize;
            let b = (end + smoothing).min(len) as usize;
            let src = audio[a..b].to_vec();
            let half = ((smoothing as f64) / 4.0).ceil() as usize;
            for i in 0..src.len() {
                let s = i.saturating_sub(half);
                let e = (i + half + 1).min(src.len());
                let m = src[s..e].iter().map(|&v| f64::from(v)).sum::<f64>() / (e - s) as f64;
                audio[a + i] = m as f32;
            }
        }
    }
}
