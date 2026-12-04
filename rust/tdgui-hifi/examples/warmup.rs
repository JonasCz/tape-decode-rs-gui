//! How far the random-access output (post-processing restarted
//! WARMUP_BLOCKS before each block) is from one continuous run, as upstream.
//! `cargo run --release --example warmup -- IN.s8 RATE_HZ SECONDS`
use std::path::Path;

use tdgui_hifi::frontend::FrontEnd;
use tdgui_hifi::post::PostChain;
use tdgui_hifi::testsupport::RawRf;
use tdgui_hifi::{HifiOptions, HifiStream, RfOpener};

fn main() -> anyhow::Result<()> {
    let a: Vec<String> = std::env::args().collect();
    let rate: f64 = a[2].parse()?;
    let secs: f64 = a[3].parse()?;
    let opts = HifiOptions::default();
    let r = opts.resolve()?;
    let rf = RawRf::open(Path::new(&a[1]), true, rate)?;
    let fe = FrontEnd::new(&r, rate)?;
    let bf = i64::from(r.audio_rate / 2);
    let nblocks = (secs * 2.0) as i64;
    let mut reader = rf.open()?;
    let mut chain = PostChain::new(&r);
    let mut continuous = Vec::new();
    for b in 0..nblocks {
        let (s, n) = fe.rf_range(b, bf);
        let mut x = vec![0.0; n];
        reader.read_at(s, &mut x)?;
        let fb = fe.decode(b, bf, &x);
        if b == 0 {
            chain.process(&fb);
        }
        continuous.extend(chain.process(&fb));
    }
    let stream = HifiStream::open(Box::new(RawRf::open(Path::new(&a[1]), true, rate)?), &opts)?;
    let mut worst: f64 = -200.0;
    for b in 1..nblocks {
        let mut out = vec![0.0f32; 2 * bf as usize];
        stream.read(b * bf, &mut out);
        let c = &continuous[(2 * b * bf) as usize..(2 * (b + 1) * bf) as usize];
        let sig: f64 = c.iter().map(|v| f64::from(*v).powi(2)).sum();
        let err: f64 = c.iter().zip(&out).map(|(x, y)| f64::from(x - y).powi(2)).sum();
        let db = 10.0 * (err / sig).log10();
        let head: f64 = c[..2400].iter().zip(&out[..2400]).map(|(x, y)| f64::from(x - y).abs()).fold(0.0, f64::max);
        worst = worst.max(db);
        if b % 10 == 1 {
            println!("block {b}: difference {db:.1} dB rel. signal; max |diff| in first 25 ms {head:.2e}");
        }
    }
    println!("worst block difference {worst:.1} dB");
    Ok(())
}
