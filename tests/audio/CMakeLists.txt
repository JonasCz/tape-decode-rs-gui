# HiFi decode quality against the Python reference (hifi-decode) and the
# capture's linear audio: needs $TDGUI_SAMPLE_DIR with
# hifi_rf_8-bit_5msps.flac, hifi_ref_default.wav (hifi-decode output, see
# docs/UPSTREAM.md D9-D12) and baseband_stereo_ch1_ch2.wav; exits 77 (skipped)
# otherwise.
qt_add_executable(tst_hifiquality tst_hifiquality.cpp)
target_link_libraries(tst_hifiquality PRIVATE tdgui-app)
add_test(NAME hifi_quality COMMAND tst_hifiquality)
set_tests_properties(hifi_quality PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    SKIP_RETURN_CODE 77
    TIMEOUT 600)

# The HiFi decoder's Rust tests (filter design against scipy, synthetic FM
# tone in / tone out, random-access determinism, overview), run through cargo
# with their own target directory.
if(DEFINED Rust_CARGO_CACHED)
    set(TDGUI_CARGO "${Rust_CARGO_CACHED}")
else()
    find_program(TDGUI_CARGO cargo REQUIRED)
endif()
add_test(NAME hifi_rust
    COMMAND "${TDGUI_CARGO}" test --release --manifest-path "${CMAKE_SOURCE_DIR}/rust/tdgui-hifi/Cargo.toml")
# The rustc beside that cargo: from PATH, the rustup proxy would pick the default toolchain
# (e.g. MSVC on Windows), which does not match the GNU one the build uses.
set(_hifi_env "CARGO_TARGET_DIR=${CMAKE_BINARY_DIR}/cargo-hifi-tests")
get_filename_component(_cargo_dir "${TDGUI_CARGO}" DIRECTORY)
if(EXISTS "${_cargo_dir}/rustc${CMAKE_EXECUTABLE_SUFFIX}")
    list(APPEND _hifi_env "RUSTC=${_cargo_dir}/rustc${CMAKE_EXECUTABLE_SUFFIX}"
         "RUSTDOC=${_cargo_dir}/rustdoc${CMAKE_EXECUTABLE_SUFFIX}")
endif()
set_tests_properties(hifi_rust PROPERTIES
    ENVIRONMENT "${_hifi_env}"
    TIMEOUT 1800)

tdgui_test_environment()
