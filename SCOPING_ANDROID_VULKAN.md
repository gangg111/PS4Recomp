### PS4Recomp fork for Android (ARM64, Vulkan): scoping

Status 2026-12-15. Code facts were read from `wie-project/PS4Recomp` (HEAD `d0f891f`) and from the
reference repositories via `gh`. Device-dependent items are measured by Spike A. Red team: Haiku 5.5 subagent.

### 1. Thesis

The whole public PS4->PC ecosystem (`dead-nation-ps4-recomp`, `rygt7`/`RyGT`) runs the game's x86-64
code directly on an x86 host and takes the GPU from shadPS4 video_core on Vulkan. Only
`wie-project/PS4Recomp` recompiles the x86-64 CPU code to ARM64 (target: Apple Silicon). An Android
port = the CPU lifter from wie-project + a Vulkan renderer (variant A or B) + an Android host.
Everything stays GPL-2.0; legal copies only, no DRM workarounds, never distribute a game or a
recompiled binary.

### 2. State of wie-project (measured)

| Component | State | Work for Android |
|---|---|---|
| Go lifter (`pkg/`) | portable, 7 `GOOS=="darwin"` branches in `cli.go` | small |
| Asm emitter | Apple/Mach-O syntax: `__TEXT,__recomp_guest`, `@PAGE`/`@PAGEOFF`, `_` prefix; x18 untouched | medium: port to GNU as/ELF + `max-page-size=16384` |
| TSO, FP semantics, indirect jumps | working on ARM64 (macOS) | re-measure, not rewrite |
| `gcn-recompiler` | shadPS4 shader_recompiler `32021e4`, native SPIR-V | none (MSL/SPIRV-Cross dropped) |
| Command parser | own PM4 walker (`ps4_gnm_ib.h`, opcodes in `ps4_gnmdriver.h`) | depends on the variant |
| Renderer | ~30k lines of Metal `.mm` in `libSceGnmDriver`, `GnmBackend` seam typed on Metal | A or B |
| Presentation | `ps4_metal_screen.m`, 2,180 lines, AppKit + CAMetalLayer | replace with `ANativeWindow` + `VK_KHR_android_surface` |
| PS4 UI dialogs | 14 `.m` files (AppKit) | native dialogs |
| GCD | `dispatch/dispatch.h` in the GPU layer | POSIX threads |

Metal symbols do not leak outside `libSceGnmDriver`/`libSceVideoOut`; the rest of the runtime calls
through the C `recomp_runtime.{c,h}`.

### 3. Decision matrix A vs B

A: rewrite wie-project's Metal renderer to Vulkan. B: graft dead-nation's `gpu/` (shadPS4:
`amdgpu/liverpool.cpp` + `renderer_vulkan/`, facade `deadnation_gpu.h`) under the wie-project runtime.

| Criterion (weight) | A | B |
|---|---|---|
| Renderer effort (3) | ~30k lines to retype, Metal semantics != Vulkan (argument buffers vs descriptors, barriers) | code exists; the work is glue: guest memory, PM4, flip/EOP, surface |
| Game coverage (3) | as much as wie-project on the Mac | shadPS4 + dead-nation/RyGT refinements |
| Integration risk (2) | low, wie-project logic stays | medium: guest memory and sync boundary with another runtime |
| Confidence on Adreno (2) | new code, untested on Adreno | shadPS4 has Android builds |
| Maintenance (1) | own renderer fork, no upstream | shadPS4 fixes can be pulled in |
| Weighted score (1-5 per criterion) | 2x3 + 2x3 + 4x2 + 2x2 + 2x1 = 26 | 4x3 + 4x3 + 3x2 + 4x2 + 4x1 = 42 |

Recommendation: B. Spike A (results: `tools/spike_a/RESULTS.md`) confirmed it on Adreno 830:
`VK_EXT_external_memory_host` is missing, but the shadPS4 renderer does not use it, and the reverse
direction works (Vulkan memory exported as an fd and mapped at a fixed guest address, coherent, no
CPU penalty, with working write tracking at 2.4 µs per fault). Missing fp64, EDS3 and GPL are not
hard requirements.

Open B decisions: which PM4 parser stays (shadPS4's `liverpool.cpp` is consistent with its
rasterizer); how the renderer receives guest memory; matching SPIR-V-Headers/sirit, VMA and fmt
versions between `gcn-recompiler` and `gpu/`; read dead-nation's CODE, not its README.

### 4. Plan and estimates

Estimates are full-time weeks for one person, approximate; uncertainty grows down the table.
Spikes A, B and C are independent and can run in parallel.

| Stage | Host | Gate (a number, not "works") | Estimate | Risk |
|---|---|---|---|---|
| Spike A: Adreno probe | Fold | full data set from section 5 | DONE 2026-12-15 (steps 1-6, triangle at 120 fps) | - |
| Spike B: `gpu/` on x86 | Windows/Linux | a frame from a captured PM4 buffer, with flip and EOP | 2-4 weeks | medium |
| Spike C: ELF emitter + a real SDK ELF | Fold via adb | X% of indirect jumps resolved statically, differential match with the macOS build | 2-4 weeks | medium |
| Integration (B) | Fold | first game frame; % of shaders passing `spirv-val` and the Adreno driver | 4-8 weeks | high |
| Android host | Fold | lifecycle, Fold unfolding (swapchain recreate), AAudio without drift, 30 min without throttling | 2-3 weeks (NMS skeleton) | medium |
| Variant A instead of B | Fold | as for integration | +3-6 months | high |

Recompiled code is ARM64, so a game cannot run on x86; on x86 only the renderer is tested
(Spike B). Loop: NDK cross-compilation, one run measured before a series.

### 5. Spike A step by step

Goal: decide whether B is viable on Adreno before any integration code exists. Part of the probe
already exists in the NMS project (metal2vulkan probe: native BC1-7, no `graphics_pipeline_library`).

1. Device: `adb shell getprop ro.product.model`, `adb shell getprop ro.build.version.sdk`,
   `adb shell getconf PAGE_SIZE`. Done when model, API level and page size (4 KB/16 KB) are known.
2. Full Vulkan report: a small NDK probe printing `vkGetPhysicalDeviceFeatures2`, `Properties2`,
   extensions and `vkGetPhysicalDeviceFormatProperties`. Done when the output is in the repo.
3. Read from the report into a table: `VK_EXT_external_memory_host` (+ `minImportedHostPointerAlignment`),
   `wideLines`, `geometryShader`, `tessellationShader`, `VK_EXT_provoking_vertex`,
   `shaderBufferInt64Atomics`, `dualSrcBlend`, descriptor indexing (partially bound),
   `VK_EXT_extended_dynamic_state3`, `maxPushConstantsSize`, `maxPerStageDescriptor*`, BC and the
   render target formats used by GCN.
4. Host memory import test: the probe allocates `mmap` memory (aligned to
   `minImportedHostPointerAlignment`), imports it as a `VkBuffer`, the GPU writes a pattern, the CPU
   reads it. Done when the pattern matches or there is an explicit driver error.
5. Write tracking test: `mprotect` on a region, `SIGSEGV` count for writes every 4 KB and every
   16 KB. Done when the cost of one invalidation (µs) and the number of false ones at 16 KB are known.
6. NDK Vulkan triangle on `ANativeWindow`. Done when there is a screenshot from the Fold.

Decision rule: memory import works and tracking at 16 KB is cheap -> B goes ahead.
Import does not work -> price the per-frame staging before the A/B decision.

Result (Fold7): 4 KB host page; host memory import unavailable, but fd export + `mmap` at a fixed
address works without a penalty; B goes ahead with guest RAM allocated by Vulkan. Triangle at
120 fps. Details and the feature table: `tools/spike_a/RESULTS.md`.

### 6. Spike C plan (after red team, 2026-12-15)

Goal: the first recompiled PS4 ELF running on the Fold, CPU only. Target binary: `hello_world.elf`
(homebrew shipped upstream; x86-64 PIE, static musl + libc++, NEEDED only `libkernel.so`).

Measured before planning:
- Apple-only assembly in the emitter/lifter: `@PAGE`/`@PAGEOFF` (10), Mach-O section names (5),
  `_` symbol prefix in templates (~30), `L` local labels (53), `.zerofill`, `section$start$`.
  No use of x18 or `TPIDR_EL0`.
- Runtime: 40 functions called from C are defined only in Objective-C (13 modules). Core/kernel use
  Mach APIs: `mach_absolute_time`, `os_unfair_lock`, `mach_vm_remap`, `mach_vm_read_overwrite`,
  `_NSGetExecutablePath`, GCD in `ps4_quit.c`. The build always compiles all 91 modules.
- **Host VA is 39 bits (512 GiB) on every target phone, not only the Fold7.** The Android common
  kernel defaults to `ARM64_VA_BITS_39` with 4 KB pages (`arch/arm64/Kconfig`), and
  `gki_defconfig` of `android16-6.12` sets it explicitly; the Fold7 reads
  `CONFIG_ARM64_VA_BITS=39`. The runtime reserves a 2 TB guest window (address space, not RAM)
  and places it above every guest address (HLE tells host pointers from guest addresses by
  range). On the Fold7 that `mmap` fails for 2048 and 1024 GiB; the largest window the runtime
  accepts lies between 128 and 200 GiB (`tools/spike_a/vaprobe.c`, RESULTS.md). `PS4_RECOMP_MEM`
  is enough for homebrew. Whether a real game fits depends on the guest addresses it gets, which
  is not measured yet.

Measured after the first lift of `hello_world.elf` on Windows (4,968 functions, 172,093
instructions, 44 imports, all bound, 0 unresolved, 23 assembly files in 0.4 s):
- The runtime exports every HLE library as a guest module (`guest_modules_synth.s` has ~3,500
  shims, for `sceKernelLoadStartModule`/`dlsym`), so selecting modules by the ELF's imports would
  change dynamic-loading semantics. The whole runtime has to build for Android.
- NDK `-fsyntax-only` over all 159 runtime C files: **121 compile unchanged, 38 fail.** First error
  per failing file, grouped:

| Cause | Files | Android replacement |
|---|---|---|
| Mach time/VM/lock, GCD, `pthread/qos.h`, `*_np` pthread calls | 12 | `clock_gettime`, `memfd` + `mmap`, futex/pthread, a signal thread, `setpriority` |
| BSD sockets (`sin_len`, `SO_NOSIGPIPE`, `IP_DONTFRAG`, kqueue `sys/event.h`, `net/if_dl.h`) | 7 | Linux socket options, epoll, netlink/`getifaddrs` |
| CommonCrypto, `uuid/uuid.h` | 3 | a portable crypto library (decision needed), `/proc/sys/kernel/random/uuid` |
| AudioToolbox, CoreFoundation (JPEG), VideoToolbox (H.264) | 6 | AAudio, a JPEG codec, NDK `AMediaCodec` |
| FreeType, libcurl (third-party) | 3 | build both for Android (download needed) |
| Other (`st_mtimespec`, `removefile.h`, `preadv` on old API levels) | 7 | POSIX equivalents |

Plus 25 Objective-C files behind a 40-function seam (screen, Metal renderer, dialogs, camera,
IME, pad keyboard), which belong to the Android host and the Vulkan renderer.

Order:
1. CLI target `android-arm64`: NDK clang, `--target=aarch64-linux-android30`. The CLI itself now
   builds and runs on Windows (`buildcancel_windows.go`).
2. DONE: assembly dialect (`pkg/asmdialect`), selected with `-target android-arm64` (ELF) or
   `macos-arm64` (Mach-O, default); the lifter owns it and the emitter reads it from the lifter.
   ELF spelling: no `_` prefix, `.L` local labels, `:lo12:`, section `recomp_guest` (the linker
   defines `__start_recomp_guest`/`__stop_recomp_guest`), resume tables in `.data.rel.ro`.
   Evidence on `hello_world.elf`: the Mach-O output is byte-identical to the output before the
   change (48 of 48 files); all 23 ELF assembly files assemble with NDK clang
   `--target=aarch64-linux-android30 -march=armv8.5-a` (no SVE: the Fold7 has none); assembling
   the same sources in both dialects gives code sections of equal size whose only differing words
   (6,594) are B/BL to global symbols that ELF leaves to the linker (`R_AARCH64_CALL26`/`JUMP26`
   at exactly those offsets); defined and undefined symbol sets are equal modulo the prefix
   (9,926 and 5,431). Lifter allocations are unchanged (BenchmarkLiftAll). The runtime still
   reads the Mach-O section bounds (`recomp_runtime.c:967`): that is part of step 3. The macOS
   build itself cannot be tested on this machine.
3. IN PROGRESS: Linux implementations of the Mach APIs. The host services sit behind
   `core/ps4_os.h`/`ps4_os.c` (macOS branches call the same Mach/libdispatch/QoS functions as
   before): ticks and timebase, absolute waits, monotonic condvar waits
   (`pthread_cond_clockwait`), small locks, thread id/name/QoS (nice values on Linux), executable
   path, tree removal, backtraces (`_Unwind_Backtrace` + `dladdr`), ucontext registers, a counted
   semaphore, and thread suspension (Linux: a real-time signal whose handler waits on a futex
   with every other signal blocked). The guest wake signal is `SIGRTMIN+4` on Linux because
   Android's runtime blocks `SIGUSR1`. Also ported: ELF guest code bounds
   (`__start_`/`__stop_recomp_guest`), direct memory aliasing (`memfd_create` + shared
   `MAP_FIXED` mappings, released with `FALLOC_FL_PUNCH_HOLE`), the guest epoll on a native epoll,
   socket differences (`sin_len`, `SO_LINGER`, `MSG_NOSIGNAL`, `IP_MTU_DISCOVER`), the quit pipe
   that replaces the dispatch signal source, netctl hardware address (`AF_PACKET`) and default
   gateway (netlink, any routing table, as Android keeps one per network), Linux `struct stat`
   fields. Android builds need `-D_GNU_SOURCE` and API level 30 or higher.
   Evidence: every runtime source that does not depend on a missing library passes NDK clang
   `-fsyntax-only` (and the changed files `-Wall` without warnings); `tests/os_test` runs the
   real `ps4_os.c` and `ps4_net_host.c` on the Fold7 (SM-F966B, Android API 37, from
   `adb shell`): 45 of 45 checks pass, including suspension (no progress while stopped, pc inside
   the spinning function, counted resumes, an exited thread fails fast), the wake signal, epoll
   semantics and EPIPE without SIGPIPE. A negative control (suspension made a no-op, as the
   upstream `#else` branch was) fails 7 checks. Not yet run on the device: direct memory
   aliasing, the quit pipe, netctl (Android 11+ hides the hardware address from apps). The
   macOS branches cannot be compiled on this machine. Still to port: the stall watchdog
   (macOS only, diagnostics), `ps4_gnm_membudget.c` (`mach_vm_region`). Then `MAP_FIXED_NOREPLACE` for the guest reservation.

   Libraries: `scripts/build-android-deps.sh` builds FreeType 2.15.0, mbedTLS 3.6.8, curl
   8.24.0 (on mbedTLS, HTTP and HTTPS only), FFmpeg 9.1 and the stb image headers as static
   arm64 libraries into `3rdparty/android-arm64` (Linux or WSL, Linux NDK r26b; the sources are
   checked against pinned SHA-256 sums). The non-Apple branches of the modules that used Apple
   frameworks: JPEG decode/encode on stb_image/stb_image_write, P2P crypto and the sysmodule
   NID hash on mbedTLS, libSceAudiodec AAC and the music player file decoder on FFmpeg,
   microphone input and music player output on AAudio, curl given the system CA directory
   (`/apex/com.android.conscrypt/cacerts`). Evidence: with the libraries, all 166 runtime
   sources pass NDK clang `-fsyntax-only`; `tests/media_port_test`
   passes 21 of 21 checks on the Fold7 (known answers from Pillow and Python `cryptography`,
   AAC levels and frequencies per channel), and a negative control (audiodec channels swapped)
   fails exactly the two level checks; the upstream `tests/avplayer_test` and
   `tests/avplayer_audio_test` pass on the Fold7 against FFmpeg 9.1.

   Video: the H.264/HEVC decode core (`ps4_h264_vt.c`) drives the platform decoder through the
   NDK `AMediaCodec` (link `-lmediandk`), synchronously in ByteBuffer mode with
   COLOR_FormatYUV420Flexible output read through the codec's MediaImage2 layout. Measured on
   the Fold7 first (c2.qti.avc / c2.qti.hevc): an AImageReader surface gets the vendor's UBWC
   format (0x7fa30c06), not readable by the CPU; `low-latency` does not shorten the 3 to 4 access
   unit pipeline delay; Main10 comes out as 8-bit. `tests/vdec_android_test` (streams, display
   order and reference pictures from x264/x265 and FFmpeg via `make_streams.py`) passes on the
   Fold7: H.264 with a mid-stream size change and HEVC are bit exact against FFmpeg, Main10
   within 1; one picture per access unit, display order and tags, decoding after finish and
   after reset, a damaged access unit; with `--negative` it fails. A bare executable must start
   the binder thread pool itself (an app process has it).

   Audio: game audio output (`ps4_audioout.c`) mixes into an AAudio stream (link `-laaudio`):
   float stereo 48 kHz, shared, low latency, buffer set to two bursts, mixed in the data callback
   exactly as in the CoreAudio render callback; a disconnect (route change) closes the stream and
   opens a new one on another thread, with output calls paced by wall time meanwhile. AAudio's
   own underrun count is in the device stats and the perf line. On the Fold7 the stream comes up
   low latency with a 96-frame burst and a 192-frame buffer. `tests/audioout_android_test`
   passes three runs in a row: 4 s of grains take the time the device clock predicts (within
   0.1 %), no late grain, no starved period, no AAudio underrun, and the dump of what the data
   callback handed to AAudio equals the signal bit for bit; compared one frame late, it fails.
   The headless `tests/audioout_test` fails its stalled-producer check (at least 5 starved
   periods during a 100 ms stall) in about a third of the runs on the Fold7, with or without the
   AAudio code (4 and 5 of 12 runs): the headless clock's catch-up there, not the output. Not yet exercised: the reopen after a disconnect
   (it needs a route change during a run, such as plugging in headphones).

   Open: `tests/font_test` loads a macOS system font and was not run.
4. Run on the Fold from `adb shell`, then from an installed APK (`untrusted_app` domain).
5. Gate: both lines exact, the `sceKernelUsleep` gap measured (~2.0 s), the process alive in its
   final loop; a two-thread litmus test for the TSO barriers; a negative control (a deliberately
   wrong `sceKernelUsleep` duration must change the measured gap). Lifter exec tests that need an
   ARM64 host run on the device.

### 7. Supported GPUs: Snapdragon 8 Gen 2 and newer (decision 2026-12-15)

Priority: the game runs on the Fold7 (Adreno 830) first. Other GPUs must not be broken by design
choices (the constraints below), but their performance is tuned later.

Minimum is Adreno 740 (8 Gen 2); 750 (8 Gen 3), 830 (8 Elite) and 840/850 follow. Only the
Fold7 (830) was measured on hardware. The rest comes from public reports in the Vulkan hardware
database (vulkan.gpuinfo.org, `api/v3/getprofile.php?id=N`), 21 reports, one per driver branch;
the tables and report ids are in `tools/spike_a/adreno_matrix.md`.

The same on every report: BC1-7 sampled, geometry and tessellation shaders, `dualSrcBlend`,
`logicOp`, `depthClamp`, `fillModeNonSolid`, D24S8 and D32S8 depth, buffer device address,
timeline semaphores, `VK_KHR_external_memory_fd`, `robustness2`, `custom_border_color`,
`vertex_input_dynamic_state`, `depth_clip_control`, `transform_feedback`,
`shader_stencil_export`, `dynamic_rendering`, `push_descriptor`; 256 B push constants,
32 KiB compute shared memory, 7 descriptor sets (31 on one 850 driver).

What differs, and what follows for the port:
- `VK_EXT_extended_dynamic_state3`: absent everywhere. The renderer must not need it.
- `VK_EXT_external_memory_host`: absent on all 740 and 750 reports, present on 830 only from
  driver 512.870. Guest memory shared with the GPU therefore uses the exported-fd mapping
  measured in Spike A as the only path. Whether that export is DEDICATED_ONLY on 740/750 as on
  the 830 is not in the database; it needs a device.
- `shaderFloat64`: depends on the vendor build, not on the GPU (OnePlus 1, Xiaomi 0 on the same
  chip). Treat it as absent; the gcn-recompiler Metal profile already sets `support_float64 =
  false`.
- `shaderSharedInt64Atomics`: absent on 740, 750 and 830; present only on 840/850. The SPIR-V
  backend asserts when a shader uses LDS 64-bit atomics without it (`emit_spirv.cpp:383`), so
  those shaders need a lowering to 32-bit operations or the game fails on the minimum GPU.
- `shaderInt64` and buffer int64 atomics: present on every report except one Adreno 740 on driver
  512.676 (Android 16). The gcn-recompiler profile assumes int64, so the port needs a minimum
  driver version (512.762 or newer on the reports seen), checked at startup with a clear error.
- `VK_EXT_graphics_pipeline_library`: present only on some driver builds. Pipeline compile
  stutter cannot rely on it; a pipeline cache and background compilation are the baseline.

### 8. Risks that stay open

- Guest address space vs 39-bit host VA (see section 6), weight unknown until a real game runs.

- GPU<->CPU synchronization (flip, EOP, labels): a missing signal means a hung game, not a black screen.
- Performance budget: CPU/GPU ms per frame, LPDDR vs GDDR5 bandwidth, throttling, AOT code bloat
  (i-cache, `.so` size). First measurement during integration, not at the end.
- Observability: guest PC -> ARM64 map and a trace mode from day one; Snapdragon Profiler.
- GCN detiling as a compute cost (BC is native on Adreno 740 and newer, so transcoding is not
  needed).
- Performance across the range: the Adreno 740 has far less GPU throughput than the 830; only the
  830 has been measured.
