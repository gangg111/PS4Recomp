### Custom patches to 3rdparty/shadps4-video

`3rdparty/shadps4-video` is shadPS4 `32021e41bc52f744c80d122e732e24e97496c98d` (see its README).
This file lists every change made to it after the import commit. Each changed place in the code
carries a `ps4recomp:` comment that names the entry here.

#### Files shared with gcn-recompiler

- **Removed**: `common/{alignment,arch,assert,bit_field,div_ceil,enum,hash,io_file,object_pool,
  path_util,small_vector,types}.h`, `common/logging/{classes,log}.h`, `core/emulator_settings.h`,
  `video_core/amdgpu/{pixel_format.cpp,pixel_format.h,regs.h,regs_color.h,regs_depth.h,
  regs_primitive.h,regs_shader.h,regs_texture.h,regs_vertex.h,resource.h,tiling.h}`.
- **Why**: `3rdparty/gcn-recompiler/src` has the same paths, some with its patches
  (`Image::Is1DAs2D`, `MapNumberConversion`) and some reduced. Linking both copies would give
  two definitions of the same classes. The video core includes gcn-recompiler's copies.
- **Moved to gcn-recompiler**: `common/{io_file,path_util,error}.cpp`, `common/error.h`,
  `common/concepts.h`, with shadPS4's full `io_file.h` and `path_util.h` (gcn-recompiler patch
  6.37, which also replaces the static user-path initializer with `SetUserDir`).

#### Android window

- **Files**: `src/video_core/renderer_vulkan/vk_platform.cpp` (`CreateSurface`,
  `GetInstanceExtensions`); `pkg/runtime/vulkan/shim/sdl_window.h` (new, outside this tree).
- **Why**: shadPS4 presents to an SDL window. On Android the window is an `ANativeWindow`.
- **Change**: `WindowSystemType::Android` creates the surface with `vkCreateAndroidSurfaceKHR`
  and enables `VK_KHR_android_surface`. The shim's `Frontend::WindowSDL` holds a reference to
  the `ANativeWindow` and reports its size; the presenter, swapchain and instance keep their
  sources. The video core is compiled with `ANDROID` defined, as the NDK's CMake toolchain does,
  which selects `VK_USE_PLATFORM_ANDROID_KHR` at the top of `vk_platform.cpp`.

#### Settings, logging and asserts from the host

- **Removed**: `src/common/assert.cpp`, `src/common/logging/log.cpp`,
  `src/common/logging/log_file_sink.h`.
- **New, outside this tree**: `pkg/runtime/vulkan/shim/core/emulator_settings.h`.
- **Why**: shadPS4's settings are the whole emulator's TOML/JSON configuration, its logging is
  spdlog with file sinks configured by those settings, and its assert handler shuts the emulator
  down. gcn-recompiler already defines `Common::Log::VLog`, `assert_fail_impl` and
  `unreachable_impl` (`compat/shim.cpp`); a second definition would not link.
- **Change**: the video core's log lines go through gcn-recompiler's sink (stderr, or the
  callback of `gcn_set_log_callback`), and its asserts throw `GcnShim::CompileError` like the
  recompiler's: one that nothing catches ends the process, as shadPS4's assert does. The
  settings header gives the 27 settings the video core reads, with shadPS4's defaults and
  setters for the host. Shader dumps follow `gcn_set_dump_dir`. RenderDoc is always off
  (`renderdoc.cpp` is not built). Tested by `tests/vk_settings_android_test`.

#### Linux ARM64 fault context

- **Files**: `src/common/signal_context.cpp` (`GetRip`, `IsWriteError`, `IsExecuteError`, new
  `GetEsr`).
- **Why**: the page tracker (`page_manager.cpp`) asks whether a fault on a protected guest page
  was a write. shadPS4 answers for Windows, x86-64 and Apple ARM64 only.
- **Change**: on Linux ARM64 the PC is `uc_mcontext.pc`, and the syndrome is the ESR the kernel
  stores in an `esr_context` record in `uc_mcontext.__reserved`. A write is a data abort with WnR
  set and CM clear, as in the kernel's `is_write_abort()`: cache maintenance (`dc civac`) reports
  WnR = 1 but does not write. An execute fault is exception class 0x20. A fault without an ESR
  record asserts, because a write taken for a read would leave the page protected.
- **Test**: `tests/signal_context_android_test` on the Galaxy Z Fold7 with real faults (read of a
  PROT_NONE page, write to a PROT_READ page, `dc civac` on a PROT_NONE page, jump into a
  non-executable page): passes three times in a row; with `--negative` it fails. Built without
  the CM check, it reports the `dc civac` fault as a write and fails.

