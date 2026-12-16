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
# Titles are emitted as ARM64 assembly: guest code is entered through the title's trampoline
# (recomp_enter_guest, recomp_context.h), as the CLI compiles the runtime with the game on macOS.
target_compile_definitions(ps4_runtime PUBLIC RECOMP_ARM64_ASM=1)
# The target floor is the oldest SoC supported, Snapdragon 8 Gen 2 (ARMv9.0-A, which includes
# ARMv8.5-A, with the AES and SHA2 instructions), as -mcpu=apple-m1 is on macOS: PCLMULQDQ
# (recomp_pclmulqdq) needs PMULL from AES, a title's TSO loads LDAPR (RCpc, ARMv8.3-A).
set(PS4_ANDROID_MARCH -march=armv8.5-a+aes+sha2 CACHE INTERNAL "")
# As the CLI compiles the runtime (pkg/cli/cli.go): no fused multiply-add in runtime float code.
target_compile_options(ps4_runtime PRIVATE ${PS4_ANDROID_MARCH} -ffp-contract=off -Wno-parentheses-equality
                       $<$<COMPILE_LANGUAGE:CXX>:-std=c++17>)
target_link_libraries(ps4_runtime PUBLIC ps4_vk_video ps4_rt_atrac9
    ${A64}/lib/libavformat.a ${A64}/lib/libavcodec.a ${A64}/lib/libswscale.a
    ${A64}/lib/libswresample.a ${A64}/lib/libavutil.a ${A64}/lib/libfreetype.a
    ${A64}/lib/libcurl.a ${A64}/lib/libmbedtls.a ${A64}/lib/libmbedx509.a
    ${A64}/lib/libmbedcrypto.a ${A64}/lib/libeverest.a ${A64}/lib/libp256m.a
    aaudio camera2ndk mediandk android log z m)

# The Android host layer (host/, docs/android-runtime.md): object files, so that JNI_OnLoad, which
# nothing in the title references, is in every title library.
add_library(ps4_android_host OBJECT ${CMAKE_CURRENT_SOURCE_DIR}/host/ps4_android_host.c
            ${CMAKE_CURRENT_SOURCE_DIR}/host/ps4_android_ui.c ${CMAKE_CURRENT_SOURCE_DIR}/host/ps4_android_camera.c
            ${CMAKE_CURRENT_SOURCE_DIR}/host/ps4_pad_android.c)
target_link_libraries(ps4_android_host PRIVATE ps4_runtime)
target_include_directories(ps4_android_host PRIVATE ${RT}/vulkan)
target_compile_options(ps4_android_host PRIVATE -Wall -Wextra -Werror)

set(PS4_ANDROID_TITLE_MAP ${CMAKE_CURRENT_SOURCE_DIR}/title.map CACHE INTERNAL "")
# ps4_add_android_title(<target> <sources...>): a title's shared library, libps4title.so, which
# scripts/build-android-apk.py packages with the host activity.
function(ps4_add_android_title target)
    add_library(${target} SHARED ${ARGN} $<TARGET_OBJECTS:ps4_android_host>)
    set_target_properties(${target} PROPERTIES OUTPUT_NAME ps4title)
    # The whole runtime: the title's generated code defines every host shim as a weak fallback that
    # reports it unimplemented, and the strong definitions in the runtime archive would otherwise
    # never be pulled in (nothing references them). The runtime's constructors need it too.
    target_link_libraries(${target} PRIVATE -Wl,--whole-archive ps4_runtime -Wl,--no-whole-archive ps4_runtime)
    target_compile_options(${target} PRIVATE ${PS4_ANDROID_MARCH})
    # 16 KiB pages: Android 15 devices may use them, and the library is mapped from the APK.
    target_link_options(${target} PRIVATE -static-libstdc++ -Wl,-z,max-page-size=16384
                        -Wl,--version-script=${PS4_ANDROID_TITLE_MAP})
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${PS4_ANDROID_TITLE_MAP})
endfunction()

option(PS4_ANDROID_HOST_TEST "Build the Android host test title" OFF)
if (PS4_ANDROID_HOST_TEST)
    ps4_add_android_title(ps4_android_host_test ${REPO}/tests/android_host_test/title.c)
    target_compile_options(ps4_android_host_test PRIVATE -Wall -Wextra -Werror)
endif()

# Links the whole runtime into a program, so the linker lists every symbol it still lacks.
option(PS4_RT_LINK_CHECK "Build the runtime link check" OFF)
if (PS4_RT_LINK_CHECK)
    add_executable(ps4_runtime_link_check ${REPO}/tests/runtime_android_link/main.c
                   $<TARGET_OBJECTS:ps4_android_host>)
    target_link_libraries(ps4_runtime_link_check PRIVATE -Wl,--whole-archive ps4_runtime
                          -Wl,--no-whole-archive ps4_runtime)
    # The NDK links with --gc-sections, which drops the sections nothing reaches from main, and
    # their undefined references with them: without --no-gc-sections the check proves nothing.
    target_link_options(ps4_runtime_link_check PRIVATE -static-libstdc++ -Wl,--no-gc-sections
                        -Wl,--error-limit=0)
endif()
