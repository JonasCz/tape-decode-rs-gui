//! A file read in large blocks: the input of every decode session.
//!
//! symphonia's `MediaSourceStream` reads at most 32 KB at a time. The preview
//! decodes with many sessions at once (the main run and a segment helper per
//! thread), each at its own place in the capture; on a spinning disk every
//! 32 KB read of one then costs a head seek, and 30 sessions together read a
//! 40 Msps capture at a few MB/s. Here reads grow from 64 KB after a seek (a
//! FLAC seek probes the file at many places: those stay small) to 4 MB while
//! a session reads on (decoding): far fewer seeks.

use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom};

use symphonia_core::io::MediaSource;

const MIN_BLOCK: usize = 64 * 1024;
const MAX_BLOCK: usize = 1024 * 1024;

pub struct LargeReadFile {
    file: File,
    len: Option<u64>,
    buf: Vec<u8>,
    /// File offset of `buf[0]`.
    buf_start: u64,
    /// Valid bytes in `buf`.
    filled: usize,
    /// Read position within `buf` (the logical position is `buf_start + cursor`).
    cursor: usize,
    /// Where the OS file handle is.
    file_pos: u64,
    /// Bytes the next refill reads.
    block: usize,
}

impl LargeReadFile {
    pub fn new(file: File) -> Self {
        let len = file.metadata().ok().map(|m| m.len());
        Self { file, len, buf: Vec::new(), buf_start: 0, filled: 0, cursor: 0, file_pos: 0, block: MIN_BLOCK }
    }

    fn position(&self) -> u64 {
        self.buf_start + self.cursor as u64
    }

    fn refill(&mut self) -> io::Result<()> {
        let pos = self.position();
        if self.file_pos != pos {
            self.file.seek(SeekFrom::Start(pos))?;
            self.file_pos = pos;
        }
        if self.buf.len() < self.block {
            self.buf.resize(self.block, 0);
        }
        let mut n = 0;
        while n < self.block {
            match self.file.read(&mut self.buf[n..self.block]) {
                Ok(0) => break,
                Ok(k) => n += k,
                Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
                Err(e) => {
                    // Keep what was read; the error shows at the next read.
                    if n == 0 {
                        self.file_pos = pos;
                        self.buf_start = pos;
                        self.cursor = 0;
                        self.filled = 0;
                        return Err(e);
                    }
                    break;
                }
            }
        }
        self.buf_start = pos;
        self.cursor = 0;
        self.filled = n;
        self.file_pos = pos + n as u64;
        self.block = (self.block * 2).min(MAX_BLOCK);
        Ok(())
    }
}

impl Read for LargeReadFile {
    fn read(&mut self, out: &mut [u8]) -> io::Result<usize> {
        if out.is_empty() {
            return Ok(0);
        }
        if self.cursor >= self.filled {
            self.refill()?;
            if self.filled == 0 {
                return Ok(0); // end of file
            }
        }
        let n = out.len().min(self.filled - self.cursor);
        out[..n].copy_from_slice(&self.buf[self.cursor..self.cursor + n]);
        self.cursor += n;
        Ok(n)
    }
}

impl Seek for LargeReadFile {
    fn seek(&mut self, pos: SeekFrom) -> io::Result<u64> {
        let target = match pos {
            SeekFrom::Start(p) => Some(p),
            SeekFrom::Current(d) => self.position().checked_add_signed(d),
            SeekFrom::End(d) => {
                let len = match self.len {
                    Some(l) => l,
                    None => self.file.metadata()?.len(),
                };
                len.checked_add_signed(d)
            }
        };
        let Some(target) = target else {
            return Err(io::Error::new(io::ErrorKind::InvalidInput, "seek to a negative position"));
        };
        if target >= self.buf_start && target <= self.buf_start + self.filled as u64 {
            // Inside what is buffered: reading goes on (and the blocks keep growing).
            self.cursor = (target - self.buf_start) as usize;
        } else {
            self.buf_start = target;
            self.cursor = 0;
            self.filled = 0;
            self.block = MIN_BLOCK;
        }
        Ok(target)
    }
}

impl MediaSource for LargeReadFile {
    fn is_seekable(&self) -> bool {
        true
    }

    fn byte_len(&self) -> Option<u64> {
        self.len
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    #[test]
    fn reads_and_seeks_like_the_file() {
        let dir = std::env::temp_dir().join(format!("tdgui-largeread-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("data.bin");
        let data: Vec<u8> = (0..(3 * MAX_BLOCK + 12345)).map(|i| (i * 7 + i / 251) as u8).collect();
        File::create(&path).unwrap().write_all(&data).unwrap();
        let mut r = LargeReadFile::new(File::open(&path).unwrap());
        assert_eq!(r.byte_len(), Some(data.len() as u64));
        let mut all = Vec::new();
        r.read_to_end(&mut all).unwrap();
        assert_eq!(all, data);
        for &(pos, n) in &[(0u64, 10usize), (MAX_BLOCK as u64 - 3, 100), (5, 70000), (data.len() as u64 - 4, 100), (1_000_000, 3_000_000)] {
            r.seek(SeekFrom::Start(pos)).unwrap();
            let mut got = vec![0u8; n];
            let mut k = 0;
            while k < n {
                let m = r.read(&mut got[k..]).unwrap();
                if m == 0 {
                    break;
                }
                k += m;
            }
            let end = (pos as usize + n).min(data.len());
            assert_eq!(&got[..k], &data[pos as usize..end]);
        }
        r.seek(SeekFrom::Start(100)).unwrap();
        assert_eq!(r.seek(SeekFrom::Current(-50)).unwrap(), 50);
        assert_eq!(r.seek(SeekFrom::End(-1)).unwrap(), data.len() as u64 - 1);
        let mut b = [0u8; 4];
        assert_eq!(r.read(&mut b).unwrap(), 1);
        assert_eq!(b[0], data[data.len() - 1]);
        assert_eq!(r.read(&mut b).unwrap(), 0);
        std::fs::remove_dir_all(&dir).ok();
    }
}
