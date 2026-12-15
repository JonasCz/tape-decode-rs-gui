//! tdgui-core: the Rust side of tape-decode-gui. See docs/PLAN.md §3.
//!
//! Every file the decoder reads or writes is read and written here.
//!
//! - [`source`], [`flacmeta`], [`options`], [`spec`]: inputs (FLAC capture
//!   rules in `flacmeta`) and decoder configuration; [`profiles`]: the embedded
//!   profiles; [`tuning`]: overrides of their decoder parameters.
//! - [`reader`], [`flac`], [`readahead`], [`largeread`]: reading the RF.
//! - [`stream`]: a decode, producing [`field::Field`]s; its threads are
//!   [`pipeline`] (reading from [`tape`]).
//! - [`tbc`]: `.tbc` files; [`cache`]: the preview's decoded frames on disk.
//! - [`hifi`]: HiFi RF captures decoded on the fly (tdgui-hifi).
//! - [`ffi`]: the C ABI (cbindgen → include/tdgui_core.h).
pub mod cache;
pub mod ffi;
pub mod field;
mod flac;
pub mod flacmeta;
pub mod hifi;
mod largeread;
mod metadata;
pub mod options;
mod pipeline;
mod profiles;
mod readahead;
mod reader;
mod request;
mod serial;
pub mod source;
pub mod spec;
pub mod stream;
mod tape;
pub mod tbc;
pub mod tuning;

/// Lock `mutex` also after a thread panicked holding it: that panic ends the
/// decode with an error, and stopping it must not panic in turn.
fn lock<T>(mutex: &std::sync::Mutex<T>) -> std::sync::MutexGuard<'_, T> {
    mutex.lock().unwrap_or_else(std::sync::PoisonError::into_inner)
}

#[cfg(test)]
mod tests;

/// The decoder allocates and frees large buffers from many threads.
#[global_allocator]
static ALLOCATOR: mimalloc::MiMalloc = mimalloc::MiMalloc;
