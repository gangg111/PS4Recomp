### Vulkan renderer for Android: shadPS4 video_core under the runtime

Status 2026-12-15. Variant B of `SCOPING_ANDROID_VULKAN.md`: the Metal renderer is not
rewritten; shadPS4's Vulkan video core (Liverpool PM4 processor, `renderer_vulkan`, buffer and
texture caches, page tracking) runs under the runtime on Android. Nothing is integrated yet;
this file records the decisions and the measurements behind them.

#### Source

Upstream shadPS4 at `32021e41bc52f744c80d122e732e24e97496c98d`, the commit
`3rdparty/gcn-recompiler` was taken from, so one shader recompiler serves both (with its ARM64
change: no Xbyak JIT for the shader resource table). `rcostanza/dead-nation-ps4-recomp` (`gpu/`,
shadPS4 `b4e7ae7`, 168 commits older, a shim written for one game with SDL3) is a reference
only: its `deadnation:` changes are read, not copied wholesale.

Pinned sources (the submodule commits of `32021e4`), with the SHA-256 of the GitHub tarballs:

| Source | Commit | SHA-256 |
|---|---|---|
| shadPS4 | `32021e41bc52` | `c8df04607de134da880f2b56bd223c6502bbbcbb328cf802c6aeeb3a0d3fa2bc` |
| Vulkan-Headers | `ee3b5caaa7e3` | `e3271e4ab8b919efa7d7d77b25ef840c35a1436678d6129db4e8148285516269` |
| VulkanMemoryAllocator | `f378e7b3f18f` | `ad4f3c9cc6f8695e5bf5edfe1fc8c7e636453a50fd12f3564a32f34ddb017a1d` |
| robin-map | `4ec1bf19c6a9` | `4968947bd2e908854481519ec422823af4161a286ff1e16943293b753e80cb3f` |
| xxHash | `953a09abc390` | `3aff4242619bcd04b415adaac2cbc950f141082962ac6e45a26877bd729880ce` |
| abseil-cpp | `76bb24329e8b` | `ed8f7d9f39139c449e79fd19765e23c96fdb774172d32d191323d3e3ea06e5ff` |
| ext-boost | `ca6f230e67be` | `9e6aa8a82bfccb1593a9ca75288f5bf8e5f344258e481dbc54c38d8c999c610f` |
| imgui | `7e1b65d26d52` | `322d0e762e5ad22b688f66f8df2773b4f23d6bca591364641065f7c0918577f0` |
| miniz | `174573d60290` | `3cb61250e4ec1890423273fe58752f1e63d9a6d0c3b58dea61e6fe6c82d6d349` |
| tracy | `143a53d1985b` | `ab18bc57f0e129bb19e64f326433e17043340d856a932a27f48d7403c7c0440c` |
| half | `1ddada225144` | `2d40de093038026aa30cc703faf897d290cd1f6dc0ca11bb6dc3562ab65619ea` |

fmt, magic_enum, sirit and SPIRV-Headers come from `3rdparty/gcn-recompiler/externals`.
Which video core file needs which extra library: abseil (`texture_cache.h`), miniz
(`cache_storage.cpp`, the pipeline cache), Boost.ICL and Boost.Pool (`buffer_cache/range_set.h`),
Dear ImGui (presenter, swapchain, instance, scheduler, `videoout/driver.cpp`), tracy
(`vk_instance.h`), stb_image_write (presenter screenshots). `renderdoc.cpp` is a debugging aid
and stays out of the build.

#### Guest addresses are not host addresses

shadPS4 maps guest memory at the guest's own addresses, so a `VAddr` from a register, a
descriptor or a PM4 packet is dereferenced as a host pointer. The runtime places guest memory
at `mem_base` (`recomp_runtime.c`), above every guest address, and HLE modules tell host
pointers from guest addresses by range. An identity mapping is not possible on the target
phones: the host VA is 39 bits (512 GiB) and the host's own mappings sit in it.

So `VAddr` stays the guest address everywhere in the video core (cache keys, page tracking,
interval sets), and only the places that turn one into a host pointer translate it:
- guest buffer contents go through `Core::Memory::CopySparseMemory` and `TryWriteBacking`, which
  the runtime's memory facade implements with `mem_base`;
- `impl.Protect` (page tracking) protects `mem_base + addr`, and the fault handler maps a host
  fault address back to a guest address;
- direct dereferences: about 79 casts in `amdgpu/liverpool.cpp` (PM4 parsing: most are inside a
  command buffer whose base is translated once, the rest are packet addresses), and about 26
  elsewhere (`texture_cache.cpp` reads of `guest_address`, `vk_rasterizer.cpp`, `pm4_cmds.h`,
  `regs_shader.h`). Each translated site gets a `ps4recomp:` comment, and the list goes into a
  patch document like `docs/gcn-recompiler-custom-patches.md`.

Guest memory stays ordinary host memory: the video core copies guest data into Vulkan buffers
and images and writes results back through the facade, so guest RAM allocated by Vulkan
(Spike A's fd export) is not needed for this design.

#### Fault handler ownership

The runtime's SIGSEGV/SIGBUS handler (`recomp_install_crash_handler`) only reports a crash, and
the runtime never `mprotect`s guest ranges itself (`sceKernelMprotect` has no host effect,
`ps4_direct_mem.c`). The video core's page tracker therefore gets the first look at every fault
through a hook the crash handler calls first; a fault it does not own goes on to the crash
report. Whether an app may use `userfaultfd` on Android is not measured; shadPS4 falls back to
the signal tracker when the syscall fails, and the signal tracker was measured on the Fold7 at 2.4 us per fault (`tools/spike_a/RESULTS.md`).

#### x86 coupling

Grep over `video_core`, `common`, `gnmdriver`, `videoout` and `shader_recompiler` for
intrinsics, Xbyak and inline assembly: `common/arch.h`, `assert.cpp`, `rdtsc.h`,
`spin_lock.cpp`, `uint128.h`, `va_ctx.h`, and the Xbyak pass already replaced in
gcn-recompiler. `video_core` itself has none.

#### NDK syntax census

42 sources (`video_core`, `gnmdriver`, `videoout`) with NDK r26b clang 17, host shaders
compiled to headers with the NDK's `glslc` (same list and defines as
`host_shaders/CMakeLists.txt`). 30 fail. The blocker is the toolchain: r26b's libc++ has no
`std::jthread` or `<stop_token>` (13 files), not even with `-fexperimental-library`. Next:
`nlohmann/json.hpp` (17 files, through `core/emulator_settings.h`), `SDL3` through
`sdl_window.h` (`vk_instance.cpp`), and clang 17 rejecting implicitly deleted default
constructors in the shader recompiler's IR (`RegTag`, `TypedValue`). The NDK has to move to a
release whose libc++ ships `jthread` before the census means more (r29.0.14206865 is the
newest stable NDK in Google's SDK repository).
