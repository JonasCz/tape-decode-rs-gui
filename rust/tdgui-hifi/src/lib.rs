//! tdgui-hifi: VHS / Video8 HiFi (AFM) audio decoding with random access.
//!
//! A Rust port of hifi-decode from vhs-decode (`vhsdecode/hifi/`, GPL-3),
//! restructured for seeking (plan §4.9; divergences in docs/UPSTREAM.md):
//!
//! - [`params`]: options and standards.
//! - [`frontend`]: RF → per-channel audio at the output rate for one block.
//! - [`post`]: DC blocker, de-emphasis, expander, stereo mix, gain.
//! - [`fir`], [`demod`], [`doc`], [`headswitch`]: front-end stages.
//! - [`design`], [`iir`], [`peaks`]: scipy.signal equivalents.
//! - [`stream`]: block grid, caches, warm-up and prefetch.
pub mod demod;
pub mod design;
pub mod doc;
pub mod fir;
pub mod frontend;
pub mod headswitch;
pub mod iir;
pub mod params;
pub mod peaks;
pub mod post;
pub mod stream;
pub mod testsupport;

pub use params::HifiOptions;
pub use stream::{HifiStream, RfOpener, RfReader};
