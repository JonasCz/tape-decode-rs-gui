//! `.tbc` output: `<base>.tbc`, `<base>_chroma.tbc` and `<base>.tbc.json`.

use std::ffi::OsString;
use std::fs::File;
use std::io::{Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};

use anyhow::{bail, Context as _, Result};
use tape_decode::DecoderMetadata;

use crate::field::Field;
use crate::metadata::metadata_to_tbc;

pub struct TbcWriter {
    luma: File,
    chroma: Option<File>,
    /// Complete, valid JSON after every field: the next field overwrites the
    /// closing bracket and the metadata after it.
    json: File,
    /// Offset of the closing `]`.
    json_fields_end: u64,
    fields: usize,
    metadata: DecoderMetadata,
}

fn create(base: &Path, suffix: &str) -> Result<File> {
    let mut path = OsString::from(base);
    path.push(suffix);
    let path = PathBuf::from(path);
    File::create(&path).with_context(|| format!("cannot write {}", path.display()))
}

impl TbcWriter {
    pub fn create(base: &Path, chroma: bool, metadata: DecoderMetadata) -> Result<Self> {
        const FIELDS_OPEN: &[u8] = b"{\"fields\":[";
        let mut writer = Self {
            luma: create(base, ".tbc")?,
            chroma: chroma.then(|| create(base, "_chroma.tbc")).transpose()?,
            json: create(base, ".tbc.json")?,
            json_fields_end: FIELDS_OPEN.len() as u64,
            fields: 0,
            metadata,
        };
        let mut chunk = FIELDS_OPEN.to_vec();
        writer.append_tail(&mut chunk)?;
        writer.json.write_all(&chunk).context("cannot write the .tbc.json")?;
        Ok(writer)
    }

    pub fn write(&mut self, field: &Field) -> Result<()> {
        self.luma.write_all(sample_bytes(field.luma())).context("cannot write the .tbc")?;
        if let Some(file) = &mut self.chroma {
            let Some(chroma) = field.chroma() else {
                bail!("the field has no chroma for the _chroma.tbc");
            };
            file.write_all(sample_bytes(chroma)).context("cannot write the _chroma.tbc")?;
        }
        let mut chunk = Vec::new();
        if self.fields > 0 {
            chunk.push(b',');
        }
        self.fields += 1;
        chunk.extend_from_slice(field.info_json().as_bytes());
        let fields_end = self.json_fields_end + chunk.len() as u64;
        self.append_tail(&mut chunk)?;
        self.json
            .seek(SeekFrom::Start(self.json_fields_end))
            .and_then(|_| self.json.write_all(&chunk))
            .context("cannot write the .tbc.json")?;
        self.json_fields_end = fields_end;
        Ok(())
    }

    /// What follows the fields: `],"pcmAudioParameters":{…},"videoParameters":{…}}\n`.
    fn append_tail(&self, chunk: &mut Vec<u8>) -> Result<()> {
        let metadata = serde_json::to_vec(&metadata_to_tbc(&self.metadata, self.fields))?;
        chunk.extend_from_slice(b"],");
        chunk.extend_from_slice(&metadata[1..]);
        chunk.push(b'\n');
        Ok(())
    }
}

/// The samples in native byte order, as the files hold them.
pub fn sample_bytes(samples: &[u16]) -> &[u8] {
    // SAFETY: any initialized u16s are bytes.
    unsafe { std::slice::from_raw_parts(samples.as_ptr().cast(), std::mem::size_of_val(samples)) }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::field::{FieldMeta, StoredField};
    use crate::spec::tests::dummy_source;
    use crate::spec::Spec;

    #[test]
    fn files_hold_the_fields() {
        let dir = crate::tests::scratch_dir("tbc");
        let spec = Spec::new(&dummy_source(40e6), "PAL_VHS", None).unwrap();
        let mut writer = TbcWriter::create(&dir.join("out"), true, spec.info.metadata.clone()).unwrap();
        for n in 1..=3u16 {
            let field = Field::stored(StoredField {
                meta: FieldMeta::default(),
                luma: vec![n; 4],
                chroma: vec![n + 10; 4],
                dropouts: Vec::new(),
                info_json: format!("{{\"seqNo\":{n}}}"),
            });
            writer.write(&field).unwrap();
            // Complete after every field.
            let json: serde_json::Value = serde_json::from_slice(&std::fs::read(dir.join("out.tbc.json")).unwrap()).unwrap();
            assert_eq!(json["fields"].as_array().unwrap().len(), n as usize);
        }
        drop(writer);
        let json = std::fs::read_to_string(dir.join("out.tbc.json")).unwrap();
        assert_eq!(json, spec.tbc_json(r#"[{"seqNo":1},{"seqNo":2},{"seqNo":3}]"#).unwrap());
        assert_eq!(std::fs::read(dir.join("out.tbc")).unwrap(), sample_bytes(&[1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3]));
        assert_eq!(std::fs::read(dir.join("out_chroma.tbc")).unwrap().len(), 24);
        let _ = std::fs::remove_dir_all(dir);
    }
}
