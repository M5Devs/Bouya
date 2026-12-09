# Bouya Qt user interface
#
# Copyright (C) 2026 Bouya contributors
#
# This program is free software: you can redistribute it and/or modify it under
# the terms of the GNU General Public License as published by the Free Software
# Foundation, either version 2 of the License, or (at your option) any later
# version.
#
# This program is distributed in the hope that it will be useful, but WITHOUT
# ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
# FOR A PARTICULAR PURPOSE.  See the GNU General Public License for more
# details.
#
# You should have received a copy of the GNU General Public License along with
# this program.  If not, see <https://www.gnu.org/licenses/>.

cmake_minimum_required(VERSION 3.16)

project(Bouya
    VERSION 0.1.0
    DESCRIPTION "Qt front-end for the Bouya x86_64 Android emulator"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_INCLUDE_CURRENT_DIR ON)

# ---------------------------------------------------------------------------
# Qt discovery: prefer Qt6, fall back to Qt5.
# ---------------------------------------------------------------------------
# OpenGL/OpenGLWidgets back the accelerated viewport; they are part of
# qt6-base-dev and qtbase5-dev, so requiring them costs nothing.
find_package(Qt6 QUIET COMPONENTS Core Gui Widgets Network OpenGL OpenGLWidgets)

# Multimedia provides QAudioSink, which plays the guest's PCM.  It is optional
# and has to be probed on its own: naming a missing component in the call above
# would clear Qt6_FOUND and send the build looking for Qt5.
if(Qt6_FOUND)
    find_package(Qt6 QUIET COMPONENTS Multimedia)
endif()
if(NOT Qt6_FOUND)
    find_package(Qt5 5.15 QUIET COMPONENTS Core Gui Widgets Network OpenGL)
endif()

if(Qt6_FOUND)
    set(BOUYA_QT_VERSION 6)
    set(CMAKE_AUTOUIC_SEARCH_PATHS "${CMAKE_CURRENT_SOURCE_DIR}/ui")
elseif(Qt5_FOUND)
    set(BOUYA_QT_VERSION 5)
    set(CMAKE_AUTOUIC_SEARCH_PATHS "${CMAKE_CURRENT_SOURCE_DIR}/ui")
else()
    message(FATAL_ERROR
        "Neither Qt6 nor Qt5 (Core, Gui, Widgets, Network) was found. "
        "Install qt6-base-dev or qtbase5-dev.")
endif()

message(STATUS "Bouya UI: building against Qt${BOUYA_QT_VERSION}")

set(BOUYA_SOURCES
    core_bridge/QmpClient.cpp
    keymapper/Keymap.cpp
    keymapper/KeymapperEngine.cpp
    keymapper/KeymapperOverlay.cpp
    process/EmulatorRunner.cpp
    tools/AdbClient.cpp
    tools/ToolRunner.cpp
    ui/MainWindow.cpp
    ui/SettingsDialog.cpp
    ui/VFlashDialog.cpp
    ui/RomManagerDialog.cpp
    ui/SharedFolderDialog.cpp
    ui/KeymapperDialog.cpp
    ui/DropHelper.cpp
    ui/GlViewport.cpp
    display/FrameBuffer.cpp
    ui/ViewportWidget.cpp
    audio/AudioOutput.cpp
    input/SensorBridge.cpp
    input/TouchSwipe.cpp
    input/GamepadMapper.cpp
    app/LaunchOptions.cpp
    app/ApkManifest.cpp
    app/LaunchSequence.cpp
    main.cpp
)

set(BOUYA_HEADERS
    core_bridge/QmpClient.h
    keymapper/Keymap.h
    keymapper/KeymapperEngine.h
    keymapper/KeymapperOverlay.h
    process/EmulatorRunner.h
    tools/AdbClient.h
    tools/ToolRunner.h
    ui/MainWindow.h
    ui/SettingsDialog.h
    ui/VFlashDialog.h
    ui/RomManagerDialog.h
    ui/SharedFolderDialog.h
    ui/KeymapperDialog.h
    ui/DropHelper.h
    ui/GlViewport.h
    display/FrameBuffer.h
    ui/ViewportWidget.h
    audio/AudioOutput.h
    input/SensorBridge.h
    input/TouchSwipe.h
    input/GamepadMapper.h
    app/LaunchOptions.h
    app/ApkManifest.h
    app/LaunchSequence.h
)

set(BOUYA_FORMS
    ui/MainWindow.ui
    ui/SettingsDialog.ui
)

add_executable(bouya
    ${BOUYA_SOURCES}
    ${BOUYA_HEADERS}
    ${BOUYA_FORMS}
    resources/resources.qrc
)

# The frame transport header is shared with the core so both sides agree on
# the shared-file layout.
target_include_directories(bouya PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../core/include/ui)
target_include_directories(bouya PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
)

if(WIN32)
    target_compile_definitions(bouya PRIVATE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
    )
endif()

# Copy the keymapper profiles next to the build-tree binary so the shipped
# default profile resolves during development.
add_custom_command(TARGET bouya POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/profiles"
        "$<TARGET_FILE_DIR:bouya>/profiles"
    COMMENT "Copying keymapper profiles")

# ---------------------------------------------------------------------------
# zlib reads the deflated AndroidManifest.xml inside an APK.  It is optional:
# without it the package name falls back to aapt, and --package still works.
# ---------------------------------------------------------------------------
find_package(ZLIB QUIET)
if(ZLIB_FOUND)
    target_link_libraries(bouya PRIVATE ZLIB::ZLIB)
    target_compile_definitions(bouya PRIVATE BOUYA_HAVE_ZLIB)
    set(BOUYA_HAVE_ZLIB ON CACHE BOOL "zlib found" FORCE)
    message(STATUS "Bouya UI: zlib found, APK manifests are read directly")
else()
    set(BOUYA_HAVE_ZLIB OFF CACHE BOOL "zlib found" FORCE)
    message(STATUS "Bouya UI: zlib missing, APK package names come from aapt or --package")
endif()

# ---------------------------------------------------------------------------
# Link against the selected Qt major version.
# ---------------------------------------------------------------------------
if(BOUYA_QT_VERSION EQUAL 6)
    target_link_libraries(bouya PRIVATE
        Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network
        Qt6::OpenGL Qt6::OpenGLWidgets)
    if(TARGET Qt6::Multimedia)
        target_link_libraries(bouya PRIVATE Qt6::Multimedia)
        target_compile_definitions(bouya PRIVATE BOUYA_HAS_MULTIMEDIA)
        set(BOUYA_HAVE_MULTIMEDIA ON CACHE BOOL "Qt Multimedia found" FORCE)
    else()
        set(BOUYA_HAVE_MULTIMEDIA OFF CACHE BOOL "Qt Multimedia found" FORCE)
        message(STATUS "Qt Multimedia not found: guest audio output disabled")
    endif()
else()
    target_link_libraries(bouya PRIVATE
        Qt5::Core Qt5::Gui Qt5::Widgets Qt5::Network Qt5::OpenGL)
endif()

# ---------------------------------------------------------------------------
# Tests (optional; only built when Qt Test is available).
# ---------------------------------------------------------------------------
option(BOUYA_BUILD_TESTS "Build the Bouya UI unit tests" ON)

if(BOUYA_BUILD_TESTS)
    if(BOUYA_QT_VERSION EQUAL 6)
        find_package(Qt6 QUIET COMPONENTS Test)
        set(BOUYA_QT_TEST Qt6::Test)
    else()
        find_package(Qt5 QUIET COMPONENTS Test)
        set(BOUYA_QT_TEST Qt5::Test)
    endif()

    if(TARGET ${BOUYA_QT_TEST})
        enable_testing()
        add_subdirectory(tests)
    else()
        message(STATUS "Qt Test not found: skipping Bouya UI tests")
    endif()
endif()

install(TARGETS bouya RUNTIME DESTINATION bin)

# Ship the keymapper profiles next to the binary so the default is found
# through QCoreApplication::applicationDirPath().
install(DIRECTORY profiles/
        DESTINATION bin/profiles
        FILES_MATCHING PATTERN "*.json")
