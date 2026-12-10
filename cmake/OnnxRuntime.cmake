# ONNX Runtime for tbc-tools' neural-network chroma decoder (NN Transform 3D,
# `nntsc3d` / `nntransform3d`; see docs/UPSTREAM.md D6 and docs/building.md).
#
# We use Microsoft's official prebuilt CPU release archives (MIT licence),
# pinned by version and SHA-256 below, downloaded once into a cache folder
# under build/ (never committed) and bundled with the application by the
# package scripts.
#
# Cache variables:
#   TDGUI_WITH_ONNXRUNTIME   AUTO (default; or $ENV{TDGUI_WITH_ONNXRUNTIME}) | ON | OFF
#                            AUTO: use ONNX Runtime when TDGUI_ONNXRUNTIME_DIR is
#                            set or the pinned archive can be fetched; otherwise
#                            build without it (warning). ON: same, but failing is
#                            an error. OFF: build without (the NN decoders are
#                            then reported as unavailable).
#   TDGUI_ONNXRUNTIME_DIR    an extracted ONNX Runtime release (include/, lib/).
#                            Empty = the pinned archive for this platform,
#                            downloaded into TDGUI_ONNXRUNTIME_CACHE.
#   TDGUI_ONNXRUNTIME_CACHE  download/extract folder (default <source>/build/onnxruntime,
#                            shared by all build directories; CI caches it).
#
# Results (when found): target tdgui::onnxruntime (SHARED IMPORTED),
#   TDGUI_HAS_ONNXRUNTIME = ON, TDGUI_ONNXRUNTIME_ROOT, TDGUI_ONNXRUNTIME_RUNTIME
#   (the shared library file) and TDGUI_ONNXRUNTIME_RUNTIME_NAME (the file name the
#   application loads it by: the SONAME on Linux, the install name on macOS).
#   tdgui_onnxruntime_deploy(<target>) puts that library where <target> finds it
#   (next to the executable, or in the .app's Contents/Frameworks) with a relative
#   run path, so the build-tree binary runs and the package scripts can copy it as is.
#
# Script mode (used by scripts/install-deps.sh|ps1 to fetch ahead of the build):
#   cmake [-DTDGUI_ONNXRUNTIME_PLATFORM=<key>] [-DTDGUI_ONNXRUNTIME_CACHE=<dir>] -P cmake/OnnxRuntime.cmake

set(TDGUI_ONNXRUNTIME_VERSION "1.23.2")
# 1.23.2 is the newest release that still ships macOS x86_64 (osx-x86_64) archives.
# Assets of https://github.com/microsoft/onnxruntime/releases/tag/v1.23.2
set(_tdgui_ort_assets
    "linux-x64|onnxruntime-linux-x64-1.23.2.tgz|1fa4dcaef22f6f7d5cd81b28c2800414350c10116f5fdd46a2160082551c5f9b"
    "linux-aarch64|onnxruntime-linux-aarch64-1.23.2.tgz|7c63c73560ed76b1fac6cff8204ffe34fe180e70d6582b5332ec094810241e5c"
    "osx-arm64|onnxruntime-osx-arm64-1.23.2.tgz|b4d513ab2b26f088c66891dbbc1408166708773d7cc4163de7bdca0e9bbb7856"
    "osx-x86_64|onnxruntime-osx-x86_64-1.23.2.tgz|d10359e16347b57d9959f7e80a225a5b4a66ed7d7e007274a15cae86836485a6"
    "win-x64|onnxruntime-win-x64-1.23.2.zip|0b38df9af21834e41e73d602d90db5cb06dbd1ca618948b8f1d66d607ac9f3cd"
    "win-arm64|onnxruntime-win-arm64-1.23.2.zip|1cfe88b6435df3b5fb0e9f6bd7d6f5df1e887b6174de7f6e2a47bab956f3f168"
)
set(_tdgui_ort_url_base "https://github.com/microsoft/onnxruntime/releases/download/v${TDGUI_ONNXRUNTIME_VERSION}")

# Release platform key for an OS (Linux|Darwin|Windows) and a processor name.
function(_tdgui_ort_platform_key os proc out)
    string(TOLOWER "${proc}" proc)
    if(proc MATCHES "^(x86_64|amd64|x64)$")
        set(arm OFF)
    elseif(proc MATCHES "^(aarch64|arm64)$")
        set(arm ON)
    else()
        set(${out} "" PARENT_SCOPE)
        return()
    endif()
    if(os STREQUAL "Linux")
        set(key linux-x64)
        if(arm)
            set(key linux-aarch64)
        endif()
    elseif(os STREQUAL "Darwin")
        set(key osx-x86_64)
        if(arm)
            set(key osx-arm64)
        endif()
    elseif(os STREQUAL "Windows")
        set(key win-x64)
        if(arm)
            set(key win-arm64)
        endif()
    else()
        set(key "")
    endif()
    set(${out} "${key}" PARENT_SCOPE)
endfunction()

# Download (if needed), verify and extract the pinned archive for <key> into
# <cache>; sets <out_dir> to the extracted root, or "" with <out_err> set.
function(_tdgui_ort_fetch key cache out_dir out_err)
    set(${out_dir} "" PARENT_SCOPE)
    set(file "")
    foreach(a IN LISTS _tdgui_ort_assets)
        string(REPLACE "|" ";" a "${a}")
        list(GET a 0 k)
        if(k STREQUAL key)
            list(GET a 1 file)
            list(GET a 2 sha)
        endif()
    endforeach()
    if(NOT file)
        set(${out_err} "no prebuilt ONNX Runtime ${TDGUI_ONNXRUNTIME_VERSION} archive for platform '${key}'" PARENT_SCOPE)
        return()
    endif()
    string(REGEX REPLACE "\\.(tgz|zip)$" "" name "${file}")
    set(root "${cache}/${name}")
    set(stamp "${root}/.tdgui-sha256")
    if(EXISTS "${stamp}")
        file(READ "${stamp}" have)
        string(STRIP "${have}" have)
        if(have STREQUAL sha)
            set(${out_dir} "${root}" PARENT_SCOPE)
            return()
        endif()
    endif()

    file(MAKE_DIRECTORY "${cache}")
    set(archive "${cache}/${file}")
    if(EXISTS "${archive}")
        file(SHA256 "${archive}" have)
        if(NOT have STREQUAL sha)
            file(REMOVE "${archive}")
        endif()
    endif()
    if(NOT EXISTS "${archive}")
        message(STATUS "Downloading ONNX Runtime ${TDGUI_ONNXRUNTIME_VERSION} (${file})")
        file(DOWNLOAD "${_tdgui_ort_url_base}/${file}" "${archive}.part"
             STATUS st TLS_VERIFY ON INACTIVITY_TIMEOUT 60)
        list(GET st 0 code)
        if(NOT code EQUAL 0)
            list(GET st 1 msg)
            file(REMOVE "${archive}.part")
            set(${out_err} "download of ${_tdgui_ort_url_base}/${file} failed: ${msg}" PARENT_SCOPE)
            return()
        endif()
        file(SHA256 "${archive}.part" have)
        if(NOT have STREQUAL sha)
            file(REMOVE "${archive}.part")
            set(${out_err} "${file}: SHA-256 ${have} does not match the pinned ${sha}" PARENT_SCOPE)
            return()
        endif()
        file(RENAME "${archive}.part" "${archive}")
    endif()

    # Only what we use: headers, the shared library (not the 380 MB of Windows .pdb files),
    # the licence and notices.
    # (Every pattern must match something in the archive.)
    if(key MATCHES "^linux")
        set(libs "*/lib/libonnxruntime.so*")
    elseif(key MATCHES "^osx")
        set(libs "*/lib/libonnxruntime*.dylib")
    else()
        set(libs "*/lib/onnxruntime.dll" "*/lib/onnxruntime.lib")
    endif()
    file(REMOVE_RECURSE "${root}")
    file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${cache}"
         PATTERNS "*/include/*" ${libs} "*/LICENSE" "*/ThirdPartyNotices.txt" "*/VERSION_NUMBER")
    if(NOT EXISTS "${root}/include/onnxruntime_cxx_api.h")
        set(${out_err} "${archive} did not extract to ${root}" PARENT_SCOPE)
        return()
    endif()
    file(WRITE "${stamp}" "${sha}\n")
    set(${out_dir} "${root}" PARENT_SCOPE)
endfunction()

# --- script mode ---------------------------------------------------------------------
if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
    if(NOT TDGUI_ONNXRUNTIME_PLATFORM)
        # cmake -P does not set CMAKE_HOST_SYSTEM_PROCESSOR (only project() does); ask the host
        set(_os "${CMAKE_HOST_SYSTEM_NAME}")
        set(_proc "${CMAKE_HOST_SYSTEM_PROCESSOR}")
        if(NOT _os)
            cmake_host_system_information(RESULT _os QUERY OS_NAME)
            if(_os STREQUAL "macOS")
                set(_os Darwin)
            endif()
        endif()
        if(NOT _proc)
            cmake_host_system_information(RESULT _proc QUERY OS_PLATFORM)
        endif()
        _tdgui_ort_platform_key("${_os}" "${_proc}" TDGUI_ONNXRUNTIME_PLATFORM)
    endif()
    if(NOT TDGUI_ONNXRUNTIME_CACHE)
        get_filename_component(TDGUI_ONNXRUNTIME_CACHE "${CMAKE_CURRENT_LIST_DIR}/../build/onnxruntime" ABSOLUTE)
    endif()
    _tdgui_ort_fetch("${TDGUI_ONNXRUNTIME_PLATFORM}" "${TDGUI_ONNXRUNTIME_CACHE}" dir err)
    if(NOT dir)
        message(FATAL_ERROR "ONNX Runtime: ${err}")
    endif()
    message(STATUS "ONNX Runtime ${TDGUI_ONNXRUNTIME_VERSION}: ${dir}")
    return()
endif()

# --- configure mode --------------------------------------------------------------------
# The environment variable of the same name sets the initial value (CI: ON, so that an
# installer is never built without the NN decoder by accident).
set(_ort_default AUTO)
if(DEFINED ENV{TDGUI_WITH_ONNXRUNTIME} AND NOT "$ENV{TDGUI_WITH_ONNXRUNTIME}" STREQUAL "")
    set(_ort_default "$ENV{TDGUI_WITH_ONNXRUNTIME}")
endif()
set(TDGUI_WITH_ONNXRUNTIME ${_ort_default} CACHE STRING
    "ONNX Runtime for the NN Transform 3D chroma decoder: AUTO (use when available), ON (required) or OFF")
set_property(CACHE TDGUI_WITH_ONNXRUNTIME PROPERTY STRINGS AUTO ON OFF)
set(TDGUI_ONNXRUNTIME_DIR "" CACHE PATH
    "Extracted ONNX Runtime release (include/, lib/); empty = download the pinned ${TDGUI_ONNXRUNTIME_VERSION} archive")
set(TDGUI_ONNXRUNTIME_CACHE "${CMAKE_SOURCE_DIR}/build/onnxruntime" CACHE PATH
    "Download and extract folder for the pinned ONNX Runtime archive")

set(TDGUI_HAS_ONNXRUNTIME OFF)

function(_tdgui_ort_unavailable why)
    if(TDGUI_WITH_ONNXRUNTIME STREQUAL "ON")
        message(FATAL_ERROR "ONNX Runtime: ${why} (TDGUI_WITH_ONNXRUNTIME=ON)")
    endif()
    message(WARNING "ONNX Runtime: ${why}. Building without it: the NN Transform 3D chroma decoder "
                    "will be unavailable (set TDGUI_ONNXRUNTIME_DIR, or TDGUI_WITH_ONNXRUNTIME=OFF to silence this).")
endfunction()

if(NOT TDGUI_WITH_ONNXRUNTIME MATCHES "^(AUTO|ON|OFF)$")
    message(FATAL_ERROR "TDGUI_WITH_ONNXRUNTIME must be AUTO, ON or OFF (got '${TDGUI_WITH_ONNXRUNTIME}')")
endif()

if(NOT TDGUI_WITH_ONNXRUNTIME STREQUAL "OFF")
    set(_ort_root "")
    if(TDGUI_ONNXRUNTIME_DIR)
        set(_ort_root "${TDGUI_ONNXRUNTIME_DIR}")
    else()
        set(_ort_proc "${CMAKE_SYSTEM_PROCESSOR}")
        if(APPLE AND CMAKE_OSX_ARCHITECTURES)
            list(LENGTH CMAKE_OSX_ARCHITECTURES _n)
            if(_n EQUAL 1)
                set(_ort_proc "${CMAKE_OSX_ARCHITECTURES}")
            else()
                set(_ort_proc "universal")   # no universal archive: give TDGUI_ONNXRUNTIME_DIR
            endif()
        endif()
        _tdgui_ort_platform_key("${CMAKE_SYSTEM_NAME}" "${_ort_proc}" _ort_key)
        if(_ort_key)
            _tdgui_ort_fetch("${_ort_key}" "${TDGUI_ONNXRUNTIME_CACHE}" _ort_root _ort_err)
        else()
            set(_ort_err "no prebuilt archive for ${CMAKE_SYSTEM_NAME}/${_ort_proc}")
        endif()
    endif()

    if(_ort_root)
        if(WIN32)
            find_file(_ort_dll NAMES onnxruntime.dll PATHS "${_ort_root}/lib" "${_ort_root}/bin" NO_DEFAULT_PATH NO_CACHE)
            find_file(_ort_implib NAMES onnxruntime.lib libonnxruntime.dll.a PATHS "${_ort_root}/lib" NO_DEFAULT_PATH NO_CACHE)
            set(_ort_lib "${_ort_dll}")
        elseif(APPLE)
            file(GLOB _ort_lib "${_ort_root}/lib/libonnxruntime.*.dylib")
        else()
            file(GLOB _ort_lib "${_ort_root}/lib/libonnxruntime.so.*.*")
        endif()
        list(LENGTH _ort_lib _n)
        if(NOT EXISTS "${_ort_root}/include/onnxruntime_cxx_api.h" OR NOT _n EQUAL 1 OR (WIN32 AND NOT _ort_implib))
            _tdgui_ort_unavailable("${_ort_root} is not an ONNX Runtime release (include/onnxruntime_cxx_api.h and one lib/ runtime expected)")
        else()
            get_filename_component(_ort_lib "${_ort_lib}" REALPATH)
            get_filename_component(_ort_name "${_ort_lib}" NAME)
            if(NOT WIN32 AND NOT APPLE)
                # Linux: link the copy next to the program (<build>/src, under its SONAME), so
                # the program's run path needs no path into this cache folder.
                string(REGEX REPLACE "^(libonnxruntime\\.so\\.[0-9]+).*" "\\1" _ort_soname "${_ort_name}")
                configure_file("${_ort_lib}" "${CMAKE_BINARY_DIR}/src/${_ort_soname}" COPYONLY)
                set(_ort_lib "${CMAKE_BINARY_DIR}/src/${_ort_soname}")
            endif()
            add_library(tdgui::onnxruntime SHARED IMPORTED GLOBAL)
            set_target_properties(tdgui::onnxruntime PROPERTIES
                IMPORTED_LOCATION "${_ort_lib}"
                INTERFACE_INCLUDE_DIRECTORIES "${_ort_root}/include")
            if(WIN32)
                set_target_properties(tdgui::onnxruntime PROPERTIES IMPORTED_IMPLIB "${_ort_implib}")
            elseif(APPLE)
                # install name @rpath/libonnxruntime.<version>.dylib
                set_target_properties(tdgui::onnxruntime PROPERTIES IMPORTED_SONAME "@rpath/${_ort_name}")
            else()
                # libonnxruntime.so.1.23.2 -> SONAME libonnxruntime.so.1
                string(REGEX REPLACE "^(libonnxruntime\\.so\\.[0-9]+).*" "\\1" _ort_name "${_ort_name}")
                set_target_properties(tdgui::onnxruntime PROPERTIES IMPORTED_SONAME "${_ort_name}")
            endif()
            set(TDGUI_HAS_ONNXRUNTIME ON)
            set(TDGUI_ONNXRUNTIME_ROOT "${_ort_root}")
            set(TDGUI_ONNXRUNTIME_RUNTIME "${_ort_lib}")
            set(TDGUI_ONNXRUNTIME_RUNTIME_NAME "${_ort_name}")
            # Licence and notices for the package scripts (they bundle this folder).
            file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/third-party/onnxruntime")
            foreach(_f LICENSE ThirdPartyNotices.txt VERSION_NUMBER)
                if(EXISTS "${_ort_root}/${_f}")
                    configure_file("${_ort_root}/${_f}" "${CMAKE_BINARY_DIR}/third-party/onnxruntime/${_f}" COPYONLY)
                endif()
            endforeach()
            message(STATUS "ONNX Runtime: ${_ort_lib}")
        endif()
    else()
        _tdgui_ort_unavailable("${_ort_err}")
    endif()
endif()
if(NOT TDGUI_HAS_ONNXRUNTIME)
    file(REMOVE_RECURSE "${CMAKE_BINARY_DIR}/third-party/onnxruntime")
endif()

# Make <target> (the application, in <build>/src) find ONNX Runtime next to itself
# with a relative run path, so the package scripts can ship the binary as built:
#   Linux    the library is already in <build>/src (above); run path $ORIGIN.
#   macOS    copied into the bundle's Contents/Frameworks, run path
#            @executable_path/../Frameworks added (macdeployqt keeps it).
#   Windows  copied next to the .exe (the DLL search starts there).
function(tdgui_onnxruntime_deploy target)
    if(NOT TDGUI_HAS_ONNXRUNTIME)
        return()
    endif()
    if(APPLE)
        get_target_property(_bundle ${target} MACOSX_BUNDLE)
        if(_bundle)
            set(_dest "$<TARGET_BUNDLE_CONTENT_DIR:${target}>/Frameworks")
            set(_rpath "@executable_path/../Frameworks")
        else()
            set(_dest "$<TARGET_FILE_DIR:${target}>")
            set(_rpath "@executable_path")
        endif()
        set_property(TARGET ${target} APPEND PROPERTY BUILD_RPATH "${_rpath}")
        set_property(TARGET ${target} APPEND PROPERTY INSTALL_RPATH "${_rpath}")
    elseif(WIN32)
        set(_dest "$<TARGET_FILE_DIR:${target}>")
    else()
        # $ORIGIN plus the link directories outside the project (e.g. a Qt not in the
        # system's library path), as the build-tree binary would otherwise get them.
        # (BUILD_RPATH_USE_ORIGIN ends up as "$ORIGIN:" here: an empty entry, which the
        # loader takes as the current directory.)
        set_target_properties(${target} PROPERTIES
            BUILD_WITH_INSTALL_RPATH ON
            INSTALL_RPATH "$ORIGIN"
            INSTALL_RPATH_USE_LINK_PATH ON)
        return()
    endif()
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_dest}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${TDGUI_ONNXRUNTIME_RUNTIME}" "${_dest}/${TDGUI_ONNXRUNTIME_RUNTIME_NAME}"
        VERBATIM)
endfunction()
