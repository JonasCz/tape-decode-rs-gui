# Selected tbc-tools libraries, built from our own source lists (plan §3.2, D4).
#
# third_party/tbc-tools is a pinned submodule that is never edited. Files we
# had to change are copied to src/thirdparty_patched/tbc-tools/<same path>
# (provenance header + `// LOCAL:` markers) and listed in docs/UPSTREAM.md.
#
# Targets:
#   tbc-library  STATIC  metadata model (TbcMetaData, JSON + SQLite I/O),
#                        SourceVideo, dropouts, line filters. No VBI code.
#   tbc-chroma   STATIC  chroma decoder classes of tbc-chroma-decoder (PAL 2D /
#                        Transform 2D/3D, NTSC 1D/2D/3D comb, NN Transform 3D,
#                        mono, SECAM FM / pre-demod, ComponentFrame, SourceField,
#                        OutputWriter, DecoderPool). No main.cpp, no CUDA.
#                        Patched comb.cpp (D6): with ONNX Runtime
#                        (cmake/OnnxRuntime.cmake) LDCHROMA_HAS_ONNX=1 and the
#                        embedded NN model; without it LDCHROMA_HAS_ONNX=0 and
#                        the stub header.
#   tbc-dropout  STATIC  DropOutCorrect::correctFrame (patched, D3).
#   tdgui-stages STATIC  our ChromaStage / DropoutCorrector (src/stages).
#
# Test-only reference tools (tbc-chroma-decoder / tbc-dropout-correct built
# from the upstream main.cpp files) are defined in tests/stages.

find_package(Qt6 REQUIRED COMPONENTS Core Gui Sql)
find_package(PkgConfig REQUIRED)
pkg_check_modules(TDGUI_FFTW3 REQUIRED IMPORTED_TARGET fftw3)

set(TBC_TOOLS_ROOT "${CMAKE_SOURCE_DIR}/third_party/tbc-tools" CACHE INTERNAL "")
set(TBC_TOOLS_SRC "${TBC_TOOLS_ROOT}/src" CACHE INTERNAL "")
set(TBC_TOOLS_PATCHED "${CMAKE_SOURCE_DIR}/src/thirdparty_patched/tbc-tools" CACHE INTERNAL "")
set(TBC_TOOLS_COMMIT "e57936d6615164864c6bd1560e86dce081b28b6b")

if(NOT EXISTS "${TBC_TOOLS_SRC}/library/tbc/tbcmetadata.h")
    message(FATAL_ERROR "third_party/tbc-tools is missing: run `git submodule update --init third_party/tbc-tools`")
endif()

# Upstream sets these globally; keep them local to our targets.
set(_tbc_common_defs _USE_MATH_DEFINES APP_BRANCH="tdgui" APP_COMMIT="${TBC_TOOLS_COMMIT}"
    APP_VERSION="tbc-tools@${TBC_TOOLS_COMMIT}")
if(WIN32)
    list(APPEND _tbc_common_defs NOMINMAX)
endif()

# Upstream code is not warning-clean; do not let our warning flags spam the build.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(_tbc_quiet -w)
elseif(MSVC)
    set(_tbc_quiet /w)
endif()

# --- tbc-library ------------------------------------------------------------
# Subset of src/library/tbc. sqliteio is needed because TbcMetaData::read/write
# handle both .db and .json; it is the only reason for Qt6::Sql.
add_library(tbc-library STATIC
    ${TBC_TOOLS_SRC}/library/tbc/dropouts.cpp
    ${TBC_TOOLS_SRC}/library/tbc/filters.cpp
    ${TBC_TOOLS_SRC}/library/tbc/jsonio.cpp
    ${TBC_TOOLS_SRC}/library/tbc/logging.cpp
    ${TBC_TOOLS_SRC}/library/tbc/sourcevideo.cpp
    ${TBC_TOOLS_SRC}/library/tbc/sqliteio.cpp
    ${TBC_TOOLS_SRC}/library/tbc/tbcmetadata.cpp
)
target_include_directories(tbc-library PUBLIC
    ${TBC_TOOLS_SRC}/library
    ${TBC_TOOLS_SRC}/library/tbc
    ${TBC_TOOLS_SRC}/library/filter)
target_compile_definitions(tbc-library PUBLIC ${_tbc_common_defs})
target_compile_options(tbc-library PRIVATE ${_tbc_quiet})
target_link_libraries(tbc-library PUBLIC Qt6::Core PRIVATE Qt6::Sql)
set_target_properties(tbc-library PROPERTIES POSITION_INDEPENDENT_CODE ON)

# --- tbc-chroma -------------------------------------------------------------
include(OnnxRuntime)
set(_chroma ${TBC_TOOLS_SRC}/tbc-chroma-decoder)
if(TDGUI_HAS_ONNXRUNTIME)
    # Embed the nnTransform3D model as upstream's
    # src/tbc-chroma-decoder/CMakeLists.txt does (same file, symbol and header
    # names), regenerated when the model changes.
    set(_nn_model_file "${_chroma}/resources/chroma_net_v2.onnx")
    if(NOT EXISTS "${_nn_model_file}")
        message(FATAL_ERROR "Missing nnTransform3D model: ${_nn_model_file}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_nn_model_file}")
    set(_nn_model_dir "${CMAKE_BINARY_DIR}/tbc-chroma-model")
    file(READ "${_nn_model_file}" _nn_model_hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _nn_model_array "${_nn_model_hex}")
    string(LENGTH "${_nn_model_hex}" _nn_model_hex_len)
    math(EXPR _nn_model_size "${_nn_model_hex_len} / 2")
    file(CONFIGURE OUTPUT "${_nn_model_dir}/chroma_net_v2_onnx_data.h" CONTENT
        "#pragma once\n#include <cstddef>\nextern const unsigned char kChromaNetV2OnnxData[];\nextern const std::size_t kChromaNetV2OnnxDataSize;\n")
    file(CONFIGURE OUTPUT "${_nn_model_dir}/chroma_net_v2_onnx_data.cpp" CONTENT
        "#include \"chroma_net_v2_onnx_data.h\"\nconst unsigned char kChromaNetV2OnnxData[] = {${_nn_model_array}};\nconst std::size_t kChromaNetV2OnnxDataSize = ${_nn_model_size};\n")
    unset(_nn_model_hex)
    unset(_nn_model_array)
    set(_nn_model_source "${_nn_model_dir}/chroma_net_v2_onnx_data.cpp")
else()
    set(_nn_model_source "")
endif()
add_library(tbc-chroma STATIC
    ${TBC_TOOLS_PATCHED}/src/tbc-chroma-decoder/comb.cpp   # LOCAL (D6)
    ${_nn_model_source}
    ${_chroma}/componentframe.cpp
    ${_chroma}/decoder.cpp
    ${_chroma}/decoderpool.cpp
    ${_chroma}/framecanvas.cpp
    ${_chroma}/monodecoder.cpp
    ${_chroma}/ntscdecoder.cpp
    ${_chroma}/outputwriter.cpp
    ${_chroma}/palcolour.cpp
    ${_chroma}/paldecoder.cpp
    ${_chroma}/secambleed.cpp
    ${_chroma}/secamdecoder.cpp
    ${_chroma}/secampredemoddecoder.cpp
    ${_chroma}/sourcefield.cpp
    ${_chroma}/transformpal.cpp
    ${_chroma}/transformpal2d.cpp
    ${_chroma}/transformpal3d.cpp
    # headers with Q_OBJECT, for AUTOMOC
    ${_chroma}/decoder.h
    ${_chroma}/monodecoder.h
    ${_chroma}/ntscdecoder.h
    ${_chroma}/paldecoder.h
    ${_chroma}/secamdecoder.h
    ${_chroma}/secampredemoddecoder.h
)
target_include_directories(tbc-chroma PUBLIC ${_chroma})
target_compile_options(tbc-chroma PRIVATE ${_tbc_quiet})
target_link_libraries(tbc-chroma PUBLIC tbc-library Qt6::Core PkgConfig::TDGUI_FFTW3)
if(TDGUI_HAS_ONNXRUNTIME)
    # upstream comb.h includes <onnxruntime_cxx_api.h>, so the include path is public
    target_include_directories(tbc-chroma PRIVATE "${_nn_model_dir}")
    target_compile_definitions(tbc-chroma PUBLIC LDCHROMA_HAS_CUDA=0 LDCHROMA_HAS_ONNX=1)
    target_link_libraries(tbc-chroma PUBLIC tdgui::onnxruntime ${CMAKE_DL_LIBS})
else()
    # The stub directory comes first: upstream comb.h includes <onnxruntime_cxx_api.h>.
    target_include_directories(tbc-chroma BEFORE PUBLIC ${TBC_TOOLS_PATCHED}/stubs)
    target_compile_definitions(tbc-chroma PUBLIC LDCHROMA_HAS_CUDA=0 LDCHROMA_HAS_ONNX=0)
endif()
set_target_properties(tbc-chroma PROPERTIES AUTOMOC ON POSITION_INDEPENDENT_CODE ON)

# --- tbc-dropout ------------------------------------------------------------
add_library(tbc-dropout STATIC
    ${TBC_TOOLS_PATCHED}/src/tbc-dropout-correct/dropoutcorrect.cpp   # LOCAL (D3)
)
target_include_directories(tbc-dropout PUBLIC ${TBC_TOOLS_PATCHED}/src/tbc-dropout-correct)
target_compile_options(tbc-dropout PRIVATE ${_tbc_quiet})
target_link_libraries(tbc-dropout PUBLIC tbc-library Qt6::Core)
set_target_properties(tbc-dropout PROPERTIES POSITION_INDEPENDENT_CODE ON)

unset(_chroma)
unset(_nn_model_source)

# --- tdgui-stages (our wrappers) ---------------------------------------------
add_subdirectory(${CMAKE_SOURCE_DIR}/src/stages ${CMAKE_BINARY_DIR}/src/stages)
