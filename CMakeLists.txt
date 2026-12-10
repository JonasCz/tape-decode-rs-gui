cmake_minimum_required(VERSION 3.22)

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" _tdgui_version_json)
string(JSON TDGUI_VERSION GET "${_tdgui_version_json}" version)
project(tape-decode-gui VERSION ${TDGUI_VERSION} LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# LOCAL: MinGW defines _stdcall (used by onnxruntime_c_api.h's ORT_API_CALL) only in GNU mode.
if(MINGW)
    set(CMAKE_CXX_EXTENSIONS ON)
else()
    set(CMAKE_CXX_EXTENSIONS OFF)
endif()
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

option(TDGUI_BUILD_TESTS "Build unit and golden tests" ON)
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

find_package(Qt6 6.2 REQUIRED COMPONENTS Core Gui Widgets Multimedia Concurrent Svg Network)
# qt_standard_project_setup() needs Qt 6.3; Ubuntu 22.04 (the .deb baseline) has 6.2.
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC ON)
include(GNUInstallDirs)

# --- Rust core (tdgui-core) via Corrosion -----------------------------------
include(TdguiRust)

# --- Selected tbc-tools libraries (our own source lists, plan D4) ----------
include(TbcTools)

# --- Application ------------------------------------------------------------
add_subdirectory(src)

if(TDGUI_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
