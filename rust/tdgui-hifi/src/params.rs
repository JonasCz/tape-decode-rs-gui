// UPSTREAM-PROVENANCE (tdgui; stripped by scripts/upstream-diff.sh)
// Upstream: third_party/vhs-decode/vhsdecode/hifi/constants.py
// Upstream: third_party/vhs-decode/vhsdecode/hifi/HiFiDecode.py
// Upstream: third_party/vhs-decode/vhsdecode/hifi/main.py
// Upstream commit: a80106300e175387124634e21e833aa4e57c0738
// Local changes (see the module docs, `LOCAL:` notes):
//   DERIVED (Python → Rust): constants.py, AFEParams*/get_standard() and the
//   option defaults of main.py's decode-options builder.
//   Options cross the C ABI as JSON (serde) instead of argparse.
// See docs/UPSTREAM.md (D9-D12).
// END-PROVENANCE
//! Decoder options and the tape standards.
//!
//! Ported from vhs-decode `vhsdecode/hifi/constants.py`, the `AFEParams*`
//! classes and `get_standard()` in `vhsdecode/hifi/HiFiDecode.py`, and the
//! option defaults built in `vhsdecode/hifi/main.py`
//! (upstream commit a80106300e175387124634e21e833aa4e57c0738).
//!
//! LOCAL: options cross the C ABI as JSON (serde) instead of argparse; option
//! names follow the CLI's `dest` names where one exists. Advanced expander and
//! de-emphasis values are `Option`s: `None` means "the format's default", as
//! the CLI's `args.x or default_x`.

use anyhow::{bail, Result};
use serde::{Deserialize, Serialize};

/// Video system: selects the carrier frequencies and the field rate.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Standard {
    #[default]
    Pal,
    Ntsc,
}

/// Tape format (`--8mm`).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum TapeFormat {
    #[default]
    Vhs,
    #[serde(rename = "8mm")]
    Video8,
}

/// `--audio_mode`.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum AudioMode {
    /// Stereo (L, R).
    #[serde(rename = "s")]
    Stereo,
    /// Stereo (L+R, L-R).
    #[serde(rename = "ms")]
    StereoMs,
    /// Dual mono (L) (R): upstream writes two files; here two channels.
    #[serde(rename = "d")]
    DualMono,
    /// Dual mono (L+R) (L-R).
    #[serde(rename = "dms")]
    DualMonoMs,
    /// Mono (L) on both channels.
    #[serde(rename = "l")]
    MonoL,
    /// Mono (R) on both channels.
    #[serde(rename = "r")]
    MonoR,
    /// Mono sum (L+R)/2 on both channels.
    #[serde(rename = "sum")]
    MonoSum,
}

impl AudioMode {
    pub fn is_dual_mono(self) -> bool {
        matches!(self, Self::DualMono | Self::DualMonoMs)
    }
    pub fn decodes_left(self) -> bool {
        self != Self::MonoR
    }
    pub fn decodes_right(self) -> bool {
        self != Self::MonoL
    }
}

/// `--doc`: dropout compensation.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum DocMode {
    /// Copy from the other channel, mute when both drop out.
    #[default]
    Full,
    /// Always mute dropouts.
    Mute,
    /// Disabled.
    Off,
}

/// `--expander_env_detection`.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum EnvDetection {
    /// JVC and IEC 60774-2.
    #[default]
    Peak,
    /// Some Panasonic and early VCRs.
    Rms,
}

/// All decoder options. Every field has a default, so `{}` is valid JSON.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct HifiOptions {
    /// `--pal` / `--ntsc`.
    pub standard: Standard,
    /// `--8mm`.
    pub tape_format: TapeFormat,
    /// `--audio_mode`; `None`: stereo for VHS, L+R/L-R for 8mm.
    pub audio_mode: Option<AudioMode>,
    /// `--audio_rate`: output rate in Hz.
    pub audio_rate: u32,
    /// `--gain`: linear gain, applied before the expander (as upstream).
    pub gain: f64,
    /// `--NR_deemphasis` (`enable_deemphasis`).
    pub deemphasis: bool,
    /// `--NR_expander` (`enable_expander`).
    pub expander: bool,
    /// `--head_switching_interpolation`.
    pub head_switch_interpolation: bool,
    /// `--doc`.
    pub doc: DocMode,
    /// `--AFE_left_carrier` in Hz; 0 = the standard's.
    pub left_carrier_hz: f64,
    /// `--AFE_right_carrier` in Hz; 0 = the standard's.
    pub right_carrier_hz: f64,
    /// `--AFE_left_carrier_deviation` in Hz; 0 = the standard's.
    pub left_deviation_hz: f64,
    /// `--AFE_right_carrier_deviation` in Hz; 0 = the standard's.
    pub right_deviation_hz: f64,
    /// `--expander_gain` (dB of makeup gain).
    pub expander_gain: Option<f64>,
    /// `--expander_ratio`.
    pub expander_ratio: Option<f64>,
    /// `--expander_env_detection`.
    pub expander_env_detection: Option<EnvDetection>,
    /// `--expander_attack_tau` (s).
    pub expander_attack_tau: Option<f64>,
    /// `--expander_hold_tau` (s).
    pub expander_hold_tau: Option<f64>,
    /// `--expander_release_tau` (s).
    pub expander_release_tau: Option<f64>,
    /// `--expander_weighting_low_tau` (s).
    pub expander_weighting_low_tau: Option<f64>,
    /// `--expander_weighting_high_tau` (s).
    pub expander_weighting_high_tau: Option<f64>,
    /// `--deemphasis_low_tau` (s).
    pub deemphasis_low_tau: Option<f64>,
    /// `--deemphasis_high_tau` (s).
    pub deemphasis_high_tau: Option<f64>,
    /// `--nr_deemphasis_low_tau` (s).
    pub nr_deemphasis_low_tau: Option<f64>,
    /// `--nr_deemphasis_high_tau` (s).
    pub nr_deemphasis_high_tau: Option<f64>,
}

impl Default for HifiOptions {
    fn default() -> Self {
        Self {
            standard: Standard::Pal,
            tape_format: TapeFormat::Vhs,
            audio_mode: None,
            audio_rate: 48000,
            gain: 1.0,
            deemphasis: true,
            expander: true,
            head_switch_interpolation: true,
            doc: DocMode::Full,
            left_carrier_hz: 0.0,
            right_carrier_hz: 0.0,
            left_deviation_hz: 0.0,
            right_deviation_hz: 0.0,
            expander_gain: None,
            expander_ratio: None,
            expander_env_detection: None,
            expander_attack_tau: None,
            expander_hold_tau: None,
            expander_release_tau: None,
            expander_weighting_low_tau: None,
            expander_weighting_high_tau: None,
            deemphasis_low_tau: None,
            deemphasis_high_tau: None,
            nr_deemphasis_low_tau: None,
            nr_deemphasis_high_tau: None,
        }
    }
}

impl HifiOptions {
    pub fn from_json(json: &str) -> Result<Self> {
        if json.trim().is_empty() {
            return Ok(Self::default());
        }
        Ok(serde_json::from_str(json)?)
    }

    pub fn to_json(&self) -> String {
        serde_json::to_string(self).expect("options serialise")
    }

    /// Resolve defaults and validate.
    pub fn resolve(&self) -> Result<Resolved> {
        let vhs = self.tape_format == TapeFormat::Vhs;
        let mut afe = match (self.tape_format, self.standard) {
            // AFEParamsPALVHS / AFEParamsNTSCVHS
            (TapeFormat::Vhs, Standard::Pal) => Afe::vhs(1.4e6, 1.8e6),
            (TapeFormat::Vhs, Standard::Ntsc) => Afe::vhs(1.3e6, 1.7e6),
            // AFEParams8mm (same carriers for both systems)
            (TapeFormat::Video8, _) => Afe {
                left_carrier: 1.5e6,
                right_carrier: 1.7e6,
                left_deviation: 100e3,
                right_deviation: 50e3,
                left_notch_width: 2.0 * (100e3 + 20e3),
                right_notch_width: 1.5 * 50e3,
            },
        };
        // get_standard(): overrides replace the carrier/deviation; the notch
        // widths stay those computed from the standard deviation.
        if self.left_deviation_hz != 0.0 {
            afe.left_deviation = self.left_deviation_hz;
        }
        if self.right_deviation_hz != 0.0 {
            afe.right_deviation = self.right_deviation_hz;
        }
        if self.left_carrier_hz != 0.0 {
            afe.left_carrier = self.left_carrier_hz;
        }
        if self.right_carrier_hz != 0.0 {
            afe.right_carrier = self.right_carrier_hz;
        }
        let field_rate = match self.standard {
            Standard::Pal => 50.0,
            Standard::Ntsc => 59.94,
        };
        let d = |v: Option<f64>, vhs_default: f64, mm_default: f64| {
            v.filter(|x| *x != 0.0).unwrap_or(if vhs { vhs_default } else { mm_default })
        };
        let r = Resolved {
            tape_format: self.tape_format,
            standard: self.standard,
            field_rate,
            afe,
            audio_mode: self.audio_mode.unwrap_or(if vhs {
                AudioMode::Stereo
            } else {
                AudioMode::StereoMs
            }),
            audio_rate: self.audio_rate,
            gain: self.gain,
            deemphasis: self.deemphasis,
            expander: self.expander,
            head_switch_interpolation: self.head_switch_interpolation,
            doc: self.doc,
            expander_gain: d(self.expander_gain, 30.0, 6.0),
            expander_ratio: d(self.expander_ratio, 2.0, 2.0),
            expander_env_detection: self.expander_env_detection.unwrap_or_default(),
            expander_attack_tau: d(self.expander_attack_tau, 6.5e-3, 3e-3),
            // VHS default hold is 0, which `or` turns into the default again.
            expander_hold_tau: d(self.expander_hold_tau, 0.0, 15e-3),
            expander_release_tau: d(self.expander_release_tau, 70e-3, 40e-3),
            expander_weighting_low_tau: d(self.expander_weighting_low_tau, 240e-6, 75e-6),
            expander_weighting_high_tau: d(self.expander_weighting_high_tau, 24e-6, 27e-6),
            deemphasis_low_tau: d(self.deemphasis_low_tau, 56e-6, 75e-6),
            deemphasis_high_tau: d(self.deemphasis_high_tau, 20e-6, 27e-6),
            nr_deemphasis_low_tau: d(self.nr_deemphasis_low_tau, 240e-6, 75e-6),
            nr_deemphasis_high_tau: d(self.nr_deemphasis_high_tau, 56e-6, 19e-6),
        };
        if !(8000..=384000).contains(&r.audio_rate) || r.audio_rate % 2 != 0 {
            bail!("audio_rate must be an even rate from 8000 to 384000 Hz, not {}", r.audio_rate);
        }
        if !(r.gain.is_finite() && r.gain > 0.0) {
            bail!("gain must be positive, not {}", r.gain);
        }
        for (name, v) in [
            ("left carrier", r.afe.left_carrier),
            ("right carrier", r.afe.right_carrier),
            ("left deviation", r.afe.left_deviation),
            ("right deviation", r.afe.right_deviation),
        ] {
            if !(v.is_finite() && v > 0.0 && v < 20e6) {
                bail!("{name} must be between 0 and 20 MHz, not {v} Hz");
            }
        }
        if r.expander_ratio <= 0.0 || r.expander_attack_tau <= 0.0 || r.expander_release_tau <= 0.0
        {
            bail!("expander ratio, attack and release must be positive");
        }
        Ok(r)
    }
}

/// Analog front end parameters (`AFEParams*`).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Afe {
    pub left_carrier: f64,
    pub right_carrier: f64,
    pub left_deviation: f64,
    pub right_deviation: f64,
    pub left_notch_width: f64,
    pub right_notch_width: f64,
}

impl Afe {
    fn vhs(left: f64, right: f64) -> Self {
        // AFEParamsVHS: IEC 60774-2 deviation, Carson's rule notch width.
        let deviation = 150e3;
        let notch_padding = 35.753125e3;
        Self {
            left_carrier: left,
            right_carrier: right,
            left_deviation: deviation,
            right_deviation: deviation,
            left_notch_width: 2.0 * (deviation + notch_padding),
            right_notch_width: 2.0 * (deviation + notch_padding),
        }
    }
}

/// Options with every default applied.
#[derive(Clone, Debug, PartialEq)]
pub struct Resolved {
    pub tape_format: TapeFormat,
    pub standard: Standard,
    pub field_rate: f64,
    pub afe: Afe,
    pub audio_mode: AudioMode,
    pub audio_rate: u32,
    pub gain: f64,
    pub deemphasis: bool,
    pub expander: bool,
    pub head_switch_interpolation: bool,
    pub doc: DocMode,
    pub expander_gain: f64,
    pub expander_ratio: f64,
    pub expander_env_detection: EnvDetection,
    pub expander_attack_tau: f64,
    pub expander_hold_tau: f64,
    pub expander_release_tau: f64,
    pub expander_weighting_low_tau: f64,
    pub expander_weighting_high_tau: f64,
    pub deemphasis_low_tau: f64,
    pub deemphasis_high_tau: f64,
    pub nr_deemphasis_low_tau: f64,
    pub nr_deemphasis_high_tau: f64,
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn defaults_round_trip() {
        let o = HifiOptions::from_json("{}").unwrap();
        assert_eq!(o, HifiOptions::default());
        let back = HifiOptions::from_json(&o.to_json()).unwrap();
        assert_eq!(back, o);
        let r = o.resolve().unwrap();
        assert_eq!(r.afe.left_carrier, 1.4e6);
        assert_eq!(r.afe.right_carrier, 1.8e6);
        assert_eq!(r.audio_mode, AudioMode::Stereo);
        assert_eq!(r.expander_gain, 30.0);
    }

    #[test]
    fn parses_modes_and_rejects_unknown() {
        let o = HifiOptions::from_json(
            r#"{"standard":"ntsc","tape_format":"8mm","audio_mode":"sum","doc":"mute"}"#,
        )
        .unwrap();
        let r = o.resolve().unwrap();
        assert_eq!(r.afe.left_carrier, 1.5e6);
        assert_eq!(r.audio_mode, AudioMode::MonoSum);
        assert_eq!(r.field_rate, 59.94);
        assert!(HifiOptions::from_json(r#"{"bogus":1}"#).is_err());
    }
}
