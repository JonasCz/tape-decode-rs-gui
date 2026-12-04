//! Helpers shared by the tests, the examples and the C ABI's callers: an
//! in-memory RF source, a raw-file RF source and a float WAV writer.

use std::fs::File;
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::sync::Arc;

use anyhow::{bail, Context, Result};

use crate::stream::{RfOpener, RfReader};

/// RF held in memory.
pub struct MemRf {
    pub data: Arc<Vec<f32>>,
    pub rate: f64,
}

struct MemReader(Arc<Vec<f32>>);

impl RfReader for MemReader {
    fn read_at(&mut self, start: i64, out: &mut [f32]) -> Result<()> {
        for (i, o) in out.iter_mut().enumerate() {
            let k = start + i as i64;
            *o = if k >= 0 && (k as usize) < self.0.len() { self.0[k as usize] } else { 0.0 };
        }
        Ok(())
    }
}

impl RfOpener for MemRf {
    fn open(&self) -> Result<Box<dyn RfReader>> {
        Ok(Box::new(MemReader(self.data.clone())))
    }
    fn len_samples(&self) -> u64 {
        self.data.len() as u64
    }
    fn rf_rate(&self) -> f64 {
        self.rate
    }
}

/// A raw 8-bit capture (`s8` or `u8`), read with seeks.
pub struct RawRf {
    pub path: PathBuf,
    pub signed: bool,
    pub rate: f64,
    pub len: u64,
}

impl RawRf {
    pub fn open(path: &Path, signed: bool, rate: f64) -> Result<Self> {
        let len = std::fs::metadata(path).with_context(|| path.display().to_string())?.len();
        Ok(Self { path: path.to_path_buf(), signed, rate, len })
    }
}

struct RawReader {
    file: File,
    signed: bool,
    len: u64,
    buf: Vec<u8>,
}

impl RfReader for RawReader {
    fn read_at(&mut self, start: i64, out: &mut [f32]) -> Result<()> {
        out.fill(0.0);
        let s = start.max(0) as u64;
        let e = ((start + out.len() as i64).max(0) as u64).min(self.len);
        if s >= e {
            return Ok(());
        }
        self.buf.resize((e - s) as usize, 0);
        self.file.seek(SeekFrom::Start(s))?;
        self.file.read_exact(&mut self.buf)?;
        let off = (s as i64 - start) as usize;
        for (o, &b) in out[off..].iter_mut().zip(&self.buf) {
            *o = if self.signed { f32::from(b as i8) / 128.0 } else { f32::from(b) * (2.0 / 255.0) - 1.0 };
        }
        Ok(())
    }
}

impl RfOpener for RawRf {
    fn open(&self) -> Result<Box<dyn RfReader>> {
        Ok(Box::new(RawReader { file: File::open(&self.path)?, signed: self.signed, len: self.len, buf: Vec::new() }))
    }
    fn len_samples(&self) -> u64 {
        self.len
    }
    fn rf_rate(&self) -> f64 {
        self.rate
    }
}

/// Write interleaved float32 samples as a WAV (IEEE float).
pub fn write_wav_f32(path: &Path, rate: u32, channels: u16, samples: &[f32]) -> Result<()> {
    let mut f = std::io::BufWriter::new(File::create(path)?);
    let data_len = (samples.len() * 4) as u32;
    if samples.len() * 4 > u32::MAX as usize - 64 {
        bail!("WAV too large");
    }
    f.write_all(b"RIFF")?;
    f.write_all(&(36 + data_len).to_le_bytes())?;
    f.write_all(b"WAVEfmt ")?;
    f.write_all(&16u32.to_le_bytes())?;
    f.write_all(&3u16.to_le_bytes())?; // IEEE float
    f.write_all(&channels.to_le_bytes())?;
    f.write_all(&rate.to_le_bytes())?;
    f.write_all(&(rate * u32::from(channels) * 4).to_le_bytes())?;
    f.write_all(&(channels * 4).to_le_bytes())?;
    f.write_all(&32u16.to_le_bytes())?;
    f.write_all(b"data")?;
    f.write_all(&data_len.to_le_bytes())?;
    for s in samples {
        f.write_all(&s.to_le_bytes())?;
    }
    Ok(())
}

/// Synthetic HiFi RF: two FM carriers modulated by `left(t)` / `right(t)`
/// (in units of the deviation), plus optional noise.
pub fn synth_fm(
    rate: f64,
    seconds: f64,
    carriers: [f64; 2],
    deviations: [f64; 2],
    left: impl Fn(f64) -> f64,
    right: impl Fn(f64) -> f64,
) -> Vec<f32> {
    let n = (rate * seconds) as usize;
    let mut ph = [0.0f64; 2];
    let two_pi = 2.0 * std::f64::consts::PI;
    (0..n)
        .map(|i| {
            let t = i as f64 / rate;
            let f = [carriers[0] + deviations[0] * left(t), carriers[1] + deviations[1] * right(t)];
            let v = 0.35 * ph[0].sin() + 0.35 * ph[1].sin();
            for c in 0..2 {
                ph[c] = (ph[c] + two_pi * f[c] / rate) % two_pi;
            }
            v as f32
        })
        .collect()
}
