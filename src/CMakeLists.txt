qt_add_executable(tape-decode-gui WIN32 MACOSX_BUNDLE
    main.cpp
    app/mainwindow.cpp app/mainwindow.h
)
target_include_directories(tape-decode-gui PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(tape-decode-gui PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Multimedia Qt6::Concurrent
    tdgui_core)
target_compile_definitions(tape-decode-gui PRIVATE TDGUI_VERSION="${PROJECT_VERSION}")
set_target_properties(tape-decode-gui PROPERTIES
    MACOSX_BUNDLE_BUNDLE_NAME "Tape Decode GUI"
    MACOSX_BUNDLE_GUI_IDENTIFIER "io.github.jonascz.tapedecodegui"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}")
install(TARGETS tape-decode-gui BUNDLE DESTINATION . RUNTIME DESTINATION bin)
