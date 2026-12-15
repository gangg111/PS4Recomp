### shadps4-video

shadPS4's Vulkan video core, used as the renderer of the Android build (variant B of
`SCOPING_ANDROID_VULKAN.md`; design notes in `docs/vulkan-renderer-port.md`).

#### Origin and license

Copied from **shadPS4** (https://github.com/shadps4-emu/shadPS4), commit
`32021e41bc52f744c80d122e732e24e97496c98d`, the commit `3rdparty/gcn-recompiler` was taken
from. Licensed **GPL-2.0-or-later**; every file keeps its SPDX and copyright header, and
`LICENSE` is shadPS4's license text.

Files copied, unchanged in the import commit:
- `src/video_core/**`: the Liverpool PM4 processor, the Vulkan renderer, the buffer and texture
  caches, page tracking and the host shaders' GLSL sources;
- `src/core/libraries/gnmdriver/**` and `src/core/libraries/videoout/**`: the sceGnm* and
  sceVideoOut libraries that feed it;
- `src/core/emulator_settings.h`: the settings interface the video core reads;
- `src/common/**`: the 55 files the above include (directly or through other `common` files),
  with the `.cpp` of each such header.

Added later from the same commit: `externals/renderdoc/renderdoc_app.h`, RenderDoc's API header
(MIT), which `src/video_core/renderdoc.cpp` includes.

Removed after the import, so that each file exists once in a program that links both trees
(two different `AmdGpu::Image` or `Common::FS::IOFile` classes would break the one-definition
rule): the 26 files `3rdparty/gcn-recompiler/src` also has, under the same paths. 19 are
identical to the import apart from line endings; `video_core/amdgpu/{resource,pixel_format,
regs_shader}.h` carry gcn-recompiler's patches, `common/enum.h` lost `noexcept`, and
`common/io_file.h`, `common/path_util.h` and `core/emulator_settings.h` are gcn-recompiler's
reduced replacements (`io_file.h` and `path_util.h` were since replaced there by
shadPS4's full files, moved from this tree with `io_file.cpp`, `path_util.cpp`, `error.{h,cpp}`
and `concepts.h`). The video core is compiled with `pkg/runtime/vulkan/shim`, then this
`src`, then `3rdparty/gcn-recompiler/src` on the include path.

Not copied: the shader recompiler (the video core uses `3rdparty/gcn-recompiler`'s, which has
the ARM64 change), and the emulator's own `core` (memory manager, signals, kernel, loader),
window, input and ImGui layers. The runtime provides those interfaces itself.

Every change after the import commit is listed in `docs/shadps4-video-custom-patches.md` and
marked in the code with a `ps4recomp:` comment.

#### Dependencies

Fetched by `scripts/fetch-shadps4-video-deps.sh` at the commits shadPS4 `32021e4` pins as
submodules, checked against SHA-256 sums: Vulkan-Headers, VulkanMemoryAllocator, robin-map,
xxHash, abseil-cpp, ext-boost, Dear ImGui, miniz, tracy, half, nlohmann/json. fmt, magic_enum,
sirit and SPIRV-Headers come from `3rdparty/gcn-recompiler/externals`.

The video core is C++23 and needs NDK r29 or newer: r26b's libc++ has no `std::jthread`.
