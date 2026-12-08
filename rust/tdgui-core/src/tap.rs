// UPSTREAM-PROVENANCE (tdgui; stripped by scripts/upstream-diff.sh)
// Upstream: third_party/tape-decode-rs/crates/tape-decode-cli/src/decode.rs
// Upstream commit: a2206f011e35135526e9cb42c01570e5eb7ed42c
// Derived from upstream's `Tape` (shared sequential input of the MT decode:
// forerunner thread, `read_into` waiting on a condvar, `drop_prefix` behind
// the slowest reader). Local design (D13 in docs/UPSTREAM.md): samples are
// kept as 16-bit codes where the format allows, in blocks; the read-ahead
// follows a horizon set by the preview engine and a memory budget; readers
// can be cancelled; a session that starts before the buffered range opens
// its own reader instead.
// END-PROVENANCE
//! The input tap: one strictly sequential reader shared by every preview
//! session of a seek job (plan §4.2; HDD read-ahead, docs/usage.md).
//!
//! On a spinning disk, each preview session reading its own place of the
//! capture makes the head jump between them. An [`InputTap`] instead owns the
//! only reader of the job: a forerunner thread seeks once, to the first sample
//! the job needs, and then reads forward in [`BLOCK`]-sample blocks into
//! memory, as far as the engine's horizon (what the playback buffer will
//! need) and a memory budget allow. Sessions opened on the tap
//! ([`InputTap::reader`]) copy their samples out of that memory, waiting for
//! samples not read yet; samples no live or announced reader needs any more
//! (before the slowest reader and before the engine's reserve) are dropped.

use std::collections::VecDeque;
use std::io::Read as _;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Condvar, Mutex, MutexGuard, Weak};
use std::thread;
use std::time::Duration;

use anyhow::{anyhow, bail, Result};

use crate::reader::{DecodeReader, SampleSource};
use crate::source::{InputFormat, SourceDesc};

/// Samples the forerunner reads per block (25 ms of a 40 MHz capture).
pub const BLOCK: usize = 1 << 20;

/// A decoder started at sample `s` first reads at or after `s - LEAD`
/// (tape-decode reads in `BLOCKSIZE` blocks from `BLOCKCUT` = 1024 samples
/// before its offset): the tap keeps that much before the start and the
/// reserve it is given.
pub const LEAD: u64 = 2 * tape_decode::BLOCKSIZE as u64;
const _: () = assert!(tape_decode::BLOCKSIZE as u64 + 1024 <= LEAD);

/// How often a reader waiting for samples checks its cancel flag.
const CANCEL_POLL: Duration = Duration::from_millis(10);

/// A read stopped because the reader's cancel flag was raised. Sessions treat
/// it like a cancel noticed between chunks (no error).
#[derive(Debug)]
pub struct TapInterrupted;

impl std::fmt::Display for TapInterrupted {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("input read cancelled")
    }
}

impl std::error::Error for TapInterrupted {}

/// How samples are stored. The integer formats (and FLAC up to 16 bits) are
/// kept as their 16-bit codes, widened on the way out exactly as the readers
/// widen them (`upstream/reader.rs`, `upstream/flac.rs`): half the memory of
/// `f32`, the same samples reach the decoders. Anything else stays `f32`.
#[derive(Clone, Copy, Debug, PartialEq)]
enum Packing {
    U8,
    S8,
    S16,
    U16,
    /// Signed FLAC samples of at most 16 bits: `code * scale`.
    FlacInt { scale: f32 },
    F32,
}

impl Packing {
    fn bytes_per_sample(self) -> u64 {
        if self == Packing::F32 {
            4
        } else {
            2
        }
    }

    /// The reader's `f32` for a stored code (bit-identical to its widening).
    #[inline]
    fn widen(self, code: i16) -> f32 {
        match self {
            Packing::U8 => {
                const MID: f32 = 127.5;
                const INV: f32 = 1.0 / 127.5;
                (f32::from(code as u8) - MID) * INV
            }
            Packing::S8 => {
                const INV: f32 = 1.0 / 128.0;
                f32::from(code as i8) * INV
            }
            Packing::S16 => {
                const INV: f32 = 1.0 / 32768.0;
                f32::from(code) * INV
            }
            Packing::U16 => {
                const MID: f32 = 32767.5;
                const INV: f32 = 1.0 / 32767.5;
                (f32::from(code as u16) - MID) * INV
            }
            Packing::FlacInt { scale } => (i32::from(code) as f32) * scale,
            Packing::F32 => unreachable!("f32 samples are stored as f32"),
        }
    }

    /// The code of a sample the reader produced (inverse of `widen`).
    #[inline]
    fn narrow(self, value: f32) -> i16 {
        let v = f64::from(value);
        match self {
            Packing::U8 => (v * 127.5 + 127.5).round().clamp(0.0, 255.0) as u8 as i16,
            Packing::S8 => (v * 128.0).round().clamp(-128.0, 127.0) as i8 as i16,
            Packing::S16 => (v * 32768.0).round().clamp(-32768.0, 32767.0) as i16,
            Packing::U16 => (v * 32767.5 + 32767.5).round().clamp(0.0, 65535.0) as u16 as i16,
            Packing::FlacInt { scale } => (v / f64::from(scale)).round().clamp(-32768.0, 32767.0) as i16,
            Packing::F32 => unreachable!("f32 samples are stored as f32"),
        }
    }

    /// The packing for `source`; FLAC by its bit depth (read from STREAMINFO).
    fn for_source(source: &SourceDesc) -> Packing {
        match source.format {
            InputFormat::U8 => Packing::U8,
            InputFormat::S8 => Packing::S8,
            InputFormat::S16Le => Packing::S16,
            InputFormat::U16Le => Packing::U16,
            InputFormat::F32Le => Packing::F32,
            InputFormat::Flac => {
                let mut prefix = [0u8; 26];
                let bits = std::fs::File::open(&source.path)
                    .and_then(|mut f| f.read_exact(&mut prefix))
                    .ok()
                    .and_then(|()| crate::flac::parse_stream_info(&prefix))
                    .map(|info| info.bits_per_sample);
                match bits {
                    Some(bits @ 1..=16) => Packing::FlacInt {
                        scale: 1.0 / ((1u64 << (bits - 1)) as f32),
                    },
                    _ => Packing::F32,
                }
            }
        }
    }
}

enum Block {
    I16(Vec<i16>),
    F32(Vec<f32>),
}

impl Block {
    fn len(&self) -> usize {
        match self {
            Block::I16(v) => v.len(),
            Block::F32(v) => v.len(),
        }
    }
}

struct State {
    /// Buffered samples, contiguous from `start`.
    blocks: VecDeque<Block>,
    start: u64,
    /// Samples in `blocks`.
    len: u64,
    packing: Packing,
    eof: bool,
    error: Option<String>,
    stop: bool,
    /// The first sample each live reader still needs (see upstream `Tape`).
    readers: Vec<Weak<AtomicU64>>,
    /// The first sample a session still to be opened will need.
    reserve: Option<u64>,
    /// Read at least up to here (the engine's buffer needs).
    horizon: u64,
    /// Highest sample a reader asked for.
    demand: u64,
    /// At most this many bytes of samples are buffered.
    budget_bytes: u64,
    /// The forerunner's reader is open and positioned (reads may start).
    ready: bool,
}

impl State {
    fn frontier(&self) -> u64 {
        self.start + self.len
    }

    /// The first sample still needed: the least of the live readers'
    /// progress and the reserve (`None` if there is neither).
    fn floor(&mut self) -> Option<u64> {
        self.readers.retain(|r| r.strong_count() != 0);
        self.readers
            .iter()
            .filter_map(Weak::upgrade)
            .map(|p| p.load(Ordering::Relaxed))
            .chain(self.reserve)
            .min()
    }

    /// Drop whole blocks before the floor.
    fn drop_prefix(&mut self) {
        let Some(floor) = self.floor() else {
            return;
        };
        while let Some(front) = self.blocks.front() {
            let n = front.len() as u64;
            if self.start + n > floor {
                break;
            }
            self.blocks.pop_front();
            self.start += n;
            self.len -= n;
        }
    }

    fn buffered_bytes(&self) -> u64 {
        self.len * self.packing.bytes_per_sample()
    }

    /// Copy `[from, from + dst.len())` (truncated at the frontier) into `dst`.
    fn copy_out(&self, from: u64, dst: &mut [f32]) -> usize {
        debug_assert!(from >= self.start);
        let mut offset = from - self.start;
        let mut written = 0;
        for block in &self.blocks {
            if written == dst.len() {
                break;
            }
            let n = block.len() as u64;
            if offset >= n {
                offset -= n;
                continue;
            }
            let lo = offset as usize;
            let take = (block.len() - lo).min(dst.len() - written);
            let out = &mut dst[written..written + take];
            match block {
                Block::F32(v) => out.copy_from_slice(&v[lo..lo + take]),
                Block::I16(v) => {
                    let packing = self.packing;
                    for (o, &c) in out.iter_mut().zip(&v[lo..lo + take]) {
                        *o = packing.widen(c);
                    }
                }
            }
            written += take;
            offset = 0;
        }
        written
    }
}

struct Shared {
    state: Mutex<State>,
    /// Signalled when samples arrive (or at EOF/stop).
    data_ready: Condvar,
    /// Signalled when the forerunner may read on (demand, horizon, reserve or
    /// reader progress moved; stop).
    more_work: Condvar,
    /// Raised with `State::stop`: the forerunner's read in progress stops at
    /// its next disk read (a stopped tap leaves the disk to the next one).
    stopped: Arc<AtomicBool>,
}

impl Shared {
    fn lock(&self) -> MutexGuard<'_, State> {
        self.state.lock().unwrap_or_else(|e| e.into_inner())
    }
}

/// A shared sequential reader of one capture from a start sample on. Cheap to
/// clone (all clones are the same tap). Dropping the last clone stops it, like
/// [`InputTap::stop`]: keep a clone as long as sessions read from it.
#[derive(Clone)]
pub struct InputTap {
    handle: Arc<Handle>,
}

struct Handle {
    shared: Arc<Shared>,
}

impl Shared {
    fn stop(&self) {
        let mut state = self.lock();
        state.stop = true;
        self.stopped.store(true, Ordering::Relaxed);
        self.more_work.notify_all();
        self.data_ready.notify_all();
    }
}

impl Drop for Handle {
    fn drop(&mut self) {
        self.shared.stop();
    }
}

impl InputTap {
    /// Start reading `source` for sessions started at sample `start` (from
    /// [`LEAD`] samples before it), in a new thread. At most
    /// `budget_bytes` of samples are buffered (at least a few blocks).
    pub fn new(source: &SourceDesc, start: u64, budget_bytes: u64) -> Self {
        let start = start.saturating_sub(LEAD);
        let shared = Arc::new(Shared {
            state: Mutex::new(State {
                blocks: VecDeque::new(),
                start,
                len: 0,
                packing: Packing::F32,
                eof: false,
                error: None,
                stop: false,
                readers: Vec::new(),
                reserve: Some(start),
                horizon: start,
                demand: 0,
                budget_bytes: budget_bytes.max(16 * BLOCK as u64),
                ready: false,
            }),
            data_ready: Condvar::new(),
            more_work: Condvar::new(),
            stopped: Arc::new(AtomicBool::new(false)),
        });
        let runner = Arc::clone(&shared);
        let source = source.clone();
        thread::Builder::new()
            .name("tdgui-input-tap".into())
            .spawn(move || forerun(&runner, &source, start))
            .expect("failed to spawn the input tap thread");
        Self { handle: Arc::new(Handle { shared }) }
    }

    fn shared(&self) -> &Arc<Shared> {
        &self.handle.shared
    }

    /// Read on (without a reader asking) up to sample `horizon`.
    pub fn set_horizon(&self, horizon: u64) {
        let mut state = self.shared().lock();
        if state.horizon != horizon {
            state.horizon = horizon;
            self.shared().more_work.notify_all();
        }
    }

    /// Keep the samples a session still to be opened at `reserve` will read
    /// (from [`LEAD`] before it; `None`: none is announced). Drops what that
    /// releases.
    pub fn set_reserve(&self, reserve: Option<u64>) {
        let mut state = self.shared().lock();
        state.reserve = reserve.map(|r| r.saturating_sub(LEAD));
        state.drop_prefix();
        self.shared().more_work.notify_all();
    }

    /// Stop reading now (between blocks); readers waiting for samples fail.
    pub fn stop(&self) {
        self.shared().stop();
    }

    /// `(start, frontier, ended, buffered bytes)`: the samples `[start,
    /// frontier)` are buffered; `ended` once the input ended or the tap stopped.
    pub fn info(&self) -> (u64, u64, bool, u64) {
        let state = self.shared().lock();
        (state.start, state.frontier(), state.eof || state.stop, state.buffered_bytes())
    }

    /// A reader of the tap starting at sample `from`. Fails if the samples
    /// from there are dropped already or the tap was stopped. `cancel`
    /// interrupts a read waiting for samples ([`TapInterrupted`]).
    pub fn reader(&self, from: u64, cancel: Option<Arc<AtomicBool>>) -> Result<TapReader> {
        let progress = Arc::new(AtomicU64::new(from));
        let mut state = self.shared().lock();
        if state.stop {
            bail!("the input tap was stopped");
        }
        if from < state.start {
            bail!("the input tap starts at sample {}, after {from}", state.start);
        }
        state.readers.push(Arc::downgrade(&progress));
        Ok(TapReader {
            shared: Arc::clone(self.shared()),
            pos: from,
            progress,
            cancel,
        })
    }
}

/// The forerunner: open the source, seek once, then read forward block by
/// block while the horizon or a reader asks for more and the budget allows.
/// Ends when the tap is stopped (its last handle dropped) or the input ends.
fn forerun(shared: &Shared, source: &SourceDesc, start: u64) {
    let debug = debug_tap();
    let started = std::time::Instant::now();
    let mut blocks = 0u64;
    let opened = (|| -> Result<(DecodeReader, Packing)> {
        let packing = Packing::for_source(source);
        let mut reader = source.open_reader_cancellable(Some(Arc::clone(&shared.stopped)))?;
        if start > 0 {
            reader.seek_samples(start)?;
        }
        Ok((reader, packing))
    })();
    let (mut reader, packing) = {
        let mut state = shared.lock();
        match opened {
            Ok((reader, packing)) => {
                state.packing = packing;
                state.ready = true;
                if debug {
                    eprintln!("tap {start}: open + seek {:?}", started.elapsed());
                }
                (reader, packing)
            }
            Err(error) => {
                state.error = Some(format!("{error:#}"));
                state.eof = true;
                shared.data_ready.notify_all();
                return;
            }
        }
    };
    let mut scratch = vec![0.0f32; BLOCK];
    loop {
        {
            let mut state = shared.lock();
            loop {
                if state.stop || state.eof {
                    if debug {
                        eprintln!(
                            "tap {start}: ends after {blocks} blocks in {:?} ({})",
                            started.elapsed(),
                            if state.stop { "stopped" } else { "end of input" }
                        );
                    }
                    return;
                }
                state.drop_prefix();
                let frontier = state.frontier();
                let floor = state.floor().unwrap_or(state.start).max(state.start);
                let cap = floor + state.budget_bytes / packing.bytes_per_sample();
                let target = state.horizon.max(state.demand.saturating_add(BLOCK as u64));
                if frontier < target && frontier < cap {
                    break;
                }
                state = shared.more_work.wait(state).unwrap_or_else(|e| e.into_inner());
            }
        }
        // Read and pack the next block with no lock held.
        let block = read_block(&mut reader, &mut scratch).map(|n| {
            if packing == Packing::F32 {
                Block::F32(scratch[..n].to_vec())
            } else {
                Block::I16(scratch[..n].iter().map(|&v| packing.narrow(v)).collect())
            }
        });
        let mut state = shared.lock();
        match block {
            Ok(block) => {
                let n = block.len();
                if n > 0 {
                    state.len += n as u64;
                    state.blocks.push_back(block);
                }
                blocks += 1;
                if debug && blocks == 1 {
                    eprintln!("tap {start}: first block at {:?}", started.elapsed());
                }
                if n < BLOCK {
                    state.eof = true;
                }
            }
            Err(error) => {
                state.error = Some(format!("{error:#}"));
                state.eof = true;
            }
        }
        shared.data_ready.notify_all();
    }
}

fn debug_tap() -> bool {
    static DEBUG: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *DEBUG.get_or_init(|| std::env::var_os("TDGUI_DEBUG_TAP").is_some())
}

fn read_block(reader: &mut DecodeReader, buf: &mut [f32]) -> Result<usize> {
    reader.read(buf)
}

/// A session's view of the tap: a [`SampleSource`] reading forward from the
/// shared buffer.
pub struct TapReader {
    shared: Arc<Shared>,
    pos: u64,
    /// The first sample this reader still needs (the tap keeps it).
    progress: Arc<AtomicU64>,
    cancel: Option<Arc<AtomicBool>>,
}

impl SampleSource for TapReader {
    fn read(&mut self, out: &mut [f32]) -> Result<usize> {
        let from = self.pos;
        let target = from + out.len() as u64;
        let mut state = self.shared.lock();
        loop {
            if state.stop {
                bail!("the input tap was stopped");
            }
            if self.cancel.as_ref().is_some_and(|c| c.load(Ordering::Relaxed)) {
                return Err(anyhow!(TapInterrupted));
            }
            if from < state.start {
                bail!("input sample {from} was dropped from the tap (starts at {})", state.start);
            }
            let have = state.ready && state.frontier() >= target;
            if have || state.eof {
                if let (false, Some(message)) = (have, &state.error) {
                    bail!("{message}");
                }
                let got = state.copy_out(from, out);
                self.pos = from + got as u64;
                self.progress.store(self.pos, Ordering::Relaxed);
                // The floor may have moved: the forerunner may read on.
                self.shared.more_work.notify_all();
                return Ok(got);
            }
            if target > state.demand {
                state.demand = target;
                self.shared.more_work.notify_all();
            }
            state = self
                .shared
                .data_ready
                .wait_timeout(state, CANCEL_POLL)
                .unwrap_or_else(|e| e.into_inner())
                .0;
        }
    }

    fn is_seekable(&self) -> bool {
        true
    }

    fn seek_samples(&mut self, sample: u64) -> Result<()> {
        let state = self.shared.lock();
        if sample < state.start {
            bail!("input sample {sample} was dropped from the tap (starts at {})", state.start);
        }
        self.pos = sample;
        self.progress.store(sample, Ordering::Relaxed);
        self.shared.more_work.notify_all();
        Ok(())
    }
}

/// Whether `error` is a [`TapInterrupted`] (possibly wrapped in context).
pub fn is_interrupted(error: &anyhow::Error) -> bool {
    error.chain().any(|e| e.is::<TapInterrupted>())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn packing_round_trips_every_code() {
        let mut packings = vec![Packing::U8, Packing::S8, Packing::S16, Packing::U16];
        for bits in 1..=16u32 {
            packings.push(Packing::FlacInt { scale: 1.0 / ((1u64 << (bits - 1)) as f32) });
        }
        for p in packings {
            let codes: Vec<i16> = match p {
                Packing::U8 => (0..=255).collect(),
                Packing::S8 => (-128..=127).collect(),
                Packing::FlacInt { scale } => {
                    let half = (1.0 / scale) as i32;
                    (-half..half).map(|c| c as i16).collect()
                }
                _ => (i16::MIN..=i16::MAX).collect(),
            };
            for c in codes {
                let v = p.widen(c);
                assert_eq!(p.narrow(v), c, "{p:?} code {c}");
            }
        }
    }

    fn read_all(r: &mut dyn SampleSource, chunk: usize) -> Vec<f32> {
        let mut all = Vec::new();
        let mut buf = vec![0f32; chunk];
        loop {
            let n = r.read(&mut buf).unwrap();
            all.extend_from_slice(&buf[..n]);
            if n < chunk {
                return all;
            }
        }
    }

    /// Readers on a tap get exactly what readers of their own get, with a
    /// budget far below the span between them (the tap waits for the slowest).
    #[test]
    fn readers_match_own_readers() {
        let dir = crate::tests::scratch_dir("tap-readers");
        let path = dir.join("noise.s16");
        let n = 12 * BLOCK + 12345;
        crate::tests::write_s16(&path, &crate::tests::noise_s16(n, 16, 7));
        let source = SourceDesc::open(&path, InputFormat::S16Le, 40e6).unwrap();
        let mut own = source.open_reader().unwrap();
        let expected = {
            let mut v = vec![0f32; n];
            assert_eq!(own.read(&mut v).unwrap(), n);
            v
        };
        let start = 1000u64;
        let tap = InputTap::new(&source, start, 0); // the minimum budget: 16 blocks of codes
        tap.set_horizon(start + 2 * BLOCK as u64);
        let froms = [start, start + 3 * BLOCK as u64 + 17, start + 77];
        let readers: Vec<TapReader> = froms.iter().map(|&f| tap.reader(f, None).unwrap()).collect();
        tap.set_reserve(None);
        let handles: Vec<_> = readers
            .into_iter()
            .zip(froms)
            .map(|(mut r, from)| std::thread::spawn(move || (from, read_all(&mut r, 300_001))))
            .collect();
        for h in handles {
            let (from, got) = h.join().unwrap();
            assert!(got == expected[from as usize..], "reader from {from} differs");
        }
        // Everything was read: the tap ended; a reader before its start is refused.
        assert!(tap.info().2);
        assert!(tap.reader(0, None).is_err());
        let _ = std::fs::remove_dir_all(dir);
    }

    /// A reader waiting for samples is interrupted by its cancel flag; a
    /// stopped tap fails its readers.
    #[test]
    fn cancel_and_stop() {
        let dir = crate::tests::scratch_dir("tap-cancel");
        let path = dir.join("noise.u8");
        std::fs::write(&path, vec![7u8; 3 * BLOCK]).unwrap();
        let source = SourceDesc::open(&path, InputFormat::U8, 20e6).unwrap();
        let tap = InputTap::new(&source, 0, 0);
        let cancel = Arc::new(AtomicBool::new(false));
        let mut held = tap.reader(0, None).unwrap(); // holds the floor at 0
        let mut far = tap.reader(0, Some(Arc::clone(&cancel))).unwrap();
        far.seek_samples(2 * BLOCK as u64).unwrap();
        let mut one = [0f32; 1];
        assert_eq!(held.read(&mut one).unwrap(), 1);
        assert_eq!(one[0], Packing::U8.widen(7));
        cancel.store(true, Ordering::Relaxed);
        let mut buf = vec![0f32; BLOCK];
        // Nothing past the horizon is read without demand; the demand is
        // served, but the cancel wins first or the read succeeds: either way
        // no hang.
        match far.read(&mut buf) {
            Err(e) => assert!(is_interrupted(&e), "{e:#}"),
            Ok(n) => assert_eq!(n, BLOCK),
        }
        tap.stop();
        assert!(held.read(&mut buf).is_err());
        let _ = std::fs::remove_dir_all(dir);
    }

    /// FLAC up to 16 bits is kept as codes and reads back bit-identical.
    #[test]
    fn flac_through_the_tap() {
        use crate::flacmeta::synth::flac_bytes;
        let dir = crate::tests::scratch_dir("tap-flac");
        let n = 3 * BLOCK + 999;
        let samples: Vec<i32> = crate::tests::noise_s16(n, 12, 5).iter().map(|&s| i32::from(s) >> 4).collect();
        let path = dir.join("x_12-bit_20msps.flac");
        let tags = [
            format!("RF_TOTAL_SAMPLES={n}"),
            "RF_SAMPLE_RATE=20000000".to_string(),
            "RF_SAMPLE_RATE_KHZ=20000".to_string(),
        ];
        let tags: Vec<&str> = tags.iter().map(String::as_str).collect();
        std::fs::write(&path, flac_bytes(20_000, 12, &samples, 4096, crate::flacmeta::misrc_header_total(n as u64), &tags)).unwrap();
        let source = SourceDesc::open(&path, InputFormat::Flac, 20e6).unwrap();
        let mut own = source.open_reader().unwrap();
        own.seek_samples(5000).unwrap();
        let mut expected = vec![0f32; n - 5000];
        assert_eq!(own.read(&mut expected).unwrap(), n - 5000);
        let tap = InputTap::new(&source, 5000, 1 << 30);
        let mut r = tap.reader(5000, None).unwrap();
        tap.set_reserve(None);
        let got = read_all(&mut r, 100_000);
        assert!(got == expected, "FLAC via the tap differs");
        // 16-bit codes, not f32.
        assert!(matches!(tap.shared().lock().packing, Packing::FlacInt { .. }));
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn probe_seek_cost() {
        let Ok(path) = std::env::var("TDGUI_TAP_PROBE") else { return };
        let pct: Vec<u64> = std::env::var("TDGUI_TAP_PCT").unwrap().split(',').map(|s| s.parse().unwrap()).collect();
        let source = SourceDesc::open(std::path::Path::new(&path), InputFormat::Flac, 40e6).unwrap();
        for p in pct {
            let t = std::time::Instant::now();
            let mut r = source.open_reader().unwrap();
            let t_open = t.elapsed();
            r.seek_samples(source.len_samples / 1000 * p).unwrap();
            let t_seek = t.elapsed();
            let mut buf = vec![0f32; BLOCK];
            r.read(&mut buf).unwrap();
            let t_read = t.elapsed();
            for _ in 0..20 { r.read(&mut buf).unwrap(); }
            let t_more = t.elapsed();
            eprintln!("{p}/1000: open {:?} seek {:?} first block {:?} +20 blocks {:?}", t_open, t_seek - t_open, t_read - t_seek, t_more - t_read);
        }
    }

    #[test]
    fn packing_matches_the_readers() {
        use crate::reader::{open_source, SampleFormat};
        let dir = crate::tests::scratch_dir("tap-packing");
        let bytes: Vec<u8> = (0..=255u8).cycle().take(4096).collect();
        let path = dir.join("x.raw");
        std::fs::write(&path, &bytes).unwrap();
        for (fmt, p, width) in [
            (SampleFormat::U8, Packing::U8, 1),
            (SampleFormat::S8, Packing::S8, 1),
            (SampleFormat::S16LE, Packing::S16, 2),
            (SampleFormat::U16LE, Packing::U16, 2),
        ] {
            let mut r = open_source(std::fs::File::open(&path).unwrap(), fmt).unwrap();
            let mut out = vec![0f32; bytes.len() / width];
            assert_eq!(r.read(&mut out).unwrap(), out.len());
            for v in out {
                assert_eq!(p.widen(p.narrow(v)).to_bits(), v.to_bits(), "{p:?}");
            }
        }
    }
}
