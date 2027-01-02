# Every module directory is globbed, so parallel branches never touch this file.
file(GLOB_RECURSE app_sources CONFIGURE_DEPENDS
    theme/*.cpp theme/*.h images/*.cpp images/*.h view/*.cpp view/*.h shell/*.cpp shell/*.h
    ops/*.cpp ops/*.h preview/*.cpp preview/*.h treemap/*.cpp treemap/*.h overlay/*.cpp overlay/*.h
    integration/*.cpp integration/*.h)
if(WIN32)
    list(FILTER app_sources EXCLUDE REGEX "_linux\\.cpp$")
else()
    list(FILTER app_sources EXCLUDE REGEX "_win\\.cpp$")
endif()

add_library(qtx_app STATIC ${app_sources})
set_target_properties(qtx_app PROPERTIES AUTOMOC ON)
target_include_directories(qtx_app PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(qtx_app PUBLIC qtx_engine Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Svg)
target_compile_definitions(qtx_app PUBLIC QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII QT_NO_CAST_TO_ASCII)
if(WIN32)
    target_link_libraries(qtx_app PUBLIC dwmapi)
endif()

if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/media/CMakeLists.txt)
    add_subdirectory(media)
endif()

add_executable(QtExplorer WIN32 main.cpp)
target_link_libraries(QtExplorer PRIVATE qtx_app)
if(WIN32)
    qtx_use_manifest(QtExplorer)
endif()

install(TARGETS QtExplorer RUNTIME DESTINATION bin)
if(TARGET qtxmedia)
    install(TARGETS qtxmedia LIBRARY DESTINATION bin)
endif()
if(WIN32)
    # Collects the Qt libraries, so that the installed folder runs on any PC.
    get_target_property(qmake_path Qt6::qmake IMPORTED_LOCATION)
    get_filename_component(qt_bin ${qmake_path} DIRECTORY)
    install(CODE "
        file(GLOB programs \"\${CMAKE_INSTALL_PREFIX}/bin/QtExplorer.exe\" \"\${CMAKE_INSTALL_PREFIX}/bin/*qtxmedia.dll\")
        execute_process(COMMAND \"${qt_bin}/windeployqt.exe\" --release --no-translations --no-compiler-runtime \${programs}
                        COMMAND_ERROR_IS_FATAL ANY)")
endif()
