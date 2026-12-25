//! FLAC input. symphonia reads the container and splits it into frames;
//! [`frame`] decodes them to `f32` samples behind the same [`SampleSource`]
//! interface as the raw formats, handing each job's buffer on as a chunk. Signed integer FLAC samples are normalized
//! to ~[-1, 1], so a 16-bit FLAC reads identically to the equivalent raw
//! `s16` capture. Seeks use symphonia's binary search.
//!
//! FLAC frames decode independently, so the packets are read in order and
//! decoded in batches by a few threads, ahead of the reads that take their
//! samples.

use std::collections::VecDeque;
use std::sync::mpsc::{sync_channel, Receiver, SyncSender};
use std::thread;

use anyhow::{bail, Context as _, Result};
use symphonia_bundle_flac::FlacReader;
use symphonia_core::codecs::CodecParameters;
use symphonia_core::errors::{Error, SeekErrorKind};
use symphonia_core::formats::{FormatOptions, FormatReader, SeekMode, SeekTo};
use symphonia_core::packet::Packet;
use symphonia_core::io::{MediaSource, MediaSourceStream};
use symphonia_core::units::Timestamp;

use crate::readahead::ReadAhead;
use crate::reader::{SampleSource, SpareBuffers};

mod frame;

use frame::FrameDecoder;

/// Decode `source` as a FLAC sample source.
pub fn open(source: ReadAhead) -> Result<Box<dyn SampleSource>> {
    Ok(Box::new(FlacSource::new(source, decode_threads())?))
}

/// Spectrum analysis seeks for each short read. Queue just one job at a
/// time so the next seek does not discard a playback buffer of decoded FLAC.
pub fn open_analysis(source: ReadAhead) -> Result<Box<dyn SampleSource>> {
    Ok(Box::new(FlacSource::new(source, 1)?))
}

/// Packets decoded as one job: enough that handing a job to a thread costs
/// little against decoding it.
const PACKETS_PER_JOB: usize = 64;
/// Jobs handed to each decode thread ahead of the reads.
const JOBS_IN_FLIGHT_PER_THREAD: usize = 2;

/// Threads decoding packets: a few on any machine, more where there are
/// cores to decode the input as fast as many threads consume it.
fn decode_threads() -> usize {
    thread::available_parallelism().map_or(3, |cores| (cores.get() / 3).clamp(2, 8))
}

/// Consecutive packets to decode, and where their samples go.
type DecodeJob = (Vec<Packet>, SyncSender<Decoded>);
/// The samples of a job's packets up to the first that failed to decode, and
/// that failure.
type Decoded = (Vec<f32>, Result<()>);

/// A decode thread's loop: decode each packet to normalized `f32` samples,
/// until the source drops its job sender.
fn decode_packets(decoder: FrameDecoder, jobs: Receiver<DecodeJob>, spares: &SpareBuffers) {
    for (packets, result) in jobs {
        let len = packets.iter().map(|packet| packet.dur.get() as usize).sum();
        let mut samples = spares.take(len);
        let mut decoded_len = 0;
        let mut decoded = Ok(());
        for packet in &packets {
            let end = decoded_len + packet.dur.get() as usize;
            decoded = decoder.decode(&packet.data, &mut samples[decoded_len..end]);
            if decoded.is_err() {
                break;
            }
            decoded_len = end;
        }
        samples.truncate(decoded_len);
        // A source that seeked away no longer wants the samples.
        let _ = result.send((samples, decoded.context("FLAC decode error")));
    }
}

struct FlacSource {
    reader: FlacReader<'static>,
    track_id: u32,
    spares: SpareBuffers,
    /// Job queues of the decode threads, taken in turn.
    decoders: Vec<SyncSender<DecodeJob>>,
    next_decoder: usize,
    /// The samples of the jobs being decoded, in stream order.
    in_flight: VecDeque<Receiver<Decoded>>,
    /// The decode failure to report once the samples before it are read.
    failure: Option<anyhow::Error>,
    /// Set once the reader has no more packets.
    packets_ended: bool,
    /// Decoded samples of the current job not yet returned.
    pending: Vec<f32>,
    pending_pos: usize,
    /// Absolute index of the next sample `read` will return.
    position: u64,
    eof: bool,
}

impl FlacSource {
    fn new(source: ReadAhead, threads: usize) -> Result<Self> {
        let source = StreamInfoTotalHidden::wrap(Box::new(source))?;
        let mss = MediaSourceStream::new(source, Default::default());
        let reader =
            FlacReader::try_new(mss, FormatOptions::default()).context("failed to read FLAC")?;

        let (track_id, params) = {
            let track = reader.tracks().first().context("FLAC has no tracks")?;
            let params = track
                .codec_params
                .as_ref()
                .and_then(CodecParameters::audio)
                .context("FLAC track is not audio")?
                .clone();
            (track.id, params)
        };

        let bits = params
            .bits_per_sample
            .context("FLAC stream info missing bits per sample")?;
        if !(1..=32).contains(&bits) {
            bail!("unsupported FLAC bit depth: {bits}");
        }
        let channels = params.channels.as_ref().map_or(1, |c| c.count());
        if channels != 1 {
            bail!("only mono FLAC input is supported, found {channels} channels");
        }

        let spares = SpareBuffers::default();
        let decoders = (0..threads)
            .map(|_| {
                let (jobs_tx, jobs) = sync_channel(JOBS_IN_FLIGHT_PER_THREAD);
                let spares = spares.clone();
                thread::spawn(move || decode_packets(FrameDecoder::new(bits), jobs, &spares));
                jobs_tx
            })
            .collect();

        Ok(Self {
            reader,
            track_id,
            spares,
            decoders,
            next_decoder: 0,
            in_flight: VecDeque::new(),
            packets_ended: false,
            failure: None,
            pending: Vec::new(),
            pending_pos: 0,
            position: 0,
            eof: false,
        })
    }

    /// Hand jobs to the decode threads until each has its share in flight or
    /// the packets end.
    fn dispatch(&mut self) -> Result<()> {
        let in_flight = if self.decoders.len() == 1 { 1 } else { JOBS_IN_FLIGHT_PER_THREAD * self.decoders.len() };
        while !self.packets_ended && self.in_flight.len() < in_flight {
            let mut packets = Vec::with_capacity(PACKETS_PER_JOB);
            while packets.len() < PACKETS_PER_JOB {
                let Some(packet) = self.reader.next_packet().context("FLAC read error")? else {
                    self.packets_ended = true;
                    break;
                };
                if packet.track_id == self.track_id {
                    packets.push(packet);
                }
            }
            if packets.is_empty() {
                break;
            }
            let (result_tx, result) = sync_channel(1);
            self.decoders[self.next_decoder]
                .send((packets, result_tx))
                .expect("the FLAC decode threads live as long as the source");
            self.next_decoder = (self.next_decoder + 1) % self.decoders.len();
            self.in_flight.push_back(result);
        }
        Ok(())
    }

    /// Take the next decoded job into `pending`. Returns false at end of
    /// input.
    fn decode_next(&mut self) -> Result<bool> {
        loop {
            if let Some(failure) = self.failure.take() {
                return Err(failure);
            }
            self.dispatch()?;
            let Some(result) = self.in_flight.pop_front() else {
                self.eof = true;
                return Ok(false);
            };
            let (samples, outcome) = result
                .recv()
                .expect("a FLAC decode thread answers every job");
            self.failure = outcome.err();
            self.pending = samples;
            if self.pending.is_empty() {
                continue;
            }
            self.pending_pos = 0;
            return Ok(true);
        }
    }

    /// Ensure `pending` has unconsumed samples, decoding if needed. False at EOF.
    fn fill(&mut self) -> Result<bool> {
        if self.pending_pos < self.pending.len() {
            return Ok(true);
        }
        if self.eof {
            return Ok(false);
        }
        self.decode_next()
    }

    /// Drop samples until `position` reaches `target` (forward only), or the
    /// input ends first.
    fn skip_to(&mut self, target: u64) -> Result<()> {
        while self.position < target {
            if !self.fill()? {
                break;
            }
            let avail = self.pending.len() - self.pending_pos;
            let n = avail.min((target - self.position) as usize);
            self.pending_pos += n;
            self.position += n as u64;
        }
        Ok(())
    }
}

impl SampleSource for FlacSource {
    fn read_chunk(&mut self) -> Result<Vec<f32>> {
        if !self.fill()? {
            return Ok(Vec::new());
        }
        let mut samples = std::mem::take(&mut self.pending);
        // Only the job a seek lands in starts part way.
        samples.drain(..self.pending_pos);
        self.pending_pos = 0;
        self.position += samples.len() as u64;
        Ok(samples)
    }

    fn spares(&self) -> &SpareBuffers {
        &self.spares
    }

    fn seek_samples(&mut self, sample: u64) -> Result<()> {
        // FLAC frames carry no state, so only the packets read ahead go.
        self.in_flight.clear();
        self.packets_ended = false;
        self.failure = None;
        self.pending.clear();
        self.pending_pos = 0;
        // Jump to the packet containing `sample` via symphonia's binary
        // search, then drop the handful of samples up to it.
        let ts = Timestamp::try_from(sample).context("seek offset too large")?;
        let seek = SeekTo::Timestamp {
            ts,
            track_id: self.track_id,
        };
        match self.reader.seek(SeekMode::Coarse, seek) {
            // The search lands past the sample only where the stream is
            // damaged, with no way back to it.
            Ok(seeked) if seeked.actual_ts > ts => bail!(
                "FLAC seek to sample {sample} landed on sample {}: the stream is damaged before it",
                seeked.actual_ts.get()
            ),
            Ok(seeked) => {
                self.eof = false;
                self.position = seeked.actual_ts.get() as u64;
            }
            // The stream ends before the sample, whether its header
            // states a length past it or none: the input is at its end.
            Err(Error::SeekError(SeekErrorKind::OutOfRange)) => {
                self.eof = true;
                return Ok(());
            }
            Err(Error::IoError(error))
                if error.kind() == std::io::ErrorKind::UnexpectedEof =>
            {
                self.eof = true;
                return Ok(());
            }
            Err(error) => return Err(error).context("FLAC seek failed"),
        }
        self.skip_to(sample)
    }
}

// MISRC writes STREAMINFO with the sample rate and the total sample count both
// divided by 1000, and symphonia refuses to seek past the stated total. It is
// shown a total of 0, which FLAC defines as unknown: it then searches the whole
// file. The real length comes from `crate::flacmeta`.

/// The STREAMINFO fields tdgui needs, read from the start of a FLAC file.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct StreamInfoHeader {
    pub sample_rate: u32,
    pub channels: u32,
    pub bits_per_sample: u32,
    /// Total samples per channel as stated (0 = unknown).
    pub total_samples: u64,
}

/// File offset of the STREAMINFO body: "fLaC" plus one metadata block header.
const STREAMINFO_BODY: usize = 8;
/// Bytes from the file start that cover the STREAMINFO block up to its total.
const STREAMINFO_PREFIX: usize = STREAMINFO_BODY + 18;

/// Parse STREAMINFO from the first bytes of a FLAC stream (at least
/// [`STREAMINFO_PREFIX`] bytes). `None` if they are not a FLAC marker followed
/// by a STREAMINFO block.
pub fn parse_stream_info(prefix: &[u8]) -> Option<StreamInfoHeader> {
    if prefix.len() < STREAMINFO_PREFIX || &prefix[..4] != b"fLaC" {
        return None;
    }
    let block_type = prefix[4] & 0x7f;
    let block_len = u32::from_be_bytes([0, prefix[5], prefix[6], prefix[7]]);
    if block_type != 0 || block_len != 34 {
        return None;
    }
    let b = &prefix[STREAMINFO_BODY..];
    let packed = u64::from_be_bytes([b[10], b[11], b[12], b[13], b[14], b[15], b[16], b[17]]);
    Some(StreamInfoHeader {
        sample_rate: (packed >> 44) as u32,
        channels: ((packed >> 41) & 0x7) as u32 + 1,
        bits_per_sample: ((packed >> 36) & 0x1f) as u32 + 1,
        total_samples: packed & ((1u64 << 36) - 1),
    })
}

/// A seekable [`MediaSource`] that reads like its inner source except that the
/// STREAMINFO total sample count reads as 0 (unknown). Sources without a leading STREAMINFO block are passed through as is.
struct StreamInfoTotalHidden {
    inner: Box<dyn MediaSource>,
    pos: u64,
}

impl StreamInfoTotalHidden {
    fn wrap(mut inner: Box<dyn MediaSource>) -> Result<Box<dyn MediaSource>> {
        use std::io::{Read as _, Seek as _, SeekFrom};
        let start = inner.stream_position().context("failed to query FLAC input position")?;
        let mut prefix = [0u8; STREAMINFO_PREFIX];
        let read = inner.read_exact(&mut prefix);
        inner
            .seek(SeekFrom::Start(start))
            .context("failed to rewind FLAC input")?;
        if start != 0 || read.is_err() || parse_stream_info(&prefix).is_none() {
            return Ok(inner);
        }
        Ok(Box::new(Self { inner, pos: 0 }))
    }
}

impl std::io::Read for StreamInfoTotalHidden {
    fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
        let n = self.inner.read(buf)?;
        // The total is the low nibble of body byte 13 and body bytes 14..18.
        let total_lo = (STREAMINFO_BODY + 13) as u64;
        let total_hi = STREAMINFO_PREFIX as u64;
        let (start, end) = (self.pos, self.pos + n as u64);
        for offset in start.max(total_lo)..end.min(total_hi) {
            let byte = &mut buf[(offset - start) as usize];
            *byte = if offset == total_lo { *byte & 0xf0 } else { 0 };
        }
        self.pos = end;
        Ok(n)
    }
}

impl std::io::Seek for StreamInfoTotalHidden {
    fn seek(&mut self, pos: std::io::SeekFrom) -> std::io::Result<u64> {
        self.pos = self.inner.seek(pos)?;
        Ok(self.pos)
    }
}

impl MediaSource for StreamInfoTotalHidden {
    fn is_seekable(&self) -> bool {
        self.inner.is_seekable()
    }

    fn byte_len(&self) -> Option<u64> {
        self.inner.byte_len()
    }
}
