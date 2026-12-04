//! Synthetic FM signals through the whole decoder: tone in, tone out.
use std::f64::consts::PI;
use std::sync::Arc;

use tdgui_hifi::testsupport::{synth_fm, MemRf};
use tdgui_hifi::{HifiOptions, HifiStream};

const RATE: f64 = 5e6;

fn raw_options() -> HifiOptions {
    HifiOptions::from_json(
        r#"{"deemphasis":false,"expander":false,"head_switch_interpolation":false,"doc":"off"}"#,
    )
    .unwrap()
}

fn stream(rf: Vec<f32>, rate: f64, opts: &HifiOptions) -> HifiStream {
    HifiStream::open(Box::new(MemRf { data: Arc::new(rf), rate }), opts).unwrap()
}

/// Amplitude and phase of `freq` in `x` (least squares fit of sin/cos).
fn fit(x: &[f32], rate: f64, freq: f64) -> (f64, f64) {
    let (mut s, mut c) = (0.0, 0.0);
    for (i, &v) in x.iter().enumerate() {
        let w = 2.0 * PI * freq * i as f64 / rate;
        s += f64::from(v) * w.sin();
        c += f64::from(v) * w.cos();
    }
    let n = x.len() as f64 / 2.0;
    ((s * s + c * c).sqrt() / n, c.atan2(s))
}

fn channel(x: &[f32], c: usize) -> Vec<f32> {
    x.iter().skip(c).step_by(2).copied().collect()
}

fn residual(x: &[f32], rate: f64, freq: f64) -> f64 {
    let (a, ph) = fit(x, rate, freq);
    let e: f64 = x
        .iter()
        .enumerate()
        .map(|(i, &v)| {
            let y = a * (2.0 * PI * freq * i as f64 / rate + ph).sin();
            (f64::from(v) - y).powi(2)
        })
        .sum::<f64>();
    (e / x.len() as f64).sqrt()
}

#[test]
fn tone_in_tone_out_pal() {
    // L: 1 kHz at 0.5 of the deviation; R: 3 kHz at 0.25.
    let rf = synth_fm(
        RATE,
        3.0,
        [1.4e6, 1.8e6],
        [150e3, 150e3],
        |t| 0.5 * (2.0 * PI * 1000.0 * t).sin(),
        |t| 0.25 * (2.0 * PI * 3000.0 * t).sin(),
    );
    let s = stream(rf, RATE, &raw_options());
    assert_eq!(s.sample_rate(), 48000.0);
    // read a span crossing a block boundary
    let first = 48000;
    let mut out = vec![0.0f32; 2 * 48000];
    s.read(first, &mut out);
    let (l, r) = (channel(&out, 0), channel(&out, 1));
    let (al, phl) = fit(&l, 48000.0, 1000.0);
    let (ar, _) = fit(&r, 48000.0, 3000.0);
    assert!((al - 0.5).abs() < 0.005, "L amplitude {al}");
    assert!((ar - 0.25).abs() < 0.005, "R amplitude {ar}");
    // timing: output frame n is RF time n / 48000 → phase 0 at frame 48000
    assert!(phl.abs() < 0.01, "L phase {phl}");
    // clean: residual far below the tone
    let rl = residual(&l, 48000.0, 1000.0);
    assert!(rl < 5e-4, "L residual {rl}");
    // no crosstalk
    let (x, _) = fit(&l, 48000.0, 3000.0);
    assert!(x < 1e-3, "crosstalk {x}");
}

#[test]
fn ntsc_carriers_and_40mhz_input() {
    let rate = 40e6;
    let opts = {
        let mut o = raw_options();
        o.standard = tdgui_hifi::params::Standard::Ntsc;
        o
    };
    let rf = synth_fm(
        rate,
        1.2,
        [1.3e6, 1.7e6],
        [150e3, 150e3],
        |t| 0.4 * (2.0 * PI * 500.0 * t).sin(),
        |t| 0.4 * (2.0 * PI * 5000.0 * t).sin(),
    );
    let s = stream(rf, rate, &opts);
    let mut out = vec![0.0f32; 2 * 24000];
    s.read(12000, &mut out);
    let (al, _) = fit(&channel(&out, 0), 48000.0, 500.0);
    let (ar, _) = fit(&channel(&out, 1), 48000.0, 5000.0);
    assert!((al - 0.4).abs() < 0.005, "{al}");
    assert!((ar - 0.4).abs() < 0.01, "{ar}");
}

#[test]
fn random_access_is_deterministic() {
    let rf = synth_fm(
        RATE,
        3.0,
        [1.4e6, 1.8e6],
        [150e3, 150e3],
        |t| 0.3 * (2.0 * PI * 440.0 * t).sin() + 0.1 * (2.0 * PI * 7000.0 * t).sin(),
        |t| 0.3 * (2.0 * PI * 660.0 * t).sin(),
    );
    let opts = HifiOptions::default();
    let a = stream(rf.clone(), RATE, &opts);
    let b = stream(rf, RATE, &opts);
    // a: sequential from 0; b: seek straight into the middle
    let mut seq = vec![0.0f32; 2 * 48000 * 2];
    for (i, c) in seq.chunks_mut(2 * 1000).enumerate() {
        a.read((i * 1000) as i64, c);
    }
    let mut mid = vec![0.0f32; 2 * 30000];
    b.read(61234, &mut mid);
    assert_eq!(&seq[2 * 61234..2 * 61234 + mid.len()], &mid[..]);
}

#[test]
fn deemphasis_and_expander_levels() {
    // de-emphasis only: a 10 kHz tone is attenuated by the 56/20 µs shelf
    // followed by the 240/56 µs NR shelf.
    let tone = |f: f64, amp: f64| {
        synth_fm(RATE, 2.0, [1.4e6, 1.8e6], [150e3, 150e3], move |t| amp * (2.0 * PI * f * t).sin(), move |t| amp * (2.0 * PI * f * t).sin())
    };
    let mut o = raw_options();
    o.deemphasis = true;
    let s = stream(tone(10000.0, 0.5), RATE, &o);
    let mut out = vec![0.0f32; 2 * 24000];
    s.read(48000, &mut out);
    let (a, _) = fit(&channel(&out, 0), 48000.0, 10000.0);
    use tdgui_hifi::post::FirstOrder;
    let shelf = |t1: f64, t2: f64| FirstOrder::shelf(true, t1, t2, 48000.0).response(10000.0, 48000.0);
    let want = 0.5 * shelf(56e-6, 20e-6) * shelf(240e-6, 56e-6);
    assert!((a / want - 1.0).abs() < 0.01, "{a} vs {want}");

    // full default chain: 2:1 expansion, a 6 dB step in gives 12 dB out
    let level = |amp: f64| {
        let s = stream(tone(1000.0, amp), RATE, &HifiOptions::default());
        let mut out = vec![0.0f32; 2 * 24000];
        s.read(48000, &mut out);
        fit(&channel(&out, 0), 48000.0, 1000.0).0
    };
    let (lo, hi) = (level(0.05), level(0.1));
    let db = 20.0 * (hi / lo).log10();
    assert!((db - 12.04).abs() < 0.3, "{db} dB");
}

#[test]
fn overview_converges_beyond_the_caches() {
    // 40 s (80 blocks, more than the 64-block audio cache), loud L tone
    let rf = synth_fm(RATE, 40.0, [1.4e6, 1.8e6], [150e3, 150e3], |t| 0.5 * (2.0 * PI * 300.0 * t).sin(), |_| 0.0);
    let s = stream(rf, RATE, &raw_options());
    let bins = 200;
    let mut out = vec![[0.0f32; 4]; bins];
    let t = std::time::Instant::now();
    while !s.peaks(0, s.frames(), bins, &mut out) {
        assert!(t.elapsed().as_secs() < 120, "overview never completed");
        std::thread::sleep(std::time::Duration::from_millis(20));
    }
    for v in &out[2..bins - 2] {
        assert!((v[1] - 0.5).abs() < 0.02 && (v[0] + 0.5).abs() < 0.02, "{v:?}");
        assert!(v[2].abs() < 0.05 && v[3].abs() < 0.05, "{v:?}");
    }
}
