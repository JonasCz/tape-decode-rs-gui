# Our processing stages on top of the tbc-tools libraries (cmake/TbcTools.cmake).
# The application links `tdgui-stages`.
add_library(tdgui-stages STATIC
    chromastage.cpp chromastage.h
    dropoutcorrector.cpp dropoutcorrector.h
    tbcadapter.cpp tbcadapter.h
    ${CMAKE_SOURCE_DIR}/src/engine/fielddata.h
)
target_include_directories(tdgui-stages PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(tdgui-stages
    PUBLIC tbc-chroma tbc-library Qt6::Core Qt6::Gui
    PRIVATE tbc-dropout)
set_target_properties(tdgui-stages PROPERTIES POSITION_INDEPENDENT_CODE ON)
