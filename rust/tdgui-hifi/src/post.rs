// UPSTREAM-PROVENANCE (tdgui; stripped by scripts/upstream-diff.sh)
// Upstream: third_party/vhs-decode/vhsdecode/hifi/HiFiDecode.py
// Upstream: third_party/vhs-decode/vhsdecode/hifi/PostProcessor.py
// Upstream commit: a80106300e175387124634e21e833aa4e57c0738
// Local changes (see the module docs, `LOCAL:` notes):
//   DERIVED: DCBlocker, build_shelf_filter, Deemphasis, Expander,
//   mix_for_mode_stereo, adjust_gain; PostProcessor dc_block/expander/
//   stereo-mix workers. Spectral NR and the first-block 1.5 ms mute are not
//   ported (D12); state restarts per block with warm-up (D11).
// See docs/UPSTREAM.md (D9-D12).
// END-PROVENANCE
//! Post-processing at the output rate: DC blocker, de-emphasis, expander
//! (noise reduction), stereo mixing and gain.
//!
//! Ported from vhs-decode `vhsdecode/hifi/HiFiDecode.py` (`DCBlocker`,
//! `build_shelf_filter`, `Deemphasis`, `Expander`, `mix_for_mode_stereo`,
//! `adjust_gain`) and `vhsdecode/hifi/PostProcessor.py`
//! (`dc_block_worker`, `expander_vhs_worker`, `expander_8mm_worker`),
//! upstream commit a801063.
//!
//! LOCAL: stereo mixing and gain happen here instead of at the end of the
//! front end (same order: mix → gain → DC blocker → …). Spectral noise
//! reduction (`--NR_spectral_amount`, default 0) is not ported. The 1.5 ms
//! mute at the start of the first block (`stereo_interleave`) is not done.

use crate::frontend::FrontBlock;
use crate::params::{AudioMode, EnvDetection, Resolved, TapeFormat};

/// First-order section `y = b0·x + b1·x[-1] − a1·y[-1]` (`lfilt_inplace`).
#[derive(Clone, Copy, Debug)]
pub struct FirstOrder {
    pub b0: f64,
    pub b1: f64,
    pub a1: f64,
    zx: f64,
    zy: f64,
}

impl FirstOrder {
    /// scipy.signal.bilinear of `(b[0]·s + b[1]) / (a[0]·s + a[1])`.
    pub fn bilinear(b: [f64; 2], a: [f64; 2], fs: f64) -> Self {
        let k = 2.0 * fs;
        let d = a[0] * k + a[1];
        Self {
            b0: (b[0] * k + b[1]) / d,
            b1: (b[1] - b[0] * k) / d,
            a1: (a[1] - a[0] * k) / d,
            zx: 0.0,
            zy: 0.0,
        }
    }

    /// `build_shelf_filter(direction, tau1, tau2, fs)`.
    pub fn shelf(low: bool, tau1: f64, tau2: f64, fs: f64) -> Self {
        let b_1 = 1.0 / (tau1 / tau2);
        let (b, a, gain) = if low {
            ([tau2 * tau2 / tau1, b_1], [tau1, 1.0], b_1 / 1.0)
        } else {
            ([tau2, b_1], [tau2, 1.0], tau2 / tau2)
        };
        Self::bilinear([b[0] / gain, b[1] / gain], a, fs)
    }

    pub fn process(&mut self, x: &mut [f32]) {
        let (mut zx, mut zy) = (self.zx, self.zy);
        for v in x.iter_mut() {
            let xi = f64::from(*v);
            let yi = self.b0 * xi + self.b1 * zx - self.a1 * zy;
            *v = yi as f32;
            zx = xi;
            zy = yi;
        }
        self.zx = zx;
        self.zy = zy;
    }

    /// Magnitude response at `f` Hz.
    pub fn response(&self, f: f64, fs: f64) -> f64 {
        let w = 2.0 * std::f64::consts::PI * f / fs;
        let (c, s) = (w.cos(), -w.sin());
        let (nr, ni) = (self.b0 + self.b1 * c, self.b1 * s);
        let (dr, di) = (1.0 + self.a1 * c, self.a1 * s);
        ((nr * nr + ni * ni) / (dr * dr + di * di)).sqrt()
    }
}

/// Three cascaded one-pole DC blockers (`DCBlocker`, cutoff 1 Hz).
#[derive(Clone, Debug)]
pub struct DcBlocker {
    r: f64,
    s: [f64; 6],
}

impl DcBlocker {
    pub fn new(fs: f64, cutoff: f64) -> Self {
        let stages = 3.0f64;
        let scale = 1.0 / (2.0f64.powf(1.0 / stages) - 1.0).sqrt();
        Self { r: (-2.0 * std::f64::consts::PI * cutoff * scale / fs).exp(), s: [0.0; 6] }
    }
    pub fn process(&mut self, audio: &mut [f32]) {
        let [mut x1, mut y1, mut x2, mut y2, mut x3, mut y3] = self.s;
        let r = self.r;
        for v in audio.iter_mut() {
            let x = f64::from(*v);
            let n1 = x - x1 + r * y1;
            x1 = x;
            y1 = n1;
            let n2 = n1 - x2 + r * y2;
            x2 = n1;
            y2 = n2;
            let n3 = n2 - x3 + r * y3;
            x3 = n2;
            y3 = n3;
            *v = n3 as f32;
        }
        self.s = [x1, y1, x2, y2, x3, y3];
    }
}

/// `Expander`: envelope of a weighted side chain drives a gain of
/// `(ratio − 1)·env_dB + makeup_dB`.
#[derive(Clone, Debug)]
pub struct Expander {
    gain_db: f64,
    ratio: f64,
    atk: f64,
    rel: f64,
    hold_samples: i32,
    rms: bool,
    env_lin: f64,
    hold_state: i32,
    weighting: FirstOrder,
}

impl Expander {
    pub fn new(r: &Resolved) -> Self {
        let fs = f64::from(r.audio_rate);
        let rms = r.expander_env_detection == EnvDetection::Rms;
        Self {
            gain_db: r.expander_gain,
            ratio: r.expander_ratio,
            atk: (-1.0 / (r.expander_attack_tau * fs)).exp(),
            rel: (-1.0 / (r.expander_release_tau * fs)).exp(),
            hold_samples: (r.expander_hold_tau * fs).round() as i32,
            rms,
            env_lin: if rms { 1e-12 } else { 0.0 },
            hold_state: 0,
            weighting: FirstOrder::shelf(
                false,
                r.expander_weighting_low_tau,
                r.expander_weighting_high_tau,
                fs,
            ),
        }
    }

    /// `side` is consumed (weighted in place); `audio` is expanded in place.
    pub fn process(&mut self, side: &mut [f32], audio: &mut [f32]) {
        self.weighting.process(side);
        let eps = f64::EPSILON;
        let one_minus_atk = 1.0 - self.atk;
        let mut env = self.env_lin;
        let mut hold = self.hold_state;
        for sc in side.iter_mut() {
            let x = f64::from(*sc);
            let v = if self.rms { x * x } else { x.abs() };
            if v > env {
                env = self.atk * env + one_minus_atk * v;
                hold = self.hold_samples;
            } else if hold > 0 {
                hold -= 1;
            } else {
                env *= self.rel;
            }
            // upstream stores the envelope in the float32 side-chain array
            *sc = if self.rms { (env + eps).sqrt() as f32 } else { env as f32 };
        }
        self.env_lin = env;
        self.hold_state = hold;
        let rm1 = self.ratio - 1.0;
        for (a, e) in audio.iter_mut().zip(side.iter()) {
            let env_db = 20.0 * f64::from(*e).max(eps).log10();
            let g = 10f64.powf((rm1 * env_db + self.gain_db) * 0.05);
            *a = (f64::from(*a) * g) as f32;
        }
    }
}

/// Per-channel stateful chain.
#[derive(Clone, Debug)]
struct Channel {
    dc: DcBlocker,
    deemph_pre: FirstOrder,
    deemph_post: FirstOrder,
    nr_deemph: FirstOrder,
    expander: Expander,
}

pub struct PostChain {
    format: TapeFormat,
    mode: AudioMode,
    gain: f32,
    deemphasis: bool,
    expander: bool,
    ch: [Channel; 2],
}

impl PostChain {
    pub fn new(r: &Resolved) -> Self {
        let fs = f64::from(r.audio_rate);
        let channel = Channel {
            dc: DcBlocker::new(fs, 1.0),
            deemph_pre: FirstOrder::shelf(true, r.deemphasis_low_tau, r.deemphasis_high_tau, fs),
            deemph_post: FirstOrder::shelf(true, r.deemphasis_low_tau, r.deemphasis_high_tau, fs),
            nr_deemph: FirstOrder::shelf(true, r.nr_deemphasis_low_tau, r.nr_deemphasis_high_tau, fs),
            expander: Expander::new(r),
        };
        Self {
            format: r.tape_format,
            mode: r.audio_mode,
            gain: r.gain as f32,
            deemphasis: r.deemphasis,
            expander: r.expander,
            ch: [channel.clone(), channel],
        }
    }

    /// Process one block; returns interleaved stereo.
    pub fn process(&mut self, fb: &FrontBlock) -> Vec<f32> {
        let (l_raw, r_raw) = (&fb.pre[0], &fb.pre[1]);
        let n = l_raw.len();
        // mix_for_mode_stereo
        let (mut l, mut r): (Vec<f32>, Vec<f32>) = match self.mode {
            AudioMode::StereoMs | AudioMode::DualMonoMs => (
                l_raw.iter().zip(r_raw).map(|(a, b)| (a + b) * 0.5).collect(),
                l_raw.iter().zip(r_raw).map(|(a, b)| (a - b) * 0.5).collect(),
            ),
            AudioMode::MonoL => (l_raw.clone(), l_raw.clone()),
            AudioMode::MonoR => (r_raw.clone(), r_raw.clone()),
            AudioMode::MonoSum => {
                let s: Vec<f32> = l_raw.iter().zip(r_raw).map(|(a, b)| (a + b) * 0.5).collect();
                (s.clone(), s)
            }
            AudioMode::Stereo | AudioMode::DualMono => (l_raw.clone(), r_raw.clone()),
        };
        if self.gain != 1.0 {
            l.iter_mut().chain(r.iter_mut()).for_each(|v| *v *= self.gain);
        }
        for (c, x) in self.ch.iter_mut().zip([&mut l, &mut r]) {
            c.dc.process(x);
            let mut pre = x.clone();
            let post = x;
            match self.format {
                TapeFormat::Vhs => {
                    if self.deemphasis {
                        c.deemph_pre.process(&mut pre);
                        c.deemph_post.process(post);
                        c.nr_deemph.process(post);
                    }
                    if self.expander {
                        c.expander.process(&mut pre, post);
                    }
                }
                TapeFormat::Video8 => {
                    if self.deemphasis {
                        c.deemph_post.process(post);
                    }
                    if self.expander {
                        c.expander.process(&mut pre, post);
                    }
                    if self.deemphasis {
                        c.nr_deemph.process(post);
                    }
                }
            }
        }
        let mut out = vec![0.0; n * 2];
        for i in 0..n {
            out[2 * i] = l[i];
            out[2 * i + 1] = r[i];
        }
        out
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn deemphasis_shelf() {
        // 56 µs / 20 µs: unity at DC, −20·log10(56/20) ≈ −8.94 dB at high f
        let f = FirstOrder::shelf(true, 56e-6, 20e-6, 48000.0);
        assert!((f.response(1.0, 48000.0) - 1.0).abs() < 1e-6);
        let hf = 20.0 * f.response(20000.0, 48000.0).log10();
        assert!(hf < -7.0 && hf > -9.0, "{hf}");
        // the expander weighting shelf boosts highs by 240/24 = 20 dB
        let w = FirstOrder::shelf(false, 240e-6, 24e-6, 48000.0);
        assert!((20.0 * w.response(1.0, 48000.0).log10() + 20.0).abs() < 0.01);
    }

    #[test]
    fn expander_is_two_to_one() {
        // a steady 1 kHz tone: output level in dB = 2·input level + makeup
        let r = crate::params::HifiOptions::default().resolve().unwrap();
        let fs = 48000.0;
        let level = |amp: f32| {
            let mut e = Expander::new(&r);
            let x: Vec<f32> = (0..48000)
                .map(|i| amp * (2.0 * std::f32::consts::PI * 1000.0 * i as f32 / fs as f32).sin())
                .collect();
            let mut side = x.clone();
            let mut a = x.clone();
            e.process(&mut side, &mut a);
            a[24000..].iter().fold(0.0f32, |m, v| m.max(v.abs()))
        };
        let (a, b) = (level(0.01), level(0.1));
        let gain_db = 20.0 * (b / a).log10();
        assert!((gain_db - 40.0).abs() < 0.5, "{gain_db}");
    }
}
