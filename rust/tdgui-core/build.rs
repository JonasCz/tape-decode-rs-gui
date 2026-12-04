//! Regenerates `include/tdgui_core.h` from the `extern "C"` items in
//! `src/ffi.rs` with cbindgen. The header is committed so the C ABI is
//! reviewable in diffs; a build that changes it shows up in `git status`.
use std::env;
use std::path::PathBuf;

fn main() {
    let crate_dir = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    println!("cargo:rerun-if-changed=src/ffi.rs");
    println!("cargo:rerun-if-changed=cbindgen.toml");
    let config = cbindgen::Config::from_file(crate_dir.join("cbindgen.toml"))
        .expect("cbindgen.toml");
    match cbindgen::Builder::new()
        .with_crate(&crate_dir)
        .with_config(config)
        .generate()
    {
        Ok(bindings) => {
            bindings.write_to_file(crate_dir.join("include/tdgui_core.h"));
        }
        Err(err) => panic!("cbindgen failed: {err}"),
    }
}
