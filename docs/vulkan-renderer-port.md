### Vulkan renderer for Android: shadPS4 video_core under the runtime

Status 2026-12-15. Variant B of `SCOPING_ANDROID_VULKAN.md`: the Metal renderer is not
rewritten; shadPS4's Vulkan video core (Liverpool PM4 processor, `renderer_vulkan`, buffer and
texture caches, page tracking) runs under the runtime on Android. The renderer builds and runs on
the device's GPU (see "Linking") behind the runtime's GPU backend interface (see "The GPU backend
interface"); the runtime itself is not linked for Android yet. This file records the decisions
and the measurements behind them.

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
tracy (`vk_instance.h`), stb_image_write (presenter screenshots), RenderDoc's API header
(`renderdoc.cpp`; vendored in `3rdparty/shadps4-video/externals/renderdoc`). Dear ImGui is no longer needed: the presenter does not use it
(see "Census of the vendored tree"), and only the unbuilt `videoout/driver.cpp` includes it.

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
- direct dereferences (done) go through `Core::FromGuestAddress<T>`
  (`pkg/runtime/vulkan/shim/core/guest_address.h`): a pointer `T` points into the guest view
  (`mem_base + addr`, guest address 0 is `nullptr`), an integer `T` stays the guest address. The
  PM4 packet accessors use it (18 in `amdgpu/pm4_cmds.h`), so the packets' pointers in
  `liverpool.cpp` (fence and data writes, `WAIT_REG_MEM` polls, indirect buffers, `COND_EXEC`)
  are translated where they are made; the command buffers the runtime submits are host spans
  already. The other sites: the compute queue's patch of `DISPATCH_DIRECT` from `DMA_DATA`
  (`ToGuestAddress` of the queue's command buffer), the rasterizer's clear color, `FillBuffer` and
  `CopyBuffer` host paths, the copy shader HLE's control buffer, four reads of
  `guest_address` in `texture_cache.cpp`, and shader code (`GetGuestParams` in
  `vk_pipeline_cache.cpp`, over gcn-recompiler's `GetParams(sh, code)`, patch 6.38). The list is
  in `docs/shadps4-video-custom-patches.md`, "Guest addresses". Tested on the Fold7 with
  `tests/guest_address_android_test`.

Guest memory stays ordinary host memory: the video core copies guest data into Vulkan buffers
and images and writes results back through the facade, so guest RAM allocated by Vulkan
(Spike A's fd export) is not needed for this design.

#### Host view of guest memory

shadPS4's `MemoryManager` reads and writes guest memory through a second, never-protected view of
its physical backing, so the GPU thread can copy into a page the page tracker has write-protected
without faulting while it holds cache locks. The runtime gives every guest page the video core can
use such a view (`ps4_guest_backing` in `ps4_direct_mem.h`):
- the physical backing (`ps4-phys`: a sparse 16 GiB memory file on Linux and Android, a sparse
  region on macOS) holds direct memory in `[0, 8 GiB)` and flexible memory above it; Linux maps the
  file a second time as the host view, macOS uses the region itself;
- flexible memory takes its pages from the flexible region and gives them back, zeroed, when the
  guest unmaps it (all of it or part of it);
- pool commits take pages from the direct memory `sceKernelMemoryPoolExpand` gave the pool, first
  fit, possibly in several pieces, and fail with ENOMEM when the pool has too few, as shadPS4's
  `PoolCommit`; decommit gives them back unchanged; releasing pooled direct memory takes it out of
  the pool;
- the lookup takes only `g_direct_mutex`, never the VM lock.

Memory the guest maps any other way (anonymous `sceKernelMmap`, the executable's own segments)
has no host view; the facade treats it as shadPS4 treats memory without backing.

The facade (`pkg/runtime/vulkan/shim/core/memory.{h,cpp}`, see
`docs/shadps4-video-custom-patches.md`) is tested by `tests/guest_memory_android_test` on the
Fold7 over the real `ps4_direct_mem.c`: a write through the host view into a write-protected page
does not fault and the guest view sees it, while a guest store there still faults; a read over
direct memory, a reservation without pages and flexible memory gives zeros for the reservation;
clamping and the 40-bit GPU check behave as shadPS4's. Five runs in a row pass; with
`--negative` (the facade told guest memory starts one page later) it fails two checks.

Open: shadPS4's userfaultfd tracker (`UffdImpl` in `page_manager.cpp`, off by default) registers
and write-protects guest addresses as host addresses; it has to translate them through
`mem_base` before it can be turned on. Tested by
`pkg/hosttest/testdata/direct_mem` (cases `flexible`, `pool`, `direct`), built with the NDK and
run on the Fold7: each case passes three runs in a row, the existing `release` and `query` cases
still pass, and `negative` (expects remapped flexible memory to keep its contents) fails. Sixteen
adjacent 16 KiB pool commits add two host mappings, not sixteen. Not run on macOS.

#### Fault handler ownership

The runtime's SIGSEGV/SIGBUS handler (`recomp_install_crash_handler`) only reports a crash, and
the runtime never `mprotect`s guest ranges itself (`sceKernelMprotect` has no host effect,
`ps4_direct_mem.c`). The video core's page tracker therefore gets the first look at every fault
through a hook the crash handler calls first; a fault it does not own goes on to the crash
report. Done: `crash_handler` first calls `ps4_guest_fault_try_handle`
(`pkg/runtime/core/ps4_guest_fault.c`), which takes a fault whose host address lies in guest
memory, turns it into a guest address and calls `ps4_guest_fault_hook`. The video core defines
the hook in `pkg/runtime/vulkan/shim/core/signals.cpp`, which replaces shadPS4's
`core/signals.h`: handlers in priority order, called with the guest address, as the page tracker
expects. Builds without the video core link `recomp_runtime.c`'s weak default, which owns no
fault. Tested by `tests/guest_fault_android_test` with real faults on the Fold7 (write and read
faults with exact guest addresses, priority order, a fault outside guest memory left to the
crash path, two threads storing to one protected page): passes five runs in a row; with
`--negative` (guest memory registered one page off) it fails 14 checks.

The page tracker resumes a fault only in memory the rasterizer knows the GPU can use
(`Rasterizer::IsMapped`, its `mapped_ranges`); in shadPS4 the guest's memory map fills that set
(`VmMap` and `BlockPool` call `Rasterizer::MapMemory` and `UnmapMemory`). Here the runtime's
memory map tells it through `ps4_guest_gpu_map` and `ps4_guest_gpu_unmap`
(`pkg/runtime/core/ps4_guest_fault.h`, defined in `pkg/runtime/vulkan/gpu_backend.cpp`): a
mapping whose protection has GPU read or write access and that ends below the GPU's 40-bit
address limit (shadPS4's `VmMapEntry::IsGpuMapping`) is given to the GPU when
`recomp_vm_alloc_named_aligned` or `recomp_vm_alloc_fixed` maps it, when `sceKernelMprotect`
gives it GPU access or when `sceKernelMemoryPoolCommit` commits it, and taken away when
`recomp_vm_free` unmaps it, `sceKernelMprotect` removes GPU access or
`sceKernelMemoryPoolDecommit` decommits it. Ranges mapped before the backend exists are kept and
handed over when it is created. Without this every fault on a page the tracker protected was a
crash: GT7's movie player wrote a decoded frame into a guest buffer whose pages the tracker had protected
(`SEGV_ACCERR` in `copy_nv12_data`, `libSceAvPlayer`).

Open, from a review of this design:
- The page tracker's handler (`page_manager.cpp`) calls `Rasterizer::InvalidateMemory` and
  `ReadMemory` from the signal handler, which take locks, as in shadPS4. A guest thread that
  faults while holding one of those locks would deadlock; shadPS4 has the same exposure.
- Host system calls that write into guest buffers (`read`, `recv`, `pread`) fail with `EFAULT`
  on a write-protected page, without a signal. The runtime's HLE has to tell the tracker before
  such a call.
- `MAP_FIXED` and `munmap` over a protected range drop the protection silently; the runtime
  reports remaps through `ps4_gnm_guest_remapped`, which the Vulkan side has to implement.
- The tracker's page is 4 KiB (`PM_PAGE_BITS`), the Fold7's page size (`getconf PAGESIZE`). A
  phone with 16 KiB pages needs a larger tracker page.
- In an APK, ART's `libsigchain` sees SIGSEGV before the app's handler; the chain is not
  measured yet. Whether an app may use `userfaultfd` on Android is not measured; shadPS4 falls back to
the signal tracker when the syscall fails, and the signal tracker was measured on the Fold7 at 2.4 us per fault (`tools/spike_a/RESULTS.md`).

#### x86 coupling

Grep over `video_core`, `common`, `gnmdriver`, `videoout` and `shader_recompiler` for
intrinsics, Xbyak and inline assembly: `common/arch.h`, `assert.cpp`, `rdtsc.h`,
`spin_lock.cpp`, `uint128.h`, `va_ctx.h`, and the Xbyak pass already replaced in
gcn-recompiler. `video_core` itself has none.

#### Toolchain and NDK syntax census

42 sources (`video_core`, `gnmdriver`, `videoout`), host shaders compiled to headers with the
NDK's `glslc` (same list and defines as `host_shaders/CMakeLists.txt`).

- NDK r26b (clang 17): 30 fail. Its libc++ has no `std::jthread` or `<stop_token>` (13 files),
  not even with `-fexperimental-library`; clang 17 also rejects implicitly deleted default
  constructors in the shader recompiler's IR (`RegTag`, `TypedValue`).
- NDK r29 (`29.0.14206865`, clang 21, SHA-1 of the Windows archive checked against Google's SDK
  repository; nlohmann/json `55f93686c015`, SHA-256
  `67f4cdd9ca930c9c1e130af4a437c7fc98fab77a2846fc2d2a14b4943831f8ef`): 6 fail.
  `vk_instance.cpp`, `vk_platform.cpp`, `vk_presenter.cpp` and `vk_swapchain.cpp` include
  `sdl_window.h` (SDL3); `cache_storage.cpp` needs miniz's CMake-generated `miniz_export.h`;
  `renderdoc.cpp` needs the RenderDoc header (since vendored, see "Linking").

The renderer is built with r29. The C runtime and its device tests build with r29 too:
`tests/vdec_android_test` and `tests/audioout_android_test` built with r29 pass on the Fold7
with the same results as with r26b, and their negative controls fail. The third-party C
libraries of `scripts/build-android-deps.sh` (built with r26b) are C only, so they link into
r29 code without a C++ runtime mismatch.

#### The window the renderer needs

`Frontend::WindowSDL` is used for its size (`GetWidth`, `GetHeight`, the swapchain is recreated
when they change) and its `WindowSystemInfo` (window system type and the native surface handle),
which `vk_platform.cpp` turns into a surface and the instance extensions. On Android it becomes a
class over `ANativeWindow`, with an Android window system type creating the surface through
`VK_KHR_android_surface`.

#### Census of the vendored tree

`3rdparty/shadps4-video` compiled alone (NDK r29, shim, the tree, gcn-recompiler's `src`):
26 of 54 sources at first; 0 of 46 now (shadPS4's GNM and video out HLE are not counted: the
runtime implements both libraries). The groups, each a piece of work (the build and the device
test are in "Linking"):

- **Signals** (done): see "Fault handler ownership".
- **Memory** (done): `core/memory.h`, see "Host view of guest memory".
- **Debug state** (done): `core/debug_state.h` keeps shadPS4's frame statistics; the GPU debugger
  is not built and its call sites are removed (`docs/shadps4-video-custom-patches.md`).
- **Presentation without ImGui** (done, not run): the presenter blits the game frame,
  letterboxed, into the swapchain image instead of drawing it as an ImGui window; shadPS4's
  overlays (devtools, notifications, splash) and its emulator-kernel thread names are not built
  (`docs/shadps4-video-custom-patches.md`).
- **Settings** (done): `pkg/runtime/vulkan/shim/core/emulator_settings.h`, the 27 settings
  the video core reads with shadPS4's defaults.
- **File access** (done): shadPS4's `io_file` and `path_util` now live in gcn-recompiler
  (patch 6.37) and serve both trees. The host calls `ps4_vk_set_user_dir` (which calls
  `Common::FS::SetUserDir`) with a directory under the app's data before the video core starts
  (pipeline cache, shader dumps, logs); the backend aborts with a message when it was not called.
- **SRT walker** (done, not run): the pipeline cache stores gcn-recompiler's SRT bytecode. The
  four image-variant members of gcn-recompiler's `Info` are not stored; the cache stays off.
- **Fault context** (done): `common/signal_context.cpp` reads the PC and the ESR on Linux
  ARM64; verified with real faults on the Fold7.
- **Logging and asserts** (done): gcn-recompiler's `VLog` and assert handlers serve both trees;
  the video core's spdlog logging and its emulator-bound assert handler are not built.
- **Library functions** (done): `sceKernelIsNeoMode`, the guest TSC and the GPU clock come from
  the runtime's libraries (`docs/shadps4-video-custom-patches.md`). shadPS4's GNM HLE
  (`core/libraries/gnmdriver`) and video out HLE (`core/libraries/videoout`) are not built.
- **GPU interrupts** (done): `core/platform.h` is vendored; `pkg/runtime/vulkan/gpu_interrupts.cpp`
  delivers end of pipe and compute release memory to the game's event queues through
  `ps4_gnm_signal_interrupt`. GfxFlip and GpuIdle are not connected: the runtime flips and ends a
  submission on the submitting thread and turns flip requests into plain NOP packets.
  `ps4_vk_connect_gpu_interrupts` must run before the video core starts.
- **Video out port** (done): the command processor's waits on flip labels go to the runtime's
  labels (`pkg/runtime/vulkan/video_out_port.cpp`); `ps4_videoout.c` wakes them when it clears a
  label. The command processor must be given `RuntimeVoPort()` (`Liverpool::SetVoPort`).
  `IsVoLabel` takes a host pointer into guest memory, which the translated `WAIT_REG_MEM`
  address is (see "Guest addresses are not host addresses").
- **Include paths** (done): `common/elf_info.h` includes from `common/`.

#### Linking

`pkg/runtime/vulkan/CMakeLists.txt` builds the renderer for arm64-v8a with NDK r29 (Ninja,
CMake 3.22 or newer; about 30 s for a full build here) as static libraries: `ps4_vk_video` (the
video core with `renderdoc.cpp`, the shim, `gpu_backend.cpp`, `gpu_interrupts.cpp`,
`video_out_port.cpp`; host
shaders compiled by `scripts/gen-shadps4-host-shaders.py` with the NDK's `glslc`),
`gcn_recompiler` (its own CMake build with `GCN_BUILD_MSL=OFF`, gcn-recompiler patch 6.39),
abseil's `flat_hash_map` and `flat_hash_set` (abseil's CMake build, as shadPS4 links it), xxHash
and miniz. System libraries: `vulkan`, `android`, `log`.

    cmake -G Ninja -S pkg/runtime/vulkan -B <build> -DPS4_VK_TESTS=ON \
      -DCMAKE_TOOLCHAIN_FILE=<ndk>/build/cmake/android.toolchain.cmake \
      -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-30 -DCMAKE_BUILD_TYPE=Release
    cmake --build <build>

What the renderer takes from the runtime, all of it linked in a test program against the
libraries (every other symbol resolves inside them):

| Symbol | Runtime source | Use |
|---|---|---|
| `ps4_guest_memory_base` | `core/ps4_guest_fault.c` | guest view (`FromGuestAddress`, faults) |
| `ps4_guest_backing` | `kernel/memory/ps4_direct_mem.c` | memory facade reads and writes |
| `recomp_vm_unmapped_ranges` | `core/recomp_runtime.c` | facade's range clamp (1 GiB and up) |
| `ps4_gnm_signal_interrupt` | `modules/libSceGnmDriver/ps4_gnmdriver.c` | GPU interrupts |
| `ps4_videoout_is_flip_label` | `modules/libSceVideoOut/ps4_videoout.c` | flip label waits |
| `sceKernelIsNeoMode` | `modules/libkernel/ps4_kernel_sys.c` | PS4 Pro mode |
| `ps4_compiled_sdk_version` | `modules/libkernel/ps4_kernel_sys.c` | hardware init sequence |
| `ps4_flip_pacer_init`, `ps4_flip_pacer_plan` | `modules/libSceVideoOut/ps4_present_queue.c` | flip pacing |
| `ps4_vblank_now_ns`, `ps4_vblank_epoch_ns`, `ps4_vblank_wait_until_ns` | `modules/libSceVideoOut/ps4_vblank_clock.c` | guest vblank timeline |
| `sceKernelReadTsc`, `sceKernelGetTscFrequency` | `modules/libkernel/ps4_kernel_time.c` | guest clock |
| `sceGnmGetGpuCoreClockFrequency` | `modules/libSceGnmDriver/ps4_gnmdriver.c` | GPU clock |
| `stbi_write_png_to_func` | `modules/libSceJpegEnc/ps4_jpegenc.c` (stb) | presenter screenshots |

The renderer gives the runtime the GPU backend interface (next section), `ps4_vk_set_window`
and `ps4_vk_set_user_dir` for the Android host and `ps4_guest_fault_hook`.

Writing the test showed the end-of-pipe and end-of-shader fences going to `mem_base` twice (read
in the code, before the first run; the test's fence check covers the end-of-pipe one): their
packets now give the fence writer the guest address (`docs/shadps4-video-custom-patches.md`,
"Guest addresses").

#### The GPU backend interface

`pkg/runtime/core/ps4_gpu.h` is what libSceGnmDriver, libSceVideoOut and the runtime core call
for GPU work and the display; a build links one backend. On macOS the Metal renderer and the Metal
screen implement it (the former `ps4_gnm_metal_*` and `ps4_metal_screen_*` entry points, renamed;
the CPU fallback of a flip that is not rendered by the GPU moved from `ps4_videoout.c` into the
Metal backend as `ps4_gpu_present_now`). On Android `pkg/runtime/vulkan/gpu_backend.cpp` does, on
the video core, created on the first call on the window the host gave `ps4_vk_set_window`
(Liverpool, its video out port, then the presenter, as shadPS4 starts them):

| Interface | Vulkan backend |
|---|---|
| `ps4_gpu_process_command_buffers` | the hardware init sequence of the guest's SDK before the first submission of a frame (as shadPS4's libSceGnmDriver), then `Liverpool::SubmitGfx` of each DCB/CCB pair, as spans into the guest view |
| `ps4_gpu_submit_done` (new: `sceGnmSubmitDone`) | `Liverpool::SubmitDone`: the rasterizer flushes; Metal commits every batch at once and does nothing here |
| `ps4_gpu_process_compute_packets` | the slot's queue in `Liverpool::asc_queues` (inserted on its first span), `Liverpool::SubmitAsc`; the command processor advances the read pointer |
| `ps4_gpu_reset_compute_queue` | waits for the GPU to go idle (Liverpool cannot drop submissions; shadPS4 waits the same way), erases the queue |
| `ps4_gpu_present` | a flip packet (NOP, PatchedFlip payload) on the graphics ring; its GfxFlip interrupt (command processor thread) runs `on_reached` and `Presenter::PrepareFrame`; the present thread runs `Presenter::Present` and `on_done` |
| `ps4_gpu_present_now` | `PrepareFrame` on the command processor thread, shown by the present thread after the frames before it |
| `ps4_gpu_flip_label_released` | wakes Liverpool's waits on flip labels (`VideoOutPort::SignalVoLabel`) |
| `ps4_gpu_screen_set_guest_flip_rate`, `_mode` | pacing by `ps4_flip_pacer_plan`, the Metal presenter's, on the guest vblank timeline |
| `ps4_gpu_screen_set_hold_depth` | frames that may wait for the display; with that many waiting, the command processor waits at the next flip (no frame is dropped) |
| `ps4_gpu_screen_set_gamma` | the presenter's post-processing gamma (`sceVideoOutAdjustColor`, as shadPS4) |
| `ps4_gpu_screen_destroy`, `ps4_gpu_destroy` | the present thread stops; flips not reached and frames not shown run `on_reached` / `on_done` once; then the presenter and Liverpool go |

`tests/vk_renderer_android_test` drives the backend only through `ps4_gpu.h` and
`ps4_vk_set_window`, with the rest of the runtime stood in for and the runtime's own pacing
sources linked in: an `EVENT_WRITE_EOP` command buffer in guest memory (fence and end-of-pipe
interrupt), a `RELEASE_MEM` on compute queue slot 3, pipe 2 (label, the pipe's interrupt, read
pointer advanced past the packet), and a flip queued behind a command buffer that waits
(`WAIT_REG_MEM`) for a label: the flip is not reached for 300 ms while the wait holds, then
reached and done once the test writes the label, the 1280x720 linear A8R8G8B8 buffer (left half
red, right half blue) is read back from the 1600x720 window letterboxed (black at x 80 and 1520,
red at x 165 and 400, blue at x 1200 and 1435), and after `ps4_gpu_destroy` `on_reached` and
`on_done` have each run once. Galaxy Z Fold7 (Adreno 830): PASS 17 of 17, four runs; `--negative`
(no interrupts requested, the waited-for label set in advance, a green buffer) fails exactly the
6 checks it targets (both interrupts, the flip's wait, three colour checks).

Not done: the runtime builds for Android with this backend but does not link yet, and has not
run there (`docs/android-runtime.md`). The display's refresh rate is not queried: the pacer takes
60 Hz (`ps4_display_info.hz = 0`), so on a 120 Hz panel a 60 Hz guest flips by the
`min_duration` wait, not by the display. The renamed Metal side is not compiled here (no macOS
toolchain on this machine).
