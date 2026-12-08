//! A file read in large blocks: the input of every decode session.
//!
//! symphonia's `MediaSourceStream` reads at most 32 KB at a time. The preview
//! decodes with many sessions at once (the main run and a segment helper per
//! thread), each at its own place in the capture; on a spinning disk every
//! 32 KB read of one then costs a head seek, and 30 sessions together read a
//! 40 Msps capture at a few MB/s. Here every read from the disk is a 1 MB
//! block: far fewer seeks.
//!
//! A FLAC seek binary-searches the bytes between two seek points (about 9 MB
//! in a MISRC capture) for the frame holding the target: a chain of a dozen
//! reads, each waiting for the one before. On a spinning disk each costs a
//! head seek and part of a rotation (some 10–60 ms), however small it is. A
//! read after a jump therefore starts a little before the position (the
//! search probes on both sides), and the last few blocks are kept while
//! reading jumps about: the probes narrow down into one block after three or
//! four reads, and the rest come from memory.
//!
//! A cancel flag ([`LargeReadFile::with_cancel`]) fails every read from the
//! disk once raised: a session or input tap superseded by a seek stops
//! reading (and moving the disk head) at its next block, not when it is done.

use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;

use symphonia_core::io::MediaSource;

/// Bytes read from the disk at a time.
const BLOCK: usize = 1024 * 1024;
/// A read after a jump starts up to this much before the position.
const BACK: u64 = 256 * 1024;
const ALIGN: u64 = 64 * 1024;
/// Blocks kept besides the current one while reading jumps about.
const KEEP: usize = 3;

struct Kept {
    start: u64,
    data: Vec<u8>,
    filled: usize,
}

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
    /// Blocks read before a jump (oldest first); dropped once reading goes on
    /// from the end of a block.
    kept: Vec<Kept>,
    /// Raised: no more reads from the disk.
    cancel: Option<Arc<AtomicBool>>,
}

impl LargeReadFile {
    pub fn new(file: File) -> Self {
        Self::with_cancel(file, None)
    }

    /// Reads from the disk fail once `cancel` is raised.
    pub fn with_cancel(file: File, cancel: Option<Arc<AtomicBool>>) -> Self {
        let len = file.metadata().ok().map(|m| m.len());
        Self {
            file,
            len,
            buf: Vec::new(),
            buf_start: 0,
            filled: 0,
            cursor: 0,
            file_pos: 0,
            kept: Vec::new(),
            cancel,
        }
    }

    fn position(&self) -> u64 {
        self.buf_start + self.cursor as u64
    }

    fn end(&self) -> u64 {
        self.buf_start + self.filled as u64
    }

    /// Read the block at the read position (the current block is used up or
    /// was left by a jump).
    fn refill(&mut self) -> io::Result<()> {
        if self.cancel.as_ref().is_some_and(|c| c.load(Ordering::Relaxed)) {
            return Err(io::Error::other("reading the input was cancelled"));
        }
        let pos = self.position();
        // Reading on where the last block ended: one stream, no search.
        let continuing = (self.filled > 0 && pos == self.end()) || pos == self.file_pos;
        let from = if continuing {
            self.kept.clear();
            pos
        } else {
            self.park();
            pos.saturating_sub(BACK) / ALIGN * ALIGN
        };
        if self.file_pos != from {
            self.file.seek(SeekFrom::Start(from))?;
            self.file_pos = from;
        }
        if self.buf.len() < BLOCK {
            self.buf.resize(BLOCK, 0);
        }
        let mut n = 0;
        while n < BLOCK {
            match self.file.read(&mut self.buf[n..BLOCK]) {
                Ok(0) => break,
                Ok(k) => n += k,
                Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
                Err(e) => {
                    if n == 0 {
                        self.buf_start = pos;
                        self.cursor = 0;
                        self.filled = 0;
                        return Err(e);
                    }
                    break; // keep what was read; the error shows at the next read
                }
            }
        }
        self.file_pos = from + n as u64;
        if pos - from > n as u64 {
            // The position is past the end of the file.
            self.buf_start = pos;
            self.cursor = 0;
            self.filled = 0;
        } else {
            self.buf_start = from;
            self.cursor = (pos - from) as usize;
            self.filled = n;
        }
        Ok(())
    }

    /// Move the current block to the kept ones (reading jumps away from it).
    fn park(&mut self) {
        if self.filled == 0 {
            return;
        }
        let data = if self.kept.len() >= KEEP {
            std::mem::replace(&mut self.buf, self.kept.remove(0).data)
        } else {
            std::mem::take(&mut self.buf)
        };
        self.kept.push(Kept { start: self.buf_start, data, filled: self.filled });
        self.filled = 0;
    }
}

impl Read for LargeReadFile {
    fn read(&mut self, out: &mut [u8]) -> io::Result<usize> {
        if out.is_empty() {
            return Ok(0);
        }
        if self.cursor >= self.filled {
            self.refill()?;
            if self.cursor >= self.filled {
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
        let holds = |start: u64, filled: usize| target >= start && target < start + filled as u64;
        if holds(self.buf_start, self.filled) || (self.filled > 0 && target == self.end()) {
            // In (or at the end of) the current block.
            self.cursor = (target - self.buf_start) as usize;
        } else if let Some(i) = self.kept.iter().position(|k| holds(k.start, k.filled)) {
            // In a kept block: it becomes the current one.
            let k = self.kept.remove(i);
            self.park();
            self.buf = k.data;
            self.buf_start = k.start;
            self.filled = k.filled;
            self.cursor = (target - k.start) as usize;
        } else {
            // Read at the next read.
            self.park();
            self.buf_start = target;
            self.cursor = 0;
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

    fn read_n(r: &mut LargeReadFile, n: usize) -> Vec<u8> {
        let mut got = vec![0u8; n];
        let mut k = 0;
        while k < n {
            let m = r.read(&mut got[k..]).unwrap();
            if m == 0 {
                break;
            }
            k += m;
        }
        got.truncate(k);
        got
    }

    #[test]
    fn reads_and_seeks_like_the_file() {
        let dir = std::env::temp_dir().join(format!("tdgui-largeread-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("data.bin");
        let data: Vec<u8> = (0..(5 * BLOCK + 12345)).map(|i| (i * 7 + i / 251) as u8).collect();
        File::create(&path).unwrap().write_all(&data).unwrap();
        let mut r = LargeReadFile::new(File::open(&path).unwrap());
        assert_eq!(r.byte_len(), Some(data.len() as u64));
        let mut all = Vec::new();
        r.read_to_end(&mut all).unwrap();
        assert_eq!(all, data);
        // Jumps about (a binary search), back into kept blocks, past the end.
        let len = data.len() as u64;
        let places = [
            (0u64, 10usize),
            (BLOCK as u64 - 3, 100),
            (5, 70000),
            (len - 4, 100),
            (1_000_000, 3_000_000),
            (3 * BLOCK as u64 + 17, 5000),
            (BLOCK as u64 + 99, 5000),
            (2 * BLOCK as u64, 300),
            (3 * BLOCK as u64 + 1000, 2 * BLOCK),
            (BLOCK as u64 + 200, 50),
            (70, 10),
            (len + 10, 10),
            (len - 1, 10),
        ];
        for &(pos, n) in &places {
            assert_eq!(r.seek(SeekFrom::Start(pos)).unwrap(), pos);
            let end = (pos as usize + n).min(data.len());
            let from = (pos as usize).min(data.len());
            assert_eq!(read_n(&mut r, n), &data[from..end], "at {pos}");
        }
        r.seek(SeekFrom::Start(100)).unwrap();
        assert_eq!(r.seek(SeekFrom::Current(-50)).unwrap(), 50);
        assert_eq!(read_n(&mut r, 5), &data[50..55]);
        assert_eq!(r.seek(SeekFrom::End(-1)).unwrap(), len - 1);
        let mut b = [0u8; 4];
        assert_eq!(r.read(&mut b).unwrap(), 1);
        assert_eq!(b[0], data[data.len() - 1]);
        assert_eq!(r.read(&mut b).unwrap(), 0);
        std::fs::remove_dir_all(&dir).ok();
    }

    #[test]
    fn cancel_stops_disk_reads() {
        let dir = std::env::temp_dir().join(format!("tdgui-largeread-cancel-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("data.bin");
        File::create(&path).unwrap().write_all(&vec![5u8; 3 * BLOCK]).unwrap();
        let cancel = Arc::new(AtomicBool::new(false));
        let mut r = LargeReadFile::with_cancel(File::open(&path).unwrap(), Some(Arc::clone(&cancel)));
        let mut b = vec![0u8; BLOCK];
        assert_eq!(r.read(&mut b).unwrap(), BLOCK);
        cancel.store(true, Ordering::Relaxed);
        assert!(r.read(&mut b).is_err());
        std::fs::remove_dir_all(&dir).ok();
    }
}
