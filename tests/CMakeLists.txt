# Tests are added per milestone.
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
