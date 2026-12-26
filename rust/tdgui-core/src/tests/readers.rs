//! RF readers: raw formats, FLAC (ordinary / MISRC-GUI, D1), seeking.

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

/// Rewrite the STREAMINFO total sample count (MISRC-GUI's finalize divides it by 1000).
fn patch_total(path: &Path, new_total: u64) {
    let mut bytes = std::fs::read(path).unwrap();
    assert_eq!(&bytes[..4], b"fLaC");
    assert_eq!(bytes[4] & 0x7f, 0, "STREAMINFO first");
    bytes[21] = (bytes[21] & 0xf0) | ((new_total >> 32) & 0x0f) as u8;
    bytes[22..26].copy_from_slice(&(new_total as u32).to_be_bytes());
    std::fs::write(path, bytes).unwrap();
}

#[test]
fn flac_misrc_untagged_ffmpeg() {
    if !have_ffmpeg() {
        eprintln!("SKIP flac_misrc_untagged_ffmpeg: ffmpeg not found");
        return;
    }
    let dir = scratch_dir("flac");
    let n = 1_200_000usize; // a multiple of 1000, so the MISRC total is exact
    let samples = noise_s16(n, 12, 7);
    let raw = dir.join("in.s16");
    write_s16(&raw, &samples);
    let expected: Vec<f32> = samples.iter().map(|&s| f32::from(s) * (1.0 / 32768.0)).collect();

    // A real encoder's FLAC at 40000 Hz: MISRC-GUI's kHz convention without its
    // tags and with libFLAC's own (real) total, as unfinalized captures have.
    let flac = dir.join("plain.flac");
    ffmpeg_flac(&raw, 40_000, &flac);
    let source = SourceDesc::open(&flac, InputFormat::Flac, 40e6).unwrap();
    assert_eq!(source.flac_header, Some((40_000, n as u64)));
    assert_eq!(source.len_samples, n as u64);
    let got = read_all(&mut source.open_reader().unwrap());
    assert!(got == expected, "untagged FLAC: full read differs");
    check_seeks(&source, &expected);

    let mut analysis = source.open_analysis_reader().unwrap();
    let mut block = vec![0.0; 8 * 32768];
    for start in [500_000, 12_345, n - 4000, 0] {
        analysis.seek_samples(start as u64).unwrap();
        let count = analysis.read(&mut block).unwrap();
        assert_eq!(count, block.len().min(n - start));
        assert_eq!(&block[..count], &expected[start..start + count]);
    }
    drop(analysis);

    // Finalized STREAMINFO (total / 1000) without the tags.
    let misrc = dir.join("misrc.flac");
    std::fs::copy(&flac, &misrc).unwrap();
    patch_total(&misrc, n as u64 / 1000);
    let source = SourceDesc::open(&misrc, InputFormat::Flac, 40e6).unwrap();
    assert_eq!(source.flac_header, Some((40_000, n as u64 / 1000)));
    assert_eq!(source.len_samples, n as u64, "real length");
    let got = read_all(&mut source.open_reader().unwrap());
    assert!(got == expected, "MISRC FLAC: reading stopped at the header total");
    check_seeks(&source, &expected);

    // Any other total, or a rate the header does not fit, opens at the
    // stream's length with a warning.
    let odd = dir.join("odd.flac");
    std::fs::copy(&flac, &odd).unwrap();
    patch_total(&odd, n as u64 / 100);
    let source = SourceDesc::open(&odd, InputFormat::Flac, 40e6).unwrap();
    assert_eq!(source.len_samples, n as u64);
    assert!(source.warnings.join("\n").contains("neither the 1200000 samples"), "{:?}", source.warnings);
    check_seeks(&source, &expected);
    let source = SourceDesc::open(&flac, InputFormat::Flac, 28.636e6).unwrap();
    assert_eq!(source.len_samples, n as u64);
    assert!(source.warnings.join("\n").contains("looks like a 40 MHz capture"), "{:?}", source.warnings);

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

/// Synthetic FLACs (built in the test, see `flacmeta::synth`) in the shapes
/// MISRC-GUI writes and the ones the app refuses.
#[test]
fn flac_misrc_gui_synthetic() {
    use crate::flacmeta::synth::flac_bytes;
    let dir = scratch_dir("flac-synth");
    let n = 70_123usize;
    let samples: Vec<i32> = noise_s16(n, 12, 3).iter().map(|&s| i32::from(s) >> 4).collect();
    let expected: Vec<f32> = samples.iter().map(|&s| s as f32 * (1.0 / 2048.0)).collect();
    let tags = ["RF_TOTAL_SAMPLES=70123", "RF_SAMPLE_RATE=20000000", "RF_SAMPLE_RATE_KHZ=20000", "DURATION_SECONDS=0.003506", "LENGTH=4"];
    let write = |name: &str, rate: u32, total: u64, tags: &[&str]| {
        let path = dir.join(name);
        std::fs::write(&path, flac_bytes(rate, 12, &samples, 4096, total, tags)).unwrap();
        path
    };

    // Finalized MISRC-GUI capture (20 MSPS, 12-bit): kHz rate, total / 1000, RF_* tags.
    let ok = write("capture_video_12-bit_20msps.flac", 20_000, 70, &tags);
    let source = SourceDesc::open(&ok, InputFormat::Flac, 20e6).unwrap();
    assert_eq!(source.len_samples, n as u64);
    assert_eq!(source.flac_header, Some((20_000, 70)));
    let got = read_all(&mut source.open_reader().unwrap());
    assert!(got == expected, "synthetic MISRC-GUI FLAC: full read differs");
    check_seeks(&source, &expected);
    let info = crate::flacmeta::read_flac_info(&ok).unwrap();
    assert_eq!(info.stream_total, n as u64);
    assert_eq!(info.stated_rf_hz(), 20e6);

    assert!(source.warnings.is_empty(), "{:?}", source.warnings);

    // Another RF rate: opens, with a warning naming the file's own.
    let other = SourceDesc::open(&ok, InputFormat::Flac, 40e6).unwrap();
    assert_eq!(other.len_samples, n as u64);
    assert!(other.warnings.join("\n").contains("RF_SAMPLE_RATE tag in the file states 20 MHz"), "{:?}", other.warnings);

    // FLAC-Chop cut / tbc-tools clip shape: MISRC-GUI tags, header total not divided.
    let real = write("flac-chop-cut.flac", 20_000, n as u64, &tags);
    let source = SourceDesc::open(&real, InputFormat::Flac, 20e6).unwrap();
    assert_eq!(source.len_samples, n as u64);
    let got = read_all(&mut source.open_reader().unwrap());
    assert!(got == expected, "FLAC-Chop-shaped FLAC: full read differs");
    check_seeks(&source, &expected);
    assert!(source.warnings.is_empty(), "{:?}", source.warnings);
    // A header total that is neither the count nor the count / 1000: the
    // stream's count, read and seeked in full, with a warning.
    let wrong = write("wrong-total.flac", 20_000, 5_000, &tags);
    let source = SourceDesc::open(&wrong, InputFormat::Flac, 20e6).unwrap();
    assert_eq!(source.len_samples, n as u64);
    assert!(source.warnings.join("\n").contains("states 5000 samples"), "{:?}", source.warnings);
    check_seeks(&source, &expected);

    // RF_TOTAL_SAMPLES that is not the stream's count: the same.
    let lying = write("lying.flac", 20_000, 71, &["RF_TOTAL_SAMPLES=71000", "RF_SAMPLE_RATE=20000000"]);
    let source = SourceDesc::open(&lying, InputFormat::Flac, 20e6).unwrap();
    assert_eq!(source.len_samples, n as u64);
    assert!(source.warnings.join("\n").contains("stream holds 70123"), "{:?}", source.warnings);

    // A truncated file (capture still being written / cut short).
    let bytes = std::fs::read(&ok).unwrap();
    let cut = dir.join("cut.flac");
    std::fs::write(&cut, &bytes[..bytes.len() - 100]).unwrap();
    let err = SourceDesc::open(&cut, InputFormat::Flac, 20e6).unwrap_err();
    assert!(format!("{err:#}").contains("complete frame"), "{err:#}");
    let _ = std::fs::remove_dir_all(dir);
}
