//! Code copied from the tape-decode-rs CLI crate (plan §3.2, divergence D2).
//!
//! Every file starts with a provenance header (upstream path, commit, local
//! changes) and marks each local change with `// LOCAL:`.
//! `scripts/upstream-diff.sh` diffs them against the pinned submodule; the list
//! lives in `docs/upstream-files.txt`. Keep changes minimal.
#![allow(dead_code)]

// Upstream statements are kept verbatim where they were rearranged.
#[allow(clippy::let_and_return, clippy::needless_borrow)]
pub mod cli;
pub mod decode;
pub mod fields_match;
pub mod flac;
pub mod metadata;
pub mod profiles;
pub mod reader;
pub mod spec_metadata;
