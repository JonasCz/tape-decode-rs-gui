//! The files of the preview's decoded-frame cache: a frame's one or two
//! fields, in native byte order (a file never outlives the program's run).

use std::fs::File;
use std::io::{Read, Write};
use std::path::Path;

use anyhow::{ensure, Context as _, Result};

use crate::field::{Dropout, Field, FieldMeta, StoredField};
use crate::tbc::sample_bytes;

const MAGIC: [u8; 8] = *b"TDGUIFC2";
/// Lengths in a file beyond this are not ours.
const MAX_LEN: u64 = 64 << 20;

/// A field to store, in the caller's memory.
pub struct FieldView<'a> {
    pub meta: FieldMeta,
    pub luma: &'a [u16],
    pub chroma: &'a [u16],
    pub dropouts: &'a [Dropout],
    pub info_json: &'a [u8],
}

/// Write `fields` to `path`, removing what was written when that fails.
/// Returns the file's size.
pub fn write_frame(path: &Path, fields: &[FieldView]) -> Result<u64> {
    let written = write_fields(path, fields);
    if written.is_err() {
        let _ = std::fs::remove_file(path);
    }
    written.with_context(|| format!("cannot write {}", path.display()))
}

fn write_fields(path: &Path, fields: &[FieldView]) -> std::io::Result<u64> {
    let mut file = File::create(path)?;
    let mut head = MAGIC.to_vec();
    head.extend_from_slice(&(fields.len() as u64).to_ne_bytes());
    let mut size = 0;
    for field in fields {
        let lens = [field.luma.len(), field.chroma.len(), field.dropouts.len(), field.info_json.len()];
        for word in field.meta.to_words().into_iter().chain(lens.map(|len| len as u64)) {
            head.extend_from_slice(&word.to_ne_bytes());
        }
        for d in field.dropouts {
            for value in [d.field_line, d.startx, d.endx] {
                head.extend_from_slice(&value.to_ne_bytes());
            }
        }
        head.extend_from_slice(field.info_json);
        for bytes in [&*head, sample_bytes(field.luma), sample_bytes(field.chroma)] {
            file.write_all(bytes)?;
            size += bytes.len() as u64;
        }
        head.clear();
    }
    Ok(size)
}

pub fn read_frame(path: &Path) -> Result<Vec<Field>> {
    let mut file = File::open(path).with_context(|| format!("cannot open {}", path.display()))?;
    let mut magic = [0u8; 8];
    file.read_exact(&mut magic)?;
    ensure!(magic == MAGIC, "not a cached frame");
    let [count] = read_words(&mut file)?;
    ensure!((1..=2).contains(&count), "a frame has one or two fields");
    (0..count).map(|_| read_field(&mut file).map(Field::stored)).collect()
}

fn read_words<const N: usize>(file: &mut File) -> Result<[u64; N]> {
    let mut words = [0u64; N];
    for word in &mut words {
        let mut bytes = [0u8; 8];
        file.read_exact(&mut bytes)?;
        *word = u64::from_ne_bytes(bytes);
    }
    Ok(words)
}

fn read_field(file: &mut File) -> Result<StoredField> {
    let meta = FieldMeta::from_words(&read_words(file)?);
    let lens = read_words::<4>(file)?;
    ensure!(lens.iter().all(|&len| len <= MAX_LEN), "the cached frame is damaged");
    let [luma, chroma, dropouts, info_json] = lens.map(|len| len as usize);
    let mut spans = vec![0u8; dropouts * 12];
    file.read_exact(&mut spans)?;
    let mut json = vec![0u8; info_json];
    file.read_exact(&mut json)?;
    Ok(StoredField {
        meta,
        dropouts: spans
            .chunks_exact(12)
            .map(|b| {
                let at = |i: usize| u32::from_ne_bytes(b[i..i + 4].try_into().expect("4 bytes"));
                Dropout { field_line: at(0), startx: at(4), endx: at(8) }
            })
            .collect(),
        info_json: String::from_utf8(json).context("the cached frame is damaged")?,
        luma: read_samples(file, luma)?,
        chroma: read_samples(file, chroma)?,
    })
}

fn read_samples(file: &mut File, len: usize) -> Result<Vec<u16>> {
    let mut samples = vec![0u16; len];
    // SAFETY: u16s are plain bytes, and any bytes make u16s.
    let bytes = unsafe { std::slice::from_raw_parts_mut(samples.as_mut_ptr().cast::<u8>(), len * 2) };
    file.read_exact(bytes)?;
    Ok(samples)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn round_trip_and_damage() {
        let dir = crate::tests::scratch_dir("cache");
        let path = dir.join("f.bin");
        let meta = FieldMeta {
            file_loc: 7,
            seq_no: 3,
            is_first_field: true,
            sync_conf: -2,
            b_psnr: 41.5,
            dropout_count: 1,
            estimated_sync: true,
            ..Default::default()
        };
        let luma: Vec<u16> = (0..5000).collect();
        let dropouts = [Dropout { field_line: 5, startx: 10, endx: 20 }];
        let view = || FieldView { meta, luma: &luma, chroma: &luma[..9], dropouts: &dropouts, info_json: b"{\"a\":1}" };
        let size = write_frame(&path, &[view(), view()]).unwrap();
        assert_eq!(size, std::fs::metadata(&path).unwrap().len());
        let fields = read_frame(&path).unwrap();
        assert_eq!(fields.len(), 2);
        for field in &fields {
            assert_eq!(field.luma(), luma);
            assert_eq!(field.chroma().unwrap(), &luma[..9]);
            assert_eq!(field.info_json(), "{\"a\":1}");
            assert_eq!(field.dropout(0), Some(dropouts[0]));
            assert!(field.dropout(1).is_none());
            let m = field.meta();
            assert_eq!((m.file_loc, m.seq_no, m.is_first_field, m.sync_conf, m.b_psnr), (7, 3, true, -2, 41.5));
            assert!(m.estimated_sync && !m.is_duplicate_field);
            assert!(m.w_snr.is_nan());
        }
        let bytes = std::fs::read(&path).unwrap();
        std::fs::write(&path, &bytes[..bytes.len() - 1]).unwrap();
        assert!(read_frame(&path).is_err());
        assert!(write_frame(&dir.join("no/such/f.bin"), &[view()]).is_err());
        let _ = std::fs::remove_dir_all(dir);
    }
}
