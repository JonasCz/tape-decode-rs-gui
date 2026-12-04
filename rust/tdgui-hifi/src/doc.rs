// UPSTREAM-PROVENANCE (tdgui; stripped by scripts/upstream-diff.sh)
// Upstream: third_party/vhs-decode/vhsdecode/hifi/HiFiDecode.py
// Upstream commit: a80106300e175387124634e21e833aa4e57c0738
// Local changes (see the module docs, `LOCAL:` notes):
//   DERIVED: _detect_dropouts, _check_other_channel, _fill, _mute_or_fill,
//   dropout_compensate. Windows aligned to the absolute 192 kHz grid; DFT of
//   the kept bins only (D10).
// See docs/UPSTREAM.md (D9-D12).
// END-PROVENANCE
//! Dropout compensation: carrier loss shows up as broadband noise above the
//! audio band; such stretches are filled from the other channel or muted.
//!
//! Ported from vhs-decode `vhsdecode/hifi/HiFiDecode.py` (`_detect_dropouts`,
//! `_check_other_channel`, `_fill`, `_mute_or_fill`, `dropout_compensate`,
//! upstream commit a801063).
//!
//! LOCAL: detection windows are aligned to multiples of the window size on the
//! absolute 192 kHz grid (upstream: from the start of each block), so the
//! result does not depend on where a block starts; the FFT bins upstream keeps
//! are computed as a direct DFT of those bins only.

use crate::params::{AudioMode, DocMode};

pub const WINDOW: usize = 128;
const FADE_SAMPLES: usize = 128;
const DC_WINDOW: usize = 256;
const AMPLITUDE_THRESHOLD: f32 = 1.0;
const STD_THRESHOLD: f32 = 1.0;
const CUTOFF_HZ: f64 = 40000.0;

pub struct DropoutDetector {
    /// bins [start, end) of a WINDOW-point DFT
    cos: Vec<Vec<f32>>,
    sin: Vec<Vec<f32>>,
}

impl DropoutDetector {
    pub fn new(audio_rate: f64) -> Self {
        // upstream: fft_start = last bin with 0 <= f <= cutoff;
        // fft_end = (first negative bin) - 1 = WINDOW/2 - 1; slice [start, end)
        let mut start = 0;
        for i in 0..WINDOW / 2 {
            if i as f64 * audio_rate / WINDOW as f64 <= CUTOFF_HZ {
                start = i;
            }
        }
        let end = WINDOW / 2 - 1;
        let mut cos = Vec::new();
        let mut sin = Vec::new();
        for k in start..end {
            let w = 2.0 * std::f64::consts::PI * k as f64 / WINDOW as f64;
            cos.push((0..WINDOW).map(|n| (w * n as f64).cos() as f32).collect());
            sin.push((0..WINDOW).map(|n| (w * n as f64).sin() as f32).collect());
        }
        Self { cos, sin }
    }

    fn is_noise(&self, w: &[f32]) -> bool {
        let mags: Vec<f32> = self
            .cos
            .iter()
            .zip(&self.sin)
            .map(|(c, s)| {
                let re = crate::fir::dot(c, w);
                let im = crate::fir::dot(s, w);
                (re * re + im * im).sqrt()
            })
            .collect();
        let n = mags.len() as f32;
        let mean = mags.iter().sum::<f32>() / n;
        let var = mags.iter().map(|m| (m - mean) * (m - mean)).sum::<f32>() / n;
        mean > AMPLITUDE_THRESHOLD && var.sqrt() > STD_THRESHOLD
    }

    /// Dropout ranges in `audio`, whose first sample is absolute index `start`.
    pub fn detect(&self, audio: &[f32], start: i64) -> Vec<(usize, usize)> {
        let first = (WINDOW - start.rem_euclid(WINDOW as i64) as usize) % WINDOW;
        let mut ranges: Vec<(usize, usize)> = Vec::new();
        let mut open = false;
        let mut s = first;
        while s + WINDOW < audio.len() {
            let e = s + WINDOW;
            if self.is_noise(&audio[s..e]) {
                if !open {
                    ranges.push((s, audio.len()));
                    open = true;
                }
            } else if open {
                ranges.last_mut().unwrap().1 = e;
                open = false;
            }
            s += WINDOW;
        }
        merge(ranges)
    }
}

pub fn merge(mut b: Vec<(usize, usize)>) -> Vec<(usize, usize)> {
    b.sort_by_key(|x| x.0);
    let mut out: Vec<(usize, usize)> = Vec::new();
    for x in b {
        match out.last_mut() {
            Some(last) if last.1 >= x.0 => last.1 = last.1.max(x.1),
            _ => out.push(x),
        }
    }
    out
}

/// (fill range, mute range): `_check_other_channel`.
fn check_other(gaps: &[(usize, usize)], source: &[(usize, usize)]) -> Vec<(Option<(usize, usize)>, Option<(usize, usize)>)> {
    let mut result = Vec::new();
    for &(mut start, end) in gaps {
        let mut overlap_found = false;
        for &(ss, se) in source {
            if end <= ss || start >= se {
                continue;
            }
            overlap_found = true;
            if start < ss {
                result.push((Some((start, ss)), None));
            }
            let os = start.max(ss);
            let oe = end.min(se);
            result.push((None, Some((os, oe))));
            start = oe;
        }
        if !overlap_found || start < end {
            result.push((Some((start, end)), None));
        }
    }
    result
}

fn mean(x: &[f32]) -> f32 {
    if x.is_empty() { 0.0 } else { x.iter().sum::<f32>() / x.len() as f32 }
}

/// `_fill`: cross-fade `outer` to `inner` (or to silence when `mute`) over
/// [start, end), matching DC offsets.
fn fill(start: usize, end: usize, outer: &mut [f32], inner: &[f32], mute: bool) {
    let epsilon = f32::from_bits(0x3a800000); // float16 eps = 2^-10, as upstream
    let len = outer.len();
    let fade_start = start.saturating_sub(FADE_SAMPLES);
    let fade_start_duration = start - fade_start;
    let dc_before_start = fade_start.saturating_sub(DC_WINDOW);
    let dc_before = if dc_before_start < start { mean(&outer[dc_before_start..start]) } else { 0.0 };
    let fade_end = len.min(end + FADE_SAMPLES);
    let fade_end_duration = fade_end - end;
    let dc_after_end = len.min(fade_end + DC_WINDOW);
    let dc_after = if end < dc_after_end { mean(&outer[end..dc_after_end]) } else { 0.0 };
    let dc_inner = if mute { 0.0 } else { mean(&inner[fade_start..fade_end]) };
    let total = fade_end - fade_start;
    let dc_interp: Vec<f32> = if total > 1 {
        let denom = (total - 1) as f64;
        (0..total)
            .map(|i| {
                let t = i as f64 / denom;
                let smooth = 0.5 * (1.0 - (std::f64::consts::PI * t).cos());
                (f64::from(dc_before) + f64::from(dc_after - dc_before) * smooth) as f32
            })
            .collect()
    } else {
        vec![dc_before; total.max(1)]
    };
    let src = |i: usize| if mute { epsilon } else { inner[i] - dc_inner + dc_interp[i - fade_start] };
    for i in 0..fade_start_duration {
        let idx = fade_start + i;
        let fin = i as f32 / fade_start_duration as f32;
        outer[idx] = outer[idx] * (1.0 - fin) + src(idx) * fin;
    }
    for i in start..end {
        let s = if mute { epsilon } else { inner[i] };
        outer[i] = s - dc_inner + dc_interp[i - fade_start];
    }
    for i in 0..fade_end_duration {
        let idx = end + i;
        let fin = (i + 1) as f32 / fade_end_duration as f32;
        outer[idx] = outer[idx] * fin + src(idx) * (1.0 - fin);
    }
}

fn mute_or_fill(drops: &[(Option<(usize, usize)>, Option<(usize, usize)>)], cur: &mut [f32], other: &[f32]) {
    for (f, m) in drops {
        if let Some((s, e)) = f {
            fill(*s, *e, cur, other, false);
        }
        if let Some((s, e)) = m {
            fill(*s, *e, cur, other, true);
        }
    }
}

/// `dropout_compensate`. `l`/`r` start at absolute 192 kHz index `start`.
pub fn compensate(det: &DropoutDetector, l: &mut [f32], r: &mut [f32], start: i64, mode: AudioMode, doc: DocMode) {
    if doc == DocMode::Off {
        return;
    }
    let bl = if mode.decodes_left() { det.detect(l, start) } else { vec![(0, r.len())] };
    let br = if mode.decodes_right() { det.detect(r, start) } else { vec![(0, l.len())] };
    let mute_all = |b: &[(usize, usize)]| b.iter().map(|&x| (None, Some(x))).collect::<Vec<_>>();
    let (dl, dr) = if mode.is_dual_mono() || doc == DocMode::Mute {
        (mute_all(&bl), mute_all(&br))
    } else {
        let dl = if mode.decodes_left() && mode.decodes_right() {
            check_other(&bl, &br)
        } else {
            mute_all(&bl)
        };
        let dr = if mode.decodes_right() && mode.decodes_left() {
            check_other(&br, &bl)
        } else {
            mute_all(&br)
        };
        (dl, dr)
    };
    // upstream fills L from R first, then R from the (already filled) L
    if mode.decodes_left() {
        let other = r.to_vec();
        mute_or_fill(&dl, l, &other);
    }
    if mode.decodes_right() {
        let other = l.to_vec();
        mute_or_fill(&dr, r, &other);
    }
}
