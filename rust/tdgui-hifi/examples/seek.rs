//! Cold-seek latency: time to the first audio at random positions.
//! `cargo run --release --example seek -- IN.s8 RATE_HZ`
use std::path::Path;
use std::time::Instant;

use tdgui_hifi::testsupport::RawRf;
use tdgui_hifi::{HifiOptions, HifiStream};

fn main() -> anyhow::Result<()> {
    let a: Vec<String> = std::env::args().collect();
    let rate: f64 = a[2].parse()?;
    let s = HifiStream::open(Box::new(RawRf::open(Path::new(&a[1]), true, rate)?), &HifiOptions::default())?;
    let mut times = Vec::new();
    for (i, pos) in [7.3, 61.1, 22.9, 40.05, 3.3, 70.7, 15.5, 33.3].iter().enumerate() {
        let frame = (pos * s.sample_rate()) as i64;
        let mut out = vec![0.0f32; 2 * 960];
        let t = Instant::now();
        s.read(frame, &mut out);
        let dt = t.elapsed().as_secs_f64() * 1000.0;
        // the next 40 ms field is (normally) already cached
        let t2 = Instant::now();
        s.read(frame + 960, &mut out);
        println!("seek {i} to {pos:5.2} s: first field {dt:6.1} ms, next {:5.2} ms", t2.elapsed().as_secs_f64() * 1000.0);
        times.push(dt);
    }
    times.sort_by(f64::total_cmp);
    println!("median {:.1} ms, max {:.1} ms", times[times.len() / 2], times[times.len() - 1]);
    Ok(())
}
