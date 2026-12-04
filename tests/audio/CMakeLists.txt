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
set_tests_properties(hifi_rust PROPERTIES
    ENVIRONMENT "CARGO_TARGET_DIR=${CMAKE_BINARY_DIR}/cargo-hifi-tests"
    TIMEOUT 1800)
