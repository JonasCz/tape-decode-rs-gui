//! Damaged vertical intervals (`vsync_tracking`, `first_line_vsync`), on a
//! synthetic PAL VHS luma signal whose fields are where they should be.

use std::f64::consts::TAU;
use std::sync::Arc;

use super::scratch_dir;
use crate::field::FieldMeta;
use crate::source::{InputFormat, SourceDesc};
use crate::spec::Spec;
use crate::stream::{Stream, StreamParams};

const RF_HZ: f64 = 20e6;
const LINE: usize = 1280;
const HALF: usize = LINE / 2;
/// Half lines in a field.
const FIELD: usize = 625;
/// The first broad pulse of field 0.
const START: usize = 40 * HALF;

/// `fields` fields of RF. In `noise(field)`, half lines from the first broad
/// pulse on, the signal is weak, under noise.
fn rf(fields: usize, noise: impl Fn(usize) -> std::ops::Range<i64>) -> Vec<i16> {
    let us = |t: f64| (t * RF_HZ / 1e6) as usize;
    let half_lines = START / HALF + fields * FIELD;
    let mut ire = vec![0f64; half_lines * HALF];
    let mut noisy = vec![false; half_lines];
    for h in 0..half_lines {
        let since = h as i64 - (START / HALF) as i64;
        let (field, at) = (since.div_euclid(FIELD as i64), since.rem_euclid(FIELD as i64));
        let out = &mut ire[h * HALF..(h + 1) * HALF];
        // The broad pulses of the first fields start on a line.
        let on_line = since.rem_euclid(2) == 0;
        let sync = match at {
            0..5 => us(27.3),
            5..10 => us(2.35),
            _ if at >= FIELD as i64 - 5 => us(2.35),
            _ if on_line => us(4.7),
            _ => 0,
        };
        out[..sync].fill(-43.0);
        if (45..FIELD as i64 - 5).contains(&at) {
            let (a, b) = if on_line { (us(10.5), HALF) } else { (0, HALF - us(1.5)) };
            for (x, v) in out[a..b].iter_mut().enumerate() {
                *v = 12.0 + 25.0 * ((x / 60 + h / 30) % 3) as f64;
            }
        }
        // (the noise before a field's first broad pulse is in the field before)
        noisy[h] = [field, field + 1].into_iter().filter(|&f| f >= 0).any(|f| {
            noise(f as usize).contains(&(since - f * FIELD as i64))
        });
    }
    let (mut phase, mut seed) = (0f64, 0x2545_f491_4f6c_dd1du64);
    ire.iter()
        .enumerate()
        .map(|(i, v)| {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            let random = (seed >> 40) as f64 / (1u64 << 24) as f64 - 0.5;
            phase = (phase + TAU * (4.1e6 + 7e3 * v) / RF_HZ) % TAU;
            let carrier = if noisy[i / HALF] { 2500.0 } else { 9000.0 } * phase.sin();
            (carrier + 6000.0 * random * if noisy[i / HALF] { 2.0 } else { 0.1 }) as i16
        })
        .collect()
}

fn decode(name: &str, samples: &[i16], options: &str) -> Vec<(FieldMeta, Vec<u16>)> {
    let dir = scratch_dir(name);
    let file = dir.join("rf.s16");
    std::fs::write(&file, samples.iter().flat_map(|v| v.to_le_bytes()).collect::<Vec<u8>>()).unwrap();
    let source = SourceDesc::open(&file, InputFormat::S16Le, RF_HZ).unwrap();
    let spec = Arc::new(Spec::new(&source, "PAL_VHS", Some(options)).unwrap());
    let mut stream = Stream::open(&source, &spec, StreamParams { start: 0, end: None, threads: 3 }, None).unwrap();
    let mut fields = Vec::new();
    while !stream.eof() {
        fields.extend(stream.next(8, 0).unwrap().iter().map(|f| (f.meta(), f.luma().to_vec())));
    }
    drop(stream);
    let _ = std::fs::remove_dir_all(dir);
    fields
}

/// How many fields are not where the same field of the undamaged signal is, or
/// of the other order; the first `settle` are not looked at.
fn misplaced(clean: &[(FieldMeta, Vec<u16>)], fields: &[(FieldMeta, Vec<u16>)], settle: usize) -> usize {
    assert!(fields.len() + 3 >= clean.len(), "{} fields of {}", fields.len(), clean.len());
    fields
        .iter()
        .skip(settle)
        .filter(|(m, _)| {
            !clean.iter().any(|(c, _)| {
                c.is_first_field == m.is_first_field && c.file_loc.abs_diff(m.file_loc) < LINE as u64 / 4
            })
        })
        .count()
}

const FIELDS: usize = 50;

#[test]
fn clean_vertical_intervals_are_left_alone() {
    let samples = rf(FIELDS, |_| 0..0);
    let without = decode("vsync-clean-off", &samples, r#"{"vsync_tracking": false}"#);
    assert!(without.len() > FIELDS - 5 && without.iter().all(|(m, _)| !m.estimated_sync));
    for options in ["{}", r#"{"first_line_vsync": true}"#, r#"{"first_line_vsync": true, "vsync_tracking": false}"#] {
        let with = decode("vsync-clean-on", &samples, options);
        assert_eq!(with.len(), without.len());
        for ((a, a_luma), (b, b_luma)) in with.iter().zip(&without) {
            assert!(a.file_loc == b.file_loc && a.is_first_field == b.is_first_field && a_luma == b_luma, "{options}");
        }
    }
}

/// Noise up to the middle of the broad pulses.
#[test]
fn tracks_the_rest_of_a_vertical_interval() {
    let clean = decode("vsync-ref", &rf(FIELDS, |_| 0..0), "{}");
    let damaged = rf(FIELDS, |field| -14..2 + (field % 3) as i64 / 2);
    let fields = decode("vsync-damaged", &damaged, "{}");
    assert_eq!(misplaced(&clean, &fields, 4), 0);
    assert!(fields.iter().all(|(m, _)| !m.is_duplicate_field));
}

/// A blank stretch after fields with sync: the decoder free-runs through it,
/// also with `fallback_vsync` and without any sync pulse.
#[test]
fn free_runs_through_blank_tape() {
    const BLANK: usize = 40;
    let clean = rf(BLANK + 40, |_| 0..0);
    let blank = START + 20 * FIELD * HALF + 100 * HALF..START + (20 + BLANK) * FIELD * HALF + 100 * HALF;
    let field = (FIELD * HALF) as u64;
    for noise in [false, true] {
        for options in ["{}", r#"{"fallback_vsync": true}"#, r#"{"vsync_tracking": false}"#] {
            let mut samples = clean.clone();
            let mut seed = 0x9e37_79b9_7f4a_7c15u64;
            for i in blank.clone() {
                seed ^= seed << 13;
                seed ^= seed >> 7;
                seed ^= seed << 17;
                // Only noise, or the carrier alone at the blanking level.
                samples[i] = if noise {
                    (seed >> 53) as i16 - 1024
                } else {
                    (9000.0 * (TAU * 4.1e6 / RF_HZ * i as f64).sin()) as i16
                };
            }
            let fields = decode("vsync-blank", &samples, options);
            let widest =
                fields.windows(2).map(|p| p[1].0.file_loc.saturating_sub(p[0].0.file_loc)).max().unwrap();
            let what = format!("noise {noise} {options}: {} fields, widest gap {widest}", fields.len());
            eprintln!("{what}");
            assert!(fields.len().abs_diff(BLANK + 40) <= 6, "{what}");
            assert!(widest < 4 * field, "{what}");
            // The fields after it are found by their sync again.
            assert!(fields.iter().rev().take(8).all(|(m, _)| !m.estimated_sync), "{what}");
        }
    }
}

/// Nothing of the vertical sync is left: only the picture tells.
#[test]
fn places_fields_by_their_first_line() {
    let clean = decode("vsync-ref-line", &rf(FIELDS, |_| 0..0), "{}");
    let damaged = rf(FIELDS, |_| -6..10);
    for options in [r#"{"first_line_vsync": true}"#, r#"{"first_line_vsync": true, "vsync_tracking": false}"#] {
        let fields = decode("vsync-line", &damaged, options);
        assert_eq!(misplaced(&clean, &fields, 4), 0, "{options}");
        assert!(fields.iter().skip(4).all(|(m, _)| !m.is_duplicate_field && !m.estimated_sync), "{options}");
    }
}
