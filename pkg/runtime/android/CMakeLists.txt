# SPDX-License-Identifier: GPL-2.0-or-later
#
# The runtime for Android (arm64-v8a, NDK r29): its C and C++ sources as a static library with the
# Vulkan GPU backend (../vulkan, docs/vulkan-renderer-port.md) in place of the Metal renderer, and
# with the third-party libraries built for Android in 3rdparty/android-arm64. The Objective-C
# sources are macOS only (Metal renderer, macOS input and dialogs); see docs/android-runtime.md.

cmake_minimum_required(VERSION 3.22)
project(ps4_runtime_android C CXX)

if (NOT ANDROID OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
    message(FATAL_ERROR "pkg/runtime/android builds for Android arm64-v8a only")
endif()

get_filename_component(REPO ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
set(RT ${REPO}/pkg/runtime)
set(A64 ${REPO}/3rdparty/android-arm64)

add_subdirectory(${RT}/vulkan vulkan)

# ATRAC9 decoder (libSceAjm, libSceMusicPlayerService), from its C sources as the CLI builds it.
file(GLOB ATRAC9_SOURCES ${REPO}/3rdparty/libatrac9/C/src/*.c)
add_library(ps4_rt_atrac9 STATIC ${ATRAC9_SOURCES})
target_include_directories(ps4_rt_atrac9 PUBLIC ${REPO}/3rdparty/libatrac9/C/src)

file(GLOB_RECURSE RT_SOURCES CONFIGURE_DEPENDS ${RT}/core/*.c ${RT}/kernel/*.c ${RT}/modules/*.c
     ${RT}/core/*.cpp ${RT}/kernel/*.cpp ${RT}/modules/*.cpp)
file(GLOB_RECURSE RT_DIRS LIST_DIRECTORIES true ${RT}/core/* ${RT}/kernel/* ${RT}/modules/*)
list(FILTER RT_DIRS INCLUDE REGEX "/[^/.]+$")

add_library(ps4_runtime STATIC ${RT_SOURCES})
target_include_directories(ps4_runtime PUBLIC ${RT}/core ${RT}/kernel ${RT}/modules ${RT_DIRS}
                           ${REPO}/3rdparty/minimp3)
target_include_directories(ps4_runtime SYSTEM PRIVATE ${A64}/include ${A64}/include/freetype2)
target_compile_definitions(ps4_runtime PRIVATE _GNU_SOURCE)
# As the CLI compiles the runtime (pkg/cli/cli.go): no fused multiply-add in runtime float code.
# The target floor is the oldest SoC supported, Snapdragon 8 Gen 2 (ARMv9.0-A, which includes
# ARMv8.5-A, with the AES and SHA2 instructions), as -mcpu=apple-m1 is on macOS: PCLMULQDQ
# (recomp_pclmulqdq) needs PMULL from AES.
target_compile_options(ps4_runtime PRIVATE -march=armv8.5-a+aes+sha2 -ffp-contract=off -Wno-parentheses-equality
                       $<$<COMPILE_LANGUAGE:CXX>:-std=c++17>)
target_link_libraries(ps4_runtime PUBLIC ps4_vk_video ps4_rt_atrac9
    ${A64}/lib/libavformat.a ${A64}/lib/libavcodec.a ${A64}/lib/libswscale.a
    ${A64}/lib/libswresample.a ${A64}/lib/libavutil.a ${A64}/lib/libfreetype.a
    ${A64}/lib/libcurl.a ${A64}/lib/libmbedtls.a ${A64}/lib/libmbedx509.a
    ${A64}/lib/libmbedcrypto.a ${A64}/lib/libeverest.a ${A64}/lib/libp256m.a
    aaudio mediandk android log z m)

# Links the whole runtime into a program, so the linker lists every symbol it still lacks.
option(PS4_RT_LINK_CHECK "Build the runtime link check" OFF)
if (PS4_RT_LINK_CHECK)
    add_executable(ps4_runtime_link_check ${REPO}/tests/runtime_android_link/main.c)
    target_link_libraries(ps4_runtime_link_check PRIVATE -Wl,--whole-archive ps4_runtime
                          -Wl,--no-whole-archive ps4_runtime)
    # The NDK links with --gc-sections, which drops the sections nothing reaches from main, and
    # their undefined references with them: without --no-gc-sections the check proves nothing.
    target_link_options(ps4_runtime_link_check PRIVATE -static-libstdc++ -Wl,--no-gc-sections
                        -Wl,--error-limit=0)
endif()
