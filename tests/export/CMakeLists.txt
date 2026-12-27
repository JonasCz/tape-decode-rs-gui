# Export tests: ffmpeg argument building (tbc-video-export port, D8) and the
# golden export equivalence test (plan §7).
find_package(Qt6 REQUIRED COMPONENTS Test)

qt_add_executable(tst_ffmpegargs tst_ffmpegargs.cpp)
target_link_libraries(tst_ffmpegargs PRIVATE tdgui-app Qt6::Test)
target_compile_definitions(tst_ffmpegargs PRIVATE
    TDGUI_EXPORT_PROFILES="${CMAKE_SOURCE_DIR}/resources/export-profiles.json"
    TDGUI_TBC_VIDEO_EXPORT_SRC="${TBC_TOOLS_SRC}/tbc-video-export/src")
add_test(NAME export_ffmpegargs COMMAND tst_ffmpegargs)
set_tests_properties(export_ffmpegargs PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 300)

# Golden export: ExportJob (ours) vs tape-decode CLI + tbc-video-export driving
# tbc-dropout-correct / tbc-chroma-decoder built from upstream sources.
# Needs $TDGUI_SAMPLE_DIR (slice_10s_3s.s16, baseband_stereo_ch1_ch2.wav),
# the tape-decode CLI (TDGUI_TAPE_DECODE or -DTDGUI_TAPE_DECODE_CLI), python3
# and ffmpeg; exits 77 (skipped) otherwise.
qt_add_executable(tst_exportgolden tst_exportgolden.cpp)
target_link_libraries(tst_exportgolden PRIVATE tdgui-app)
add_dependencies(tst_exportgolden tdgui-ref-chroma-decoder tdgui-ref-dropout-correct)
target_compile_definitions(tst_exportgolden PRIVATE
    TDGUI_EXPORT_PROFILES="${CMAKE_SOURCE_DIR}/resources/export-profiles.json"
    TDGUI_TBC_VIDEO_EXPORT_SRC="${TBC_TOOLS_SRC}/tbc-video-export/src"
    TDGUI_TAPE_DECODE_DEFAULT="${TDGUI_TAPE_DECODE_CLI}"
    TDGUI_REF_CHROMA_DECODER="$<TARGET_FILE:tdgui-ref-chroma-decoder>"
    TDGUI_REF_DROPOUT_CORRECT="$<TARGET_FILE:tdgui-ref-dropout-correct>"
    TDGUI_EXPORT_WORKDIR="${CMAKE_CURRENT_BINARY_DIR}/golden")
add_test(NAME export_golden COMMAND tst_exportgolden)
set_tests_properties(export_golden PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    SKIP_RETURN_CODE 77
    TIMEOUT 1800)

# Export with a HiFi RF audio track (R12 with HiFi): needs $TDGUI_SAMPLE_DIR
# (slice_10s_3s.s16, hifi_rf_8-bit_5msps.flac); exits 77 (skipped) otherwise.
qt_add_executable(tst_hifiexport tst_hifiexport.cpp)
target_link_libraries(tst_hifiexport PRIVATE tdgui-app)
add_test(NAME export_hifi COMMAND tst_hifiexport)
set_tests_properties(export_hifi PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    SKIP_RETURN_CODE 77
    TIMEOUT 900)

# Queue-export window (settings binding, empty states) and quickexport::run
# without a capture; no samples needed.
qt_add_executable(tst_exportdialog tst_exportdialog.cpp)
target_link_libraries(tst_exportdialog PRIVATE tdgui-app Qt6::Test)
add_test(NAME export_dialog COMMAND tst_exportdialog)
set_tests_properties(export_dialog PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)

# `tape-decode-gui --decode` run as a program; its decode needs $TDGUI_SYNTH_SAMPLE.
qt_add_executable(tst_decodecli tst_decodecli.cpp)
target_link_libraries(tst_decodecli PRIVATE Qt6::Core Qt6::Test)
add_dependencies(tst_decodecli tape-decode-gui)
target_compile_definitions(tst_decodecli PRIVATE TDGUI_APP="$<TARGET_FILE:tape-decode-gui>")
add_test(NAME export_decodecli COMMAND tst_decodecli)
set_tests_properties(export_decodecli PROPERTIES TIMEOUT 600)

tdgui_test_environment()
