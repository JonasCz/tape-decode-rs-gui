//! Golden tests on real captures, gated on `TDGUI_SAMPLE_DIR` (skipped when
//! unset). Sample data is never committed.
//!
//! - `slice_10s_3s.s16`: 3 s of PAL VHS SP RF, s16le, 40 MHz.
//! - `video_rf_12-bit_40msps.flac`: the full MISRC capture (75 s), optional.
//!
//! The export comparison runs the upstream CLI (`TDGUI_TD_CLI`, default
//! `/home/user/td-cli-target/release/tape-decode`) on the same range and
//! requires **bit-identical** `.tbc`, `_chroma.tbc` and `.tbc.json` output. The
//! decoder's float code is sensitive to the target CPU features, so the CLI
//! and this test binary must be built with the same `-C target-cpu` (e.g. both
//! with `RUSTFLAGS="-C target-cpu=native"`), and the same Cargo.lock
//! dependency versions (ours mirrors upstream's).
//!
//! Run them one at a time with output, e.g.
//! `TDGUI_SAMPLE_DIR=/home/user/sample RUSTFLAGS="-C target-cpu=native" \
//!  cargo test --release golden -- --nocapture --test-threads=1`
//! (they also serialize themselves on a lock).

use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::Mutex;
use std::time::Instant;

use super::scratch_dir;
use crate::export::{Export, ExportParams};
use crate::field::Field;
use crate::session::Session;
use crate::source::{InputFormat, SourceDesc};
use crate::spec::Spec;

static SERIAL: Mutex<()> = Mutex::new(());

const SLICE: &str = "slice_10s_3s.s16";
const MISRC_FLAC: &str = "video_rf_12-bit_40msps.flac";
const PROFILE: &str = "PAL_VHS";

fn sample(name: &str) -> Option<PathBuf> {
    let dir = std::env::var_os("TDGUI_SAMPLE_DIR")?;
    let path = Path::new(&dir).join(name);
    if path.is_file() {
        Some(path)
    } else {
        eprintln!("SKIP: {} not found", path.display());
        None
    }
}

fn cli() -> Option<PathBuf> {
    let path = std::env::var_os("TDGUI_TD_CLI")
        .map(PathBuf::from)
        .unwrap_or_else(|| "/home/user/td-cli-target/release/tape-decode".into());
    if path.is_file() {
        Some(path)
    } else {
        eprintln!("SKIP: upstream CLI {} not found (set TDGUI_TD_CLI)", path.display());
        None
    }
}

fn slice_source(path: &Path) -> SourceDesc {
    SourceDesc::open(path, InputFormat::S16Le, 40e6).unwrap()
}

fn assert_metadata_eq(a: &tape_decode::DecoderMetadata, b: &tape_decode::DecoderMetadata) {
    assert_eq!(a.system, b.system);
    assert_eq!(a.field_width, b.field_width);
    assert_eq!(a.field_height, b.field_height);
    assert_eq!(a.sample_rate.to_bits(), b.sample_rate.to_bits());
    assert_eq!(a.black_16b_ire.to_bits(), b.black_16b_ire.to_bits());
    assert_eq!(a.white_16b_ire.to_bits(), b.white_16b_ire.to_bits());
    assert_eq!(a.blanking_16b_ire.to_bits(), b.blanking_16b_ire.to_bits());
    assert_eq!(a.colour_burst_start, b.colour_burst_start);
    assert_eq!(a.colour_burst_end, b.colour_burst_end);
    assert_eq!(a.active_video_start, b.active_video_start);
    assert_eq!(a.active_video_end, b.active_video_end);
}

/// Seek to `targets`, check the first field lands at or after the target and
/// within `max_fields` fields of it, and report the cold seek latency (session
/// open → first field). `warmup` 0 opens like the CLI's `--offset`.
fn check_seeks(source: &SourceDesc, spec: &Spec, targets: &[u64], warmup: u64, max_fields: f64, label: &str) {
    let spf = spec.info.rf_samples_per_field;
    let mut latencies = Vec::new();
    for &target in targets {
        let started = Instant::now();
        let mut session = Session::open_seek(source, spec, target, warmup, None).unwrap();
        let fields = session.next(1, 0, None).unwrap();
        let latency = started.elapsed().as_secs_f64();
        latencies.push(latency);
        let field = fields.first().unwrap_or_else(|| panic!("{label}: no field after {target}"));
        let loc = field.inner.info.file_loc;
        eprintln!(
            "{label}: seek {target} -> first field fileLoc {loc} (+{:.2} fields, syncConf {}, first {}) in {:.3} s",
            (loc as f64 - target as f64) / spf as f64,
            field.inner.info.sync_conf,
            field.inner.info.is_first_field,
            latency
        );
        assert!(loc >= target, "{label}: field at {loc} before the seek target {target}");
        assert!(
            ((loc - target) as f64) < max_fields * spf as f64,
            "{label}: first field {loc} more than {max_fields} fields after {target}"
        );
        assert_eq!(field.inner.info.seq_no, 1);
        assert_metadata_eq(session.metadata().unwrap(), &spec.info.metadata);
    }
    latencies.sort_by(f64::total_cmp);
    eprintln!(
        "{label}: cold seek latency min {:.3} s, median {:.3} s, max {:.3} s",
        latencies[0],
        latencies[latencies.len() / 2],
        latencies[latencies.len() - 1]
    );
}

#[test]
fn golden_session_seek_slice() {
    let _lock = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
    let Some(path) = sample(SLICE) else { return };
    let source = slice_source(&path);
    let spec = Spec::new(&source, PROFILE, None).unwrap();
    let targets = [0, 7_777_777, 31_000_000, 45_000_001, 60_123_456, 99_999_999, 110_000_000];
    let spf = spec.info.rf_samples_per_field;
    // Like the CLI's --offset: a fresh decoder emits from the first *first*
    // field after it locked on, up to about two fields after the offset.
    check_seeks(&source, &spec, &targets, 0, 2.5, "slice --offset");
    // With a two-field warm-up the first field at/after the target comes out.
    check_seeks(&source, &spec, &targets, 2 * spf, 1.5, "slice warm-up");
    check_tap_sessions(&source, &spec, &[7_000_000, 7_777_777, 31_000_000]);
}

/// Sessions reading from one shared input tap decode the same fields as
/// sessions with readers of their own.
fn check_tap_sessions(source: &SourceDesc, spec: &Spec, starts: &[u64]) {
    let tap = crate::tap::InputTap::new(source, starts[0], 1 << 30);
    tap.set_horizon(source.len_samples);
    for &start in starts {
        let mut own = Session::open(source, spec, start, None).unwrap();
        let mut tapped = Session::open_tap(source, spec, start, Some(&tap), None).unwrap();
        assert!(tapped.uses_tap(), "session from {start} did not read from the tap");
        let a = own.next(6, 0, None).unwrap();
        let b = tapped.next(6, 0, None).unwrap();
        assert!(!a.is_empty(), "no fields from {start}");
        assert_eq!(a.len(), b.len(), "tap session from {start}");
        for (x, y) in a.iter().zip(&b) {
            assert_eq!(x.inner.info.file_loc, y.inner.info.file_loc);
            assert!(x.luma() == y.luma() && x.chroma() == y.chroma(), "tap session from {start}: output differs");
        }
    }
}

/// The same on the synthetic PAL VHS capture ($TDGUI_SYNTH_SAMPLE, u8 20 MHz).
#[test]
fn tap_sessions_synth() {
    let Ok(path) = std::env::var("TDGUI_SYNTH_SAMPLE") else {
        eprintln!("SKIP: set TDGUI_SYNTH_SAMPLE");
        return;
    };
    let source = SourceDesc::open(Path::new(&path), InputFormat::U8, 20e6).unwrap();
    let spec = Spec::new(&source, "PAL_VHS", None).unwrap();
    let spf = spec.info.rf_samples_per_field;
    let mid = source.len_samples / 2;
    check_tap_sessions(&source, &spec, &[mid, mid + 3 * spf + 12345, mid + 20 * spf]);
}
#[test]
fn golden_session_seek_misrc_flac() {
    let _lock = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
    let Some(path) = sample(MISRC_FLAC) else { return };
    let source = SourceDesc::open(&path, InputFormat::Flac, 40e6).unwrap();
    assert_eq!(source.flac_header, Some((40_000, 3_009_413)));
    // The real count (RF_TOTAL_SAMPLES / last frame); the header holds it / 1000.
    assert_eq!(crate::flacmeta::misrc_header_total(source.len_samples), 3_009_413);
    let spec = Spec::new(&source, PROFILE, None).unwrap();
    // 70 s and 74 s are far past the header total of 3,009,413 samples.
    let targets = [400_000_000, 2_800_000_000, 2_960_000_123];
    let spf = spec.info.rf_samples_per_field;
    check_seeks(&source, &spec, &targets, 2 * spf, 1.5, "misrc-flac warm-up");
}

struct CliRun {
    luma: Vec<u8>,
    chroma: Vec<u8>,
    json: String,
}

fn run_cli(cli: &Path, input: &Path, offset: u64, mt: bool, dir: &Path) -> CliRun {
    let tag = if mt { "mt" } else { "serial" };
    let luma = dir.join(format!("cli_{tag}.tbc"));
    let chroma = dir.join(format!("cli_{tag}_chroma.tbc"));
    let json = dir.join(format!("cli_{tag}.tbc.json"));
    let mut cmd = Command::new(cli);
    cmd.args(["decode", "--profile", PROFILE, "--input-format", "s16le", "--frequency", "40"])
        .args(["--offset", &offset.to_string(), "--overwrite"])
        .arg("--luma-out")
        .arg(&luma)
        .arg("--chroma-out")
        .arg(&chroma)
        .arg("--metadata-out")
        .arg(&json);
    if mt {
        cmd.args(["--mt-threads", "4", "--mt-distance-size", "30"]);
    }
    let started = Instant::now();
    let output = cmd.arg(input).output().unwrap();
    assert!(output.status.success(), "CLI failed: {}", String::from_utf8_lossy(&output.stderr));
    eprintln!("CLI {tag} decode took {:.1} s", started.elapsed().as_secs_f64());
    CliRun {
        luma: std::fs::read(luma).unwrap(),
        chroma: std::fs::read(chroma).unwrap(),
        json: std::fs::read_to_string(json).unwrap(),
    }
}

struct OurRun {
    fields: Vec<Field>,
    luma: Vec<u8>,
    chroma: Vec<u8>,
    fields_json: String,
}

fn run_export(source: &SourceDesc, spec: &Spec, params: ExportParams, label: &str) -> OurRun {
    let started = Instant::now();
    let mut export = Export::open(source, spec, params).unwrap();
    let mut fields = Vec::new();
    while !export.eof() {
        fields.extend(export.next(16, None).unwrap());
    }
    let elapsed = started.elapsed().as_secs_f64();
    eprintln!(
        "{label}: {} fields in {elapsed:.1} s = {:.2} fields/s",
        fields.len(),
        fields.len() as f64 / elapsed
    );
    let mut luma = Vec::new();
    let mut chroma = Vec::new();
    let mut json = Vec::new();
    for field in &fields {
        luma.extend(field.luma().iter().flat_map(|v| v.to_ne_bytes()));
        chroma.extend(field.chroma().unwrap().iter().flat_map(|v| v.to_ne_bytes()));
        json.push(field.info_json());
    }
    OurRun {
        fields,
        luma,
        chroma,
        fields_json: format!("[{}]", json.join(",")),
    }
}

/// Our bounded run must be exactly the CLI's fields with fileLoc < out.
fn assert_prefix(ours: &OurRun, cli: &CliRun, out: u64, label: &str) {
    let all: serde_json::Value = serde_json::from_str(&cli.json).unwrap();
    let expected = all["fields"]
        .as_array()
        .unwrap()
        .iter()
        .take_while(|f| f["fileLoc"].as_u64().unwrap() < out)
        .count();
    assert_eq!(ours.fields.len(), expected, "{label}: field count");
    assert!(expected > 0);
    let field_bytes = ours.luma.len() / expected;
    assert!(ours.luma == cli.luma[..field_bytes * expected], "{label}: luma differs");
    assert!(ours.chroma == cli.chroma[..field_bytes * expected], "{label}: chroma differs");
    let ours_text = format!("{{\"fields\":{}", &ours.fields_json[..ours.fields_json.len() - 1]);
    assert!(cli.json.starts_with(&ours_text), "{label}: field JSON differs");
    assert!(matches!(cli.json.as_bytes()[ours_text.len()], b',' | b']'));
}

#[test]
fn golden_export_matches_cli() {
    let _lock = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
    let (Some(path), Some(cli)) = (sample(SLICE), cli()) else { return };
    let dir = scratch_dir("golden-export");
    let source = slice_source(&path);
    let spec = Spec::new(&source, PROFILE, None).unwrap();
    let in_sample = 20_000_000;
    let out_sample = 70_000_000;

    // Multithreaded, to the end: the whole document must be byte-identical.
    let cli_mt = run_cli(&cli, &path, in_sample, true, &dir);
    let mt = |out_sample| ExportParams { in_sample, out_sample, threads: 4, distance: 30 };
    let ours = run_export(&source, &spec, mt(None), "export mt4/30 to end");
    assert!(ours.luma == cli_mt.luma, "MT luma differs");
    assert!(ours.chroma == cli_mt.chroma, "MT chroma differs");
    let doc = spec.tbc_json(&ours.fields_json).unwrap();
    assert!(doc == cli_mt.json, "MT .tbc.json differs");
    // Bounded range.
    let ours = run_export(&source, &spec, mt(Some(out_sample)), "export mt4/30 bounded");
    assert_prefix(&ours, &cli_mt, out_sample, "MT bounded");

    // Serial.
    let cli_serial = run_cli(&cli, &path, in_sample, false, &dir);
    let serial = ExportParams { in_sample, out_sample: Some(out_sample), threads: 0, distance: 0 };
    let ours = run_export(&source, &spec, serial, "export serial bounded");
    assert_prefix(&ours, &cli_serial, out_sample, "serial bounded");

    // Teardown mid-stream joins every thread promptly.
    let mut export = Export::open(&source, &spec, mt(None)).unwrap();
    let mut got = 0;
    while got < 3 {
        got += export.next(3 - got, None).unwrap().len();
    }
    let started = Instant::now();
    drop(export);
    let teardown = started.elapsed().as_secs_f64();
    eprintln!("MT export dropped mid-stream: joined in {teardown:.3} s");
    assert!(teardown < 5.0);
    let _ = std::fs::remove_dir_all(dir);
}
