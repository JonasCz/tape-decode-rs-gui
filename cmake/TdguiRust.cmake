# Builds rust/tdgui-core (staticlib) with Corrosion and exposes it as the
# `tdgui-core` CMake target, with the cbindgen header on its include path.
include(FetchContent)
FetchContent_Declare(Corrosion
    GIT_REPOSITORY https://github.com/corrosion-rs/corrosion.git
    GIT_TAG v0.5.2
    GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(Corrosion)

# tape-decode assumes an x86-64-v3 baseline (plan §10). Developers may set
# TDGUI_RUST_TARGET_CPU=native for local builds.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    set(_tdgui_cpu_default "x86-64-v3")
else()
    set(_tdgui_cpu_default "")
endif()
set(TDGUI_RUST_TARGET_CPU "${_tdgui_cpu_default}" CACHE STRING
    "Rust -C target-cpu for tdgui-core (empty = toolchain default)")

corrosion_import_crate(
    MANIFEST_PATH "${CMAKE_SOURCE_DIR}/rust/tdgui-core/Cargo.toml"
    CRATES tdgui-core
    CRATE_TYPES staticlib
    PROFILE release)
if(TDGUI_RUST_TARGET_CPU)
    corrosion_add_target_rustflags(tdgui_core "-Ctarget-cpu=${TDGUI_RUST_TARGET_CPU}")
endif()
target_include_directories(tdgui_core INTERFACE "${CMAKE_SOURCE_DIR}/rust/tdgui-core/include")
