//! Crate tests that need the readers, the C ABI or sample data. They live in
//! the library's test binary (one LTO link instead of one per test file).
//!
//! Golden tests run only when `TDGUI_SAMPLE_DIR` names a directory holding
//! `slice_10s_3s.s16` (and `video_rf_12-bit_40msps.flac` for the MISRC seek
//! test); see `golden.rs` for the requirements on the upstream CLI binary.
mod ffi_smoke;
mod golden;
mod readers;

use std::path::PathBuf;

/// A fresh scratch directory for one test.
pub fn scratch_dir(name: &str) -> PathBuf {
    let dir = std::env::temp_dir().join(format!("tdgui-core-test-{}-{name}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    dir
}

/// Deterministic pseudo-random 16-bit samples limited to `bits` of amplitude.
pub fn noise_s16(n: usize, bits: u32, seed: u64) -> Vec<i16> {
    let mut state = seed.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
    let half = 1i32 << (bits - 1);
    (0..n)
        .map(|i| {
            state = state.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
            let r = ((state >> 33) as i32) % half;
            // A slow ramp under the noise makes misplaced seeks obvious.
            let ramp = ((i / 997) % 64) as i32 - 32;
            (r / 2 + ramp * (half / 128)).clamp(-half, half - 1) as i16
        })
        .collect()
}

pub fn write_s16(path: &std::path::Path, samples: &[i16]) {
    let bytes: Vec<u8> = samples.iter().flat_map(|s| s.to_le_bytes()).collect();
    std::fs::write(path, bytes).unwrap();
}
