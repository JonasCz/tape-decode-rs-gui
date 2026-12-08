find_package(PkgConfig REQUIRED)
pkg_check_modules(SNDFILE REQUIRED IMPORTED_TARGET sndfile)
pkg_check_modules(SAMPLERATE REQUIRED IMPORTED_TARGET samplerate)

# Everything except main(): shared by the application and the tests.
qt_add_library(tdgui-app STATIC
    app/audiotracksdialog.cpp app/audiotracksdialog.h
    app/mainwindow.cpp app/mainwindow.h
    app/captureguess.cpp app/captureguess.h
    app/sourcepanel.cpp app/sourcepanel.h
    app/profiles.cpp app/profiles.h
    app/project.cpp app/project.h
    app/script.cpp app/script.h
    audio/alignmap.cpp audio/alignmap.h
    audio/audioengine.cpp audio/audioengine.h
    audio/audiosource.cpp audio/audiosource.h
    audio/hifisource.cpp audio/hifisource.h
    engine/chromarenderer.cpp engine/chromarenderer.h
    engine/fielddata.h
    engine/fieldindex.cpp engine/fieldindex.h
    engine/frame.cpp engine/frame.h
    engine/framestore.cpp engine/framestore.h
    export/exportdialog.cpp export/exportdialog.h
    export/exportjob.cpp export/exportjob.h
    export/exportreport.cpp export/exportreport.h
    export/diskspace.cpp export/diskspace.h
    export/exportplan.cpp export/exportplan.h
    export/quickexport.cpp export/quickexport.h
    export/ffmpegargs.cpp export/ffmpegargs.h
    export/ffmpegsink.cpp export/ffmpegsink.h
    engine/playback.cpp engine/playback.h
    engine/previewengine.cpp engine/previewengine.h
    engine/storageinfo.cpp engine/storageinfo.h
    engine/tdcore.cpp engine/tdcore.h
    jobs/jobqueue.cpp jobs/jobqueue.h
    jobs/jobrunner.cpp jobs/jobrunner.h
    jobs/jobspec.cpp jobs/jobspec.h
    jobs/jobswindow.cpp jobs/jobswindow.h
    settings/settingsmodel.cpp settings/settingsmodel.h
    settings/settingspanel.cpp settings/settingspanel.h
    settings/stageoptions.cpp settings/stageoptions.h
    settings/preferencesdialog.cpp settings/preferencesdialog.h
    settings/rowlayout.cpp settings/rowlayout.h
    settings/spinboxes.h
    widgets/audiowaveform.cpp widgets/audiowaveform.h
    widgets/busyspinner.h
    widgets/elidedlabel.h
    widgets/icons.cpp widgets/icons.h
    widgets/scopes.cpp widgets/scopes.h
    widgets/timeline.cpp widgets/timeline.h
    widgets/videoview.cpp widgets/videoview.h
)
target_include_directories(tdgui-app PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(tdgui-app PUBLIC
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Multimedia Qt6::Concurrent Qt6::Svg
    PkgConfig::SNDFILE PkgConfig::SAMPLERATE
    tdgui-stages
    tdgui_core)
qt_add_resources(tdgui-app "resources"
    PREFIX "/"
    BASE ${CMAKE_SOURCE_DIR}/resources
    FILES
        ${CMAKE_SOURCE_DIR}/resources/decoder-options.json
        ${CMAKE_SOURCE_DIR}/resources/export-profiles.json
        ${CMAKE_SOURCE_DIR}/resources/settings-schema.json
        ${CMAKE_SOURCE_DIR}/resources/icons/tape-decode-gui.svg
)
target_compile_definitions(tdgui-app PUBLIC TDGUI_VERSION="${PROJECT_VERSION}")

qt_add_executable(tape-decode-gui WIN32 MACOSX_BUNDLE main.cpp)
target_link_libraries(tape-decode-gui PRIVATE tdgui-app)
set_target_properties(tape-decode-gui PROPERTIES
    MACOSX_BUNDLE_BUNDLE_NAME "Jonas's Tape-decode GUI"
    MACOSX_BUNDLE_GUI_IDENTIFIER "io.github.jonascz.tapedecodegui"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}")
# ONNX Runtime (NN Transform 3D chroma decoder) next to the program / in the bundle,
# found through a relative run path (cmake/OnnxRuntime.cmake); the package scripts copy it.
tdgui_onnxruntime_deploy(tape-decode-gui)
install(TARGETS tape-decode-gui BUNDLE DESTINATION . RUNTIME DESTINATION bin)
