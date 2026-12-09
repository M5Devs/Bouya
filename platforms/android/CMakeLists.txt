# Bouya Android front-end
#
# libbouya_core.so is produced by the core's own build (see README.md) and is
# linked here by path, because cross-building QEMU needs its own configure run
# with the NDK toolchain, not a CMake sub-project.

cmake_minimum_required(VERSION 3.22)
project(bouya_android C)

set(CMAKE_C_STANDARD 11)

if(NOT ANDROID)
    message(FATAL_ERROR "platforms/android is built with the Android NDK toolchain file")
endif()

set(BOUYA_CORE_LIB "" CACHE FILEPATH
    "Path to the aarch64 libbouya_core.so built from core/")
set(BOUYA_CORE_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/include" CACHE PATH
    "Directory holding bouya_core.h")

if(NOT BOUYA_CORE_LIB)
    message(FATAL_ERROR
        "Set -DBOUYA_CORE_LIB=<path to libbouya_core.so>. "
        "Build it with BOUYA_ENABLE_SHARED=1 and an aarch64 NDK toolchain.")
endif()

add_library(bouya SHARED
    native/bouya_jni.c
    native/bouya_gl.c)

target_include_directories(bouya PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/native"
    "${BOUYA_CORE_INCLUDE}")

target_compile_options(bouya PRIVATE -Wall -Wextra -Wno-unused-parameter)

target_link_libraries(bouya
    "${BOUYA_CORE_LIB}"
    android
    log
    EGL
    GLESv2)
