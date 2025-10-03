cmake_minimum_required(VERSION 3.16)

# Project configuration
project(QtExplorer VERSION 0.1 LANGUAGES CXX)

# C++ standard
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Find Qt6 components
find_package(Qt6 REQUIRED COMPONENTS Core Widgets Concurrent Multimedia MultimediaWidgets Svg SvgWidgets)
# Qt PDF is optional: without it the preview panel shows a placeholder for PDFs.
find_package(Qt6 QUIET OPTIONAL_COMPONENTS Pdf PdfWidgets)

# Qt standard project setup
qt_standard_project_setup(REQUIRES 6.5)

# Core (GUI-free) library: index, scanners, cache. Shared by the app, tests and benchmark.
add_library(qtexplorer_core STATIC
    fileindex.h fileindex.cpp
    scancontrol.h
    dirscanner.h dirscanner.cpp
    mftparser.h mftparser.cpp
    mftscanner.h mftscanner.cpp
    treemaplayout.h treemaplayout.cpp
    metadatacache.h metadatacache.cpp
    elevation.h elevation.cpp
    indexer.h indexer.cpp
)
target_include_directories(qtexplorer_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(qtexplorer_core PUBLIC Qt6::Core Qt6::Concurrent)
target_compile_features(qtexplorer_core PUBLIC cxx_std_17)
if(WIN32)
    target_link_libraries(qtexplorer_core PUBLIC shell32)
endif()
set_target_properties(qtexplorer_core PROPERTIES AUTOMOC ON)

# Create executable with source files
qt_add_executable(appQtExplorer
    main.cpp
    mainwindow.cpp
    mainwindow.h
    filesystemmodel.h filesystemmodel.cpp
    directorytreeview.h directorytreeview.cpp
    filelistview.h filelistview.cpp
    chunkedfilemodel.h chunkedfilemodel.cpp
    previewpanel.h previewpanel.cpp
    treemapwidget.h treemapwidget.cpp
)

# Optional: Add resources (icons, images, etc.) - uncomment when needed
# qt_add_resources(appQtExplorer "resources"
#     PREFIX "/"
#     FILES
#         icons/folder.png
#         icons/file.png
#         # Add more resource files here
# )

# Set target properties
set_target_properties(appQtExplorer PROPERTIES
    # Application metadata
    OUTPUT_NAME "QtExplorer"

    # macOS bundle configuration
    MACOSX_BUNDLE_GUI_IDENTIFIER com.yourcompany.qtexplorer
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}
    MACOSX_BUNDLE_BUNDLE_NAME "Qt Explorer"
    MACOSX_BUNDLE_INFO_STRING "Cross-platform File Manager"
    MACOSX_BUNDLE TRUE

    # Windows executable configuration
    WIN32_EXECUTABLE TRUE
)

# Link Qt libraries
target_link_libraries(appQtExplorer
    PRIVATE
        Qt6::Core
        Qt6::Widgets
        Qt6::Multimedia
        Qt6::MultimediaWidgets
        Qt6::Svg
        Qt6::SvgWidgets
        qtexplorer_core
)
if(TARGET Qt6::PdfWidgets)
    target_link_libraries(appQtExplorer PRIVATE Qt6::Pdf Qt6::PdfWidgets)
    target_compile_definitions(appQtExplorer PRIVATE HAVE_QTPDF)
    message(STATUS "Qt PDF found: PDF preview enabled")
else()
    message(STATUS "Qt PDF not found: PDF preview shows a placeholder")
endif()

# Compiler-specific options
target_compile_features(appQtExplorer PRIVATE cxx_std_17)

# Platform-specific configurations
if(WIN32)
    # Windows specific settings
    set_target_properties(appQtExplorer PROPERTIES
        WIN32_EXECUTABLE TRUE
    )

    # Optional: Set Windows application icon
    # set(app_icon_resource_windows "${CMAKE_CURRENT_SOURCE_DIR}/resources/app.rc")
    # target_sources(appQtExplorer PRIVATE ${app_icon_resource_windows})

elseif(APPLE)
    # macOS specific settings
    set_target_properties(appQtExplorer PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_FRAMEWORK_IDENTIFIER com.yourcompany.qtexplorer
    )

    # Optional: Set macOS application icon
    # set(MACOSX_BUNDLE_ICON_FILE app.icns)
    # set(app_icon_macos "${CMAKE_CURRENT_SOURCE_DIR}/resources/app.icns")
    # set_source_files_properties(${app_icon_macos} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    # target_sources(appQtExplorer PRIVATE ${app_icon_macos})

elseif(UNIX)
    # Linux specific settings
    set_target_properties(appQtExplorer PROPERTIES
        OUTPUT_NAME "qtexplorer"
    )
endif()

# Installation configuration
include(GNUInstallDirs)

install(TARGETS appQtExplorer
    BUNDLE DESTINATION .
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

# Optional: Install desktop file on Linux
if(UNIX AND NOT APPLE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/QtExplorer.desktop.in")
    # Create desktop entry for Linux
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/QtExplorer.desktop.in"
        "${CMAKE_CURRENT_BINARY_DIR}/QtExplorer.desktop"
        @ONLY
    )

    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/QtExplorer.desktop"
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/applications
    )
endif()

# Development configuration
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    target_compile_definitions(appQtExplorer PRIVATE QT_QML_DEBUG)
endif()

# Qt meta-object / resource tooling
set_target_properties(appQtExplorer PROPERTIES
    AUTOMOC ON
    AUTOUIC ON
    AUTORCC ON
)

# Command-line benchmark (no GUI): qtexplorer_bench <path-or-drive> [--mft] [--baseline]
add_executable(qtexplorer_bench tools/benchmark.cpp)
target_link_libraries(qtexplorer_bench PRIVATE qtexplorer_core)

# Unit tests (ctest)
option(QTEXPLORER_BUILD_TESTS "Build unit tests" ON)
if(QTEXPLORER_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
