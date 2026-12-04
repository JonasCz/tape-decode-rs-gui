//! Random access over a HiFi RF capture (plan §4.9).
//!
//! Upstream hifi-decode is a streaming decoder: 0.5 s blocks read in order,
//! front end per block (stateless apart from the block overlap), then a
//! stateful post-processor (DC blocker, de-emphasis, expander). This module
//! (new code, no upstream counterpart) makes that seekable:
//!
//! - **Block grid.** Block `b` owns output frames `[b·B, (b+1)·B)` with
//!   `B = audio_rate / 2` (upstream's `BLOCKS_PER_SECOND = 2`), on a grid
//!   anchored at RF sample 0. Output frame `n` is RF time `n / audio_rate`.
//! - **Front end** (`frontend.rs`): one block from the RF around it
//!   (with margins), independent of every other block. Cached.
//! - **Post-processing** (`post.rs`) of block `b` always starts from a fresh
//!   state at block `b - WARMUP_BLOCKS` and runs up to `b`; block 0 is first
//!   processed once more to prime the state, as upstream does. A block's
//!   output therefore depends only on its index, never on the read history:
//!   preview and export produce identical samples. Cached.
//! - **Concurrency.** Any number of threads may read; a block is decoded by
//!   one thread while others wait for it. Missing front-end blocks of one
//!   request are decoded in parallel. A background worker serves prefetch
//!   requests and reads ahead of the last read.

use std::collections::{HashMap, HashSet, VecDeque};
use std::sync::{Arc, Condvar, Mutex, Weak};
use std::thread;

use anyhow::Result;

use crate::frontend::{FrontBlock, FrontEnd};
use crate::params::{HifiOptions, Resolved};
use crate::post::PostChain;

/// Blocks of post-processing run before the requested one (0.5 s each).
pub const WARMUP_BLOCKS: i64 = 1;
/// Blocks read ahead of the last read (background).
const READ_AHEAD_BLOCKS: i64 = 3;
const MAX_FRONT_BLOCKS: usize = 64;
const MAX_POST_BLOCKS: usize = 64;
/// Frames per overview bucket (min/max per channel, kept for every block).
pub const OVERVIEW_FRAMES: i64 = 256;

/// RF samples on demand. `start` may be negative and the range may run past
/// the end of the capture: those samples read as 0.
pub trait RfReader: Send {
    fn read_at(&mut self, start: i64, out: &mut [f32]) -> Result<()>;
}

/// Opens independent readers (one per decoding thread).
pub trait RfOpener: Send + Sync {
    fn open(&self) -> Result<Box<dyn RfReader>>;
    /// RF samples in the capture (0 if unknown).
    fn len_samples(&self) -> u64;
    fn rf_rate(&self) -> f64;
}

struct Lru<V> {
    map: HashMap<i64, V>,
    order: VecDeque<i64>,
    cap: usize,
}

impl<V: Clone> Lru<V> {
    fn new(cap: usize) -> Self {
        Self { map: HashMap::new(), order: VecDeque::new(), cap }
    }
    fn get(&mut self, k: i64) -> Option<V> {
        let v = self.map.get(&k)?.clone();
        if let Some(pos) = self.order.iter().position(|x| *x == k) {
            self.order.remove(pos);
        }
        self.order.push_back(k);
        Some(v)
    }
    fn contains(&self, k: i64) -> bool {
        self.map.contains_key(&k)
    }
    fn insert(&mut self, k: i64, v: V) {
        if self.map.insert(k, v).is_none() {
            self.order.push_back(k);
        }
        while self.order.len() > self.cap {
            if let Some(old) = self.order.pop_front() {
                self.map.remove(&old);
            }
        }
    }
}

struct State {
    front: Lru<Arc<FrontBlock>>,
    front_busy: HashSet<i64>,
    post: Lru<Arc<Vec<f32>>>,
    post_busy: HashSet<i64>,
    readers: Vec<Box<dyn RfReader>>,
    prefetch: VecDeque<i64>,
    /// Low priority (overview): served only when `prefetch` is empty.
    background: VecDeque<i64>,
    background_set: HashSet<i64>,
    shutdown: bool,
    last_error: Option<String>,
    /// Per decoded block: [min L, max L, min R, max R] per OVERVIEW_FRAMES
    /// bucket. Never evicted (≈ 11 MB per hour at 48 kHz).
    overview: HashMap<i64, Arc<Vec<[f32; 4]>>>,
    /// Carrier bias of the most recently decoded block (Hz).
    bias_hz: [f64; 2],
}

struct Shared {
    opener: Box<dyn RfOpener>,
    resolved: Resolved,
    options: HifiOptions,
    front_end: FrontEnd,
    block_frames: i64,
    total_frames: i64,
    num_blocks: i64,
    threads: usize,
    state: Mutex<State>,
    cond: Condvar,
    work: Condvar,
}

/// A decoded HiFi track: interleaved stereo `f32` at `audio_rate`.
pub struct HifiStream {
    shared: Arc<Shared>,
    worker: Option<thread::JoinHandle<()>>,
}

impl HifiStream {
    pub fn open(opener: Box<dyn RfOpener>, options: &HifiOptions) -> Result<Self> {
        let resolved = options.resolve()?;
        let rf_rate = opener.rf_rate();
        let front_end = FrontEnd::new(&resolved, rf_rate)?;
        let block_frames = i64::from(resolved.audio_rate / 2);
        let total_frames =
            (opener.len_samples() as f64 * f64::from(resolved.audio_rate) / rf_rate).floor() as i64;
        let num_blocks = (total_frames + block_frames - 1) / block_frames;
        let threads = thread::available_parallelism().map_or(2, |n| n.get()).clamp(1, 8);
        let shared = Arc::new(Shared {
            opener,
            resolved,
            options: options.clone(),
            front_end,
            block_frames,
            total_frames,
            num_blocks,
            threads,
            state: Mutex::new(State {
                front: Lru::new(MAX_FRONT_BLOCKS),
                front_busy: HashSet::new(),
                post: Lru::new(MAX_POST_BLOCKS),
                post_busy: HashSet::new(),
                readers: Vec::new(),
                prefetch: VecDeque::new(),
                background: VecDeque::new(),
                background_set: HashSet::new(),
                shutdown: false,
                last_error: None,
                bias_hz: [0.0; 2],
                overview: HashMap::new(),
            }),
            cond: Condvar::new(),
            work: Condvar::new(),
        });
        // Fail early on unreadable input.
        let reader = shared.opener.open()?;
        shared.state.lock().unwrap().readers.push(reader);
        let weak = Arc::downgrade(&shared);
        let worker = thread::Builder::new()
            .name("hifi-prefetch".into())
            .spawn(move || prefetch_worker(weak))?;
        Ok(Self { shared, worker: Some(worker) })
    }

    pub fn sample_rate(&self) -> f64 {
        f64::from(self.shared.resolved.audio_rate)
    }
    pub fn channels(&self) -> usize {
        2
    }
    pub fn frames(&self) -> i64 {
        self.shared.total_frames
    }
    pub fn block_frames(&self) -> i64 {
        self.shared.block_frames
    }
    pub fn options(&self) -> &HifiOptions {
        &self.shared.options
    }
    pub fn resolved(&self) -> &Resolved {
        &self.shared.resolved
    }
    pub fn front_end(&self) -> &FrontEnd {
        &self.shared.front_end
    }
    /// Carrier bias (offset of the mean carrier frequency from the nominal
    /// one, Hz) of the most recently decoded block, per channel; upstream
    /// logs it as "Bias L/R".
    pub fn bias_hz(&self) -> [f64; 2] {
        self.shared.state.lock().unwrap().bias_hz
    }

    pub fn last_error(&self) -> Option<String> {
        self.shared.state.lock().unwrap().last_error.clone()
    }

    /// Read `out.len() / 2` interleaved stereo frames starting at `frame`,
    /// decoding as needed (blocking). Frames outside the capture are silence.
    pub fn read(&self, frame: i64, out: &mut [f32]) {
        let (first, last) = self.blocks_for(frame, out.len() / 2);
        out.fill(0.0);
        if first <= last {
            for b in first..=last {
                let data = self.shared.post_block(b);
                self.copy_block(b, &data, frame, out);
            }
            self.read_ahead(last);
        }
    }

    /// Like [`read`](Self::read), but never decodes: returns false (and
    /// silence) unless every needed block is cached, and schedules the
    /// missing ones in the background.
    pub fn try_read(&self, frame: i64, out: &mut [f32]) -> bool {
        let (first, last) = self.blocks_for(frame, out.len() / 2);
        out.fill(0.0);
        if first > last {
            return true;
        }
        let blocks: Option<Vec<_>> = {
            let mut st = self.shared.state.lock().unwrap();
            (first..=last).map(|b| st.post.get(b)).collect()
        };
        match blocks {
            Some(blocks) => {
                for (b, data) in (first..=last).zip(blocks) {
                    self.copy_block(b, &data, frame, out);
                }
                self.read_ahead(last);
                true
            }
            None => {
                self.schedule(first..=last.min(first + READ_AHEAD_BLOCKS + 1), true);
                false
            }
        }
    }

    /// True when `count` frames at `frame` can be read without decoding.
    pub fn is_ready(&self, frame: i64, count: usize) -> bool {
        let (first, last) = self.blocks_for(frame, count);
        let st = self.shared.state.lock().unwrap();
        (first..=last).all(|b| st.post.contains(b))
    }

    /// Min/max overview for drawing a zoomed-out waveform, never decoding:
    /// splits `[frame, frame + count)` into `bins` equal bins and writes
    /// `[min L, max L, min R, max R]` per bin from the overview of decoded
    /// blocks (resolution OVERVIEW_FRAMES). Bins outside the capture are 0;
    /// bins whose blocks were never decoded are NaN and those blocks are
    /// scheduled in the background. Returns true when no bin is NaN. The
    /// overview outlives the audio caches, so this converges for any span.
    pub fn peaks(&self, frame: i64, count: i64, bins: usize, out: &mut [[f32; 4]]) -> bool {
        let s = &self.shared;
        let bins = bins.min(out.len());
        let mut missing: Vec<i64> = Vec::new();
        {
            let st = s.state.lock().unwrap();
            for (i, o) in out[..bins].iter_mut().enumerate() {
                let a = frame + (count as i128 * i as i128 / bins as i128) as i64;
                let b = (frame + (count as i128 * (i as i128 + 1) / bins as i128) as i64).max(a + 1);
                let (a, b) = (a.max(0), b.min(s.total_frames));
                *o = [0.0; 4];
                if a >= b {
                    continue;
                }
                let mut acc = [f32::INFINITY, f32::NEG_INFINITY, f32::INFINITY, f32::NEG_INFINITY];
                let mut nan = false;
                let mut f = a;
                while f < b {
                    let blk = f.div_euclid(s.block_frames);
                    let blk_end = ((blk + 1) * s.block_frames).min(b);
                    match st.overview.get(&blk) {
                        Some(ov) => {
                            let k0 = ((f - blk * s.block_frames) / OVERVIEW_FRAMES) as usize;
                            let k1 = ((blk_end - 1 - blk * s.block_frames) / OVERVIEW_FRAMES) as usize;
                            for v in &ov[k0..=k1.min(ov.len() - 1)] {
                                acc = [acc[0].min(v[0]), acc[1].max(v[1]), acc[2].min(v[2]), acc[3].max(v[3])];
                            }
                        }
                        None => {
                            nan = true;
                            if missing.last() != Some(&blk) {
                                missing.push(blk);
                            }
                        }
                    }
                    f = blk_end;
                }
                *o = if nan { [f32::NAN; 4] } else { acc };
            }
        }
        if missing.is_empty() {
            return true;
        }
        missing.dedup();
        let mut st = s.state.lock().unwrap();
        for b in missing {
            if !st.post_busy.contains(&b) && st.background_set.insert(b) {
                st.background.push_back(b);
            }
        }
        drop(st);
        s.work.notify_all();
        false
    }

    /// Decode `count` frames at `frame` in the background (most recent
    /// request first).
    pub fn prefetch(&self, frame: i64, count: usize) {
        let (first, last) = self.blocks_for(frame, count);
        if first <= last {
            self.schedule(first..=last, true);
        }
    }

    fn blocks_for(&self, frame: i64, count: usize) -> (i64, i64) {
        let end = frame.saturating_add(count as i64);
        let s = &self.shared;
        let first = frame.max(0).div_euclid(s.block_frames);
        let last = (end.min(s.total_frames) - 1).div_euclid(s.block_frames);
        (first, last.min(s.num_blocks - 1))
    }

    fn copy_block(&self, b: i64, data: &[f32], frame: i64, out: &mut [f32]) {
        let bf = self.shared.block_frames;
        let block_start = b * bf;
        let n = (out.len() / 2) as i64;
        let lo = block_start.max(frame);
        let hi = (block_start + bf).min(frame + n).min(self.shared.total_frames);
        if lo >= hi {
            return;
        }
        let src = ((lo - block_start) * 2) as usize..((hi - block_start) * 2) as usize;
        let dst = ((lo - frame) * 2) as usize;
        out[dst..dst + src.len()].copy_from_slice(&data[src]);
    }

    fn read_ahead(&self, last: i64) {
        let s = &self.shared;
        let to = (last + READ_AHEAD_BLOCKS).min(s.num_blocks - 1);
        if last + 1 <= to {
            self.schedule(last + 1..=to, false);
        }
    }

    fn schedule(&self, blocks: std::ops::RangeInclusive<i64>, urgent: bool) {
        let mut st = self.shared.state.lock().unwrap();
        let mut added = false;
        let list: Vec<i64> = blocks.collect();
        // urgent requests go to the front, in order
        let iter: Box<dyn Iterator<Item = &i64>> =
            if urgent { Box::new(list.iter().rev()) } else { Box::new(list.iter()) };
        for &b in iter {
            if st.post.contains(b) || st.post_busy.contains(&b) {
                continue;
            }
            if let Some(pos) = st.prefetch.iter().position(|x| *x == b) {
                if !urgent {
                    continue;
                }
                st.prefetch.remove(pos);
            }
            if urgent {
                st.prefetch.push_front(b);
            } else {
                st.prefetch.push_back(b);
            }
            added = true;
        }
        // Bound the queue (overview requests can be long).
        st.prefetch.truncate(4096);
        if added {
            self.shared.work.notify_all();
        }
    }
}

impl Drop for HifiStream {
    fn drop(&mut self) {
        {
            let mut st = self.shared.state.lock().unwrap();
            st.shutdown = true;
            st.prefetch.clear();
            st.background.clear();
            st.background_set.clear();
        }
        self.shared.work.notify_all();
        if let Some(w) = self.worker.take() {
            let _ = w.join();
        }
    }
}

fn prefetch_worker(weak: Weak<Shared>) {
    loop {
        let Some(shared) = weak.upgrade() else { return };
        let next = {
            let mut st = shared.state.lock().unwrap();
            loop {
                if st.shutdown {
                    return;
                }
                if let Some(b) = st.prefetch.pop_front() {
                    break b;
                }
                if let Some(b) = st.background.pop_front() {
                    st.background_set.remove(&b);
                    if st.overview.contains_key(&b) {
                        continue;
                    }
                    break b;
                }
                st = shared.work.wait(st).unwrap();
            }
        };
        shared.post_block(next);
    }
}

impl Shared {
    fn take_reader(&self) -> Result<Box<dyn RfReader>> {
        if let Some(r) = self.state.lock().unwrap().readers.pop() {
            return Ok(r);
        }
        self.opener.open()
    }

    fn give_reader(&self, r: Box<dyn RfReader>) {
        let mut st = self.state.lock().unwrap();
        if st.readers.len() < self.threads {
            st.readers.push(r);
        }
    }

    fn decode_front(&self, b: i64) -> FrontBlock {
        let result = (|| -> Result<FrontBlock> {
            let mut reader = self.take_reader()?;
            let (start, len) = self.front_end.rf_range(b, self.block_frames);
            let mut rf = vec![0.0f32; len];
            let r = reader.read_at(start, &mut rf);
            self.give_reader(reader);
            r?;
            let fb = self.front_end.decode(b, self.block_frames, &rf);
            let dev = [self.resolved.afe.left_deviation, self.resolved.afe.right_deviation];
            self.state.lock().unwrap().bias_hz = [0, 1].map(|i| f64::from(fb.dc[i]) * dev[i]);
            Ok(fb)
        })();
        result.unwrap_or_else(|e| {
            self.state.lock().unwrap().last_error = Some(format!("{e:#}"));
            FrontBlock::silent(self.block_frames as usize)
        })
    }

    /// Front-end blocks `blocks` (all in range), decoding missing ones in
    /// parallel and waiting for ones other threads are decoding.
    fn front_blocks(&self, blocks: &[i64]) -> Vec<Arc<FrontBlock>> {
        let mut mine = Vec::new();
        {
            let mut st = self.state.lock().unwrap();
            for &b in blocks {
                if !st.front.contains(b) && !st.front_busy.contains(&b) {
                    st.front_busy.insert(b);
                    mine.push(b);
                }
            }
        }
        if !mine.is_empty() {
            let decoded: Vec<(i64, FrontBlock)> = if mine.len() == 1 {
                vec![(mine[0], self.decode_front(mine[0]))]
            } else {
                thread::scope(|s| {
                    let handles: Vec<_> = mine
                        .iter()
                        .map(|&b| s.spawn(move || (b, self.decode_front(b))))
                        .collect();
                    handles.into_iter().map(|h| h.join().unwrap()).collect()
                })
            };
            let mut st = self.state.lock().unwrap();
            for (b, fb) in decoded {
                st.front.insert(b, Arc::new(fb));
                st.front_busy.remove(&b);
            }
            self.cond.notify_all();
        }
        let mut st = self.state.lock().unwrap();
        loop {
            let got: Option<Vec<_>> = blocks.iter().map(|&b| st.front.get(b)).collect();
            if let Some(got) = got {
                return got;
            }
            // A block evicted before we could take it (cache churn) is
            // decoded again by this thread.
            if let Some(&b) = blocks
                .iter()
                .find(|&&b| !st.front.contains(b) && !st.front_busy.contains(&b))
            {
                st.front_busy.insert(b);
                drop(st);
                let fb = self.decode_front(b);
                st = self.state.lock().unwrap();
                st.front.insert(b, Arc::new(fb));
                st.front_busy.remove(&b);
                self.cond.notify_all();
                continue;
            }
            st = self.cond.wait(st).unwrap();
        }
    }

    fn post_block(&self, b: i64) -> Arc<Vec<f32>> {
        {
            let mut st = self.state.lock().unwrap();
            loop {
                if let Some(v) = st.post.get(b) {
                    return v;
                }
                if !st.post_busy.contains(&b) {
                    st.post_busy.insert(b);
                    break;
                }
                st = self.cond.wait(st).unwrap();
            }
        }
        let start = (b - WARMUP_BLOCKS).max(0);
        let mut needed: Vec<i64> = (start..=b).collect();
        if start == 0 && b != 0 {
            needed.insert(0, 0);
            needed.dedup();
        }
        let fronts = self.front_blocks(&needed);
        let by_index: HashMap<i64, &Arc<FrontBlock>> = needed.iter().copied().zip(fronts.iter()).collect();
        let mut chain = PostChain::new(&self.resolved);
        if start == 0 {
            // upstream primes the post-processing state with block 0
            chain.process(by_index[&0]);
        }
        let mut out = Vec::new();
        for i in start..=b {
            out = chain.process(by_index[&i]);
        }
        let overview: Vec<[f32; 4]> = out
            .chunks(2 * OVERVIEW_FRAMES as usize)
            .map(|c| {
                let mut m = [f32::INFINITY, f32::NEG_INFINITY, f32::INFINITY, f32::NEG_INFINITY];
                for f in c.chunks_exact(2) {
                    m = [m[0].min(f[0]), m[1].max(f[0]), m[2].min(f[1]), m[3].max(f[1])];
                }
                m
            })
            .collect();
        let out = Arc::new(out);
        let mut st = self.state.lock().unwrap();
        st.overview.insert(b, Arc::new(overview));
        st.post.insert(b, out.clone());
        st.post_busy.remove(&b);
        self.cond.notify_all();
        out
    }
}
