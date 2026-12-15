//! Decoding on the calling thread: the SECAM calibration pass, and the
//! reference the pipeline's output is tested against.

use anyhow::Result;
use tape_decode::{Decoder, DecoderSpec, WriteableField, BLOCKSIZE};

use crate::reader::DecodeReader;

/// Stream `reader` through `decoder`, handing every batch of decoded fields to
/// `sink` until the input ends or `sink` returns false.
pub fn decode_serial(
    reader: &mut DecodeReader,
    decoder: &mut Decoder,
    spec: &DecoderSpec,
    mut sink: impl FnMut(Vec<WriteableField>) -> Result<bool>,
) -> Result<()> {
    // Feed the decoder at least a chunk at a time over a sliding window
    // starting at absolute sample `base`. A chunk exceeds one field's span, so
    // each refill makes progress. `decode` reports the offset before which
    // input is no longer needed; that prefix is dropped, or skipped past.
    let chunk = spec.readlen() + 4 * BLOCKSIZE;
    let spares = reader.spares();
    let mut window: Vec<f32> = Vec::new();
    // An empty window does no work and reports the first sample needed.
    let mut base = decoder.decode(&[], 0, false).0;
    let mut read_pos = base;
    reader.seek_samples(base)?;
    loop {
        let mut final_chunk = false;
        let mut read = 0;
        while read < chunk {
            let samples = reader.read_chunk()?;
            if samples.is_empty() {
                final_chunk = true;
                break;
            }
            window.extend_from_slice(&samples);
            read += samples.len();
            spares.give(samples);
        }
        read_pos += read as u64;

        let (consumed, fields) = decoder.decode(&window, base, final_chunk);
        if !sink(fields)? || final_chunk {
            return Ok(());
        }
        if consumed > read_pos {
            // Past everything buffered (a stretch without sync).
            reader.seek_samples(consumed)?;
            read_pos = consumed;
            window.clear();
        } else {
            window.drain(..(consumed - base) as usize);
        }
        base = consumed;
    }
}
