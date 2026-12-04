// UPSTREAM-PROVENANCE (tdgui; stripped by scripts/upstream-diff.sh)
// Upstream: third_party/tape-decode-rs/crates/tape-decode/src/decode/mod.rs
// Upstream commit: a2206f011e35135526e9cb42c01570e5eb7ed42c
// Local changes (each marked `// LOCAL:`):
//   - DERIVED, not a copy: `Decoder::metadata` (decode/mod.rs:1618-1662) with
//     its helpers `hz_to_output_scalar`, `usectooutpx`, `BADJ`, plus the output
//     scale / line count of decode/field.rs:773 and :803-811, re-expressed over
//     the public `DecodeRequest` instead of the crate-private `DecoderSpec`
//     fields, so the TBC video parameters are known before any field decodes.
//   - Raw f32 export is never requested, so the hertz mapping is omitted.
//   - Checked against `Decoder::metadata()` by the golden tests; re-check by
//     hand on every bump (scripts/upstream-diff.sh lists this file as derived).
// See docs/UPSTREAM.md.
// END-PROVENANCE
//! The `DecoderMetadata` a decoder reports once it has decoded a field,
//! computed from the request alone.

use tape_decode::{ColorSystem, DecodeRequest, DecoderMetadata, LineSystem};

const BADJ: f64 = -1.4;

fn iretohz(ire0: f32, hz_ire: f32, ire: f32) -> f32 {
    ire0 + (hz_ire * ire)
}

/// `DecoderMetadata` for `request` (rf_export_raw_tbc must be false).
pub fn metadata_for_request(request: &DecodeRequest) -> DecoderMetadata {
    let sys = &request.decode_profile.sys_params;
    let decoder_params = &request.decode_profile.decoder_params;
    // decode/field.rs: the output scale and line count of every field.
    let out_scale = if sys.frame_lines == LineSystem::Line525 {
        f64::from(0xC800 - 0x0400) / (100.0 - f64::from(sys.vsync_ire))
    } else {
        f64::from(0xD300 - 0x0100) / (100.0 - f64::from(sys.vsync_ire))
    };
    let outlinecount = (sys.frame_lines.line_count() / 2) + 1;
    // spec.rs: black pedestal and colour system as the spec stores them.
    let black_ire = if sys.frame_lines == LineSystem::Line525 && !request.ntscj {
        7.5
    } else {
        0.0
    };
    let color_system = if decoder_params.is_composite_color {
        ColorSystem::Monochrome
    } else {
        sys.color_system
    };
    let tbc_sample_rate = sys.outlinelen as f64 * 1e6 / sys.line_period;

    let hz_to_output_scalar = |input: f64| {
        let mut reduced = (input - f64::from(sys.ire0)) / f64::from(sys.hz_ire);
        reduced -= f64::from(sys.vsync_ire);
        (((reduced * out_scale) + sys.output_zero as f64).clamp(0.0, 65535.0) + 0.5) as u16 as f64
    };
    let code_of_ire = |ire: f32| hz_to_output_scalar(f64::from(iretohz(sys.ire0, sys.hz_ire, ire)));
    let black = code_of_ire(black_ire as f32) * (1.0 - request.level_adjust as f64);
    let white = code_of_ire(100.0) * (1.0 + request.level_adjust as f64);
    let blanking = code_of_ire(0.0);
    let to_sample = |us: f64| (us * tbc_sample_rate / 1e6 + BADJ).round_ties_even() as i64;
    let system = match (sys.frame_lines, color_system) {
        (LineSystem::Line525, ColorSystem::Pal) => "PAL-M",
        (LineSystem::Line525, _) => "NTSC",
        _ => "PAL",
    };
    DecoderMetadata {
        system,
        field_width: sys.outlinelen,
        sample_rate: tbc_sample_rate,
        black_16b_ire: black,
        white_16b_ire: white,
        blanking_16b_ire: blanking,
        field_height: outlinecount,
        colour_burst_start: to_sample(sys.color_burst_us[0]),
        colour_burst_end: to_sample(sys.color_burst_us[1]),
        active_video_start: to_sample(sys.active_video_us[0]),
        active_video_end: to_sample(sys.active_video_us[1]),
    }
}
