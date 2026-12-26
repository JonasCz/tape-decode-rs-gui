//! RF input descriptors (plan §4.1): format guessing, length, and opening an
//! independent reader per decode.

use std::fs::File;
use std::path::{Path, PathBuf};
use std::sync::atomic::AtomicBool;
use std::sync::Arc;

use anyhow::{bail, Context as _, Result};

use crate::flacmeta::read_flac_info;
use crate::reader::{open_source, DecodeReader, SampleFormat};

/// Input sample rates the decoder accepts, in Hz (tape-decode `INPUT_RATE_MHZ`).
pub const RF_HZ_RANGE: std::ops::RangeInclusive<f64> = 2.0e6..=1000.0e6;

/// RF input format (the CLI's `--input-format`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum InputFormat {
    U8,
    S8,
    S16Le,
    U16Le,
    F32Le,
    Flac,
}

impl InputFormat {
    pub fn sample_format(self) -> SampleFormat {
        match self {
            Self::U8 => SampleFormat::U8,
            Self::S8 => SampleFormat::S8,
            Self::S16Le => SampleFormat::S16LE,
            Self::U16Le => SampleFormat::U16LE,
            Self::F32Le => SampleFormat::F32LE,
            Self::Flac => SampleFormat::Flac,
        }
    }

    /// Bytes per sample of a raw format; `None` for FLAC.
    pub fn raw_width(self) -> Option<u64> {
        match self {
            Self::U8 | Self::S8 => Some(1),
            Self::S16Le | Self::U16Le => Some(2),
            Self::F32Le => Some(4),
            Self::Flac => None,
        }
    }
}

/// Guess the input format and RF rate from a capture's file name (MISRC and
/// cxadc naming conventions). Returns the format if the extension (or a
/// format token in the name) identifies one, and the rate in Hz if the name
/// states one (`40msps`, `28.6msps`, `40mhz`, `_40m_`...). FLAC and
/// MISRC-GUI-style names (`rfA_`/`rfB_` prefix, `_8-bit`/`_12-bit`/`_16-bit`,
/// `misrc`) default to 40 MHz when no rate is stated; otherwise the rate is
/// `None`. No file content is inspected (a FLAC's own rate: `flacmeta`).
pub fn guess_format(path: &Path) -> (Option<InputFormat>, Option<f64>) {
    let name = path
        .file_name()
        .map(|n| n.to_string_lossy().to_ascii_lowercase())
        .unwrap_or_default();
    let ext = path
        .extension()
        .map(|e| e.to_string_lossy().to_ascii_lowercase())
        .unwrap_or_default();
    let from_token = |token: &str| match token {
        // `.ldf`: ld-decode / tbc-tools ld-lds-converter FLAC (40000 Hz header = 40 MHz).
        "flac" | "ldf" => Some(InputFormat::Flac),
        "u8" | "r8" | "cxadc" => Some(InputFormat::U8),
        "s8" => Some(InputFormat::S8),
        "s16" | "s16le" | "r16" | "i16" => Some(InputFormat::S16Le),
        "u16" | "u16le" => Some(InputFormat::U16Le),
        "f32" | "f32le" | "float" => Some(InputFormat::F32Le),
        _ => None,
    };
    let tokens: Vec<&str> = name
        .split(|c: char| !c.is_ascii_alphanumeric() && c != '.')
        .flat_map(|t| t.split('.'))
        .filter(|t| !t.is_empty())
        .collect();
    let format = from_token(&ext).or_else(|| tokens.iter().rev().find_map(|t| from_token(t)));

    // Rates are looked for in the name without its extension, keeping
    // decimal points ("28.636msps").
    let stem = path
        .file_stem()
        .map(|n| n.to_string_lossy().to_ascii_lowercase())
        .unwrap_or_default();
    let rate_tokens: Vec<&str> = stem
        .split(|c: char| !c.is_ascii_alphanumeric() && c != '.')
        .filter(|t| !t.is_empty())
        .collect();
    let mut rate = None;
    for token in &rate_tokens {
        // A number followed by a rate unit, within one token: "40msps", "28.636mhz", "40m".
        let digits_end = token
            .find(|c: char| !(c.is_ascii_digit() || c == '.'))
            .unwrap_or(token.len());
        if digits_end == 0 {
            continue;
        }
        let (number, unit) = token.split_at(digits_end);
        let Ok(value) = number.parse::<f64>() else {
            continue;
        };
        let hz = match unit {
            "msps" | "mhz" | "m" | "ms" => value * 1e6,
            "ksps" | "khz" => value * 1e3,
            _ => continue,
        };
        if RF_HZ_RANGE.contains(&hz) {
            rate = Some(hz);
            break;
        }
    }
    // Sample rates written with a separate unit token: "40_msps".
    if rate.is_none() {
        for pair in rate_tokens.windows(2) {
            if let (Ok(value), "msps" | "mhz") = (pair[0].parse::<f64>(), pair[1]) {
                if RF_HZ_RANGE.contains(&(value * 1e6)) {
                    rate = Some(value * 1e6);
                    break;
                }
            }
        }
    }
    // MISRC-GUI names its RF outputs "rfA_<base>_<8|12|16>-bit.<ext>" or
    // "<base>_<tag>_<bits>-bit.<ext>"; a rate token appears only when the
    // channel was resampled, otherwise it is the 40 MSPS ADC rate.
    let misrc_hint = name.contains("misrc")
        || name.starts_with("rfa_")
        || name.starts_with("rfb_")
        || ["_8-bit", "_12-bit", "_16-bit", "12bit"].iter().any(|t| name.contains(t));
    if rate.is_none() && (format == Some(InputFormat::Flac) || misrc_hint) {
        rate = Some(40e6);
    }
    (format, rate)
}

/// An RF capture: path, format and rate. Opening one validates it; readers are
/// opened per decode.
#[derive(Clone, Debug)]
pub struct SourceDesc {
    pub path: PathBuf,
    pub format: InputFormat,
    pub rf_hz: f64,
    /// RF samples in the file (FLAC: the real count, checked against the header).
    pub len_samples: u64,
    /// FLAC STREAMINFO rate/total, for information.
    pub flac_header: Option<(u32, u64)>,
    /// What the file states that does not match it (FLAC header or tags; the
    /// file opens anyway, see `flacmeta`).
    pub warnings: Vec<String>,
}

impl SourceDesc {
    pub fn open(path: &Path, format: InputFormat, rf_hz: f64) -> Result<Self> {
        if !RF_HZ_RANGE.contains(&rf_hz) {
            bail!("RF sample rate must be from 2 to 1000 MHz, not {rf_hz} Hz");
        }
        let meta = std::fs::metadata(path)
            .with_context(|| format!("failed to open input {}", path.display()))?;
        if !meta.is_file() {
            bail!("{} is not a regular file", path.display());
        }
        let (len_samples, flac_header, warnings) = match format.raw_width() {
            Some(width) => (meta.len() / width, None, Vec::new()),
            None => {
                // The real count from the stream; header and tags only warn (flacmeta.rs).
                let info = read_flac_info(path)?;
                let r = info.resolve(rf_hz)?;
                (r.len, Some((info.sample_rate, info.header_total)), r.warnings)
            }
        };
        // Fail early on files the reader cannot open (e.g. a FLAC symphonia rejects).
        let source = Self {
            path: path.to_path_buf(),
            format,
            rf_hz,
            len_samples,
            flac_header,
            warnings,
        };
        source.open_reader()?;
        Ok(source)
    }

    /// A new, independent reader positioned at sample 0.
    pub fn open_reader(&self) -> Result<DecodeReader> {
        self.open_reader_cancellable(None)
    }

    pub fn open_analysis_reader(&self) -> Result<DecodeReader> {
        if self.format != InputFormat::Flac {
            return self.open_reader();
        }
        let file = File::open(&self.path)
            .with_context(|| format!("failed to open input {}", self.path.display()))?;
        let input = crate::readahead::ReadAhead::new(file, None)?;
        Ok(DecodeReader::new(crate::flac::open_analysis(input)?))
    }

    /// Like [`SourceDesc::open_reader`]; its reads from the disk fail once
    /// `cancel` is raised (a reader superseded by a seek stops reading).
    pub fn open_reader_cancellable(&self, cancel: Option<Arc<AtomicBool>>) -> Result<DecodeReader> {
        let file = File::open(&self.path)
            .with_context(|| format!("failed to open input {}", self.path.display()))?;
        Ok(DecodeReader::new(open_source(file, self.format.sample_format(), cancel)?))
    }

    /// The rate in MHz, as `DecodeRequest::inputfreq` takes it.
    pub fn rf_mhz(&self) -> f64 {
        self.rf_hz / 1e6
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn guesses() {
        let g = |s: &str| guess_format(Path::new(s));
        assert_eq!(
            g("/x/video_rf_12-bit_40msps.flac"),
            (Some(InputFormat::Flac), Some(40e6))
        );
        assert_eq!(g("capture.flac"), (Some(InputFormat::Flac), Some(40e6)));
        assert_eq!(g("tape_28msps.u8"), (Some(InputFormat::U8), Some(28e6)));
        assert_eq!(g("tape_28.636msps.u8"), (Some(InputFormat::U8), Some(28.636e6)));
        assert_eq!(g("slice_10s_3s.s16"), (Some(InputFormat::S16Le), None));
        assert_eq!(g("cap_40mhz.u16"), (Some(InputFormat::U16Le), Some(40e6)));
        assert_eq!(g("cap_20_msps.f32"), (Some(InputFormat::F32Le), Some(20e6)));
        assert_eq!(g("cap.s8"), (Some(InputFormat::S8), None));
        assert_eq!(g("misrc_capture.raw"), (None, Some(40e6)));
        assert_eq!(g("notes.txt"), (None, None));
        // MISRC-GUI output names (gui_record.c): unresampled = 40 MSPS.
        assert_eq!(g("rfA_capture_8-bit.s8"), (Some(InputFormat::S8), Some(40e6)));
        assert_eq!(g("rfB_capture_16-bit.u16"), (Some(InputFormat::U16Le), Some(40e6)));
        assert_eq!(g("capture_video_16-bit.s16"), (Some(InputFormat::S16Le), Some(40e6)));
        assert_eq!(g("capture_hifi_8-bit_10msps.u8"), (Some(InputFormat::U8), Some(10e6)));
        assert_eq!(g("capture_hifi_rf_16-bit_8.000msps.flac"), (Some(InputFormat::Flac), Some(8e6)));
        assert_eq!(g("tape.ldf"), (Some(InputFormat::Flac), Some(40e6)));
        // Packed 10-bit .lds has no reader: no format guessed.
        assert_eq!(g("tape.lds"), (None, None));
    }
}
