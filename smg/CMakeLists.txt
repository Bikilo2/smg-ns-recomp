# SPDX-License-Identifier: GPL-3.0-or-later
# smg_boot = the runtime + smg/src/smg_boot.cpp + the modules lifted by smg/tools/lift.py.
#   cmake -S smg -B smg/build/cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
#   cmake --build smg/build/cmake --target smg_boot
cmake_minimum_required(VERSION 3.25)
project(smg_boot C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(FEFW "${ROOT}/third_party/fefw-recomp")
set(SMG_LIFT_DIR "${ROOT}/smg/build/lift" CACHE PATH "output of smg/tools/lift.py")

set(NXRT_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(NXRT_BUILD_GFX ON CACHE BOOL "" FORCE)
set(NXRT_BUILD_GAMES OFF CACHE BOOL "" FORCE)
set(NXRT_ASTC2BC7 OFF CACHE BOOL "")
set(NXRT_RECOMP_INCLUDE "${FEFW}/recomp/include" CACHE PATH "")
# A release (tools/release/build-appimage.sh) builds everything but the lifted code into libsmg_rt.so; on the player's PC
# smg/tools/build_bundled.py compiles the lifted code and smg_stub.cpp and links them against it.
option(SMG_SPLIT_RT "build libsmg_rt.so instead of smg_boot" OFF)
set(SMG_BUILD_STAMP "source" CACHE STRING "ties smg_boot to its libsmg_rt.so")
if(SMG_SPLIT_RT)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()
add_subdirectory("${FEFW}/runtime" runtime)

set(RT_SOURCES src/smg_boot.cpp src/vk_bridge.cpp src/movie.cpp src/pad.cpp src/picker.cpp src/pointer.cpp src/resolution.cpp src/autosave.cpp src/png.cpp src/hud.cpp src/inflate_fast.c
    src/png_ahead.cpp
    ${ROOT}/third_party/zlib/inflate.c
    ${ROOT}/third_party/zlib/inftrees.c
    ${ROOT}/third_party/zlib/adler32.c)
# the part of zlib that is built in, and inflate_fast.c, which stands in for the game's copy of it: under other names
set_source_files_properties(src/inflate_fast.c ${ROOT}/third_party/zlib/inflate.c ${ROOT}/third_party/zlib/inftrees.c
    ${ROOT}/third_party/zlib/adler32.c PROPERTIES COMPILE_DEFINITIONS "Z_PREFIX;NO_GZIP")
if(SMG_SPLIT_RT)
    add_library(smg_rt SHARED ${RT_SOURCES})
    set(RT smg_rt)
    # the lifted code is not there yet: keep all of the runtime, and leave nothing undefined
    target_link_libraries(smg_rt PRIVATE -Wl,--whole-archive nxrt nxrt_gfx -Wl,--no-whole-archive SDL3::SDL3-static vpx ${CMAKE_DL_LIBS})
    target_link_options(smg_rt PRIVATE -Wl,-z,defs)
else()
    set(LIFT_FLAGS -O1 -w -fno-exceptions -fno-rtti -fno-strict-aliasing -ffp-contract=off -fno-math-errno -fno-threadsafe-statics
                   -mcx16 -msse4.2 -mpopcnt -mavx -mfma)   # the same list is in tools/build_bundled.py
    set(OBJECTS "")
    foreach(m rtld main subsdk0 subsdk2 sdk)
        file(GLOB _srcs CONFIGURE_DEPENDS "${SMG_LIFT_DIR}/${m}/*.cpp")
        if(NOT _srcs)
            message(FATAL_ERROR "no lifted sources in ${SMG_LIFT_DIR}/${m}: run smg/tools/lift.py")
        endif()
        add_library(smg_lift_${m} OBJECT ${_srcs})
        target_include_directories(smg_lift_${m} PRIVATE "${FEFW}/recomp/include" "${SMG_LIFT_DIR}/${m}")
        target_compile_definitions(smg_lift_${m} PRIVATE NX_INLINE_INDIRECT=1)
        target_compile_options(smg_lift_${m} PRIVATE ${LIFT_FLAGS})
        list(APPEND OBJECTS $<TARGET_OBJECTS:smg_lift_${m}>)
    endforeach()
    # which `main` was lifted (lift.py): the game refuses another one
    set(_mark "${SMG_LIFT_DIR}/main/build.id")
    if(EXISTS "${_mark}")
        file(READ "${_mark}" _lifted)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_mark}")
        set_source_files_properties(src/smg_stub.cpp PROPERTIES COMPILE_DEFINITIONS "SMG_LIFTED_MAIN=\"${_lifted}\"")
    endif()
    add_executable(smg_boot src/smg_stub.cpp ${RT_SOURCES} ${OBJECTS})
    set(RT smg_boot)
    target_link_libraries(smg_boot PRIVATE nxrt_gfx nxrt SDL3::SDL3-static vpx ${CMAKE_DL_LIBS})
    target_link_options(smg_boot PRIVATE -rdynamic)
endif()

target_include_directories(${RT} BEFORE PRIVATE "${FEFW}/runtime/src/os/posix/include")
target_include_directories(${RT} PRIVATE "${FEFW}/recomp/include" "${FEFW}/runtime/include" "${FEFW}/runtime/src/media")
FetchContent_GetProperties(vulkan_headers)
target_include_directories(${RT} SYSTEM PRIVATE "${vulkan_headers_SOURCE_DIR}/include")
target_compile_definitions(${RT} PRIVATE NXRT_LINUX=1 NOMINMAX WIN32_LEAN_AND_MEAN SMG_BUILD_STAMP="${SMG_BUILD_STAMP}")
target_compile_options(${RT} PRIVATE -fno-strict-aliasing -ffp-contract=off -mcx16 -mfma -fno-omit-frame-pointer -fms-extensions
                       "SHELL:-include ${FEFW}/runtime/src/os/posix/include/nxrt_crt_compat.h")
