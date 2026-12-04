//! Decode a raw 8-bit HiFi RF capture to a float WAV and report the speed.
//!
//! `cargo run --release --example decode -- IN.s8|IN.u8 RATE_HZ OUT.wav [OPTIONS_JSON] [START_S] [SECONDS]`
use std::path::Path;
use std::time::Instant;

use tdgui_hifi::testsupport::{write_wav_f32, RawRf};
use tdgui_hifi::{HifiOptions, HifiStream};

fn main() -> anyhow::Result<()> {
    let a: Vec<String> = std::env::args().collect();
    if a.len() < 4 {
        anyhow::bail!("usage: decode IN.s8|IN.u8 RATE_HZ OUT.wav [OPTIONS_JSON] [START_S] [SECONDS]");
    }
    let signed = !a[1].ends_with(".u8");
    let rate: f64 = a[2].parse()?;
    let opts = HifiOptions::from_json(a.get(4).map_or("{}", |s| s.as_str()))?;
    let rf = RawRf::open(Path::new(&a[1]), signed, rate)?;
    let t0 = Instant::now();
    let s = HifiStream::open(Box::new(rf), &opts)?;
    let setup = t0.elapsed().as_secs_f64();
    let sr = s.sample_rate();
    let start = a.get(5).map_or(Ok(0.0), |v| v.parse::<f64>())?;
    let secs = a.get(6).map_or(Ok(s.frames() as f64 / sr - start), |v| v.parse::<f64>())?;
    let first = (start * sr).round() as i64;
    let count = (secs * sr).round() as usize;
    let mut out = vec![0.0f32; count * 2];
    let t1 = Instant::now();
    let chunk = 4800usize;
    for (i, c) in out.chunks_mut(chunk * 2).enumerate() {
        s.read(first + (i * chunk) as i64, c);
    }
    let dt = t1.elapsed().as_secs_f64();
    write_wav_f32(Path::new(&a[3]), sr as u32, 2, &out)?;
    let (fr, fb, fd) = s.front_end().rates();
    eprintln!(
        "setup {setup:.3} s; decoded {secs:.2} s in {dt:.2} s ({:.1}x real time); rates rf {fr} / b {fb} / demod {fd}; bias {:?} Hz; error {:?}",
        secs / dt,
        s.bias_hz(),
        s.last_error()
    );
    Ok(())
}
