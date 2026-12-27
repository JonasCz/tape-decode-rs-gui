//! C ABI consumed by the Qt application (plan §3.3). cbindgen turns this file
//! into `include/tdgui_core.h`.
//!
//! Conventions:
//! - Handles (`td_source`, `td_spec`, `td_stream`, `td_field`, `td_tbc_writer`,
//!   `td_cancel`) are opaque, created by a `*_new`/`*_open` function and released
//!   with the matching `*_free` (NULL is accepted and ignored).
//! - Functions that can fail take `char **err_out` (may be NULL). On failure
//!   they store a heap string describing the error there; release it with
//!   `td_string_free`. On success `*err_out` is left untouched.
//! - Every other `char *` returned is also heap-allocated, NUL-terminated UTF-8
//!   and released with `td_string_free`.
//! - Paths are UTF-8. RF positions and lengths are in RF samples of the source.
//! - No Rust panic unwinds into C: a panic is reported as an error.
//! - Thread safety: `td_source` and `td_spec` are immutable after creation and
//!   may be shared by any number of threads; a stream keeps what it needs of
//!   them, so they may be freed before it. A `td_field` is immutable too. A
//!   `td_stream` or `td_tbc_writer` is used by one thread at a time (it may
//!   move between threads). `td_cancel` may be triggered from any thread while
//!   another uses it.
#![allow(non_camel_case_types, clippy::missing_safety_doc)]

use std::ffi::{c_char, c_int, CStr, CString};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::path::{Path, PathBuf};
use std::sync::Arc;

use anyhow::{anyhow, bail, Context as _, Result};
use tape_decode::DecoderMetadata;

use crate::cache::{self, FieldView};
use crate::field::{Dropout, Field, FieldMeta};
use crate::options::DecodeArgs;
use crate::pipeline::panic_message;
use crate::profiles::profile_names;
use crate::source::{guess_format, InputFormat, SourceDesc};
use crate::spec::{Spec, VideoInfo};
use crate::stream::{Cancel, Stream, StreamParams};
use crate::tbc::TbcWriter;

// --- Types -------------------------------------------------------------------

/// RF input sample format.
/// cbindgen:prefix-with-name=false
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum td_input_format {
    /// Unsigned 8-bit samples.
    TD_FORMAT_U8 = 0,
    /// Signed 8-bit samples.
    TD_FORMAT_S8 = 1,
    /// Signed little-endian 16-bit samples.
    TD_FORMAT_S16LE = 2,
    /// Unsigned little-endian 16-bit samples.
    TD_FORMAT_U16LE = 3,
    /// Little-endian 32-bit float samples.
    TD_FORMAT_F32LE = 4,
    /// Mono FLAC (MISRC scaled headers supported).
    TD_FORMAT_FLAC = 5,
}

impl From<td_input_format> for InputFormat {
    fn from(value: td_input_format) -> Self {
        match value {
            td_input_format::TD_FORMAT_U8 => InputFormat::U8,
            td_input_format::TD_FORMAT_S8 => InputFormat::S8,
            td_input_format::TD_FORMAT_S16LE => InputFormat::S16Le,
            td_input_format::TD_FORMAT_U16LE => InputFormat::U16Le,
            td_input_format::TD_FORMAT_F32LE => InputFormat::F32Le,
            td_input_format::TD_FORMAT_FLAC => InputFormat::Flac,
        }
    }
}

impl From<InputFormat> for td_input_format {
    fn from(value: InputFormat) -> Self {
        match value {
            InputFormat::U8 => td_input_format::TD_FORMAT_U8,
            InputFormat::S8 => td_input_format::TD_FORMAT_S8,
            InputFormat::S16Le => td_input_format::TD_FORMAT_S16LE,
            InputFormat::U16Le => td_input_format::TD_FORMAT_U16LE,
            InputFormat::F32Le => td_input_format::TD_FORMAT_F32LE,
            InputFormat::Flac => td_input_format::TD_FORMAT_FLAC,
        }
    }
}

/// An RF capture: path, format, rate and length. Immutable; shareable.
pub struct td_source(SourceDesc);

/// A resolved decoder configuration (profile + options + source rate).
/// Immutable; shareable.
pub struct td_spec(Arc<Spec>);

/// A running decode of an RF range (see `td_stream_open`).
pub struct td_stream(Stream);

/// `.tbc` output files (see `td_tbc_writer_open`).
pub struct td_tbc_writer(TbcWriter);

/// One decoded field: luma, chroma and metadata. Owned by the caller.
pub struct td_field(Field);

/// A cancellation flag shared between threads.
pub struct td_cancel(Cancel);

/// A HiFi RF capture decoded on the fly (see `td_hifi_open`).
pub struct td_hifi(tdgui_hifi::HifiStream);

/// TBC output parameters of a spec: the `videoParameters` of a `.tbc.json` plus
/// facts the GUI needs. Levels are 16-bit output codes.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct td_video_params {
    /// `videoParameters.system`: "PAL", "NTSC" or "PAL-M"
    /// (NUL-terminated).
    pub system: [c_char; 16],
    /// The profile's video colour system: "PAL", "NTSC", "SECAM" or
    /// "MONOCHROME" (NUL-terminated). Selects the chroma decoder family;
    /// composite formats carry colour in the luma and report has_chroma false.
    pub color_system: [c_char; 16],
    /// Output samples per line.
    pub field_width: u32,
    /// Output lines per field.
    pub field_height: u32,
    /// TBC output sample rate in Hz (4fsc for PAL/NTSC).
    pub sample_rate: f64,
    pub black_16b_ire: f64,
    pub white_16b_ire: f64,
    pub blanking_16b_ire: f64,
    pub colour_burst_start: i64,
    pub colour_burst_end: i64,
    pub active_video_start: i64,
    pub active_video_end: i64,
    /// RF sample rate of the source in Hz.
    pub rf_sample_rate: f64,
    /// Fields per second (50, 59.94...).
    pub field_rate: f64,
    /// Nominal RF samples per field.
    pub rf_samples_per_field: u64,
    /// 525-line system.
    pub is_525: bool,
    /// Fields carry a separate chroma plane (colour-under, chroma not skipped).
    pub has_chroma: bool,
    /// ME-SECAM-style chroma whose carrier phase continues across fields.
    pub chroma_phase_continuous: bool,
}

/// Per-field metadata (the `.tbc.json` field entry), from `td_field_info`.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct td_field_meta {
    /// RF sample at which the field starts (`fileLoc`).
    pub file_loc: u64,
    /// 1-based position in the stream (`seqNo`).
    pub seq_no: u64,
    pub is_first_field: bool,
    pub detected_first_field: bool,
    pub is_duplicate_field: bool,
    /// Sync confidence, 0..100.
    pub sync_conf: i64,
    /// `fieldPhaseID`.
    pub field_phase_id: i64,
    /// -1: colour killer active for the whole field; 0: colour for the whole
    /// field; n: colour from field line n on.
    pub burst_start_line: i64,
    /// `decodeFaults` bit set; 0 when the field has none.
    pub decode_faults: i64,
    /// VITS black PSNR in dB, NaN when not measured.
    pub b_psnr: f64,
    /// VITS white SNR in dB, NaN when not measured.
    pub w_snr: f64,
    /// `diskLoc`.
    pub disk_loc: f64,
    /// Number of dropout runs (see `td_field_dropout`).
    pub dropout_count: usize,
    /// No vertical interval was found: the field was placed by the estimate
    /// off the previous one (free-running).
    pub estimated_sync: bool,
}

impl From<FieldMeta> for td_field_meta {
    fn from(m: FieldMeta) -> Self {
        Self {
            file_loc: m.file_loc,
            seq_no: m.seq_no,
            is_first_field: m.is_first_field,
            detected_first_field: m.detected_first_field,
            is_duplicate_field: m.is_duplicate_field,
            sync_conf: m.sync_conf,
            field_phase_id: m.field_phase_id,
            burst_start_line: m.burst_start_line,
            decode_faults: m.decode_faults,
            b_psnr: m.b_psnr,
            w_snr: m.w_snr,
            disk_loc: m.disk_loc,
            dropout_count: m.dropout_count,
            estimated_sync: m.estimated_sync,
        }
    }
}

impl From<td_field_meta> for FieldMeta {
    fn from(m: td_field_meta) -> Self {
        Self {
            file_loc: m.file_loc,
            seq_no: m.seq_no,
            is_first_field: m.is_first_field,
            detected_first_field: m.detected_first_field,
            is_duplicate_field: m.is_duplicate_field,
            sync_conf: m.sync_conf,
            field_phase_id: m.field_phase_id,
            burst_start_line: m.burst_start_line,
            decode_faults: m.decode_faults,
            b_psnr: m.b_psnr,
            w_snr: m.w_snr,
            disk_loc: m.disk_loc,
            dropout_count: m.dropout_count,
            estimated_sync: m.estimated_sync,
        }
    }
}

/// A dropout run: 1-based field line and the [startx, endx) sample range on
/// it, as in the `.tbc.json` `dropOuts`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct td_dropout {
    pub field_line: u32,
    pub startx: u32,
    pub endx: u32,
}

/// A field in the caller's memory, to be stored by `td_cache_write`.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct td_field_view {
    /// `dropout_count` is the length of `dropouts`.
    pub meta: td_field_meta,
    pub luma: *const u16,
    pub luma_len: usize,
    /// NULL when the field has no chroma.
    pub chroma: *const u16,
    pub chroma_len: usize,
    pub dropouts: *const td_dropout,
    /// The field's `.tbc.json` entry; may be NULL.
    pub info_json: *const c_char,
}

// --- Helpers -----------------------------------------------------------------

fn set_error(err_out: *mut *mut c_char, error: &anyhow::Error) {
    if err_out.is_null() {
        return;
    }
    let text = format!("{error:#}").replace('\0', " ");
    let text = CString::new(text).unwrap_or_default();
    unsafe { *err_out = text.into_raw() };
}

/// Run `f`, turning an error or a panic into `fallback` plus `*err_out`.
fn guard<T>(err_out: *mut *mut c_char, fallback: T, f: impl FnOnce() -> Result<T>) -> T {
    match catch_unwind(AssertUnwindSafe(f)) {
        Ok(Ok(value)) => value,
        Ok(Err(error)) => {
            set_error(err_out, &error);
            fallback
        }
        Err(payload) => {
            set_error(err_out, &anyhow!("internal error (panic): {}", panic_message(&*payload)));
            fallback
        }
    }
}

/// Run `f` where no error can be reported; a panic yields `fallback`.
fn guard_quiet<T>(fallback: T, f: impl FnOnce() -> T) -> T {
    catch_unwind(AssertUnwindSafe(f)).unwrap_or(fallback)
}

fn string_out(text: String) -> *mut c_char {
    CString::new(text.replace('\0', " "))
        .unwrap_or_default()
        .into_raw()
}

unsafe fn str_arg<'a>(ptr: *const c_char, what: &str) -> Result<&'a str> {
    if ptr.is_null() {
        bail!("{what} is NULL");
    }
    CStr::from_ptr(ptr)
        .to_str()
        .with_context(|| format!("{what} is not valid UTF-8"))
}

unsafe fn opt_str_arg<'a>(ptr: *const c_char, what: &str) -> Result<Option<&'a str>> {
    if ptr.is_null() {
        Ok(None)
    } else {
        str_arg(ptr, what).map(Some)
    }
}

unsafe fn handle<'a, T>(ptr: *const T, what: &str) -> Result<&'a T> {
    ptr.as_ref().with_context(|| format!("{what} is NULL"))
}

unsafe fn handle_mut<'a, T>(ptr: *mut T, what: &str) -> Result<&'a mut T> {
    ptr.as_mut().with_context(|| format!("{what} is NULL"))
}

fn fixed_str(text: &str) -> [c_char; 16] {
    let mut out = [0 as c_char; 16];
    for (dst, &byte) in out.iter_mut().zip(text.as_bytes().iter().take(15)) {
        *dst = byte as c_char;
    }
    out
}

fn video_params(info: &VideoInfo, metadata: &DecoderMetadata) -> td_video_params {
    td_video_params {
        system: fixed_str(metadata.system),
        color_system: fixed_str(info.color_system),
        field_width: metadata.field_width as u32,
        field_height: metadata.field_height as u32,
        sample_rate: metadata.sample_rate,
        black_16b_ire: metadata.black_16b_ire,
        white_16b_ire: metadata.white_16b_ire,
        blanking_16b_ire: metadata.blanking_16b_ire,
        colour_burst_start: metadata.colour_burst_start,
        colour_burst_end: metadata.colour_burst_end,
        active_video_start: metadata.active_video_start,
        active_video_end: metadata.active_video_end,
        rf_sample_rate: info.rf_hz,
        field_rate: info.field_rate,
        rf_samples_per_field: info.rf_samples_per_field,
        is_525: info.is_525,
        has_chroma: info.has_chroma,
        chroma_phase_continuous: info.chroma_phase_continuous,
    }
}

fn hand_out_fields(fields: Vec<Field>, out: *mut *mut td_field) -> c_int {
    let count = fields.len();
    for (i, field) in fields.into_iter().enumerate() {
        unsafe { *out.add(i) = Box::into_raw(Box::new(td_field(field))) };
    }
    count as c_int
}

// --- General -----------------------------------------------------------------

/// NUL-terminated version string of tdgui-core (static storage; do not free).
#[no_mangle]
pub extern "C" fn td_core_version() -> *const c_char {
    concat!(env!("CARGO_PKG_VERSION"), "\0").as_ptr() as *const c_char
}

/// Release a string returned by this library (error messages included).
/// NULL is ignored.
#[no_mangle]
pub unsafe extern "C" fn td_string_free(s: *mut c_char) {
    if !s.is_null() {
        guard_quiet((), || drop(CString::from_raw(s)));
    }
}

// --- Sources -----------------------------------------------------------------

/// Guess the input format and RF rate from the file name alone (MISRC/cxadc
/// conventions: extensions `.flac` `.u8` `.s8` `.s16` `.u16` `.f32`, rate tokens
/// such as `_40msps`, `28.6msps`, `40mhz`; FLAC and MISRC-GUI names (`rfA_`,
/// `_12-bit`, `misrc`) default to 40 MHz). Returns true when the format was recognised and stores
/// it in `*fmt` (if not NULL). `*rf_hz` (if not NULL) receives the rate in Hz,
/// or 0 when the name states none. The file is not opened.
#[no_mangle]
pub unsafe extern "C" fn td_format_guess(
    path: *const c_char,
    fmt: *mut td_input_format,
    rf_hz: *mut f64,
) -> bool {
    guard_quiet(false, || {
        let Ok(path) = str_arg(path, "path") else {
            return false;
        };
        let (format, rate) = guess_format(Path::new(path));
        if let Some(rf_hz) = rf_hz.as_mut() {
            *rf_hz = rate.unwrap_or(0.0);
        }
        match format {
            Some(format) => {
                if let Some(fmt) = fmt.as_mut() {
                    *fmt = format.into();
                }
                true
            }
            None => false,
        }
    })
}

/// What a FLAC capture states about itself (`td_flac_probe`).
#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct td_flac_info {
    /// STREAMINFO sample rate in Hz (MISRC-GUI: the RF rate / 1000).
    pub header_rate: u32,
    /// STREAMINFO total samples (0 = unknown; MISRC-GUI finalized: real / 1000).
    pub header_total: u64,
    pub bits_per_sample: u32,
    pub channels: u32,
    /// Samples in the stream (end of the last frame).
    pub stream_total: u64,
    /// The RF rate the file states: MISRC-GUI's `RF_SAMPLE_RATE` tag, else the
    /// header rate × 1000 when that is an RF rate; 0 if neither.
    pub stated_rf_hz: f64,
    /// MISRC-GUI's `RF_*` Vorbis tags are present.
    pub has_misrc_tags: bool,
    /// After a successful check: the header rate is the RF rate / 1000
    /// (MISRC-GUI's kHz convention; false: the RF rate itself, or neither).
    pub misrc: bool,
    /// After a successful check: the RF length in samples.
    pub len_samples: u64,
}

/// Read a FLAC capture's STREAMINFO, MISRC-GUI tags and real sample count
/// into `*info` and check it for an RF rate of `rf_hz` (0 = the rate the file
/// states) the way `td_source_open` does. Returns 1 when the file opens
/// (`*err_out`: what its header or tags state that does not match, one
/// warning per line, or null), 0 when it was read but cannot be decoded
/// (`*info` filled, the reason in `*err_out`), -1 when it could not be read as
/// FLAC (`*err_out`).
#[no_mangle]
pub unsafe extern "C" fn td_flac_probe(
    path: *const c_char,
    rf_hz: f64,
    info: *mut td_flac_info,
    err_out: *mut *mut c_char,
) -> c_int {
    let read = guard(err_out, None, || {
        let path = str_arg(path, "path")?;
        Ok(Some(crate::flacmeta::read_flac_info(Path::new(path))?))
    });
    let Some(meta) = read else { return -1 };
    let mut out = td_flac_info {
        header_rate: meta.sample_rate,
        header_total: meta.header_total,
        bits_per_sample: meta.bits_per_sample,
        channels: meta.channels,
        stream_total: meta.stream_total,
        stated_rf_hz: meta.stated_rf_hz(),
        has_misrc_tags: meta.tags.rf_total_samples.is_some() || meta.tags.rf_sample_rate.is_some(),
        ..Default::default()
    };
    let rate = if rf_hz > 0.0 { rf_hz } else { out.stated_rf_hz };
    let result = guard(err_out, 0, || {
        let r = meta.resolve(rate)?;
        out.len_samples = r.len;
        out.misrc = matches!(r.kind, crate::flacmeta::FlacKind::Misrc { .. });
        if !r.warnings.is_empty() && !err_out.is_null() {
            *err_out = string_out(r.warnings.join("\n"));
        }
        Ok(1)
    });
    if let Some(info) = info.as_mut() {
        *info = out;
    }
    result
}

/// Open an RF capture descriptor. `rf_hz` is the RF sample rate in Hz (2 MHz to
/// 1 GHz). The file is checked (a FLAC must decode; what its header or tags
/// state that does not match is in `td_source_warnings`) but no reader is
/// kept open: every stream opens its own. Free with `td_source_free`.
#[no_mangle]
pub unsafe extern "C" fn td_source_open(
    path: *const c_char,
    fmt: td_input_format,
    rf_hz: f64,
    err_out: *mut *mut c_char,
) -> *mut td_source {
    guard(err_out, std::ptr::null_mut(), || {
        let path = str_arg(path, "path")?;
        let source = SourceDesc::open(Path::new(path), fmt.into(), rf_hz)?;
        Ok(Box::into_raw(Box::new(td_source(source))))
    })
}

/// Length of the capture in RF samples. Raw formats: file size / sample width.
/// FLAC: the real sample count of the stream (whatever the header states; see
/// `td_flac_probe`).
#[no_mangle]
pub unsafe extern "C" fn td_source_len_samples(source: *const td_source) -> u64 {
    guard_quiet(0, || source.as_ref().map_or(0, |s| s.0.len_samples))
}

/// What the file states that does not match it (a FLAC's header or tags),
/// one warning per line; null when nothing. Free with `td_string_free`.
#[no_mangle]
pub unsafe extern "C" fn td_source_warnings(source: *const td_source) -> *mut c_char {
    guard_quiet(std::ptr::null_mut(), || match source.as_ref() {
        Some(s) if !s.0.warnings.is_empty() => string_out(s.0.warnings.join("\n")),
        _ => std::ptr::null_mut(),
    })
}

/// RF sample rate of the source in Hz.
#[no_mangle]
pub unsafe extern "C" fn td_source_rf_hz(source: *const td_source) -> f64 {
    guard_quiet(0.0, || source.as_ref().map_or(0.0, |s| s.0.rf_hz))
}

/// Release a source.
#[no_mangle]
pub unsafe extern "C" fn td_source_free(source: *mut td_source) {
    if !source.is_null() {
        guard_quiet((), || drop(Box::from_raw(source)));
    }
}

// --- Profiles and specs ------------------------------------------------------

/// JSON array of the embedded profile names, sorted (e.g. `["405_BETAMAX",...]`).
#[no_mangle]
pub extern "C" fn td_profile_names() -> *mut c_char {
    guard(std::ptr::null_mut(), std::ptr::null_mut(), || {
        Ok(string_out(serde_json::to_string(&profile_names()?)?))
    })
}

/// The decoder options JSON object (every key of resources/decoder-options.json)
/// with its defaults, and the profile-derived defaults resolved for
/// `profile` (a profile name or a profile JSON file path): `cafc`,
/// `fallback_vsync`, `field_order_action`, `fm_audio_notch`,
/// `disable_burst_hsync` and the profile tuning keys (src/tuning.rs). NULL on
/// error.
#[no_mangle]
pub unsafe extern "C" fn td_profile_defaults_json(
    profile: *const c_char,
    err_out: *mut *mut c_char,
) -> *mut c_char {
    guard(err_out, std::ptr::null_mut(), || {
        let name = str_arg(profile, "profile")?;
        let profile_json = crate::spec::load_profile_json(name)?;
        let profile: tape_decode::DecodeProfile = serde::Deserialize::deserialize(&profile_json)
            .with_context(|| format!("failed to load profile {name}"))?;
        let options = &profile.decode_options;
        let args = DecodeArgs {
            cafc: Some(options.cafc),
            fallback_vsync: Some(options.fallback_vsync),
            fm_audio_notch: Some(options.fm_audio_notch),
            disable_burst_hsync: !options.burst_hsync,
            ..DecodeArgs::default()
        };
        let mut value = serde_json::to_value(&args)?;
        value["field_order_action"] = serde_json::Value::String(
            match options.field_order_action {
                tape_decode::FieldOrderAction::Detect => "detect",
                tape_decode::FieldOrderAction::Duplicate => "duplicate",
                tape_decode::FieldOrderAction::Drop => "drop",
                tape_decode::FieldOrderAction::None => "none",
            }
            .into(),
        );
        // The profile tuning options: the profile's decoder parameters.
        for (key, v) in crate::tuning::profile_values(&profile_json) {
            value[key] = v;
        }
        // Not a decoder option: the profile's FM (HiFi) audio carriers in MHz,
        // offered by the GUI as RF notch frequencies.
        if let Some(ch) = &profile.decoder_params.fm_audio_channels {
            value["fm_audio_carriers_mhz"] =
                serde_json::json!([ch.channel_0_freq / 1e6, ch.channel_1_freq / 1e6]);
        }
        Ok(string_out(value.to_string()))
    })
}

/// Flatten a tape profile and apply the profile tuning keys from options_json.
/// Validate at the input sample rate before returning standalone JSON or NULL on error.
#[no_mangle]
pub unsafe extern "C" fn td_export_validated_profile_json(
    profile: *const c_char,
    options_json: *const c_char,
    rf_hz: f64,
    err_out: *mut *mut c_char,
) -> *mut c_char {
    guard(err_out, std::ptr::null_mut(), || {
        let args = DecodeArgs::from_json(opt_str_arg(options_json, "options_json")?)?;
        let mut json = crate::spec::load_profile_json(str_arg(profile, "profile")?)?;
        let tuned = crate::tuning::apply(&args.tuning, &mut json)?;
        let request = crate::request::build_request(&args, tuned, rf_hz / 1e6);
        tape_decode::DecoderSpec::new(&request).context("invalid decoder settings")?;
        Ok(string_out(serde_json::to_string_pretty(&json)?))
    })
}

/// Build a decoder spec. `profile_name_or_path`: an embedded profile name or a
/// path to a profile JSON file. `options_json`: a JSON object of decoder options
/// (keys as in resources/decoder-options.json; missing keys take the
/// defaults; unknown keys are an error); NULL or "" for all defaults. The RF
/// rate comes from `source` (the `input_format`/`frequency` options are
/// ignored). Construction validates everything (≈0.1 s). Free with
/// `td_spec_free`.
#[no_mangle]
pub unsafe extern "C" fn td_spec_new(
    source: *const td_source,
    profile_name_or_path: *const c_char,
    options_json: *const c_char,
    err_out: *mut *mut c_char,
) -> *mut td_spec {
    guard(err_out, std::ptr::null_mut(), || {
        let source = handle(source, "source")?;
        let profile = str_arg(profile_name_or_path, "profile")?;
        let options = opt_str_arg(options_json, "options_json")?;
        let spec = Spec::new(&source.0, profile, options)?;
        Ok(Box::into_raw(Box::new(td_spec(Arc::new(spec)))))
    })
}

/// Number of one-sided bins (including DC and Nyquist) per RF trace.
#[no_mangle]
pub extern "C" fn td_rf_bins() -> usize {
    tape_decode::DecoderSpec::RF_FFT_SIZE / 2 + 1
}

/// One spectrum session. Use from one thread at a time.
pub struct td_rf_reader {
    reader: crate::reader::DecodeReader,
    rf_hz: f64,
}

/// Open an independent reader for repeated spectrum measurements.
#[no_mangle]
pub unsafe extern "C" fn td_rf_reader_open(
    source: *const td_source,
    err_out: *mut *mut c_char,
) -> *mut td_rf_reader {
    guard(err_out, std::ptr::null_mut(), || {
        let source = &handle(source, "source")?.0;
        Ok(Box::into_raw(Box::new(td_rf_reader {
            reader: source.open_analysis_reader()?,
            rf_hz: source.rf_hz,
        })))
    })
}

/// Release the spectrum reader after its last measurement.
#[no_mangle]
pub unsafe extern "C" fn td_rf_reader_free(reader: *mut td_rf_reader) {
    if !reader.is_null() {
        guard_quiet((), || drop(Box::from_raw(reader)));
    }
}

/// Write linear gains and optional raw amplitudes to distinct arrays of
/// td_rf_bins() floats. Pass NULL for raw to reuse cached input analysis.
/// Returns -1 on error, 0 for luma only, 1 with a chroma burst path.
#[no_mangle]
pub unsafe extern "C" fn td_rf_reader_spectrum(
    session: *mut td_rf_reader,
    spec: *const td_spec,
    start: u64,
    raw: *mut f32,
    luma: *mut f32,
    burst: *mut f32,
    err_out: *mut *mut c_char,
) -> c_int {
    guard(err_out, -1, || {
        let session = handle_mut(session, "RF reader")?;
        let spec = &handle(spec, "spec")?.0;
        if session.rf_hz != spec.rf_hz || luma.is_null() || burst.is_null() {
            bail!("Invalid RF analysis arguments");
        }
        let bins = td_rf_bins();
        if !raw.is_null() {
            let reader = &mut session.reader;
            reader.seek_samples(start)?;
            let n = tape_decode::DecoderSpec::RF_FFT_SIZE;
            let mut samples = vec![0.0; (spec.info.rf_samples_per_field as usize).min(8 * n)];
            let count = reader.read(&mut samples)?;
            if count < 32 {
                bail!("Not enough RF samples at this position");
            }
            spec.spec.rf_amplitudes(&samples[..count], std::slice::from_raw_parts_mut(raw, bins));
        }
        Ok(spec.spec.rf_gains(
            std::slice::from_raw_parts_mut(luma, bins),
            std::slice::from_raw_parts_mut(burst, bins),
        ) as c_int)
    })
}

/// Release a spec.
#[no_mangle]
pub unsafe extern "C" fn td_spec_free(spec: *mut td_spec) {
    if !spec.is_null() {
        guard_quiet((), || drop(Box::from_raw(spec)));
    }
}

/// The TBC video parameters of every decode with the spec.
/// A zeroed struct for a NULL spec.
#[no_mangle]
pub unsafe extern "C" fn td_spec_video_params(spec: *const td_spec) -> td_video_params {
    let zero = td_video_params {
        system: [0; 16],
        color_system: [0; 16],
        field_width: 0,
        field_height: 0,
        sample_rate: 0.0,
        black_16b_ire: 0.0,
        white_16b_ire: 0.0,
        blanking_16b_ire: 0.0,
        colour_burst_start: 0,
        colour_burst_end: 0,
        active_video_start: 0,
        active_video_end: 0,
        rf_sample_rate: 0.0,
        field_rate: 0.0,
        rf_samples_per_field: 0,
        is_525: false,
        has_chroma: false,
        chroma_phase_continuous: false,
    };
    guard_quiet(zero, || match spec.as_ref() {
        Some(spec) => video_params(&spec.0.info, &spec.0.info.metadata),
        None => zero,
    })
}

/// A complete `.tbc.json` document: `{"fields":<fields_json_array>,
/// "pcmAudioParameters":{...},"videoParameters":{...}}` plus a newline, with the
/// parameter objects as `td_tbc_writer` writes them and
/// `numberOfSequentialFields` = the array length. `fields_json_array` is a JSON
/// array of `td_field_info_json` strings joined with "," inside "[...]"; it is
/// spliced verbatim. NULL on error.
#[no_mangle]
pub unsafe extern "C" fn td_tbc_json(
    spec: *const td_spec,
    fields_json_array: *const c_char,
    err_out: *mut *mut c_char,
) -> *mut c_char {
    guard(err_out, std::ptr::null_mut(), || {
        let spec = handle(spec, "spec")?;
        let fields = str_arg(fields_json_array, "fields_json_array")?;
        Ok(string_out(spec.0.tbc_json(fields)?))
    })
}

// --- Cancellation ------------------------------------------------------------

/// A new, untriggered cancellation flag. Free with `td_cancel_free`.
#[no_mangle]
pub extern "C" fn td_cancel_new() -> *mut td_cancel {
    Box::into_raw(Box::new(td_cancel(Cancel::default())))
}

/// Trigger the flag, for good (any thread): the streams opened with it stop,
/// and a `td_stream_next` waiting on one returns. Does not wait for them.
#[no_mangle]
pub unsafe extern "C" fn td_cancel_trigger(cancel: *const td_cancel) {
    if let Some(cancel) = cancel.as_ref() {
        guard_quiet((), || cancel.0.raise());
    }
}

/// Whether the flag is triggered.
#[no_mangle]
pub unsafe extern "C" fn td_cancel_is_triggered(cancel: *const td_cancel) -> bool {
    cancel.as_ref().is_some_and(|c| c.0.is_raised())
}

/// Release a flag. NULL is ignored.
#[no_mangle]
pub unsafe extern "C" fn td_cancel_free(cancel: *mut td_cancel) {
    if !cancel.is_null() {
        guard_quiet((), || drop(Box::from_raw(cancel)));
    }
}

// --- Streams -----------------------------------------------------------------

/// Decode `source` from RF sample `start` up to the last field with
/// `file_loc < end` (`end` 0: to the end of input), in background threads:
/// `threads` (at least 1) each for demodulating and for rendering fields. The
/// output depends neither on their number nor on `end`. It starts with the
/// first first field after the decoder locked on, up to about two fields after
/// `start`, and numbers the fields `seq_no` 1, 2, ... The decode runs up to a
/// few fields ahead of `td_stream_next`, then waits.
///
/// Returns at once: the input is opened by the decode, whose errors
/// `td_stream_next` reports. `cancel` (may be NULL) stops the stream when
/// triggered. With `secam_servo_passes` 2 on ME-SECAM the first stream of a
/// spec begins with the calibration decode (~60 fields). Free with
/// `td_stream_free`.
#[no_mangle]
pub unsafe extern "C" fn td_stream_open(
    source: *const td_source,
    spec: *const td_spec,
    start: u64,
    end: u64,
    threads: c_int,
    cancel: *const td_cancel,
    err_out: *mut *mut c_char,
) -> *mut td_stream {
    guard(err_out, std::ptr::null_mut(), || {
        let source = handle(source, "source")?;
        let spec = handle(spec, "spec")?;
        if source.0.rf_hz != spec.0.rf_hz {
            bail!(
                "the spec was built for {} Hz, the source is {} Hz",
                spec.0.rf_hz,
                source.0.rf_hz
            );
        }
        let params = StreamParams {
            start,
            end: (end != 0).then_some(end),
            threads: usize::try_from(threads).context("threads must not be negative")?,
        };
        let stream = Stream::open(&source.0, &spec.0, params, cancel.as_ref().map(|c| &c.0))?;
        Ok(Box::into_raw(Box::new(td_stream(stream))))
    })
}

/// Store the next fields, up to `max_fields`, in `out[0..n)` (caller-owned
/// array; each field is then owned by the caller and freed with
/// `td_field_free`). Waits until at least one is ready; the decoder has gone at
/// least `max_samples` RF samples on without one (0: no limit; use it to
/// notice long stretches without fields); the stream ended (`td_stream_eof`);
/// or its cancel flag is triggered. Returns n ≥ 0, or -1 when the decode failed
/// (`*err_out` set; the stream has then ended).
#[no_mangle]
pub unsafe extern "C" fn td_stream_next(
    stream: *mut td_stream,
    out: *mut *mut td_field,
    max_fields: c_int,
    max_samples: u64,
    err_out: *mut *mut c_char,
) -> c_int {
    guard(err_out, -1, || {
        let stream = handle_mut(stream, "stream")?;
        if max_fields <= 0 {
            return Ok(0);
        }
        if out.is_null() {
            bail!("out is NULL");
        }
        Ok(hand_out_fields(stream.0.next(max_fields as usize, max_samples)?, out))
    })
}

/// The RF sample decoded up to: the last field's start, or where the decoder
/// is searching when it finds none. Never decreases.
#[no_mangle]
pub unsafe extern "C" fn td_stream_position(stream: *const td_stream) -> u64 {
    guard_quiet(0, || stream.as_ref().map_or(0, |s| s.0.position()))
}

/// True once every field of the range has been returned (or the decode failed).
#[no_mangle]
pub unsafe extern "C" fn td_stream_eof(stream: *const td_stream) -> bool {
    guard_quiet(true, || stream.as_ref().is_none_or(|s| s.0.eof()))
}

/// Stop the stream and release it, without waiting for its threads: they end
/// by themselves within a field. NULL is ignored.
#[no_mangle]
pub unsafe extern "C" fn td_stream_free(stream: *mut td_stream) {
    if !stream.is_null() {
        guard_quiet((), || drop(Box::from_raw(stream)));
    }
}

// --- Fields ------------------------------------------------------------------

/// The field's metadata. A zeroed struct for NULL.
#[no_mangle]
pub unsafe extern "C" fn td_field_info(field: *const td_field) -> td_field_meta {
    guard_quiet(FieldMeta::default(), || field.as_ref().map(|f| f.0.meta()).unwrap_or_default()).into()
}

/// The field's encoded 16-bit luma, `field_width × field_height` samples in
/// line order, as a `.tbc` holds it (native endianness).
/// `*len` (if not NULL) receives the sample count. Owned by the field.
#[no_mangle]
pub unsafe extern "C" fn td_field_luma(field: *const td_field, len: *mut usize) -> *const u16 {
    guard_quiet(std::ptr::null(), || {
        let luma = field.as_ref().map_or(&[][..], |f| f.0.luma());
        if let Some(len) = len.as_mut() {
            *len = luma.len();
        }
        if luma.is_empty() {
            std::ptr::null()
        } else {
            luma.as_ptr()
        }
    })
}

/// The field's 16-bit chroma as a `_chroma.tbc` holds it
/// (same geometry as the luma), or NULL (with `*len` = 0) when the spec has no
/// chroma. Owned by the field.
#[no_mangle]
pub unsafe extern "C" fn td_field_chroma(field: *const td_field, len: *mut usize) -> *const u16 {
    guard_quiet(std::ptr::null(), || {
        let chroma = field.as_ref().and_then(|f| f.0.chroma());
        if let Some(len) = len.as_mut() {
            *len = chroma.map_or(0, <[u16]>::len);
        }
        chroma.map_or(std::ptr::null(), <[u16]>::as_ptr)
    })
}

/// Dropout run `i` (0 ≤ i < dropout_count). Returns false when `i` is out of
/// range.
#[no_mangle]
pub unsafe extern "C" fn td_field_dropout(field: *const td_field, i: usize, out: *mut td_dropout) -> bool {
    guard_quiet(false, || {
        let (Some(field), Some(out)) = (field.as_ref(), out.as_mut()) else {
            return false;
        };
        match field.0.dropout(i) {
            Some(Dropout { field_line, startx, endx }) => {
                *out = td_dropout { field_line, startx, endx };
                true
            }
            None => false,
        }
    })
}

/// The field's `.tbc.json` entry, serialized.
#[no_mangle]
pub unsafe extern "C" fn td_field_info_json(field: *const td_field) -> *mut c_char {
    guard_quiet(std::ptr::null_mut(), || match field.as_ref() {
        Some(field) => string_out(field.0.info_json()),
        None => std::ptr::null_mut(),
    })
}

/// Release a field. NULL is ignored.
#[no_mangle]
pub unsafe extern "C" fn td_field_free(field: *mut td_field) {
    if !field.is_null() {
        guard_quiet((), || drop(Box::from_raw(field)));
    }
}

// --- TBC files ---------------------------------------------------------------

/// Create `<base>.tbc`, `<base>_chroma.tbc` (if the spec has chroma) and
/// `<base>.tbc.json`, overwriting them. Close with `td_tbc_writer_free`.
#[no_mangle]
pub unsafe extern "C" fn td_tbc_writer_open(
    base: *const c_char,
    spec: *const td_spec,
    err_out: *mut *mut c_char,
) -> *mut td_tbc_writer {
    guard(err_out, std::ptr::null_mut(), || {
        let base = PathBuf::from(str_arg(base, "base")?);
        let info = &handle(spec, "spec")?.0.info;
        let writer = TbcWriter::create(&base, info.has_chroma, info.metadata.clone())?;
        Ok(Box::into_raw(Box::new(td_tbc_writer(writer))))
    })
}

/// Append a decoded field. The files are complete after every call. Returns
/// false on error.
#[no_mangle]
pub unsafe extern "C" fn td_tbc_writer_write(
    writer: *mut td_tbc_writer,
    field: *const td_field,
    err_out: *mut *mut c_char,
) -> bool {
    guard(err_out, false, || {
        handle_mut(writer, "writer")?.0.write(&handle(field, "field")?.0)?;
        Ok(true)
    })
}

/// Close the files. NULL is ignored.
#[no_mangle]
pub unsafe extern "C" fn td_tbc_writer_free(writer: *mut td_tbc_writer) {
    if !writer.is_null() {
        guard_quiet((), || drop(Box::from_raw(writer)));
    }
}

// --- Frame cache files ---------------------------------------------------------

unsafe fn slice_arg<'a, T>(ptr: *const T, len: usize) -> &'a [T] {
    if ptr.is_null() {
        &[]
    } else {
        std::slice::from_raw_parts(ptr, len)
    }
}

/// Write the one or two fields of a frame to `path`. Returns the file's size,
/// or -1 on error (nothing is left behind then).
#[no_mangle]
pub unsafe extern "C" fn td_cache_write(
    path: *const c_char,
    fields: *const td_field_view,
    count: usize,
    err_out: *mut *mut c_char,
) -> i64 {
    guard(err_out, -1, || {
        let path = str_arg(path, "path")?;
        let dropouts: Vec<Vec<Dropout>> = slice_arg(fields, count)
            .iter()
            .map(|f| {
                slice_arg(f.dropouts, f.meta.dropout_count)
                    .iter()
                    .map(|&td_dropout { field_line, startx, endx }| Dropout { field_line, startx, endx })
                    .collect()
            })
            .collect();
        let views: Vec<FieldView> = slice_arg(fields, count)
            .iter()
            .zip(&dropouts)
            .map(|(f, dropouts)| FieldView {
                meta: FieldMeta { dropout_count: dropouts.len(), ..f.meta.into() },
                luma: slice_arg(f.luma, f.luma_len),
                chroma: slice_arg(f.chroma, f.chroma_len),
                dropouts,
                info_json: if f.info_json.is_null() { b"" } else { CStr::from_ptr(f.info_json).to_bytes() },
            })
            .collect();
        Ok(cache::write_frame(Path::new(path), &views)? as i64)
    })
}

/// Read a frame back into `out[0..n)` (room for two; the fields are then owned
/// by the caller). Returns n, 1 or 2, or -1 on error.
#[no_mangle]
pub unsafe extern "C" fn td_cache_read(
    path: *const c_char,
    out: *mut *mut td_field,
    err_out: *mut *mut c_char,
) -> c_int {
    guard(err_out, -1, || {
        if out.is_null() {
            bail!("out is NULL");
        }
        Ok(hand_out_fields(cache::read_frame(Path::new(str_arg(path, "path")?))?, out))
    })
}

// --- HiFi audio (plan §4.9) -----------------------------------------------------

/// All HiFi decoder options with their defaults, as a JSON object (free with
/// `td_string_free`). Keys: `standard` ("pal"/"ntsc"), `tape_format`
/// ("vhs"/"8mm"), `audio_mode` (null = format default, "s", "ms", "d", "dms",
/// "l", "r", "sum"), `audio_rate` (Hz), `gain` (linear), `deemphasis`,
/// `expander`, `head_switch_interpolation` (bools), `doc` ("full"/"mute"/"off"),
/// `left_carrier_hz`, `right_carrier_hz`, `left_deviation_hz`,
/// `right_deviation_hz` (0 = standard), and the advanced expander/de-emphasis
/// values (`expander_gain` dB, `expander_ratio`, `expander_env_detection`
/// "peak"/"rms", `expander_attack_tau`, `expander_hold_tau`,
/// `expander_release_tau`, `expander_weighting_low_tau`,
/// `expander_weighting_high_tau`, `deemphasis_low_tau`, `deemphasis_high_tau`,
/// `nr_deemphasis_low_tau`, `nr_deemphasis_high_tau`; seconds; null = format
/// default). Unknown keys are an error in `td_hifi_open`.
#[no_mangle]
pub extern "C" fn td_hifi_defaults_json() -> *mut c_char {
    guard_quiet(std::ptr::null_mut(), || {
        string_out(tdgui_hifi::HifiOptions::default().to_json())
    })
}

/// Open a HiFi RF capture (same formats and MISRC FLAC handling as
/// `td_source_open`; `rf_hz` is the HiFi capture's rate, e.g. 5e6) for
/// decoding with `options_json` (NULL or "" = defaults; see
/// `td_hifi_defaults_json`). Output frame n is RF time n / sample rate, so a
/// capture on the same clock as the video RF needs no offset. Free with
/// `td_hifi_free`.
#[no_mangle]
pub unsafe extern "C" fn td_hifi_open(
    path: *const c_char,
    fmt: td_input_format,
    rf_hz: f64,
    options_json: *const c_char,
    err_out: *mut *mut c_char,
) -> *mut td_hifi {
    guard(err_out, std::ptr::null_mut(), || {
        let path = str_arg(path, "path")?;
        let options = if options_json.is_null() {
            tdgui_hifi::HifiOptions::default()
        } else {
            tdgui_hifi::HifiOptions::from_json(str_arg(options_json, "options_json")?)
                .context("invalid HiFi options")?
        };
        let source = SourceDesc::open(Path::new(path), fmt.into(), rf_hz)?;
        let stream = crate::hifi::open_hifi(source, &options)?;
        Ok(Box::into_raw(Box::new(td_hifi(stream))))
    })
}

/// Output sample rate in Hz (the `audio_rate` option).
#[no_mangle]
pub unsafe extern "C" fn td_hifi_sample_rate(hifi: *const td_hifi) -> f64 {
    guard_quiet(0.0, || hifi.as_ref().map_or(0.0, |h| h.0.sample_rate()))
}

/// Output channels (always 2, interleaved).
#[no_mangle]
pub unsafe extern "C" fn td_hifi_channels(hifi: *const td_hifi) -> u32 {
    guard_quiet(0, || hifi.as_ref().map_or(0, |h| h.0.channels() as u32))
}

/// Output frames covering the capture.
#[no_mangle]
pub unsafe extern "C" fn td_hifi_frames(hifi: *const td_hifi) -> i64 {
    guard_quiet(0, || hifi.as_ref().map_or(0, |h| h.0.frames()))
}

/// Read `count` interleaved stereo frames starting at `frame` into `out`
/// (2 × count floats), decoding as needed: blocks until done. Frames before 0
/// or past the end are silence. Thread-safe; any number of threads may read
/// concurrently. Decoded audio depends only on the position, never on what was
/// read before. Returns false only on invalid arguments.
#[no_mangle]
pub unsafe extern "C" fn td_hifi_read(
    hifi: *const td_hifi,
    frame: i64,
    count: i32,
    out: *mut f32,
) -> bool {
    guard_quiet(false, || {
        let (Some(h), false, true) = (hifi.as_ref(), out.is_null(), count >= 0) else {
            return false;
        };
        let out = std::slice::from_raw_parts_mut(out, count as usize * 2);
        h.0.read(frame, out);
        true
    })
}

/// Like `td_hifi_read`, but never decodes: returns true and the audio when
/// every needed block is already decoded; otherwise fills `out` with silence,
/// schedules the decode in the background and returns false.
#[no_mangle]
pub unsafe extern "C" fn td_hifi_try_read(
    hifi: *const td_hifi,
    frame: i64,
    count: i32,
    out: *mut f32,
) -> bool {
    guard_quiet(false, || {
        let (Some(h), false, true) = (hifi.as_ref(), out.is_null(), count >= 0) else {
            return false;
        };
        let out = std::slice::from_raw_parts_mut(out, count as usize * 2);
        h.0.try_read(frame, out)
    })
}

/// True when `count` frames at `frame` can be read without decoding.
#[no_mangle]
pub unsafe extern "C" fn td_hifi_is_ready(hifi: *const td_hifi, frame: i64, count: i64) -> bool {
    guard_quiet(false, || {
        hifi.as_ref()
            .is_some_and(|h| h.0.is_ready(frame, count.max(0) as usize))
    })
}

/// Start decoding `count` frames at `frame` in the background (returns at
/// once). The newest request is served first. Reads also read ahead by
/// themselves; call this after a seek to warm the cache.
#[no_mangle]
pub unsafe extern "C" fn td_hifi_prefetch(hifi: *const td_hifi, frame: i64, count: i64) {
    guard_quiet((), || {
        if let Some(h) = hifi.as_ref() {
            h.0.prefetch(frame, count.max(0) as usize);
        }
    })
}

/// Min/max overview for drawing a zoomed-out waveform; never decodes.
/// Splits `count` frames at `frame` into `bins` equal bins and writes 4 floats
/// per bin to `out` (min L, max L, min R, max R; 4 × bins floats) from an
/// overview kept for every block decoded so far (256-frame resolution; it is
/// never evicted, unlike the audio caches). Bins outside the capture are 0.
/// Bins not decoded yet are NaN and are scheduled for decoding in the
/// background; returns true when none is NaN. Use `td_hifi_try_read` when a
/// bin is shorter than 256 frames.
#[no_mangle]
pub unsafe extern "C" fn td_hifi_peaks(
    hifi: *const td_hifi,
    frame: i64,
    count: i64,
    bins: i32,
    out: *mut f32,
) -> bool {
    guard_quiet(false, || {
        let (Some(h), false, true) = (hifi.as_ref(), out.is_null(), bins > 0) else {
            return false;
        };
        let out = std::slice::from_raw_parts_mut(out.cast::<[f32; 4]>(), bins as usize);
        h.0.peaks(frame, count.max(0), bins as usize, out)
    })
}

/// Information as JSON (free with `td_string_free`): `options` (as given),
/// `audio_rate`, `frames`, `block_frames`, `carriers_hz` [L, R],
/// `deviations_hz` [L, R], `audio_mode`, `bias_hz` [L, R] (carrier offset
/// measured on the most recently decoded block), `last_error` (null if none: an RF
/// read error makes the affected block silent).
#[no_mangle]
pub unsafe extern "C" fn td_hifi_info_json(hifi: *const td_hifi) -> *mut c_char {
    guard_quiet(std::ptr::null_mut(), || {
        let Some(h) = hifi.as_ref() else {
            return std::ptr::null_mut();
        };
        let s = &h.0;
        let r = s.resolved();
        let info = serde_json::json!({
            "options": s.options(),
            "audio_rate": r.audio_rate,
            "frames": s.frames(),
            "block_frames": s.block_frames(),
            "carriers_hz": [r.afe.left_carrier, r.afe.right_carrier],
            "deviations_hz": [r.afe.left_deviation, r.afe.right_deviation],
            "audio_mode": r.audio_mode,
            "bias_hz": s.bias_hz(),
            "last_error": s.last_error(),
        });
        string_out(info.to_string())
    })
}

/// Release a HiFi decoder (waits for its background decoding to stop).
#[no_mangle]
pub unsafe extern "C" fn td_hifi_free(hifi: *mut td_hifi) {
    if !hifi.is_null() {
        guard_quiet((), || drop(Box::from_raw(hifi)));
    }
}
