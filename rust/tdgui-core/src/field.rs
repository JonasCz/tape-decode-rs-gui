//! A decoded field as handed to the C++ side.

use tape_decode::{LumaOutput, WriteableField};

/// Per-field metadata (the `.tbc.json` field entry).
#[derive(Clone, Copy, Debug)]
pub struct FieldMeta {
    pub file_loc: u64,
    pub seq_no: u64,
    pub is_first_field: bool,
    pub detected_first_field: bool,
    pub is_duplicate_field: bool,
    pub sync_conf: i64,
    pub field_phase_id: i64,
    pub burst_start_line: i64,
    /// 0 when the field has none.
    pub decode_faults: i64,
    /// NaN when not measured, as `w_snr`.
    pub b_psnr: f64,
    pub w_snr: f64,
    pub disk_loc: f64,
    pub dropout_count: usize,
    /// Placed by the estimate off the previous field, without a vertical
    /// interval (free-running).
    pub estimated_sync: bool,
}

impl Default for FieldMeta {
    fn default() -> Self {
        Self::from_words(&[0, 0, 0, 0, 0, 0, 0, f64::NAN.to_bits(), f64::NAN.to_bits(), 0, 0])
    }
}

impl FieldMeta {
    /// The metadata as [`crate::cache`] stores it.
    pub(crate) fn to_words(self) -> [u64; 11] {
        let flags = [
            self.is_first_field,
            self.detected_first_field,
            self.is_duplicate_field,
            self.estimated_sync,
        ];
        [
            self.file_loc,
            self.seq_no,
            flags.iter().rev().fold(0, |bits, &flag| bits << 1 | u64::from(flag)),
            self.sync_conf as u64,
            self.field_phase_id as u64,
            self.burst_start_line as u64,
            self.decode_faults as u64,
            self.b_psnr.to_bits(),
            self.w_snr.to_bits(),
            self.disk_loc.to_bits(),
            self.dropout_count as u64,
        ]
    }

    pub(crate) fn from_words(w: &[u64; 11]) -> Self {
        Self {
            file_loc: w[0],
            seq_no: w[1],
            is_first_field: w[2] & 1 != 0,
            detected_first_field: w[2] & 2 != 0,
            is_duplicate_field: w[2] & 4 != 0,
            estimated_sync: w[2] & 8 != 0,
            sync_conf: w[3] as i64,
            field_phase_id: w[4] as i64,
            burst_start_line: w[5] as i64,
            decode_faults: w[6] as i64,
            b_psnr: f64::from_bits(w[7]),
            w_snr: f64::from_bits(w[8]),
            disk_loc: f64::from_bits(w[9]),
            dropout_count: w[10] as usize,
        }
    }
}

/// A dropout run: 1-based field line and the [startx, endx) sample range.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Dropout {
    pub field_line: u32,
    pub startx: u32,
    pub endx: u32,
}

/// A field read back from the frame cache.
pub struct StoredField {
    pub meta: FieldMeta,
    pub luma: Vec<u16>,
    /// Empty when the field has none.
    pub chroma: Vec<u16>,
    pub dropouts: Vec<Dropout>,
    pub info_json: String,
}

enum Data {
    Decoded {
        field: WriteableField,
        /// The chroma to write, when that differs from the decoded chroma
        /// (NTSC fields 2 and 3 of the colour-frame sequence are inverted).
        chroma: Option<Vec<u16>>,
    },
    Stored(StoredField),
}

pub struct Field(Data);

impl Field {
    pub fn new(field: WriteableField) -> Self {
        let chroma = match field.chroma_output() {
            Some(std::borrow::Cow::Owned(chroma)) => Some(chroma),
            _ => None,
        };
        Self(Data::Decoded { field, chroma })
    }

    pub fn stored(field: StoredField) -> Self {
        Self(Data::Stored(field))
    }

    /// Encoded 16-bit luma.
    pub fn luma(&self) -> &[u16] {
        match &self.0 {
            Data::Decoded { field, .. } => match field.luma() {
                LumaOutput::Encoded(values) => values,
                LumaOutput::Raw(_) => &[], // never requested
            },
            Data::Stored(stored) => &stored.luma,
        }
    }

    /// The chroma as a `_chroma.tbc` holds it.
    pub fn chroma(&self) -> Option<&[u16]> {
        match &self.0 {
            Data::Decoded { field, chroma } => chroma.as_deref().or_else(|| field.chroma()),
            Data::Stored(stored) => (!stored.chroma.is_empty()).then_some(&*stored.chroma),
        }
    }

    /// The field's `.tbc.json` entry.
    pub fn info_json(&self) -> String {
        match &self.0 {
            Data::Decoded { field, .. } => serde_json::to_string(&field.info).expect("FieldInfoEntry serializes"),
            Data::Stored(stored) => stored.info_json.clone(),
        }
    }

    pub fn meta(&self) -> FieldMeta {
        let info = match &self.0 {
            Data::Decoded { field, .. } => &field.info,
            Data::Stored(stored) => return stored.meta,
        };
        FieldMeta {
            file_loc: info.file_loc,
            seq_no: info.seq_no as u64,
            is_first_field: info.is_first_field,
            detected_first_field: info.detected_first_field,
            is_duplicate_field: info.is_duplicate_field,
            sync_conf: info.sync_conf,
            field_phase_id: info.field_phase_id,
            burst_start_line: info.burst_start_line,
            decode_faults: info.decode_faults.unwrap_or(0),
            b_psnr: info.vits_metrics.b_psnr.unwrap_or(f64::NAN),
            w_snr: info.vits_metrics.w_snr.unwrap_or(f64::NAN),
            disk_loc: f64::from(info.disk_loc),
            dropout_count: info.drop_outs.as_ref().map_or(0, |d| d.field_line.len()),
            estimated_sync: info.estimated_sync,
        }
    }

    pub fn dropout(&self, i: usize) -> Option<Dropout> {
        match &self.0 {
            Data::Decoded { field, .. } => {
                let d = field.info.drop_outs.as_ref()?;
                Some(Dropout {
                    field_line: *d.field_line.get(i)? as u32,
                    startx: *d.startx.get(i)? as u32,
                    endx: *d.endx.get(i)? as u32,
                })
            }
            Data::Stored(stored) => stored.dropouts.get(i).copied(),
        }
    }
}
