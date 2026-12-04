//! RF readers: raw formats, FLAC, MISRC-style FLAC (D1), seeking.

use std::path::Path;
use std::process::Command;

use super::{noise_s16, scratch_dir, write_s16};
use crate::reader::DecodeReader;
use crate::source::{InputFormat, SourceDesc};

fn read_all(reader: &mut DecodeReader) -> Vec<f32> {
    let mut out = Vec::new();
    let mut buf = vec![0.0f32; 77_777];
    loop {
        let n = reader.read(&mut buf).unwrap();
        out.extend_from_slice(&buf[..n]);
        if n < buf.len() {
            return out;
        }
    }
}

fn read_n(reader: &mut DecodeReader, n: usize) -> Vec<f32> {
    let mut buf = vec![0.0f32; n];
    let got = reader.read(&mut buf).unwrap();
    buf.truncate(got);
    buf
}

/// Seek to a set of positions (forward, backward, near and past the end) and
/// compare what is read with `expected`.
fn check_seeks(source: &SourceDesc, expected: &[f32]) {
    let len = expected.len() as u64;
    let mut reader = source.open_reader().unwrap();
    let targets = [
        len / 2,
        17,
        len - 5000,
        1,
        len / 3 + 4095,
        len - 1,
        0,
        len - 4097,
        len,
        len + 123_456,
        len / 7,
    ];
    for &target in &targets {
        reader.seek_samples(target).unwrap();
        let got = read_n(&mut reader, 10_000);
        let want_end = (target + 10_000).min(len);
        let want = if target >= len { &[][..] } else { &expected[target as usize..want_end as usize] };
        assert_eq!(got.len(), want.len(), "{:?}: read length after seek to {target}", source.format);
        assert!(got == want, "{:?}: samples after seek to {target} differ", source.format);
    }
}

#[test]
fn raw_formats_read_and_seek() {
    let dir = scratch_dir("raw");
    let n = 300_001usize;
    let bytes: Vec<u8> = (0..n * 4).map(|i| ((i * 7919 + i / 13) % 251) as u8).collect();
    let path = dir.join("raw.bin");
    std::fs::write(&path, &bytes).unwrap();
    for format in [
        InputFormat::U8,
        InputFormat::S8,
        InputFormat::S16Le,
        InputFormat::U16Le,
        InputFormat::F32Le,
    ] {
        let width = format.raw_width().unwrap() as usize;
        let expected: Vec<f32> = bytes
            .chunks_exact(width)
            .map(|b| match format {
                InputFormat::U8 => (f32::from(b[0]) - 127.5) * (1.0 / 127.5),
                InputFormat::S8 => f32::from(b[0] as i8) * (1.0 / 128.0),
                InputFormat::S16Le => f32::from(i16::from_le_bytes([b[0], b[1]])) * (1.0 / 32768.0),
                InputFormat::U16Le => {
                    (f32::from(u16::from_le_bytes([b[0], b[1]])) - 32767.5) * (1.0 / 32767.5)
                }
                InputFormat::F32Le => f32::from_le_bytes([b[0], b[1], b[2], b[3]]),
                InputFormat::Flac => unreachable!(),
            })
            .collect();
        let source = SourceDesc::open(&path, format, 40e6).unwrap();
        assert_eq!(source.len_samples, (n * 4 / width) as u64);
        let got = read_all(&mut source.open_reader().unwrap());
        // f32 noise bytes include NaNs: compare bit patterns.
        assert!(
            got.iter().map(|v| v.to_bits()).eq(expected.iter().map(|v| v.to_bits())),
            "{format:?}: full read differs"
        );
        if format != InputFormat::F32Le {
            check_seeks(&source, &expected);
        }
    }
    let _ = std::fs::remove_dir_all(dir);
}

fn have_ffmpeg() -> bool {
    Command::new("ffmpeg").arg("-version").output().is_ok_and(|o| o.status.success())
}

/// Encode `raw` (s16le mono) as FLAC at `rate` Hz with ffmpeg.
fn ffmpeg_flac(raw: &Path, rate: u32, out: &Path) {
    let status = Command::new("ffmpeg")
        .args(["-hide_banner", "-loglevel", "error", "-y", "-f", "s16le", "-ar"])
        .arg(rate.to_string())
        .args(["-ac", "1", "-i"])
        .arg(raw)
        .args(["-c:a", "flac"])
        .arg(out)
        .status()
        .unwrap();
    assert!(status.success(), "ffmpeg failed");
}

/// Rewrite STREAMINFO the way MISRC does: the sample rate stays what the frames
/// use, the total sample count is divided by 1000.
fn patch_total(path: &Path, new_total: u64) {
    let mut bytes = std::fs::read(path).unwrap();
    assert_eq!(&bytes[..4], b"fLaC");
    assert_eq!(bytes[4] & 0x7f, 0, "STREAMINFO first");
    bytes[21] = (bytes[21] & 0xf0) | ((new_total >> 32) & 0x0f) as u8;
    bytes[22..26].copy_from_slice(&(new_total as u32).to_be_bytes());
    std::fs::write(path, bytes).unwrap();
}

#[test]
fn flac_normal_and_misrc() {
    if !have_ffmpeg() {
        eprintln!("SKIP flac_normal_and_misrc: ffmpeg not found");
        return;
    }
    let dir = scratch_dir("flac");
    let n = 1_200_000usize; // a multiple of 1000, so the MISRC total is exact
    let samples = noise_s16(n, 12, 7);
    let raw = dir.join("in.s16");
    write_s16(&raw, &samples);
    let expected: Vec<f32> = samples.iter().map(|&s| f32::from(s) * (1.0 / 32768.0)).collect();

    // Ordinary FLAC: the header total is the real sample count. (An RF rate
    // cannot be stored in STREAMINFO, so the length still scales by
    // rf_hz / header rate; here ×100.)
    let flac = dir.join("normal.flac");
    ffmpeg_flac(&raw, 48_000, &flac);
    let source = SourceDesc::open(&flac, InputFormat::Flac, 4.8e6).unwrap();
    assert_eq!(source.flac_header, Some((48_000, n as u64)));
    assert_eq!(source.len_samples, n as u64 * 100);
    let got = read_all(&mut source.open_reader().unwrap());
    assert!(got == expected, "normal FLAC: full read differs");
    check_seeks(&source, &expected);

    // MISRC-style: STREAMINFO total / 1000, RF rate 1000 × the header rate.
    let misrc = dir.join("misrc.flac");
    std::fs::copy(&flac, &misrc).unwrap();
    patch_total(&misrc, n as u64 / 1000);
    let source = SourceDesc::open(&misrc, InputFormat::Flac, 48e6).unwrap();
    assert_eq!(source.flac_header, Some((48_000, n as u64 / 1000)));
    assert_eq!(source.len_samples, n as u64, "scaled length");
    let got = read_all(&mut source.open_reader().unwrap());
    assert!(got == expected, "MISRC FLAC: reading stopped at the header total");
    check_seeks(&source, &expected);

    // Without the D1 wrapper, symphonia refuses seeks past the header total.
    {
        use symphonia_bundle_flac::FlacReader;
        use symphonia_core::formats::{FormatOptions, FormatReader, SeekMode, SeekTo};
        use symphonia_core::io::MediaSourceStream;
        let file = std::fs::File::open(&misrc).unwrap();
        let mss = MediaSourceStream::new(Box::new(file), Default::default());
        let mut reader = FlacReader::try_new(mss, FormatOptions::default()).unwrap();
        let seek = reader.seek(
            SeekMode::Coarse,
            SeekTo::Timestamp {
                ts: symphonia_core::units::Timestamp::try_from(500_000u64).unwrap(),
                track_id: 0,
            },
        );
        assert!(seek.is_err(), "stock symphonia now seeks past the header total; D1 may be obsolete");
    }
    let _ = std::fs::remove_dir_all(dir);
}
