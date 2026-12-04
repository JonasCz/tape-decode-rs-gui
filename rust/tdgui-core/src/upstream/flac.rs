// UPSTREAM-PROVENANCE (tdgui; stripped by scripts/upstream-diff.sh)
// Upstream: third_party/tape-decode-rs/crates/tape-decode-cli/src/flac.rs
// Upstream commit: a2206f011e35135526e9cb42c01570e5eb7ed42c
// Local changes (each marked `// LOCAL:`):
//   - D1: the input is wrapped in `StreamInfoTotalHidden`, which reads STREAMINFO's total sample count as 0 (unknown), so symphonia's seek no longer refuses targets past the (MISRC-scaled) header total and the stated-length EOF shortcut in `seek_samples` never triggers.
//   - D1: appended `StreamInfoHeader`, `parse_stream_info`, `read_stream_info` (header rate/total for the scaled RF length) and the `StreamInfoTotalHidden` wrapper.
// See docs/UPSTREAM.md.
// END-PROVENANCE
//! FLAC input via symphonia. Decodes a mono FLAC stream to `f32` samples behind
//! the same [`SampleSource`] interface as the raw formats. Signed integer FLAC
//! samples are normalized to ~[-1, 1], so a 16-bit FLAC reads identically to the
//! equivalent raw `s16` capture. File-backed input seeks via
//! symphonia's binary search; stdin can only skip forward by decoding.

use anyhow::{bail, Context as _, Result};
use symphonia_bundle_flac::{FlacDecoder, FlacReader};
use symphonia_core::audio::{Audio, GenericAudioBufferRef};
use symphonia_core::codecs::audio::{AudioDecoder, AudioDecoderOptions};
use symphonia_core::codecs::CodecParameters;
use symphonia_core::errors::{Error, SeekErrorKind};
use symphonia_core::formats::{FormatOptions, FormatReader, SeekMode, SeekTo};
use symphonia_core::io::{MediaSource, MediaSourceStream};
use symphonia_core::units::Timestamp;

use crate::reader::SampleSource;

/// Decode `source` (a seekable file or a forward-only pipe) as a FLAC sample
/// source.
pub fn open(source: Box<dyn MediaSource>) -> Result<Box<dyn SampleSource>> {
    Ok(Box::new(FlacSource::new(source)?))
}

struct FlacSource {
    reader: FlacReader<'static>,
    decoder: FlacDecoder,
    track_id: u32,
    /// Right shift undoing symphonia's normalization of samples to the full i32
    /// range (`32 - bits_per_sample`), then `scale` normalizes the native signed
    /// integer amplitude to match raw signed PCM input.
    shift: u32,
    scale: f32,
    /// Whether the source supports real seeking (a regular file); pipes can only
    /// skip forward by decoding.
    seekable: bool,
    /// Samples in the stream, when its header states them.
    num_frames: Option<u64>,
    /// Decoded samples of the current packet not yet returned.
    pending: Vec<f32>,
    pending_pos: usize,
    /// Absolute index of the next sample `read` will return.
    position: u64,
    eof: bool,
}

impl FlacSource {
    fn new(source: Box<dyn MediaSource>) -> Result<Self> {
        let seekable = source.is_seekable();
        // LOCAL: D1 — hide STREAMINFO's total sample count from symphonia, whose
        // seek refuses targets past it (MISRC headers state total / 1000).
        let source = StreamInfoTotalHidden::wrap(source)?;
        let mss = MediaSourceStream::new(source, Default::default());
        let reader =
            FlacReader::try_new(mss, FormatOptions::default()).context("failed to read FLAC")?;

        let (track_id, num_frames, params) = {
            let track = reader.tracks().first().context("FLAC has no tracks")?;
            let params = track
                .codec_params
                .as_ref()
                .and_then(CodecParameters::audio)
                .context("FLAC track is not audio")?
                .clone();
            (track.id, track.num_frames, params)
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

        let decoder = FlacDecoder::try_new(&params, &AudioDecoderOptions::default())
            .context("failed to initialize FLAC decoder")?;

        let scale = 1.0 / ((1u64 << (bits - 1)) as f32);

        Ok(Self {
            reader,
            decoder,
            track_id,
            shift: 32 - bits,
            scale,
            seekable,
            num_frames,
            pending: Vec::new(),
            pending_pos: 0,
            position: 0,
            eof: false,
        })
    }

    /// Decode the next packet into `pending`. Returns false at end of input.
    fn decode_next(&mut self) -> Result<bool> {
        let shift = self.shift;
        let scale = self.scale;
        loop {
            let Some(packet) = self.reader.next_packet().context("FLAC read error")? else {
                self.eof = true;
                return Ok(false);
            };
            if packet.track_id != self.track_id {
                continue;
            }
            let decoded = self.decoder.decode(&packet).context("FLAC decode error")?;
            if decoded.frames() == 0 {
                continue;
            }
            let GenericAudioBufferRef::S32(buf) = decoded else {
                bail!("unexpected FLAC sample format (expected signed 32-bit)");
            };
            let plane = buf.plane(0).expect("mono FLAC has one plane");
            self.pending.clear();
            self.pending
                .extend(plane.iter().map(|&s| ((s >> shift) as f32) * scale));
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
    fn read(&mut self, out: &mut [f32]) -> Result<usize> {
        let mut written = 0;
        while written < out.len() {
            if !self.fill()? {
                break;
            }
            let avail = &self.pending[self.pending_pos..];
            let n = avail.len().min(out.len() - written);
            out[written..written + n].copy_from_slice(&avail[..n]);
            self.pending_pos += n;
            written += n;
        }
        self.position += written as u64;
        Ok(written)
    }

    fn is_seekable(&self) -> bool {
        self.seekable
    }

    fn seek_samples(&mut self, sample: u64) -> Result<()> {
        if self.seekable {
            self.decoder.reset();
            self.pending.clear();
            self.pending_pos = 0;
            // A stream of stated length ends at or before a sample past it.
            if self.num_frames.is_some_and(|num_frames| sample >= num_frames) {
                self.eof = true;
                return Ok(());
            }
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
        } else if sample < self.position {
            bail!("cannot seek backward on a non-seekable FLAC input (stdin)");
        }
        self.skip_to(sample)
    }
}

// LOCAL: D1 (MISRC FLAC, docs/UPSTREAM.md). Everything below is local.
//
// MISRC writes STREAMINFO with the sample rate and the total sample count both
// divided by 1000. symphonia's `FlacReader::seek` rejects any target past the
// stated total (`SeekErrorKind::OutOfRange`), and the stated total is the only
// place it comes from (`Track::num_frames`, private to the reader). The source
// is therefore presented to symphonia with the 36-bit total cleared to 0, which
// FLAC defines as "unknown": seeks then search the SEEKTABLE / binary search the
// whole file, and reading continues to the real end of the stream. Nothing else
// in the stream is altered (the STREAMINFO MD5 is not verified on decode). The
// RF length is computed separately from the real header ([`read_stream_info`]).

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

/// Read the STREAMINFO header of the FLAC file at `path`.
pub fn read_stream_info(path: &std::path::Path) -> Result<StreamInfoHeader> {
    use std::io::Read as _;
    let mut prefix = [0u8; STREAMINFO_PREFIX];
    std::fs::File::open(path)
        .and_then(|mut file| file.read_exact(&mut prefix))
        .with_context(|| format!("failed to read FLAC header of {}", path.display()))?;
    parse_stream_info(&prefix).context("not a FLAC file (no fLaC marker + STREAMINFO block)")
}

/// A seekable [`MediaSource`] that reads like its inner source except that the
/// STREAMINFO total sample count reads as 0 (unknown). Non-seekable sources
/// and sources without a leading STREAMINFO block are passed through as is.
struct StreamInfoTotalHidden {
    inner: Box<dyn MediaSource>,
    pos: u64,
}

impl StreamInfoTotalHidden {
    fn wrap(mut inner: Box<dyn MediaSource>) -> Result<Box<dyn MediaSource>> {
        use std::io::{Read as _, Seek as _, SeekFrom};
        if !inner.is_seekable() {
            return Ok(inner);
        }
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
