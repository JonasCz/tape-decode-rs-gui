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
fn rf_spectrum() {
    unsafe {
        let file = scratch_dir("ffi-spectrum").join("tone.s16");
        let n = 2 * (td_rf_bins() - 1);
        // 5 MHz at 40 MS/s, half scale, preceded by silence to test seeking.
        let mut samples = vec![0; n];
        samples.extend((0..2 * n).map(|i| {
            (16384.0 * (std::f64::consts::TAU * (i % 8) as f64 / 8.0).sin()).round() as i16
        }));
        write_s16(&file, &samples);
        let path = CString::new(file.to_str().unwrap()).unwrap();
        let mut err = ptr::null_mut();
        let src = td_source_open(path.as_ptr(), td_input_format::TD_FORMAT_S16LE, 40e6, &mut err);
        let profile = CString::new("PAL_VHS").unwrap();
        let spec = td_spec_new(src, profile.as_ptr(), ptr::null(), &mut err);
        assert!(!spec.is_null(), "{}", take_string(err));
        let mut raw = vec![0.0; td_rf_bins()];
        let mut y = raw.clone();
        let mut c = raw.clone();
        let reader = td_rf_reader_open(src, &mut err);
        assert!(!reader.is_null(), "{}", take_string(err));
        let status = td_rf_reader_spectrum(reader, spec, n as u64, raw.as_mut_ptr(), y.as_mut_ptr(), c.as_mut_ptr(), &mut err);
        assert_eq!(status, 1);
        assert!((raw[n / 8] - 0.5).abs() < 0.0001);
        assert!(raw[n / 4] < 0.0001);
        assert!(y[n / 8] > y[n / 2] && c[n / 64] > c[n / 8]);
        let old = y[n / 8];
        let opts = CString::new(r#"{"video_lpf_extra":2000000}"#).unwrap();
        let tuned = td_spec_new(src, profile.as_ptr(), opts.as_ptr(), &mut err);
        assert!(!tuned.is_null(), "{}", take_string(err));
        assert_eq!(td_rf_reader_spectrum(reader, tuned, 0, ptr::null_mut(), y.as_mut_ptr(), c.as_mut_ptr(), &mut err), 1);
        assert!(y[n / 8] < old);
        // The same handle seeks backwards and forwards without reopening the file.
        td_source_free(src);
        std::fs::rename(&file, file.with_extension("moved")).unwrap();
        for (start, amplitude) in [(0, 0.5 * (2.0_f32 / 3.0).sqrt()), (2 * n, 0.5)] {
            assert_eq!(td_rf_reader_spectrum(reader, tuned, start as u64, raw.as_mut_ptr(),
                                            y.as_mut_ptr(), c.as_mut_ptr(), &mut err), 1);
            assert!((raw[n / 8] - amplitude).abs() < 0.0001);
        }
        td_rf_reader_free(reader);
        td_spec_free(tuned);
        td_spec_free(spec);
    }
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

        // A bad range, no threads.
        for (start, end, threads) in [(500, 400, 1), (0, 0, 0), (0, 0, -1)] {
            let mut err = ptr::null_mut();
            assert!(td_stream_open(source, spec, start, end, threads, ptr::null(), &mut err).is_null());
            td_string_free(err);
        }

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
        td_stream_free(ptr::null_mut());
        td_tbc_writer_free(ptr::null_mut());
        td_string_free(ptr::null_mut());
        assert_eq!(td_source_len_samples(ptr::null()), 0);
        let _ = std::fs::remove_dir_all(dir);
    }
}

/// Streams over noise: no fields need to come out, but every call must behave
/// (limits, cancel, the end, teardown mid-stream).
#[test]
fn streams_on_noise() {
    unsafe {
        let dir = scratch_dir("ffi-noise");
        let file = dir.join("noise.s16");
        let len = 4_000_000u64; // 5 PAL fields at 40 MHz
        write_s16(&file, &noise_s16(len as usize, 12, 3));
        let path = CString::new(file.to_str().unwrap()).unwrap();
        let mut err = ptr::null_mut();
        let source = td_source_open(path.as_ptr(), td_input_format::TD_FORMAT_S16LE, 40e6, &mut err);
        assert!(!source.is_null());
        assert_eq!(td_source_len_samples(source), len);
        let profile = CString::new("PAL_VHS").unwrap();
        let spec = td_spec_new(source, profile.as_ptr(), ptr::null(), &mut err);
        assert!(!spec.is_null(), "{}", take_string(err));
        let mut out = [ptr::null_mut::<td_field>(); 8];

        // A triggered flag stops the streams opened with it, before or after.
        let cancel = td_cancel_new();
        let running = td_stream_open(source, spec, 1_000_000, 0, 2, cancel, &mut err);
        assert!(!running.is_null());
        assert!(!td_cancel_is_triggered(cancel));
        td_cancel_trigger(cancel);
        assert!(td_cancel_is_triggered(cancel));
        let stopped = td_stream_open(source, spec, 0, 0, 2, cancel, &mut err);
        for stream in [running, stopped] {
            assert_eq!(td_stream_next(stream, out.as_mut_ptr(), 8, 0, &mut err), 0);
            assert!(!td_stream_eof(stream));
            td_stream_free(stream);
        }
        td_cancel_free(cancel);

        // To the end, in steps of at most about 500000 samples without a field;
        // the handles it was opened with may be gone.
        for threads in [1, 6] {
            let stream = td_stream_open(source, spec, 0, 0, threads, ptr::null(), &mut err);
            let mut position = 0;
            while !td_stream_eof(stream) {
                let n = td_stream_next(stream, out.as_mut_ptr(), 8, 500_000, &mut err);
                assert!(n >= 0, "{}", take_string(err));
                let now = td_stream_position(stream);
                assert!(now >= position);
                position = now;
                for f in &out[..n as usize] {
                    let mut luma_len = 0;
                    assert!(!td_field_luma(*f, &mut luma_len).is_null());
                    td_field_free(*f);
                }
            }
            td_stream_free(stream);
        }

        // Past the end: no fields.
        let stream = td_stream_open(source, spec, 10 * len, 0, 2, ptr::null(), &mut err);
        assert_eq!(td_stream_next(stream, out.as_mut_ptr(), 8, 0, &mut err), 0);
        assert!(td_stream_eof(stream));
        td_stream_free(stream);

        // Freed mid-stream, after its source and spec.
        let stream = td_stream_open(source, spec, 0, 0, 2, ptr::null(), &mut err);
        td_spec_free(spec);
        td_source_free(source);
        td_stream_free(stream);
        let _ = std::fs::remove_dir_all(dir);
    }
}

/// With `free_run` the decoder free-runs over noise from the start, one field
/// per field's worth of samples, each flagged `estimated_sync`, on the same
/// grid wherever it starts (a seek and its refining decode agree); without it,
/// noise gives no fields.
#[test]
fn free_runs_on_noise() {
    unsafe {
        let dir = scratch_dir("ffi-free-run");
        let file = dir.join("noise.s16");
        let len = 12_000_000u64; // 15 PAL fields at 40 MHz
        write_s16(&file, &noise_s16(len as usize, 12, 5));
        let path = CString::new(file.to_str().unwrap()).unwrap();
        let mut err = ptr::null_mut();
        let source = td_source_open(path.as_ptr(), td_input_format::TD_FORMAT_S16LE, 40e6, &mut err);
        assert!(!source.is_null());
        let profile = CString::new("PAL_VHS").unwrap();
        let mut out = [ptr::null_mut::<td_field>(); 8];
        let mut decode = |options: &str, start: u64| {
            let options = CString::new(options).unwrap();
            let spec = td_spec_new(source, profile.as_ptr(), options.as_ptr(), &mut err);
            assert!(!spec.is_null(), "{}", take_string(err));
            let stream = td_stream_open(source, spec, start, 0, 3, ptr::null(), &mut err);
            let mut metas = Vec::new();
            while !td_stream_eof(stream) {
                let n = td_stream_next(stream, out.as_mut_ptr(), 8, 0, &mut err);
                assert!(n >= 0, "{}", take_string(err));
                for f in &out[..n as usize] {
                    let mut luma_len = 0;
                    let luma = td_field_luma(*f, &mut luma_len);
                    metas.push((td_field_info(*f), std::slice::from_raw_parts(luma, luma_len).to_vec()));
                    td_field_free(*f);
                }
            }
            td_stream_free(stream);
            td_spec_free(spec);
            metas
        };
        let mut decodes = Vec::new();
        for start in [0, 1_234_567] {
            let with_luma = decode(r#"{"free_run": true}"#, start);
            let fields: Vec<td_field_meta> = with_luma.iter().map(|(m, _)| *m).collect();
            let expected = (len - start) / 800_000;
            eprintln!("free run from {start}: {} fields", fields.len());
            assert!(fields.len() as u64 + 3 >= expected, "{} fields of about {expected}", fields.len());
            assert!(fields.iter().all(|m| m.estimated_sync));
            // The output starts on a first field.
            assert!(fields[0].is_first_field && fields[0].file_loc < start + 1_700_000);
            // Evenly spaced, alternating.
            for pair in fields.windows(2) {
                let step = pair[1].file_loc - pair[0].file_loc;
                assert!((790_000..=810_000).contains(&step), "step {step}");
                assert_ne!(pair[0].is_first_field, pair[1].is_first_field);
            }
            decodes.push(with_luma);
            let fields = decode(r#"{"free_run": false}"#, start);
            eprintln!("no free run from {start}: {} fields", fields.len());
            assert!(fields.is_empty());
        }
        // The later start's fields are the earlier's, after its first one
        // (whose input began elsewhere).
        let (early, late) = (&decodes[0], &decodes[1]);
        let mut compared = 0;
        for (meta, luma) in &late[1..] {
            let same = early.iter().find(|(m, _)| m.file_loc == meta.file_loc);
            let (other, other_luma) = same.unwrap_or_else(|| panic!("no field at {} from 0", meta.file_loc));
            assert_eq!(other.is_first_field, meta.is_first_field);
            assert!(other_luma == luma, "field at {} differs", meta.file_loc);
            compared += 1;
        }
        assert!(compared >= 10);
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
