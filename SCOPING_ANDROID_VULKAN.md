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

### 6. Risks that stay open

- GPU<->CPU synchronization (flip, EOP, labels): a missing signal means a hung game, not a black screen.
- Performance budget: CPU/GPU ms per frame, LPDDR vs GDDR5 bandwidth, throttling, AOT code bloat
  (i-cache, `.so` size). First measurement during integration, not at the end.
- Observability: guest PC -> ARM64 map and a trace mode from day one; Snapdragon Profiler.
- GCN detiling as a compute cost (BC is native on Adreno 830, so transcoding is not needed).
