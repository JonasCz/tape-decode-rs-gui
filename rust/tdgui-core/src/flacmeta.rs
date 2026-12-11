//! FLAC RF captures: what the file states (STREAMINFO, MISRC-GUI's Vorbis
//! tags, the real sample count from the last frame header) and the rules that
//! decide its RF length (docs/usage.md "FLAC captures", docs/UPSTREAM.md D1).
//!
//! The RF length is always the real sample count N, read from the stream:
//! the last frame header (CRC-8 and the frame's CRC-16 to the end of the file
//! both checked) gives the number of its first sample and its block size. The
//! header and the tags are not needed to open a file: what they state is only
//! checked against N and the RF rate set for the file, and a mismatch is a
//! warning ([`FlacResolved::warnings`]), not an error. Errors are only what
//! cannot be read: more than one channel, a header rate of 0, or a stream
//! that does not end with a complete frame.
//!
//! What the files state when they are consistent:
//!
//! - **Ordinary FLAC**: STREAMINFO states the RF rate itself and the real
//!   sample count (or 0, unknown). FLAC's 20-bit rate field tops out at
//!   1,048,575 Hz, so in practice no RF capture (2 MHz and up) has this shape.
//! - **MISRC-GUI FLAC** (harrypm/MISRC-GUI, `misrc_capture` and `misrc_gui`):
//!   mono, one RF sample per FLAC sample, STREAMINFO rate = RF rate / 1000
//!   ("kHz domain": 40 MSPS is written as 40000 Hz). When the capture is
//!   finalized, the recorder rewrites STREAMINFO total to
//!   `round(N / 1000)` (at least 1, at most 2^36 - 1) and appends the Vorbis
//!   tags `RF_TOTAL_SAMPLES` = N, `RF_SAMPLE_RATE` (Hz), `RF_SAMPLE_RATE_KHZ`,
//!   `DURATION_SECONDS` and `LENGTH` (ms). Files without those tags (CLI
//!   builds before finalization was added, or a finalize that did not run)
//!   keep libFLAC's own total: the real count N. harrypm/FLAC-Chop writes its
//!   cuts with the tags and a header total of N (and repairs MISRC-GUI sources
//!   under 2^36 samples to that in place), as do the tbc-tools test clips.
//!
//! A header total is consistent when it is N, 0 (unknown), N's low 36 bits
//! (libFLAC on a stream of 2^36 samples or more) or round(N / 1000).

use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::Path;

use anyhow::{bail, Context as _, Result};

/// Largest value of the 36-bit STREAMINFO total sample count.
const TOTAL_MASK: u64 = (1 << 36) - 1;
/// Bytes read from the end of the file to find the last frame.
const TAIL_MIN: u64 = 1 << 20;

/// The Vorbis tags MISRC-GUI writes when it finalizes an RF FLAC.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct MisrcTags {
    /// `RF_TOTAL_SAMPLES`: real RF samples in the stream.
    pub rf_total_samples: Option<u64>,
    /// `RF_SAMPLE_RATE`: RF rate in Hz.
    pub rf_sample_rate: Option<u64>,
    /// `RF_SAMPLE_RATE_KHZ`: the STREAMINFO rate it wrote.
    pub rf_sample_rate_khz: Option<u64>,
}

impl MisrcTags {
    fn any(&self) -> bool {
        self.rf_total_samples.is_some() || self.rf_sample_rate.is_some() || self.rf_sample_rate_khz.is_some()
    }
}

/// What a FLAC file states about itself.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FlacFileInfo {
    pub sample_rate: u32,
    pub channels: u32,
    pub bits_per_sample: u32,
    /// STREAMINFO total samples (0 = unknown).
    pub header_total: u64,
    pub min_block_size: u32,
    pub max_block_size: u32,
    pub max_frame_size: u32,
    pub tags: MisrcTags,
    /// Samples in the stream: end of the last frame.
    pub stream_total: u64,
}

/// How a FLAC capture states its rate.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FlacKind {
    /// Header rate = RF rate.
    Ordinary,
    /// Header rate = RF rate / 1000; `tagged` when MISRC-GUI's `RF_*` tags
    /// are present.
    Misrc { tagged: bool },
    /// Header rate is neither (a warning says so).
    Other,
}

/// The outcome of [`FlacFileInfo::resolve`].
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FlacResolved {
    /// RF length in samples: the real count in the stream.
    pub len: u64,
    pub kind: FlacKind,
    /// What the header or tags state that does not match the stream or the
    /// RF rate (the file opens anyway).
    pub warnings: Vec<String>,
}

/// STREAMINFO total MISRC-GUI writes when it finalizes a capture of `n`
/// samples (`gui_record_finalize_flac_metadata`, `cli_finalize_rf_flac_metadata`).
pub fn misrc_header_total(n: u64) -> u64 {
    ((n + 500) / 1000).clamp(1, TOTAL_MASK)
}

/// Whether `stated` is what libFLAC writes for a stream of `n` samples: the
/// count itself (its low 36 bits when it does not fit), or 0 (unknown).
fn is_real_total(stated: u64, n: u64) -> bool {
    stated == 0 || stated == n || (n > TOTAL_MASK && stated == n & TOTAL_MASK)
}

fn hz_text(hz: f64) -> String {
    if hz >= 1e6 {
        format!("{} MHz", hz / 1e6)
    } else {
        format!("{hz} Hz")
    }
}

impl FlacFileInfo {
    /// The RF rate in Hz the file itself states, if any: MISRC-GUI's
    /// `RF_SAMPLE_RATE` tag, else the header rate × 1000 (MISRC-GUI's kHz
    /// convention) when that is an RF rate. 0 if neither.
    pub fn stated_rf_hz(&self) -> f64 {
        if let Some(rate) = self.tags.rf_sample_rate {
            return rate as f64;
        }
        let khz = f64::from(self.sample_rate) * 1000.0;
        if crate::source::RF_HZ_RANGE.contains(&khz) {
            khz
        } else {
            0.0
        }
    }

    /// The RF length (the real count in the stream) for an RF rate of
    /// `rf_hz`, with a warning for everything the header and tags state that
    /// does not match it. Errors only for what cannot be decoded.
    pub fn resolve(&self, rf_hz: f64) -> Result<FlacResolved> {
        if self.channels != 1 {
            bail!("only mono FLAC input is supported, found {} channels", self.channels);
        }
        if self.sample_rate == 0 {
            bail!("FLAC STREAMINFO states a sample rate of 0");
        }
        let rf = rf_hz.round();
        let header = f64::from(self.sample_rate);
        let n = self.stream_total;
        let t = self.header_total;
        let tags = &self.tags;
        let mut warnings = Vec::new();

        let kind = if header == rf {
            FlacKind::Ordinary
        } else if header * 1000.0 == rf {
            FlacKind::Misrc { tagged: tags.any() }
        } else {
            FlacKind::Other
        };
        match tags.rf_sample_rate {
            Some(rate) if rate as f64 != rf => warnings.push(format!(
                "the RF_SAMPLE_RATE tag in the file states {} but the RF rate here (left panel) is set to {}",
                hz_text(rate as f64),
                hz_text(rf_hz)
            )),
            Some(_) => {}
            None if kind == FlacKind::Other => {
                let stated = self.stated_rf_hz();
                let hint = if stated > 0.0 {
                    format!("; it looks like a {} capture (MISRC-GUI convention)", hz_text(stated))
                } else {
                    String::new()
                };
                warnings.push(format!(
                    "the FLAC header rate is {} Hz, which is neither the RF rate ({}) nor RF / 1000 \
                     as MISRC-GUI writes it ({} Hz){hint}",
                    self.sample_rate,
                    hz_text(rf_hz),
                    rf / 1000.0
                ));
            }
            None => {}
        }
        if let Some(khz) = tags.rf_sample_rate_khz {
            if khz != u64::from(self.sample_rate) {
                warnings.push(format!(
                    "the RF_SAMPLE_RATE_KHZ tag ({khz}) does not match the FLAC header rate ({} Hz)",
                    self.sample_rate
                ));
            }
        }
        if !is_real_total(t, n) && t != misrc_header_total(n) {
            warnings.push(format!(
                "the FLAC header states {t} samples, which is neither the {n} samples in the stream \
                 nor {} (their count / 1000 as MISRC-GUI writes it); the stream's count is used",
                misrc_header_total(n)
            ));
        }
        if let Some(tag_total) = tags.rf_total_samples {
            if tag_total != n {
                warnings.push(format!(
                    "the RF_TOTAL_SAMPLES tag states {tag_total} samples but the stream holds {n}; \
                     the stream's count is used"
                ));
            }
        }
        Ok(FlacResolved { len: n, kind, warnings })
    }
}

/// Read STREAMINFO, the Vorbis tags and the real sample count of a FLAC file.
pub fn read_flac_info(path: &Path) -> Result<FlacFileInfo> {
    let mut file = File::open(path).with_context(|| format!("failed to open {}", path.display()))?;
    let file_len = file.metadata()?.len();
    let mut marker = [0u8; 4];
    file.read_exact(&mut marker).context("not a FLAC file (too short)")?;
    if &marker != b"fLaC" {
        bail!("not a FLAC file (no fLaC marker)");
    }
    let mut info = None;
    let mut tags = MisrcTags::default();
    let mut pos = 4u64;
    loop {
        let mut head = [0u8; 4];
        file.read_exact(&mut head).context("FLAC metadata is truncated")?;
        let last = head[0] & 0x80 != 0;
        let kind = head[0] & 0x7f;
        let len = u32::from_be_bytes([0, head[1], head[2], head[3]]) as u64;
        pos += 4 + len;
        if pos > file_len {
            bail!("FLAC metadata is truncated");
        }
        match kind {
            0 if info.is_none() && len == 34 => {
                let mut b = [0u8; 34];
                file.read_exact(&mut b)?;
                info = Some(b);
            }
            0 => bail!("FLAC STREAMINFO block is malformed or repeated"),
            4 => {
                let mut b = vec![0u8; len as usize];
                file.read_exact(&mut b)?;
                tags = parse_misrc_tags(&b).context("FLAC Vorbis comment block is malformed")?;
            }
            _ => {
                file.seek(SeekFrom::Start(pos))?;
            }
        }
        if info.is_none() {
            bail!("not a FLAC file (STREAMINFO is not the first block)");
        }
        if last {
            break;
        }
    }
    let b = info.unwrap();
    let packed = u64::from_be_bytes([b[10], b[11], b[12], b[13], b[14], b[15], b[16], b[17]]);
    let mut info = FlacFileInfo {
        sample_rate: (packed >> 44) as u32,
        channels: ((packed >> 41) & 0x7) as u32 + 1,
        bits_per_sample: ((packed >> 36) & 0x1f) as u32 + 1,
        header_total: packed & TOTAL_MASK,
        min_block_size: u32::from(u16::from_be_bytes([b[0], b[1]])),
        max_block_size: u32::from(u16::from_be_bytes([b[2], b[3]])),
        max_frame_size: u32::from_be_bytes([0, b[7], b[8], b[9]]),
        tags,
        stream_total: 0,
    };
    let audio_start = pos;
    if audio_start < file_len {
        let tail_len = (file_len - audio_start).min(TAIL_MIN.max(2 * u64::from(info.max_frame_size) + 64));
        file.seek(SeekFrom::Start(file_len - tail_len))?;
        let mut tail = vec![0u8; tail_len as usize];
        file.read_exact(&mut tail)?;
        info.stream_total = last_frame_end(&tail, &info).context(
            "the FLAC stream does not end with a complete frame (truncated, or still being recorded?)",
        )?;
    }
    Ok(info)
}

/// Parse a Vorbis comment block for MISRC-GUI's RF tags (names case-insensitive).
pub fn parse_misrc_tags(b: &[u8]) -> Option<MisrcTags> {
    let u32_at = |p: usize| -> Option<u32> { Some(u32::from_le_bytes(b.get(p..p + 4)?.try_into().ok()?)) };
    let vendor = u32_at(0)? as usize;
    let mut p = 4usize.checked_add(vendor)?;
    let count = u32_at(p)?;
    p += 4;
    let mut tags = MisrcTags::default();
    for _ in 0..count {
        let len = u32_at(p)? as usize;
        p += 4;
        let entry = b.get(p..p.checked_add(len)?)?;
        p += len;
        let Some(eq) = entry.iter().position(|&c| c == b'=') else { continue };
        let name = String::from_utf8_lossy(&entry[..eq]).to_ascii_uppercase();
        let value = std::str::from_utf8(&entry[eq + 1..]).ok().map(str::trim);
        let slot = match name.as_str() {
            "RF_TOTAL_SAMPLES" => &mut tags.rf_total_samples,
            "RF_SAMPLE_RATE" => &mut tags.rf_sample_rate,
            "RF_SAMPLE_RATE_KHZ" => &mut tags.rf_sample_rate_khz,
            _ => continue,
        };
        // A tag that is present but not a number is kept as 0 so it fails the checks.
        *slot = Some(value.and_then(|v| v.parse().ok()).unwrap_or(0));
    }
    Some(tags)
}

/// Sample count at the end of the last frame in `tail` (the last bytes of the
/// file): the last position holding a valid frame header (CRC-8) whose frame
/// runs to the end of the file (CRC-16).
fn last_frame_end(tail: &[u8], info: &FlacFileInfo) -> Option<u64> {
    if tail.len() < 8 {
        return None;
    }
    for p in (0..tail.len() - 6).rev() {
        if tail[p] != 0xff || tail[p + 1] & 0xfe != 0xf8 {
            continue;
        }
        let Some((first_sample, block)) = parse_frame_header(&tail[p..], info) else { continue };
        let frame = &tail[p..];
        let (body, crc) = frame.split_at(frame.len() - 2);
        if crc16(body) == u16::from_be_bytes([crc[0], crc[1]]) {
            return Some(first_sample + u64::from(block));
        }
    }
    None
}

/// Parse a frame header at the start of `b`: (number of its first sample, block size).
fn parse_frame_header(b: &[u8], info: &FlacFileInfo) -> Option<(u64, u32)> {
    let variable = b[1] & 1 != 0;
    let bs_code = b[2] >> 4;
    let sr_code = b[2] & 0x0f;
    let ch_code = b[3] >> 4;
    let bps_code = (b[3] >> 1) & 7;
    if bs_code == 0 || sr_code == 15 || ch_code > 10 || bps_code == 3 || b[3] & 1 != 0 {
        return None;
    }
    // The channel count must match STREAMINFO; this also rejects stray sync patterns.
    let frame_channels = if ch_code <= 7 { u32::from(ch_code) + 1 } else { 2 };
    if frame_channels != info.channels {
        return None;
    }
    // UTF-8-style coded frame/sample number.
    let mut p = 4;
    let lead = *b.get(p)?;
    let extra = lead.leading_ones() as usize;
    if extra == 1 || extra > 7 || (!variable && extra > 6) {
        return None;
    }
    let mut number = if extra == 0 { u64::from(lead) } else { u64::from(lead & (0x7f >> extra)) };
    for k in 1..extra.max(1) {
        let c = *b.get(p + k)?;
        if c & 0xc0 != 0x80 {
            return None;
        }
        number = (number << 6) | u64::from(c & 0x3f);
    }
    p += extra.max(1);
    let block = match bs_code {
        1 => 192,
        2..=5 => 576 << (bs_code - 2),
        6 => {
            p += 1;
            u32::from(*b.get(p - 1)?) + 1
        }
        7 => {
            p += 2;
            u32::from(u16::from_be_bytes([*b.get(p - 2)?, *b.get(p - 1)?])) + 1
        }
        _ => 256 << (bs_code - 8),
    };
    p += match sr_code {
        12 => 1,
        13 | 14 => 2,
        _ => 0,
    };
    if crc8(b.get(..p)?) != *b.get(p)? {
        return None;
    }
    let first = if variable { number } else { number * u64::from(info.max_block_size) };
    Some((first, block))
}

fn crc8(data: &[u8]) -> u8 {
    data.iter().fold(0u8, |mut crc, &byte| {
        crc ^= byte;
        for _ in 0..8 {
            crc = if crc & 0x80 != 0 { (crc << 1) ^ 0x07 } else { crc << 1 };
        }
        crc
    })
}

fn crc16(data: &[u8]) -> u16 {
    static TABLE: std::sync::OnceLock<[u16; 256]> = std::sync::OnceLock::new();
    let table = TABLE.get_or_init(|| {
        let mut t = [0u16; 256];
        for (i, slot) in t.iter_mut().enumerate() {
            let mut crc = (i as u16) << 8;
            for _ in 0..8 {
                crc = if crc & 0x8000 != 0 { (crc << 1) ^ 0x8005 } else { crc << 1 };
            }
            *slot = crc;
        }
        t
    });
    data.iter().fold(0u16, |crc, &byte| (crc << 8) ^ table[usize::from((crc >> 8) as u8 ^ byte)])
}

/// Test support: a minimal FLAC writer (verbatim subframes) for synthetic files.
#[cfg(test)]
pub mod synth {
    use super::{crc16, crc8};

    /// A mono FLAC of `samples` (`bits` wide) with STREAMINFO rate `rate`, total
    /// `header_total`, fixed block size `block`, and the given Vorbis comments.
    pub fn flac_bytes(rate: u32, bits: u32, samples: &[i32], block: usize, header_total: u64, tags: &[&str]) -> Vec<u8> {
        let mut out = b"fLaC".to_vec();
        // STREAMINFO
        out.push(0x00);
        out.extend_from_slice(&[0, 0, 34]);
        out.extend_from_slice(&(block as u16).to_be_bytes());
        out.extend_from_slice(&(block as u16).to_be_bytes());
        out.extend_from_slice(&[0; 6]); // frame sizes unknown
        let packed = (u64::from(rate) << 44) | (u64::from(bits - 1) << 36) | (header_total & super::TOTAL_MASK);
        out.extend_from_slice(&packed.to_be_bytes());
        out.extend_from_slice(&[0; 16]); // MD5 unset
        // VORBIS_COMMENT (last)
        let vendor = b"tdgui-test";
        let mut vc = Vec::new();
        vc.extend_from_slice(&(vendor.len() as u32).to_le_bytes());
        vc.extend_from_slice(vendor);
        vc.extend_from_slice(&(tags.len() as u32).to_le_bytes());
        for t in tags {
            vc.extend_from_slice(&(t.len() as u32).to_le_bytes());
            vc.extend_from_slice(t.as_bytes());
        }
        out.push(0x84);
        out.extend_from_slice(&(vc.len() as u32).to_be_bytes()[1..]);
        out.extend_from_slice(&vc);
        let bps_code = match bits {
            8 => 1,
            12 => 2,
            16 => 4,
            _ => panic!("bits"),
        };
        for (frame_no, chunk) in samples.chunks(block).enumerate() {
            let start = out.len();
            out.extend_from_slice(&[0xff, 0xf8, 0x70, (bps_code << 1) as u8]); // bs from 16-bit field, sr from STREAMINFO, mono
            // frame number, UTF-8 coded
            let n = frame_no as u32;
            if n < 0x80 {
                out.push(n as u8);
            } else if n < 0x800 {
                out.extend_from_slice(&[0xc0 | (n >> 6) as u8, 0x80 | (n & 0x3f) as u8]);
            } else {
                assert!(n < 0x10000);
                out.extend_from_slice(&[0xe0 | (n >> 12) as u8, 0x80 | ((n >> 6) & 0x3f) as u8, 0x80 | (n & 0x3f) as u8]);
            }
            out.extend_from_slice(&((chunk.len() - 1) as u16).to_be_bytes());
            let c = crc8(&out[start..]);
            out.push(c);
            // Verbatim subframe, bit-packed.
            let mut bits_out = BitWriter::default();
            bits_out.put(0b0000_0010, 8); // zero pad, type 000001 (verbatim), no wasted bits
            for &s in chunk {
                bits_out.put((s as u32 & ((1u64 << bits) - 1) as u32) as u64, bits);
            }
            out.extend_from_slice(&bits_out.finish());
            let c = crc16(&out[start..]);
            out.extend_from_slice(&c.to_be_bytes());
        }
        out
    }

    #[derive(Default)]
    struct BitWriter {
        bytes: Vec<u8>,
        acc: u64,
        n: u32,
    }

    impl BitWriter {
        fn put(&mut self, value: u64, bits: u32) {
            self.acc = (self.acc << bits) | (value & ((1u64 << bits) - 1));
            self.n += bits;
            while self.n >= 8 {
                self.n -= 8;
                self.bytes.push((self.acc >> self.n) as u8);
            }
        }
        fn finish(mut self) -> Vec<u8> {
            if self.n > 0 {
                let pad = 8 - self.n;
                self.put(0, pad);
            }
            self.bytes
        }
    }
}

#[cfg(test)]
mod unit {
    use super::*;

    fn info(rate: u32, header_total: u64, stream_total: u64, tags: MisrcTags) -> FlacFileInfo {
        FlacFileInfo {
            sample_rate: rate,
            channels: 1,
            bits_per_sample: 16,
            header_total,
            min_block_size: 4096,
            max_block_size: 4096,
            max_frame_size: 0,
            tags,
            stream_total,
        }
    }

    fn misrc_tags(n: u64, rate: u64) -> MisrcTags {
        MisrcTags { rf_total_samples: Some(n), rf_sample_rate: Some(rate), rf_sample_rate_khz: Some(rate / 1000) }
    }

    #[test]
    fn header_total_rounding() {
        assert_eq!(misrc_header_total(3_009_412_600), 3_009_413);
        assert_eq!(misrc_header_total(7_169_418), 7_169);
        assert_eq!(misrc_header_total(7_169_500), 7_170);
        assert_eq!(misrc_header_total(12), 1);
        assert_eq!(misrc_header_total(u64::MAX / 2), TOTAL_MASK);
    }

    /// Resolve and return (length, kind) after checking there is no warning.
    fn clean(i: &FlacFileInfo, rf: f64) -> (u64, FlacKind) {
        let r = i.resolve(rf).unwrap();
        assert!(r.warnings.is_empty(), "{:?}", r.warnings);
        (r.len, r.kind)
    }

    /// Resolve and return the length and the warnings joined.
    fn warned(i: &FlacFileInfo, rf: f64) -> (u64, String) {
        let r = i.resolve(rf).unwrap();
        assert!(!r.warnings.is_empty());
        (r.len, r.warnings.join("\n"))
    }

    #[test]
    fn ordinary() {
        // Ordinary shape (not reachable for real RF rates).
        assert_eq!(clean(&info(500_000, 1234, 1234, MisrcTags::default()), 500e3), (1234, FlacKind::Ordinary));
        assert_eq!(clean(&info(500_000, 0, 1234, MisrcTags::default()), 500e3).0, 1234);
        let (len, w) = warned(&info(500_000, 1000, 1234, MisrcTags::default()), 500e3);
        assert_eq!(len, 1234);
        assert!(w.contains("states 1000 samples") && w.contains("1234 samples in the stream"), "{w}");
    }

    #[test]
    fn misrc_finalized() {
        let n = 3_009_412_600;
        let i = info(40_000, 3_009_413, n, misrc_tags(n, 40_000_000));
        assert_eq!(i.stated_rf_hz(), 40e6);
        assert_eq!(clean(&i, 40e6), (n, FlacKind::Misrc { tagged: true }));
        // Another RF rate: opens, with the file's own rate named.
        let (len, w) = warned(&i, 28.636e6);
        assert_eq!(len, n);
        assert!(w.contains("RF_SAMPLE_RATE tag in the file states 40 MHz"), "{w}");
        // Tag count that does not match the stream: the stream wins.
        let bad = info(40_000, 3_009_413, n, misrc_tags(n + 5000, 40_000_000));
        let (len, w) = warned(&bad, 40e6);
        assert_eq!(len, n);
        assert!(w.contains("RF_TOTAL_SAMPLES tag states"), "{w}");
        // Only one of the tags: fine.
        let partial = MisrcTags { rf_total_samples: Some(n), ..Default::default() };
        assert_eq!(clean(&info(40_000, 3_009_413, n, partial), 40e6).0, n);
    }

    #[test]
    fn misrc_untagged() {
        // Not finalized (older CLI): header total is the real count.
        let i = info(40_000, 16_025_600, 16_025_600, MisrcTags::default());
        assert_eq!(clean(&i, 40e6), (16_025_600, FlacKind::Misrc { tagged: false }));
        // Finalized STREAMINFO without tags.
        assert_eq!(clean(&info(40_000, 16_026, 16_025_600, MisrcTags::default()), 40e6).0, 16_025_600);
        // Neither: opens with the stream's count, and a warning.
        let (len, w) = warned(&info(40_000, 99_999, 16_025_600, MisrcTags::default()), 40e6);
        assert_eq!(len, 16_025_600);
        assert!(w.contains("neither the 16025600 samples"), "{w}");
        // Long capture: libFLAC keeps the low 36 bits of the count.
        let n = TOTAL_MASK + 1_000_000;
        assert_eq!(clean(&info(40_000, n & TOTAL_MASK, n, MisrcTags::default()), 40e6).0, n);
    }

    #[test]
    fn tagged_with_real_header_total() {
        // FLAC-Chop cuts (header total = the real count, RF_* tags rewritten
        // for the cut) and third_party/tbc-tools/test-data/secam/
        // mesecam-tape275-testcard-10f-rf.flac: MISRC-GUI tags, STREAMINFO
        // total not divided by 1000.
        let n = 7_169_418;
        let i = info(17_898, n, n, misrc_tags(n, 17_898_000));
        assert_eq!(i.stated_rf_hz(), 17.898e6);
        assert_eq!(clean(&i, 17.898e6), (n, FlacKind::Misrc { tagged: true }));
        let n = 400_000_000;
        assert_eq!(clean(&info(40_000, n, n, misrc_tags(n, 40_000_000)), 40e6), (n, FlacKind::Misrc { tagged: true }));
        // A header total that is neither.
        let (len, w) = warned(&info(40_000, 12_345, n, misrc_tags(n, 40_000_000)), 40e6);
        assert_eq!(len, n);
        assert!(w.contains("states 12345 samples") && w.contains("nor 400000"), "{w}");
    }

    #[test]
    fn rate_mismatch_without_tags() {
        let i = info(17_898, 7_169_418, 7_169_418, MisrcTags::default());
        let r = i.resolve(40e6).unwrap();
        assert_eq!((r.len, r.kind), (7_169_418, FlacKind::Other));
        let w = r.warnings.join("\n");
        assert!(w.contains("17898 Hz") && w.contains("looks like a 17.898 MHz capture"), "{w}");
        let (_, w) = warned(&info(48_000, 100, 100, MisrcTags::default()), 4.8e6);
        assert!(w.contains("neither the RF rate"), "{w}");
    }

    #[test]
    fn stereo_rejected() {
        let mut i = info(40_000, 10, 10, MisrcTags::default());
        i.channels = 2;
        assert!(i.resolve(40e6).unwrap_err().to_string().contains("mono"));
    }

    #[test]
    fn tags_parse() {
        let mut b = Vec::new();
        b.extend_from_slice(&3u32.to_le_bytes());
        b.extend_from_slice(b"abc");
        let entries = ["rf_total_samples=123", "RF_SAMPLE_RATE=40000000", "OTHER=1", "RF_SAMPLE_RATE_KHZ=x"];
        b.extend_from_slice(&(entries.len() as u32).to_le_bytes());
        for e in entries {
            b.extend_from_slice(&(e.len() as u32).to_le_bytes());
            b.extend_from_slice(e.as_bytes());
        }
        let t = parse_misrc_tags(&b).unwrap();
        assert_eq!(t, MisrcTags { rf_total_samples: Some(123), rf_sample_rate: Some(40_000_000), rf_sample_rate_khz: Some(0) });
        assert!(parse_misrc_tags(&b[..b.len() - 3]).is_none());
    }
}
