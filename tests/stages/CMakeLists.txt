# Stage tests (ChromaStage, DropoutCorrector).
#
# The golden tests need TBCs made by the upstream tape-decode CLI from the
# sample slice; they are generated into the build tree by the
# `stages_testdata` fixture and skipped when unavailable:
#   TDGUI_SAMPLE_DIR   directory holding slice_10s_3s.s16
#   TDGUI_TAPE_DECODE  path of the tape-decode CLI (or set the cache variable
#                      TDGUI_TAPE_DECODE_CLI at configure time)
# Generated data lives in <build>/tests/stages/testdata (override with
# TDGUI_STAGES_TESTDATA).

find_package(Qt6 REQUIRED COMPONENTS Test)

find_program(_tdgui_td_cli NAMES tape-decode)
set(TDGUI_TAPE_DECODE_CLI "${_tdgui_td_cli}" CACHE FILEPATH "tape-decode CLI used to generate stage test data")
if(NOT TDGUI_TAPE_DECODE_CLI)
    set(TDGUI_TAPE_DECODE_CLI "")
endif()
set(_testdata_dir "${CMAKE_CURRENT_BINARY_DIR}/testdata")

# --- reference tools, built from upstream main.cpp files ---------------------
# tbc-chroma-decoder: upstream main.cpp against our tbc-chroma library (the
# only source difference is the patched comb.cpp, D6).
add_executable(tdgui-ref-chroma-decoder ${TBC_TOOLS_SRC}/tbc-chroma-decoder/main.cpp)
target_compile_options(tdgui-ref-chroma-decoder PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang>:-w>)
target_link_libraries(tdgui-ref-chroma-decoder PRIVATE tbc-chroma tbc-library Qt6::Core)

# tbc-dropout-correct: entirely upstream (unpatched dropoutcorrect.cpp and
# CorrectorPool; vbidecoder for its multi-source path).
add_executable(tdgui-ref-dropout-correct
    ${TBC_TOOLS_SRC}/tbc-dropout-correct/main.cpp
    ${TBC_TOOLS_SRC}/tbc-dropout-correct/correctorpool.cpp
    ${TBC_TOOLS_SRC}/tbc-dropout-correct/correctorpool.h
    ${TBC_TOOLS_SRC}/tbc-dropout-correct/dropoutcorrect.cpp
    ${TBC_TOOLS_SRC}/tbc-dropout-correct/dropoutcorrect.h
    ${TBC_TOOLS_SRC}/library/tbc/vbidecoder.cpp
)
set_target_properties(tdgui-ref-dropout-correct PROPERTIES AUTOMOC ON)
target_include_directories(tdgui-ref-dropout-correct BEFORE PRIVATE ${TBC_TOOLS_SRC}/tbc-dropout-correct)
target_compile_options(tdgui-ref-dropout-correct PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang>:-w>)
target_link_libraries(tdgui-ref-dropout-correct PRIVATE tbc-library Qt6::Core)

# --- test data fixture -----------------------------------------------------------
function(tdgui_stage_test_defs target)
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_definitions(${target} PRIVATE
        TDGUI_STAGES_TESTDATA_DEFAULT="${_testdata_dir}"
        TDGUI_TAPE_DECODE_DEFAULT="${TDGUI_TAPE_DECODE_CLI}"
        TDGUI_REF_CHROMA_DECODER="$<TARGET_FILE:tdgui-ref-chroma-decoder>"
        TDGUI_REF_DROPOUT_CORRECT="$<TARGET_FILE:tdgui-ref-dropout-correct>")
endfunction()

add_executable(tdgui-stages-make-testdata make_testdata.cpp stagestestutil.h)
tdgui_stage_test_defs(tdgui-stages-make-testdata)
target_link_libraries(tdgui-stages-make-testdata PRIVATE tdgui-stages Qt6::Core)
add_test(NAME stages_testdata COMMAND tdgui-stages-make-testdata)
set_tests_properties(stages_testdata PROPERTIES
    FIXTURES_SETUP stages_data
    ENVIRONMENT "TDGUI_STAGES_TESTDATA=${_testdata_dir}"
    TIMEOUT 600)

# --- tests -------------------------------------------------------------------------
foreach(_t dropoutcorrector chromastage)
    add_executable(tst_${_t} tst_${_t}.cpp stagestestutil.h)
    set_target_properties(tst_${_t} PROPERTIES AUTOMOC ON)
    tdgui_stage_test_defs(tst_${_t})
    target_link_libraries(tst_${_t} PRIVATE tdgui-stages Qt6::Core Qt6::Gui Qt6::Test)
    add_dependencies(tst_${_t} tdgui-ref-chroma-decoder tdgui-ref-dropout-correct)
    add_test(NAME stages_${_t} COMMAND tst_${_t})
    set_tests_properties(stages_${_t} PROPERTIES
        FIXTURES_REQUIRED stages_data
        ENVIRONMENT "TDGUI_STAGES_TESTDATA=${_testdata_dir};QT_QPA_PLATFORM=offscreen"
        TIMEOUT 1200)
endforeach()

tdgui_test_environment()
