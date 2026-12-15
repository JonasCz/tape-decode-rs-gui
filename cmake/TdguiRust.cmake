# Builds rust/tdgui-core as shared libraries ("core flavours") that the application loads at
# run time (src/engine/tdcoreloader.cpp), so one installer can carry a fast and a compatible core:
#
#   x86_64   tdgui_core_v3  -C target-cpu=x86-64-v3  (AVX2/FMA/BMI2: the fast one)
#            tdgui_core_v2  -C target-cpu=x86-64-v2  (SSE4.2: runs on any CPU from ~2009 on)
#   others   tdgui_core     the toolchain's default CPU
#
# The flavours are separate cargo builds (own target directories) so that RUSTFLAGS apply to
# the whole dependency tree, not just to our crate. They are copied next to the application as
# tdgui_core_<flavour>.dll / libtdgui_core_<flavour>.so|.dylib (${TDGUI_CORE_OUTPUT_DIR}).
#
# Options:
#   TDGUI_RUST_TARGET_CPU   non-empty (e.g. "native"): build ONE flavour with that -C target-cpu,
#                           named plain tdgui_core (local builds tuned for this machine).
#
# Exposes: TDGUI_CORE_FLAVORS (list of file-name suffixes, "" = plain), TDGUI_CORE_OUTPUT_DIR,
# the target `tdgui_core_all` and the generated header tdgui_core_dyn.h (cmake/GenCoreApi.cmake).
# A build directory configured with another toolchain than the build scripts ask for now
# (RUSTUP_TOOLCHAIN) would keep it: Corrosion caches its choice.
if(DEFINED CACHE{Rust_TOOLCHAIN} AND NOT "$ENV{RUSTUP_TOOLCHAIN}" STREQUAL "")
    string(FIND "$CACHE{Rust_TOOLCHAIN}-" "$ENV{RUSTUP_TOOLCHAIN}-" _pos)
    if(NOT _pos EQUAL 0)
        set(Rust_TOOLCHAIN "$ENV{RUSTUP_TOOLCHAIN}")
    endif()
endif()

include(FetchContent)
FetchContent_Declare(Corrosion
    GIT_REPOSITORY https://github.com/corrosion-rs/corrosion.git
    GIT_TAG v0.6.1
    GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(Corrosion)
# Corrosion is only used for its toolchain discovery (Rust_CARGO, Rust_COMPILER, Rust_CARGO_TARGET).
list(APPEND CMAKE_MODULE_PATH "${corrosion_SOURCE_DIR}/cmake")
find_package(Rust REQUIRED)
# The decoder's std::simd code needs a nightly compiler; with any other it builds its scalar code.
execute_process(COMMAND "${Rust_COMPILER}" --version OUTPUT_VARIABLE _rustc_version OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT _rustc_version MATCHES "nightly")
    message(WARNING "${_rustc_version} is not a nightly compiler: the decoder will be 15-20 % slower")
endif()

set(TDGUI_RUST_TARGET_CPU "" CACHE STRING
    "Build a single core with this Rust -C target-cpu (e.g. native) instead of the v2 + v3 pair")

if(TDGUI_RUST_TARGET_CPU)
    set(_flavors "")
    set(_flavor_cpu_ "${TDGUI_RUST_TARGET_CPU}")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    set(_flavors "v2;v3")
    set(_flavor_cpu_v2 "x86-64-v2")
    set(_flavor_cpu_v3 "x86-64-v3")
else()
    set(_flavors "")
    set(_flavor_cpu_ "")
endif()
set(TDGUI_CORE_FLAVORS "${_flavors}")
if(NOT _flavors)
    set(_flavors "")           # one flavour: the plain one
endif()

set(TDGUI_CORE_OUTPUT_DIR "${CMAKE_BINARY_DIR}/core")
set(TDGUI_CORE_HEADER "${CMAKE_SOURCE_DIR}/rust/tdgui-core/include/tdgui_core.h")
set(_core_sources_glob "${CMAKE_SOURCE_DIR}/rust/tdgui-core/src/*.rs")

# cargo's file name of a cdylib, and ours for a flavour
if(WIN32)
    set(_cargo_lib "tdgui_core.dll")
    set(_our_prefix "")
    set(_our_ext ".dll")
elseif(APPLE)
    set(_cargo_lib "libtdgui_core.dylib")
    set(_our_prefix "lib")
    set(_our_ext ".dylib")
else()
    set(_cargo_lib "libtdgui_core.so")
    set(_our_prefix "lib")
    set(_our_ext ".so")
endif()

set(_core_targets "")
set(_prev "")
if(TDGUI_CORE_FLAVORS)
    set(_iter "${TDGUI_CORE_FLAVORS}")
else()
    set(_iter "PLAIN")
endif()
foreach(_flavor IN LISTS _iter)
    if(_flavor STREQUAL "PLAIN")
        set(_suffix "")
        set(_cpu "${_flavor_cpu_}")
        set(_tname "tdgui_core_plain")
    else()
        set(_suffix "_${_flavor}")
        set(_cpu "${_flavor_cpu_${_flavor}}")
        set(_tname "tdgui_core_${_flavor}")
    endif()
    set(_cargo_target_dir "${CMAKE_BINARY_DIR}/cargo${_suffix}")
    set(_out "${TDGUI_CORE_OUTPUT_DIR}/${_our_prefix}tdgui_core${_suffix}${_our_ext}")
    set(_built "${_cargo_target_dir}/${Rust_CARGO_TARGET}/release/${_cargo_lib}")

    # RUSTFLAGS must replace, not extend, a user's own (they would differ between flavours).
    set(_envcmd ${CMAKE_COMMAND} -E env "RUSTC=${Rust_COMPILER}")
    if(_cpu)
        list(APPEND _envcmd "CARGO_ENCODED_RUSTFLAGS=-Ctarget-cpu=${_cpu}")
    else()
        list(APPEND _envcmd "CARGO_ENCODED_RUSTFLAGS=")
    endif()
    add_custom_target(${_tname} ALL
        COMMAND ${_envcmd}
            "${Rust_CARGO}" build --release --lib
            --manifest-path "${CMAKE_SOURCE_DIR}/rust/tdgui-core/Cargo.toml"
            --target "${Rust_CARGO_TARGET}"
            --target-dir "${_cargo_target_dir}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${TDGUI_CORE_OUTPUT_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_built}" "${_out}"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/rust/tdgui-core"
        COMMENT "Building the Rust core${_suffix} (target-cpu=${_cpu})"
        USES_TERMINAL
        VERBATIM)
    # one cargo at a time: each build.rs rewrites the shared cbindgen header
    if(_prev)
        add_dependencies(${_tname} ${_prev})
    endif()
    set(_prev ${_tname})
    list(APPEND _core_targets ${_tname})
endforeach()
add_custom_target(tdgui_core_all DEPENDS ${_core_targets})

# The application calls the core through function pointers (tdgui_core_dyn.h, generated from
# the cbindgen header once the first flavour has been built).
set(TDGUI_CORE_DYN_HEADER "${CMAKE_BINARY_DIR}/generated/tdgui_core_dyn.h")
# Runs in every build, after cargo, which may just have rewritten the cbindgen header; the
# script leaves an unchanged output alone.
add_custom_target(tdgui_core_dyn
    COMMAND ${CMAKE_COMMAND} "-DIN=${TDGUI_CORE_HEADER}" "-DOUT=${TDGUI_CORE_DYN_HEADER}"
            -P "${CMAKE_SOURCE_DIR}/cmake/GenCoreApi.cmake"
    BYPRODUCTS "${TDGUI_CORE_DYN_HEADER}"
    COMMENT "Generating tdgui_core_dyn.h"
    VERBATIM)
add_dependencies(tdgui_core_dyn tdgui_core_all)
