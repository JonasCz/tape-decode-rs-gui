//! The threaded decode ([`Stream`]) against the serial one, on a capture:
//! `TDGUI_SAMPLE` names it, `TDGUI_SAMPLE_PROFILE` its profile (`PAL_VHS`);
//! format and rate come from its name. Skipped when unset. Captures are never
//! committed.
//!
//! With `TDGUI_TD_CLI` (a `tape-decode` of the repository `rust/tape-decode`
//! comes from, see docs/UPSTREAM.md, built with the same toolchain and
//! `-C target-cpu`) `.tbc` files are compared with that program's too.

use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use tape_decode::Decoder;

use super::scratch_dir;
use crate::field::Field;
use crate::serial::decode_serial;
use crate::source::{guess_format, SourceDesc};
use crate::spec::Spec;
use crate::stream::{Cancel, Stream, StreamParams};
use crate::tbc::TbcWriter;

/// One at a time: some measure time.
static ONE: Mutex<()> = Mutex::new(());

fn sample() -> Option<(SourceDesc, Arc<Spec>)> {
    let Some(path) = std::env::var_os("TDGUI_SAMPLE").map(PathBuf::from) else {
        eprintln!("SKIP: set TDGUI_SAMPLE");
        return None;
    };
    let (Some(format), Some(rf_hz)) = guess_format(&path) else {
        panic!("the name of TDGUI_SAMPLE does not state its format and rate");
    };
    let source = SourceDesc::open(&path, format, rf_hz).unwrap();
    let profile = std::env::var("TDGUI_SAMPLE_PROFILE").unwrap_or("PAL_VHS".into());
    let spec = Arc::new(Spec::new(&source, &profile, None).unwrap());
    Some((source, spec))
}

fn serial(source: &SourceDesc, spec: &Spec, start: u64, end: u64) -> Vec<Field> {
    let mut reader = source.open_reader_cancellable(None).unwrap();
    let mut decoder = Decoder::new(Arc::clone(&spec.spec), start);
    let mut fields = Vec::new();
    decode_serial(&mut reader, &mut decoder, &spec.spec, |batch| {
        for field in batch {
            if field.info.file_loc >= end {
                return Ok(false);
            }
            fields.push(Field::new(field));
        }
        Ok(true)
    })
    .unwrap();
    fields
}

fn drain(stream: &mut Stream) -> Vec<Field> {
    let mut fields = Vec::new();
    while !stream.eof() {
        fields.extend(stream.next(8, 0).unwrap());
    }
    fields
}

fn assert_same(a: &[Field], b: &[Field], what: &str) {
    assert_eq!(a.len(), b.len(), "{what}: field count");
    for (i, (a, b)) in a.iter().zip(b).enumerate() {
        assert_eq!(a.info_json(), b.info_json(), "{what}: field {i}");
        assert!(a.luma() == b.luma() && a.chroma() == b.chroma(), "{what}: field {i} differs");
    }
}

#[test]
fn streams_equal_the_serial_decode() {
    let _one = ONE.lock().unwrap_or_else(|e| e.into_inner());
    let Some((source, spec)) = sample() else { return };
    let field = spec.info.rf_samples_per_field;
    for start in [0, 100 * field + 12_345] {
        let end = start + 40 * field;
        let expected = serial(&source, &spec, start, end);
        assert!(expected.len() > 30 && expected[0].meta().is_first_field && expected[0].meta().seq_no == 1);
        for threads in [1, 3, 6] {
            let started = Instant::now();
            let params = StreamParams { start, end: Some(end), threads };
            let mut stream = Stream::open(&source, &spec, params, None).unwrap();
            let fields = drain(&mut stream);
            eprintln!("{threads} threads: {:.1} fields/s", fields.len() as f64 / started.elapsed().as_secs_f64());
            assert_same(&expected, &fields, &format!("{threads} threads from {start}"));
        }
    }
}

/// To the end of the capture, and one field from shortly before it.
#[test]
fn the_end_of_the_input() {
    let _one = ONE.lock().unwrap_or_else(|e| e.into_inner());
    let Some((source, spec)) = sample() else { return };
    let start = source.len_samples - 12 * spec.info.rf_samples_per_field;
    let expected = serial(&source, &spec, start, u64::MAX);
    let mut stream = Stream::open(&source, &spec, StreamParams { start, end: None, threads: 4 }, None).unwrap();
    assert_same(&expected, &drain(&mut stream), "to the end");
}

#[test]
fn first_field_latency_and_stopping() {
    let _one = ONE.lock().unwrap_or_else(|e| e.into_inner());
    let Some((source, spec)) = sample() else { return };
    for threads in [1, 6] {
        for part in [1, 5, 3] {
            let start = source.len_samples / 7 * part;
            let cancel = Cancel::default();
            let started = Instant::now();
            let mut stream = Stream::open(&source, &spec, StreamParams { start, end: None, threads }, Some(&cancel)).unwrap();
            let opened = started.elapsed();
            let first = stream.next(1, 0).unwrap();
            let latency = started.elapsed();
            let after = first[0].meta().file_loc.saturating_sub(start) as f64 / spec.info.rf_samples_per_field as f64;
            let started = Instant::now();
            cancel.raise();
            let raised = started.elapsed();
            assert!(stream.next(1, 0).unwrap().is_empty());
            drop(stream);
            eprintln!("{threads} threads, from {start}: open {opened:?}, first field (+{after:.2}) {latency:?}, cancel {raised:?}");
            assert!(opened < Duration::from_millis(50) && raised < Duration::from_millis(50));
        }
    }
}

#[test]
fn tbc_files_equal_the_cli() {
    let _one = ONE.lock().unwrap_or_else(|e| e.into_inner());
    let Some((source, spec)) = sample() else { return };
    let Some(cli) = std::env::var_os("TDGUI_TD_CLI") else {
        eprintln!("SKIP: set TDGUI_TD_CLI");
        return;
    };
    let dir = scratch_dir("cli");
    let start = source.len_samples - 30 * spec.info.rf_samples_per_field;
    let mut writer = TbcWriter::create(&dir.join("ours"), spec.info.has_chroma, spec.info.metadata.clone()).unwrap();
    let mut stream = Stream::open(&source, &spec, StreamParams { start, end: None, threads: 6 }, None).unwrap();
    for field in drain(&mut stream) {
        writer.write(&field).unwrap();
    }
    drop(writer);
    let out = |name: &str| dir.join(name);
    let status = std::process::Command::new(Path::new(&cli))
        .args(["decode", "--profile", &std::env::var("TDGUI_SAMPLE_PROFILE").unwrap_or("PAL_VHS".into())])
        .args(["--input-format", &format!("{:?}", source.format).to_lowercase(), "--frequency", &(source.rf_hz / 1e6).to_string()])
        .args(["--offset", &start.to_string()])
        .arg("--luma-out")
        .arg(out("cli.tbc"))
        .arg("--chroma-out")
        .arg(out("cli_chroma.tbc"))
        .arg("--metadata-out")
        .arg(out("cli.tbc.json"))
        .arg(&source.path)
        .status()
        .unwrap();
    assert!(status.success());
    for suffix in [".tbc", "_chroma.tbc", ".tbc.json"] {
        let (ours, cli) = (std::fs::read(out(&format!("ours{suffix}"))).unwrap(), std::fs::read(out(&format!("cli{suffix}"))).unwrap());
        assert!(!ours.is_empty() && ours == cli, "{suffix} differs");
    }
    let _ = std::fs::remove_dir_all(dir);
}
