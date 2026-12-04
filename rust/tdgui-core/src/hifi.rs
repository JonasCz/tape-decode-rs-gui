//! HiFi RF captures as random-access audio (plan §4.9): adapts the RF
//! readers of [`crate::source`] to `tdgui_hifi::RfOpener`.

use anyhow::Result;
use tdgui_hifi::{HifiOptions, HifiStream, RfOpener, RfReader};

use crate::reader::DecodeReader;
use crate::source::SourceDesc;

struct Opener(SourceDesc);

struct Reader {
    reader: DecodeReader,
    /// Next sample `reader` returns; `None` after an error or at EOF.
    position: Option<u64>,
}

impl RfOpener for Opener {
    fn open(&self) -> Result<Box<dyn RfReader>> {
        Ok(Box::new(Reader { reader: self.0.open_reader()?, position: Some(0) }))
    }
    fn len_samples(&self) -> u64 {
        self.0.len_samples
    }
    fn rf_rate(&self) -> f64 {
        self.0.rf_hz
    }
}

impl RfReader for Reader {
    fn read_at(&mut self, start: i64, out: &mut [f32]) -> Result<()> {
        out.fill(0.0);
        let skip = (-start).max(0) as usize;
        if skip >= out.len() {
            return Ok(());
        }
        let first = start.max(0) as u64;
        if self.position != Some(first) {
            self.position = None;
            self.reader.seek_samples(first)?;
            self.position = Some(first);
        }
        let mut filled = skip;
        while filled < out.len() {
            let n = self.reader.read(&mut out[filled..])?;
            if n == 0 {
                break; // EOF: the rest stays 0
            }
            filled += n;
        }
        self.position = Some(first + (filled - skip) as u64);
        Ok(())
    }
}

/// Open a HiFi RF capture for decoding with `options`.
pub fn open_hifi(source: SourceDesc, options: &HifiOptions) -> Result<HifiStream> {
    HifiStream::open(Box::new(Opener(source)), options)
}
