// UPSTREAM-PROVENANCE (tdgui; stripped by scripts/upstream-diff.sh)
// Upstream: third_party/vhs-decode/vhsdecode/hifi/HiFiDecode.py
// Upstream commit: a80106300e175387124634e21e833aa4e57c0738
// Local changes (see the module docs, `LOCAL:` notes):
//   DERIVED: block_decode, demod_process_audio, head_switch_resample,
//   cancelDC_trim, AFEFilterable. Band-pass as a complex FIR to the same
//   |H|^2 (D9), sinc resampling instead of soxr (D9), block geometry and
//   time alignment (D11).
// See docs/UPSTREAM.md (D9-D12).
// END-PROVENANCE
//! Front end: RF → audio at the output rate, one block at a time, each block
//! independent of the others (random access).
//!
//! Ported from vhs-decode `vhsdecode/hifi/HiFiDecode.py` (`block_decode`,
//! `demod_process_audio`, `head_switch_resample`, `cancelDC_trim`;
//! upstream commit a801063). Per channel, as upstream:
//! band-pass around the carrier → FM demodulation → resample to 192 kHz →
//! subtract the block's mean (carrier bias) → dropout compensation (both
//! channels) → head-switch interpolation → resample to the output rate.
//!
//! LOCAL (docs/UPSTREAM.md D9, D11, D12):
//! - The band-pass (`AFEFilterable`: Chebyshev II, order 22, 220 dB, applied
//!   with `sosfiltfilt`, so |H|² with zero phase) is realised as a complex
//!   linear-phase FIR designed to the same |H|², decimating to ~1 MHz; for
//!   inputs above ~5 MHz a real low-pass decimator runs first. The FIR
//!   rejects negative frequencies, so the 2·fc mixing image upstream's
//!   quadrature demodulator leaves in is gone.
//! - Resampling (soxr "VHQ" upstream) is a Kaiser-windowed sinc on absolute
//!   grids.
//! - Block geometry: blocks are computed with real RF context on both sides
//!   (4096 samples at 192 kHz) instead of upstream's overlap/trim scheme;
//!   the bias is the mean over the block itself. Output frame n is RF time
//!   n / audio_rate (upstream's output lags by ~132 frames at 48 kHz).
//! - Only the quadrature demodulator path is ported (no `--demod hilbert`),
//!   and no `--bias_guess` / `--auto_fine_tune` (both off by default).

use anyhow::{bail, Result};

use crate::demod::demod;
use crate::design::{cheby2, freqz_zpk, Band};
use crate::doc::{compensate, DropoutDetector};
use crate::fir::{kaiser_beta, ComplexDecimator, Decimator, Resampler};
use crate::headswitch::HeadSwitch;
use crate::params::{AudioMode, DocMode, Resolved};

/// Upstream's intermediate audio rate (`HiFiDecode.audio_rate`).
pub const AUDIO_RATE_192K: f64 = 192000.0;
/// Context on each side of a block, in 192 kHz samples.
const MARGIN_192K: i64 = 4096;
/// Target rate of the demodulator (complex samples/s).
const DEMOD_RATE_MIN: f64 = 1.0e6;
/// Length of the band-pass FIR in seconds.
const BANDPASS_SPAN_S: f64 = 160e-6;

/// One block of front-end output at the final rate, per channel ("pre"
/// signals of upstream's post-processor), plus the carrier bias (mean
/// demodulator output, in units of the deviation).
pub struct FrontBlock {
    pub pre: [Vec<f32>; 2],
    pub dc: [f32; 2],
}

impl FrontBlock {
    pub fn silent(frames: usize) -> Self {
        Self { pre: [vec![0.0; frames], vec![0.0; frames]], dc: [0.0; 2] }
    }
}

struct Channel {
    carrier: f64,
    deviation: f64,
    bandpass: ComplexDecimator,
}

pub struct FrontEnd {
    rf_rate: f64,
    stage_a: Option<Decimator>,
    rate_b: f64,
    rate_d: f64,
    channels: [Option<Channel>; 2],
    rs1: Resampler,
    rs2: Option<Resampler>,
    doc: DropoutDetector,
    doc_mode: DocMode,
    mode: AudioMode,
    headswitch: Option<HeadSwitch>,
}

/// Sample ranges of one block on every grid.
struct Plan {
    rf: (i64, usize),
    b: (i64, usize),
    complex: (i64, usize),
    demod: (i64, usize),
    a192: (i64, usize),
    out: (i64, usize),
}

impl FrontEnd {
    pub fn new(r: &Resolved, rf_rate: f64) -> Result<Self> {
        let afe = &r.afe;
        let f_hi = (afe.left_carrier + afe.left_notch_width).max(afe.right_carrier + afe.right_notch_width);
        if rf_rate < 2.0 * f_hi {
            bail!(
                "the HiFi RF rate ({:.3} MHz) must be at least {:.3} MHz for these carriers",
                rf_rate / 1e6,
                2.0 * f_hi / 1e6
            );
        }
        // Stage A: real low-pass decimation to ≥ 2·f_hi + 0.5 MHz.
        let ka = (rf_rate / (2.0 * f_hi + 0.5e6)).floor().max(1.0) as usize;
        let (stage_a, rate_b) = if ka >= 2 {
            let rate_b = rf_rate / ka as f64;
            let d = Decimator::lowpass(ka, rate_b / 2.0 / rf_rate, (rate_b - 2.0 * f_hi) / rf_rate, 100.0);
            (Some(d), rate_b)
        } else {
            (None, rf_rate)
        };
        let kb = (rate_b / DEMOD_RATE_MIN).floor().max(1.0) as usize;
        let rate_d = rate_b / kb as f64;
        let half = (BANDPASS_SPAN_S * rate_b / 2.0).round() as usize;
        let bins = ((rate_b / 2.0 / 100.0) as usize).next_power_of_two();
        let beta = kaiser_beta(100.0);
        let channel = |enabled: bool, carrier: f64, deviation: f64, width: f64| {
            enabled.then(|| {
                // AFEFilterable: designed at the input rate, applied twice
                let zpk = cheby2(22, 220.0, Band::Bandpass(carrier - width, carrier + width), rf_rate);
                let bandpass = ComplexDecimator::from_response(rate_b, kb, half, beta, bins, |f| {
                    let h = freqz_zpk(&zpk, f, rf_rate);
                    h.re * h.re + h.im * h.im
                });
                Channel { carrier, deviation, bandpass }
            })
        };
        let mode = r.audio_mode;
        let channels = [
            channel(mode.decodes_left(), afe.left_carrier, afe.left_deviation, afe.left_notch_width),
            channel(mode.decodes_right(), afe.right_carrier, afe.right_deviation, afe.right_notch_width),
        ];
        let audio_rate = f64::from(r.audio_rate);
        Ok(Self {
            rf_rate,
            stage_a,
            rate_b,
            rate_d,
            channels,
            rs1: Resampler::new(rate_d, AUDIO_RATE_192K, 0.85, 1.0, 120.0),
            rs2: (audio_rate != AUDIO_RATE_192K)
                .then(|| Resampler::new(AUDIO_RATE_192K, audio_rate, 0.9, 1.0, 120.0)),
            doc: DropoutDetector::new(AUDIO_RATE_192K),
            doc_mode: r.doc,
            mode,
            headswitch: r
                .head_switch_interpolation
                .then(|| HeadSwitch::new(AUDIO_RATE_192K, r.field_rate)),
        })
    }

    /// Rates of the internal stages (Hz): RF, after stage A, demodulator.
    pub fn rates(&self) -> (f64, f64, f64) {
        (self.rf_rate, self.rate_b, self.rate_d)
    }

    fn plan(&self, b: i64, block_frames: i64) -> Plan {
        let out = (b * block_frames, block_frames as usize);
        let core = match &self.rs2 {
            Some(rs) => rs.input_range(out.0, out.1),
            None => out,
        };
        let a192 = (core.0 - MARGIN_192K, core.1 + 2 * MARGIN_192K as usize);
        let demod = self.rs1.input_range(a192.0, a192.1);
        let complex = (demod.0 - 1, demod.1 + 1);
        let bp = self
            .channels
            .iter()
            .flatten()
            .next()
            .expect("at least one channel")
            .bandpass
            .input_range(complex.0, complex.1);
        let rf = match &self.stage_a {
            Some(a) => a.input_range(bp.0, bp.1),
            None => bp,
        };
        Plan { rf, b: bp, complex, demod, a192, out }
    }

    /// RF samples a block needs: (start, len).
    pub fn rf_range(&self, b: i64, block_frames: i64) -> (i64, usize) {
        self.plan(b, block_frames).rf
    }

    /// Decode block `b` from `rf` (the samples of [`rf_range`](Self::rf_range)).
    pub fn decode(&self, b: i64, block_frames: i64, rf: &[f32]) -> FrontBlock {
        let p = self.plan(b, block_frames);
        let xb_owned;
        let xb: &[f32] = match &self.stage_a {
            Some(a) => {
                xb_owned = a.process(rf, p.rf.0, p.b.0, p.b.1);
                &xb_owned
            }
            None => rf,
        };
        let core = (MARGIN_192K as usize, p.a192.1 - MARGIN_192K as usize);
        // The two carriers are independent until dropout compensation:
        // demodulate them on two threads (halves the latency of a seek).
        let run = |ch: &Option<Channel>| -> (Vec<f32>, f32) {
            let Some(ch) = ch else { return (vec![0.0; p.a192.1], 0.0) };
            let (re, im) = ch.bandpass.process(xb, p.b.0, p.complex.0, p.complex.1);
            let d = demod(&re, &im, self.rate_d, ch.carrier, ch.deviation);
            let mut a = self.rs1.process(&d, p.demod.0, p.a192.0, p.a192.1);
            // cancelDC_trim: the block's mean is the carrier bias
            let slice = &a[core.0..core.1];
            let mean = (slice.iter().map(|&v| f64::from(v)).sum::<f64>() / slice.len() as f64) as f32;
            a.iter_mut().for_each(|v| *v -= mean);
            (a, mean)
        };
        let ((l, dl), (r, dr)) = if self.channels.iter().all(Option::is_some) {
            std::thread::scope(|s| {
                let h = s.spawn(|| run(&self.channels[1]));
                let l = run(&self.channels[0]);
                (l, h.join().expect("demodulator thread"))
            })
        } else {
            (run(&self.channels[0]), run(&self.channels[1]))
        };
        let mut a192 = [l, r];
        let dc = [dl, dr];
        let [l, r] = &mut a192;
        compensate(&self.doc, l, r, p.a192.0, self.mode, self.doc_mode);
        if let Some(hs) = &self.headswitch {
            for (i, a) in a192.iter_mut().enumerate() {
                if self.channels[i].is_some() {
                    hs.process(a);
                }
            }
        }
        let pre = a192.map(|a| match &self.rs2 {
            Some(rs) => rs.process(&a, p.a192.0, p.out.0, p.out.1),
            None => a[core.0..core.0 + p.out.1].to_vec(),
        });
        FrontBlock { pre, dc }
    }
}
