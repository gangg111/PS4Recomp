# SPDX-License-Identifier: GPL-2.0-or-later
#
# The Vulkan renderer of the Android build (docs/vulkan-renderer-port.md): shadPS4's video core
# from 3rdparty/shadps4-video, the runtime's shim (pkg/runtime/vulkan), gcn-recompiler and the
# libraries they use, as static libraries for arm64-v8a with NDK r29:
#
#   cmake -G Ninja -S pkg/runtime/vulkan -B <build> \
#     -DCMAKE_TOOLCHAIN_FILE=<ndk>/build/cmake/android.toolchain.cmake \
#     -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-30 -DCMAKE_BUILD_TYPE=Release
#   cmake --build <build>
#
# ps4_vk_video is the renderer; what it needs from the runtime (guest memory, GPU interrupts,
# flip labels, the guest clock) is listed in docs/vulkan-renderer-port.md, "Linking".

cmake_minimum_required(VERSION 3.22)
project(ps4_vk_video C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
if (NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()
if (NOT ANDROID OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
    message(FATAL_ERROR "ps4_vk_video is built for Android arm64-v8a with the NDK toolchain file")
endif()

get_filename_component(REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(VIDEO ${REPO}/3rdparty/shadps4-video/src)
set(DEPS ${REPO}/3rdparty/shadps4-video-deps)
set(GCN ${REPO}/3rdparty/gcn-recompiler)
set(GCN_EXT ${GCN}/externals)

# gcn-recompiler: the shader recompiler both trees share, without the Metal helper and the
# macOS tools.
set(GCN_BUILD_MSL OFF CACHE BOOL "" FORCE)
set(GCN_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
add_subdirectory(${GCN} gcn_recompiler)

# Host shaders compiled to headers with the NDK's glslc.
find_program(GLSLC glslc REQUIRED
             PATHS ${CMAKE_ANDROID_NDK}/shader-tools/${ANDROID_HOST_TAG} NO_DEFAULT_PATH)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
file(GLOB HOST_SHADER_SOURCES CONFIGURE_DEPENDS ${VIDEO}/video_core/host_shaders/*.comp
     ${VIDEO}/video_core/host_shaders/*.frag ${VIDEO}/video_core/host_shaders/*.vert
     ${VIDEO}/video_core/host_shaders/*.glsl)
set(HOST_SHADERS_DIR ${CMAKE_CURRENT_BINARY_DIR}/host_shaders)
set(HOST_SHADERS_STAMP ${HOST_SHADERS_DIR}/video_core/host_shaders/post_process_frag.h)
add_custom_command(
    OUTPUT ${HOST_SHADERS_STAMP}
    COMMAND Python3::Interpreter ${REPO}/scripts/gen-shadps4-host-shaders.py ${VIDEO} ${GLSLC}
            ${HOST_SHADERS_DIR}
    DEPENDS ${HOST_SHADER_SOURCES} ${REPO}/scripts/gen-shadps4-host-shaders.py
    COMMENT "Compiling the shadps4-video host shaders"
    VERBATIM)
add_custom_target(ps4_vk_host_shaders DEPENDS ${HOST_SHADERS_STAMP})

# Third-party libraries with sources.
add_library(ps4_vk_xxhash STATIC ${DEPS}/xxHash/xxhash.c)
target_include_directories(ps4_vk_xxhash PUBLIC ${DEPS}/xxHash)

add_library(ps4_vk_miniz STATIC ${DEPS}/miniz/miniz.c ${DEPS}/miniz/miniz_tdef.c
            ${DEPS}/miniz/miniz_tinfl.c ${DEPS}/miniz/miniz_zip.c)
target_include_directories(ps4_vk_miniz PUBLIC ${DEPS}/miniz)

# Abseil's flat hash containers (texture cache), with abseil's own build, as shadPS4 does.
set(ABSL_PROPAGATE_CXX_STD ON CACHE BOOL "" FORCE)
set(ABSL_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(ABSL_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(${DEPS}/abseil-cpp abseil EXCLUDE_FROM_ALL)

# The video core.
file(GLOB_RECURSE VIDEO_SOURCES CONFIGURE_DEPENDS ${VIDEO}/video_core/*.cpp ${VIDEO}/core/*.cpp
     ${VIDEO}/common/*.cpp)
list(FILTER VIDEO_SOURCES EXCLUDE REGEX "/core/libraries/(gnmdriver|videoout)/")
set(SHIM_SOURCES
    shim/core/memory.cpp
    shim/core/signals.cpp
    gpu_backend.cpp
    gpu_interrupts.cpp
    video_out_port.cpp)

# The shim's sources include runtime headers, which include each other by file name from every
# directory under pkg/runtime/core, plus the direct memory header and the presenter's pacing
# (libSceVideoOut).
file(GLOB_RECURSE RUNTIME_CORE_DIRS LIST_DIRECTORIES true ${REPO}/pkg/runtime/core/*)
list(FILTER RUNTIME_CORE_DIRS INCLUDE REGEX "/[^/.]+$")
set(RUNTIME_INCLUDE_DIRS ${REPO}/pkg/runtime/core ${RUNTIME_CORE_DIRS} ${REPO}/pkg/runtime
    ${REPO}/pkg/runtime/kernel/memory ${REPO}/pkg/runtime/modules/libSceVideoOut)
set_source_files_properties(${SHIM_SOURCES} PROPERTIES INCLUDE_DIRECTORIES
                            "${RUNTIME_INCLUDE_DIRS}")

add_library(ps4_vk_video STATIC ${VIDEO_SOURCES} ${SHIM_SOURCES})
add_dependencies(ps4_vk_video ps4_vk_host_shaders)
target_include_directories(ps4_vk_video
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/shim
            ${VIDEO}
            ${GCN}/src
    PRIVATE ${HOST_SHADERS_DIR})
target_include_directories(ps4_vk_video SYSTEM PUBLIC
    ${DEPS}/Vulkan-Headers/include
    ${DEPS}/VulkanMemoryAllocator/include
    ${DEPS}/robin-map/include
    ${REPO}/3rdparty/shadps4-video/externals/renderdoc
    ${DEPS}/ext-boost
    ${DEPS}/tracy/public
    ${DEPS}/half/include
    ${DEPS}/json/include
    ${REPO}/3rdparty/android-arm64/include
    ${GCN_EXT}/magic_enum/include
    ${GCN_EXT}/magic_enum/include/magic_enum
    ${GCN_EXT}/fmt/include
    ${GCN_EXT}/sirit/include
    ${GCN_EXT}/sirit/externals/SPIRV-Headers/include)
# FMT_USE_NONTYPE_TEMPLATE_ARGS=0 as in gcn-recompiler: fmt's templates must be the same in both.
target_compile_definitions(ps4_vk_video PUBLIC _GNU_SOURCE BOOST_ASIO_STANDALONE
                           FMT_USE_NONTYPE_TEMPLATE_ARGS=0)
target_compile_options(ps4_vk_video PRIVATE -Wno-unused-parameter -Wno-invalid-offsetof)
target_link_libraries(ps4_vk_video PUBLIC gcn_recompiler absl::flat_hash_map absl::flat_hash_set ps4_vk_xxhash ps4_vk_miniz vulkan
                      android log)

# Device tests (run on an arm64 Android device through adb).
option(PS4_VK_TESTS "Build the renderer's device tests" OFF)
if (PS4_VK_TESTS)
    # The presenter's pacing comes from the runtime's own sources.
    add_executable(vk_renderer_android_test ${REPO}/tests/vk_renderer_android_test/main.cpp
        ${REPO}/pkg/runtime/modules/libSceVideoOut/ps4_present_queue.c
        ${REPO}/pkg/runtime/modules/libSceVideoOut/ps4_vblank_clock.c)
    target_include_directories(vk_renderer_android_test PRIVATE ${HOST_SHADERS_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR} ${RUNTIME_INCLUDE_DIRS})
    target_link_libraries(vk_renderer_android_test PRIVATE ps4_vk_video mediandk)
    target_link_options(vk_renderer_android_test PRIVATE -static-libstdc++ -Wl,--error-limit=0)
endif()
