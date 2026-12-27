//! Building the decoder's request from the options and the profile.

use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;

use anyhow::Result;
use serde::{Deserialize, Serialize};

use crate::options::DecodeArgs;
use crate::reader::DecodeReader;
use crate::serial::decode_serial;
use tape_decode::{
    DecodeProfile, DecodeRequest, Decoder, DecoderSpec, FieldOrderAction, Ire0Adjust, NotchFilter,
    WowInterpolation,
};

pub(crate) const DEFAULT_THRESHOLD_P_DDD: f32 = 0.18;
pub(crate) const DEFAULT_HYSTERESIS: f32 = 1.25;
/// Fields the SECAM carrier servo calibration pass decodes at most.
const SECAM_CALIBRATION_FIELDS: usize = 60;

#[derive(Clone, Copy, Debug, Deserialize, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum CliFieldOrderAction {
    Detect,
    Duplicate,
    Drop,
    None,
}

impl From<CliFieldOrderAction> for FieldOrderAction {
    fn from(value: CliFieldOrderAction) -> Self {
        match value {
            CliFieldOrderAction::Detect => FieldOrderAction::Detect,
            CliFieldOrderAction::Duplicate => FieldOrderAction::Duplicate,
            CliFieldOrderAction::Drop => FieldOrderAction::Drop,
            CliFieldOrderAction::None => FieldOrderAction::None,
        }
    }
}

#[derive(Clone, Copy, Debug, Deserialize, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum CliWowInterpolation {
    Linear,
    Quadratic,
    Cubic,
}

impl From<CliWowInterpolation> for WowInterpolation {
    fn from(value: CliWowInterpolation) -> Self {
        match value {
            CliWowInterpolation::Linear => WowInterpolation::Linear,
            CliWowInterpolation::Quadratic => WowInterpolation::Quadratic,
            CliWowInterpolation::Cubic => WowInterpolation::Cubic,
        }
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq, Deserialize, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum CliIre0AdjustMode {
    /// Set the black level from each field's back porch level.
    Backporch,
    /// Scale the levels from each field's sync tip to back porch distance, which corrects AGC errors on second-generation tapes.
    Hsync,
}

#[derive(Clone, Copy, Debug, Deserialize, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum CliSampleFormat {
    /// Unsigned 8-bit samples.
    U8,
    /// Signed 8-bit samples.
    S8,
    /// Signed little-endian 16-bit samples.
    S16LE,
    /// Unsigned little-endian 16-bit samples.
    U16LE,
    /// Little-endian 32-bit float samples.
    F32LE,
    /// Mono FLAC stream (decoded to its native bit depth).
    Flac,
}

/// The request for `profile` with the options `cli`, at an RF rate of
/// `inputfreq` MHz.
pub fn build_request(cli: &DecodeArgs, profile: DecodeProfile, inputfreq: f64) -> DecodeRequest {
    DecodeRequest {
        inputfreq,

        chroma_trap: cli.chroma_trap,
        sharpness: cli.sharpness,
        notch: cli.notch.map(|freq| NotchFilter {
            freq,
            q: cli.notch_q,
        }),
        dod_threshold_p: cli.dod_threshold_p,
        dod_threshold_a: cli.dod_threshold_a,
        dod_hysteresis: cli.dod_hysteresis,
        track_phase: cli.track_phase,
        high_boost: cli.high_boost,
        video_disable_diff_demod: cli.disable_diff_demod,
        fm_audio_notch: cli
            .fm_audio_notch
            .unwrap_or(profile.decode_options.fm_audio_notch),
        disable_comb: cli.no_comb,
        skip_chroma: cli.skip_chroma,
        video_nldeemp_enabled: cli.nldeemp,
        subdeemp: cli.subdeemp,
        y_comb: cli.y_comb,
        cafc: cli.cafc.unwrap_or(profile.decode_options.cafc),
        rf_disable_right_hsync: cli.disable_right_hsync,
        fallback_vsync: cli
            .fallback_vsync
            .unwrap_or(profile.decode_options.fallback_vsync),
        rf_relaxed_line0: cli.relaxed_line0,
        rf_free_run: cli.free_run,
        rf_vsync_tracking: cli.vsync_tracking,
        rf_first_line_vsync: cli.first_line_vsync,
        rf_field_order_confidence: cli.field_order_confidence.clamp(0, 100),
        rf_saved_levels: cli.use_saved_levels,
        rf_skip_hsync_refine: cli.skip_hsync_refine,
        rf_export_raw_tbc: false,
        rf_ire0_adjust: {
            let modes = cli.ire0_adjust.as_deref().unwrap_or_default();
            Ire0Adjust {
                backporch: modes.contains(&CliIre0AdjustMode::Backporch),
                hsync: modes.contains(&CliIre0AdjustMode::Hsync),
            }
        },
        rf_detect_chroma_track_phase: cli.detect_chroma_track_phase,
        rf_enable_color_killer: cli.enable_color_killer,
        rf_disable_burst_hsync: cli.disable_burst_hsync || !profile.decode_options.burst_hsync,
        rf_disable_phase_correction: cli.disable_phase_correction,
        rf_secam_carrier_servo: cli.secam_servo_passes >= 1,
        secam_lo_trim: cli.secam_lo_trim,
        cti_mix: cli.cti_mix,
        cti_width: cli.cti_width,

        wow_level_adjust_smoothing: cli.wow_level_adjust_smoothing,
        wow_interpolation_method: cli.wow_interpolation_method.into(),

        field_order_action: cli
            .field_order_action
            .map(FieldOrderAction::from)
            .unwrap_or(profile.decode_options.field_order_action),
        level_adjust: cli.level_adjust,
        do_dod: !cli.no_dod,
        decode_profile: profile,
        ntscj: cli.ntscj,
    }
}

/// Whether the ME-SECAM carrier servo gets a calibration pass.
pub fn wants_secam_calibration(cli: &DecodeArgs, request: &DecodeRequest, spec: &DecoderSpec) -> bool {
    cli.secam_servo_passes == 2 && request.secam_lo_trim.is_none() && spec.chroma_phase_continuous()
}

/// The ME-SECAM calibration pass: decode up to [`SECAM_CALIBRATION_FIELDS`]
/// fields from `start`, discarding the pictures, and seed the decoder with the
/// carrier trim the servo converged to. `spec` is what `request` makes, and
/// what is returned without a usable measurement.
pub fn calibrate_secam(
    request: &DecodeRequest,
    spec: &Arc<DecoderSpec>,
    reader: &mut DecodeReader,
    start: u64,
    stop: &AtomicBool,
) -> Result<Arc<DecoderSpec>> {
    let calibration = Arc::new(DecoderSpec::new(&DecodeRequest {
        do_dod: false,
        // Fields placed without sync would only blur the measurement.
        rf_free_run: false,
        ..request.clone()
    })?);
    let mut decoder = Decoder::new(Arc::clone(&calibration), start);
    let mut decoded = 0;
    decode_serial(reader, &mut decoder, &calibration, |fields| {
        decoded += fields.len();
        Ok(decoded < SECAM_CALIBRATION_FIELDS && !stop.load(Ordering::Relaxed))
    })?;
    match decoder.secam_lo_trim() {
        Some(trim) => Ok(Arc::new(DecoderSpec::new(&DecodeRequest {
            secam_lo_trim: Some(trim),
            ..request.clone()
        })?)),
        None => Ok(Arc::clone(spec)),
    }
}
