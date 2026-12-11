//! C ABI smoke tests on synthetic input (no sample data needed).

use std::ffi::{c_char, CStr, CString};
use std::ptr;

use super::{noise_s16, scratch_dir, write_s16};
use crate::ffi::*;

unsafe fn take_string(s: *mut c_char) -> String {
    assert!(!s.is_null());
    let text = CStr::from_ptr(s).to_str().unwrap().to_string();
    td_string_free(s);
    text
}

#[test]
fn format_guess() {
    unsafe {
        let mut fmt = td_input_format::TD_FORMAT_U8;
        let mut hz = -1.0;
        let path = CString::new("/caps/video_rf_12-bit_40msps.flac").unwrap();
        assert!(td_format_guess(path.as_ptr(), &mut fmt, &mut hz));
        assert_eq!(fmt, td_input_format::TD_FORMAT_FLAC);
        assert_eq!(hz, 40e6);
        let path = CString::new("tape.s16").unwrap();
        assert!(td_format_guess(path.as_ptr(), &mut fmt, &mut hz));
        assert_eq!((fmt, hz), (td_input_format::TD_FORMAT_S16LE, 0.0));
        let path = CString::new("readme.txt").unwrap();
        assert!(!td_format_guess(path.as_ptr(), ptr::null_mut(), ptr::null_mut()));
        assert!(!td_format_guess(ptr::null(), ptr::null_mut(), ptr::null_mut()));
    }
}

#[test]
fn profiles_and_specs() {
    unsafe {
        let names: Vec<String> = serde_json::from_str(&take_string(td_profile_names())).unwrap();
        assert_eq!(names.len(), 52);
        assert!(names.iter().any(|n| n == "PAL_VHS"));

        let profile = CString::new("NTSC_VHS").unwrap();
        let mut err = ptr::null_mut();
        let mut defaults: serde_json::Value =
            serde_json::from_str(&take_string(td_profile_defaults_json(profile.as_ptr(), &mut err)))
                .unwrap();
        assert!(err.is_null());
        assert!(defaults["cafc"].is_boolean());
        assert!(defaults["field_order_action"].is_string());
        assert_eq!(defaults["sharpness"], 0);
        assert!(defaults["video_lpf_order"].is_u64() && defaults["video_lpf_freq"].is_f64());
        // The resolved defaults are themselves valid options (once the extra
        // profile facts are taken out).
        defaults.as_object_mut().unwrap().remove("fm_audio_carriers_mhz");
        crate::options::DecodeArgs::from_json(Some(&defaults.to_string())).unwrap();

        let bad = CString::new("NO_SUCH_PROFILE").unwrap();
        assert!(td_profile_defaults_json(bad.as_ptr(), &mut err).is_null());
        assert!(take_string(err).contains("unknown profile"));
    }
}

#[test]
fn errors_are_reported() {
    unsafe {
        let mut err = ptr::null_mut();
        let path = CString::new("/nonexistent/capture.u8").unwrap();
        let source = td_source_open(path.as_ptr(), td_input_format::TD_FORMAT_U8, 28e6, &mut err);
        assert!(source.is_null());
        assert!(take_string(err).contains("failed to open input"));
        // NULL err_out is allowed.
        assert!(td_source_open(path.as_ptr(), td_input_format::TD_FORMAT_U8, 28e6, ptr::null_mut()).is_null());

        let dir = scratch_dir("ffi-errors");
        let file = dir.join("x.u8");
        std::fs::write(&file, vec![128u8; 1000]).unwrap();
        let path = CString::new(file.to_str().unwrap()).unwrap();
        let mut err = ptr::null_mut();
        assert!(td_source_open(path.as_ptr(), td_input_format::TD_FORMAT_U8, 1e3, &mut err).is_null());
        assert!(take_string(err).contains("2 to 1000 MHz"));
        let source = td_source_open(path.as_ptr(), td_input_format::TD_FORMAT_U8, 28.636e6, &mut err);
        assert!(!source.is_null());
        assert_eq!(td_source_len_samples(source), 1000);

        let profile = CString::new("NTSC_VHS").unwrap();
        let options = CString::new(r#"{"no_such_option": true}"#).unwrap();
        let mut err = ptr::null_mut();
        assert!(td_spec_new(source, profile.as_ptr(), options.as_ptr(), &mut err).is_null());
        assert!(take_string(err).contains("no_such_option"));
        let options = CString::new(r#"{"frequency": 1e9}"#).unwrap(); // ignored
        let spec = td_spec_new(source, profile.as_ptr(), options.as_ptr(), &mut err);
        assert!(!spec.is_null());
        let params = td_spec_video_params(spec);
        assert_eq!(CStr::from_ptr(params.system.as_ptr()).to_str().unwrap(), "NTSC");
        assert!(params.is_525 && params.has_chroma);
        assert_eq!(params.rf_sample_rate, 28.636e6);

        // A FLAC that is not one.
        let mut err = ptr::null_mut();
        assert!(td_source_open(path.as_ptr(), td_input_format::TD_FORMAT_FLAC, 40e6, &mut err).is_null());
        assert!(take_string(err).contains("FLAC"));

        // Bad export ranges.
        let mut err = ptr::null_mut();
        assert!(td_export_open(source, spec, 500, 400, 0, 0, &mut err).is_null());
        td_string_free(err);
        let mut err = ptr::null_mut();
        assert!(td_export_open(source, spec, 0, 0, 2, 0, &mut err).is_null());
        td_string_free(err);

        // tbc json
        let fields = CString::new("not json").unwrap();
        let mut err = ptr::null_mut();
        assert!(td_tbc_json(spec, fields.as_ptr(), &mut err).is_null());
        td_string_free(err);

        td_spec_free(spec);
        td_source_free(source);
        // NULLs are harmless.
        td_spec_free(ptr::null_mut());
        td_source_free(ptr::null_mut());
        td_field_free(ptr::null_mut());
        td_session_free(ptr::null_mut());
        td_export_free(ptr::null_mut());
        td_string_free(ptr::null_mut());
        assert_eq!(td_source_len_samples(ptr::null()), 0);
        let _ = std::fs::remove_dir_all(dir);
    }
}

/// Sessions and exports over noise: no fields need to come out, but every call
/// must behave (limits, cancel, EOF, teardown mid-stream).
#[test]
fn sessions_and_exports_on_noise() {
    unsafe {
        let dir = scratch_dir("ffi-noise");
        let file = dir.join("noise.s16");
        let len = 4_000_000usize; // 5 PAL fields at 40 MHz
        write_s16(&file, &noise_s16(len, 12, 3));
        let path = CString::new(file.to_str().unwrap()).unwrap();
        let mut err = ptr::null_mut();
        let source = td_source_open(path.as_ptr(), td_input_format::TD_FORMAT_S16LE, 40e6, &mut err);
        assert!(!source.is_null());
        assert_eq!(td_source_len_samples(source), len as u64);
        let profile = CString::new("PAL_VHS").unwrap();
        let spec = td_spec_new(source, profile.as_ptr(), ptr::null(), &mut err);
        assert!(!spec.is_null(), "{}", take_string(err));

        let cancel = td_cancel_new();
        let mut out = [ptr::null_mut::<td_field>(); 8];

        // A triggered cancel returns at once.
        let session = td_session_open(source, spec, 1_000_000, &mut err);
        assert!(!session.is_null());
        let start = td_session_position(session);
        assert!(start <= 1_000_000);
        td_cancel_trigger(cancel);
        assert!(td_cancel_is_triggered(cancel));
        assert_eq!(td_session_next(session, out.as_mut_ptr(), 8, 0, cancel, &mut err), 0);
        assert_eq!(td_session_position(session), start);
        td_cancel_reset(cancel);

        // The sample budget bounds one call.
        let mut total = 0;
        let n = td_session_next(session, out.as_mut_ptr(), 8, 500_000, cancel, &mut err);
        assert!(n >= 0);
        assert!(td_session_position(session) >= start + 500_000 || td_session_eof(session));
        total += n;
        for f in &out[..n as usize] {
            td_field_free(*f);
        }
        // Run to the end.
        while !td_session_eof(session) {
            let n = td_session_next(session, out.as_mut_ptr(), 8, 0, ptr::null(), &mut err);
            assert!(n >= 0);
            for f in &out[..n as usize] {
                let info = td_field_info(*f);
                assert!(info.seq_no >= 1);
                let mut luma_len = 0;
                assert!(!td_field_luma(*f, &mut luma_len).is_null());
                td_field_free(*f);
            }
            total += n;
        }
        assert!(total >= 0);
        td_session_free(session);

        // Session past the end: EOF without fields.
        let session = td_session_open(source, spec, 10 * len as u64, &mut err);
        assert!(!session.is_null());
        assert_eq!(td_session_next(session, out.as_mut_ptr(), 8, 0, ptr::null(), &mut err), 0);
        assert!(td_session_eof(session));
        td_session_free(session);

        // Exports: serial and MT to the end, then one freed mid-stream.
        for threads in [0, 2] {
            let export = td_export_open(source, spec, 0, 0, threads, 1, &mut err);
            assert!(!export.is_null());
            loop {
                let n = td_export_next(export, out.as_mut_ptr(), 8, ptr::null(), &mut err);
                assert!(n >= 0, "{}", take_string(err));
                for f in &out[..n as usize] {
                    td_field_free(*f);
                }
                if n == 0 && td_export_eof(export) {
                    break;
                }
            }
            td_export_free(export);
        }
        let export = td_export_open(source, spec, 0, 0, 2, 1, &mut err);
        td_cancel_trigger(cancel);
        let n = td_export_next(export, out.as_mut_ptr(), 8, cancel, &mut err);
        assert!(n >= 0);
        for f in &out[..n as usize] {
            td_field_free(*f);
        }
        td_export_free(export);

        td_cancel_free(cancel);
        td_spec_free(spec);
        td_source_free(source);
        let _ = std::fs::remove_dir_all(dir);
    }
}

#[test]
fn header_compiles_as_c_and_cpp() {
    let header = concat!(env!("CARGO_MANIFEST_DIR"), "/include/tdgui_core.h");
    for (compiler, args) in [
        ("cc", &["-std=c11", "-Wall", "-Werror", "-fsyntax-only", "-x", "c"][..]),
        ("c++", &["-std=c++17", "-Wall", "-Werror", "-fsyntax-only", "-x", "c++"][..]),
    ] {
        match std::process::Command::new(compiler).args(args).arg(header).status() {
            Ok(status) => assert!(status.success(), "{compiler} rejects the header"),
            Err(_) => eprintln!("SKIP: {compiler} not found"),
        }
    }
}

#[test]
fn flac_probe() {
    use crate::flacmeta::synth::flac_bytes;
    let dir = scratch_dir("ffi-flac");
    let samples: Vec<i32> = (0..10_000).map(|i| (i % 200) - 100).collect();
    let tagged = dir.join("tagged.flac");
    std::fs::write(
        &tagged,
        flac_bytes(40_000, 8, &samples, 4096, 10, &["RF_TOTAL_SAMPLES=10000", "RF_SAMPLE_RATE=40000000"]),
    )
    .unwrap();
    let real = dir.join("real.flac");
    std::fs::write(
        &real,
        flac_bytes(40_000, 8, &samples, 4096, 10_000, &["RF_TOTAL_SAMPLES=10000", "RF_SAMPLE_RATE=40000000"]),
    )
    .unwrap();
    let wrong = dir.join("wrong.flac");
    std::fs::write(
        &wrong,
        flac_bytes(40_000, 8, &samples, 4096, 77, &["RF_TOTAL_SAMPLES=10000", "RF_SAMPLE_RATE=40000000"]),
    )
    .unwrap();
    let not_flac = dir.join("x.flac");
    std::fs::write(&not_flac, b"RIFF....").unwrap();
    unsafe {
        let mut info = td_flac_info::default();
        let mut err = ptr::null_mut();
        let p = CString::new(tagged.to_str().unwrap()).unwrap();
        // 0 = the rate the file states.
        assert_eq!(td_flac_probe(p.as_ptr(), 0.0, &mut info, &mut err), 1);
        assert!(err.is_null());
        assert_eq!((info.header_rate, info.header_total, info.stream_total), (40_000, 10, 10_000));
        assert_eq!((info.stated_rf_hz, info.has_misrc_tags, info.misrc, info.len_samples), (40e6, true, true, 10_000));
        // Another rate: opens, with a warning.
        assert_eq!(td_flac_probe(p.as_ptr(), 20e6, &mut info, &mut err), 1);
        assert!(take_string(err).contains("RF_SAMPLE_RATE tag in the file states 40 MHz"));
        let source = td_source_open(p.as_ptr(), td_input_format::TD_FORMAT_FLAC, 40e6, ptr::null_mut());
        assert_eq!(td_source_len_samples(source), 10_000);
        assert!(td_source_warnings(source).is_null());
        td_source_free(source);

        // FLAC-Chop shape: tags plus the real count in the header.
        let p = CString::new(real.to_str().unwrap()).unwrap();
        let mut err = ptr::null_mut();
        assert_eq!(td_flac_probe(p.as_ptr(), 40e6, &mut info, &mut err), 1);
        assert!(err.is_null());
        assert_eq!((info.header_total, info.stream_total, info.len_samples), (10_000, 10_000, 10_000));
        let source = td_source_open(p.as_ptr(), td_input_format::TD_FORMAT_FLAC, 40e6, ptr::null_mut());
        assert_eq!(td_source_len_samples(source), 10_000);
        td_source_free(source);

        // A wrong header total: opens with the stream's count, and a warning.
        let p = CString::new(wrong.to_str().unwrap()).unwrap();
        let mut err = ptr::null_mut();
        assert_eq!(td_flac_probe(p.as_ptr(), 40e6, &mut info, &mut err), 1);
        assert_eq!((info.stream_total, info.len_samples), (10_000, 10_000));
        assert!(take_string(err).contains("states 77 samples"));
        let mut err = ptr::null_mut();
        let source = td_source_open(p.as_ptr(), td_input_format::TD_FORMAT_FLAC, 40e6, &mut err);
        assert!(!source.is_null() && err.is_null());
        assert_eq!(td_source_len_samples(source), 10_000);
        assert!(take_string(td_source_warnings(source)).contains("states 77 samples"));
        td_source_free(source);

        let p = CString::new(not_flac.to_str().unwrap()).unwrap();
        let mut err = ptr::null_mut();
        assert_eq!(td_flac_probe(p.as_ptr(), 40e6, &mut info, &mut err), -1);
        assert!(take_string(err).contains("not a FLAC file"));
    }
    let _ = std::fs::remove_dir_all(dir);
}
