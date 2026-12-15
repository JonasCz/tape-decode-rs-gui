# Tests are added per milestone.

# Windows has no run path either: the tests of a directory take the Qt they were built with
# and its plugins, whichever Qt PATH finds first. A test that finds no platform plugin
# stops at a message box until somebody clicks OK. Called at the end of each directory.
function(tdgui_test_environment)
    if(NOT WIN32)
        return()
    endif()
    set(_qt "${QT6_INSTALL_PREFIX}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/qt.conf" "[Paths]\nPlugins=${_qt}/${QT6_INSTALL_PLUGINS}\n")
    get_property(_tests DIRECTORY PROPERTY TESTS)
    set_property(TEST ${_tests} APPEND PROPERTY ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_qt}/${QT6_INSTALL_BINS}")
endfunction()

add_subdirectory(app)
add_subdirectory(audio)
add_subdirectory(stages)
add_subdirectory(export)

# Windows has no run path: put ONNX Runtime next to the test programs (a PATH entry
# would lose against the older onnxruntime.dll that Windows 11 has in System32).
if(WIN32 AND TDGUI_HAS_ONNXRUNTIME)
    foreach(_dir app audio stages export)
        configure_file("${TDGUI_ONNXRUNTIME_RUNTIME}"
                       "${CMAKE_CURRENT_BINARY_DIR}/${_dir}/${TDGUI_ONNXRUNTIME_RUNTIME_NAME}" COPYONLY)
    endforeach()
endif()
