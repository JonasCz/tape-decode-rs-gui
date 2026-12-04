//! C ABI consumed by the Qt application (plan §3.3).
use std::os::raw::c_char;

/// NUL-terminated version string of tdgui-core (static storage).
#[no_mangle]
pub extern "C" fn td_core_version() -> *const c_char {
    concat!(env!("CARGO_PKG_VERSION"), "\0").as_ptr() as *const c_char
}
