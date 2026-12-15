### Spike A: results on Galaxy Z Fold7 (2026-12-15)

Probe: `vkprobe.c` (NDK 26.1, `aarch64-linux-android31`, ELF with `max-page-size=16384`), run via
`adb shell /data/local/tmp/ps4_vkprobe`. Raw data: `probe_fold7.txt`, `device.txt`.
To reproduce: build with the command in the last section, `adb push`, `chmod 755`, run.

### Device

SM-F966B, SoC SM8750, Adreno 830, Android 17 (SDK 37), kernel `6.6.127-android15-...-4k`, host
page **4 KB**. Vulkan: instance 1.4.0, device 1.3.284, driver 0x80320040, 171 extensions.

### Guest memory (decides variant B)

| Test | Result |
|---|---|
| `VK_EXT_external_memory_host` | **missing** |
| Does the dead-nation (shadPS4) renderer use `external_memory_host`? | **no** (`gh search code`: 0 hits) |
| Vulkan memory -> opaque fd export -> `mmap` at fixed address `0x6000000000` (`MAP_FIXED_NOREPLACE`) | **works** (`fixed=1`) |
| Export requirement | `DEDICATED_ONLY` (features 0x7): dedicated allocation per buffer |
| Coherency: CPU write -> GPU copy -> CPU read (16 MB) | **0 mismatches** |
| CPU bandwidth on the fd mapping vs anonymous memory | 35.3 / 60.9 GB/s vs 34.9 / 55.0 GB/s (read / write), no penalty (first run 23.9 / 34.6 vs 26.6 / 43.3, noise) |
| `mprotect`+SIGSEGV write tracking on the fd mapping | works, **2.4 µs per fault**, 1 guest page per fault |
| Write tracking on anonymous memory | 3.1-5.9 µs per fault (spread between runs) |

Conclusion: guest RAM can be memory allocated by Vulkan and mapped by the CPU at guest addresses,
with no staging copy and no CPU penalty. The missing `external_memory_host` does not block B.
Constraint: dedicated allocations, so guest RAM is one or a few large buffers.

### Features relevant to shadPS4 and GCN

| Feature | Adreno 830 | Note |
|---|---|---|
| BC1-BC7 | sampled: yes | color/storage: no (normal for BC) |
| geometryShader, tessellationShader | yes | cost to be measured |
| wideLines, dualSrcBlend, logicOp, depthClamp, fillModeNonSolid, multiViewport | yes | |
| shaderFloat64 | **no** | gcn-recompiler has `LowerFp64ToFp32` (recompiler.cpp:105); the wie-project profile already has fp64 = false (Metal) |
| shaderInt64, shaderBufferInt64Atomics | yes | |
| shaderSharedInt64Atomics | **no** | to check whether shadPS4 requires it |
| `VK_EXT_extended_dynamic_state3` | **no** | optional in shadPS4 (`unlink`, vk_instance.cpp:682) |
| `VK_EXT_graphics_pipeline_library` | **no** | no compile-stutter mitigation: a pipeline cache is needed (as in NMS) |
| provoking_vertex, vertex_input_dynamic_state, robustness2, custom_border_color, depth_clip_control, dynamic_rendering, push_descriptor, transform_feedback, shader_stencil_export, maintenance4/5 | yes | |
| descriptor indexing, partially bound, BDA, timeline semaphore, scalar block layout | yes | |
| maxPushConstantsSize | 256 | |
| maxBoundDescriptorSets | 7 | |
| D24_UNORM_S8_UINT, D32_SFLOAT_S8_UINT | yes (depth) | |
| Queues | 0: graphics+compute (3), 1: compute, 2: sparse | async compute possible |

### Spike A answer

Variant B is viable on Adreno 830. None of the missing features is a hard requirement of the
renderer or the shader translator. The memory model changes compared with desktop shadPS4: guest
RAM has to be allocated through Vulkan (fd export, dedicated allocations) and mapped at guest
addresses. This is a decision for Spike C and integration: how the wie-project guest memory
allocator builds the address space.

Open: `shaderSharedInt64Atomics` in shadPS4, geometry/tessellation cost on Adreno.

### Step 6: triangle on `ANativeWindow`

Directory `triangle/`: a NativeActivity in C (`android_native_app_glue`, no Java and no Gradle),
GLSL shaders compiled with `glslc` from NDK 28.2, APK assembled by `build.sh` (aapt2,
`zipalign -P 16`, apksigner with the debug key). Evidence: `triangle/logcat_fold7.txt`,
`triangle/triangle_fold7.png`.

| Measurement | Result |
|---|---|
| `VK_KHR_android_surface` surface | support=1, 1080x2520 (cover screen, Fold folded) |
| Swapchain format | 37 = `R8G8B8A8_UNORM`, 5 formats available |
| `currentTransform` / supportedTransforms | 0x1 (IDENTITY) / 0x1ff |
| minImageCount / swapchain images | 4 / 5 |
| Pipeline creation (2 shaders) | 7.07 ms (6.44 ms in an earlier run) |
| FIFO | **120 fps** steady (120.0 and 120.7 in 2 s windows), 300 frames in 2.50 s |
| Image | triangle with interpolated colors, matching the shaders |

Notes for the host: with the screen locked, the system stops the activity before it gets a window;
the test activity sets `showWhenLocked`/`turnScreenOn` (it does not unlock the device). Rotation
and unfolding the Fold (second screen, resize, pre-transform) were not tested here: that is host
work, not Spike A. NMS already has a skeleton for it.

**Spike A closed: steps 1-6 done, no hardware blockers for variant B.**

### Building the probe

```bash
NDK="$LOCALAPPDATA/Android/Sdk/ndk/26.1.10909125"
"$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe" --target=aarch64-linux-android31 -O2 \
  -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers \
  -Wl,-z,max-page-size=16384 -o vkprobe vkprobe.c -lvulkan
MSYS_NO_PATHCONV=1 adb push vkprobe /data/local/tmp/ps4_vkprobe
MSYS_NO_PATHCONV=1 adb shell 'chmod 755 /data/local/tmp/ps4_vkprobe && /data/local/tmp/ps4_vkprobe'
```

### Guest address space vs host VA (Spike C input)

Kernel config (`zcat /proc/config.gz`): `CONFIG_ARM64_VA_BITS=39`, `CONFIG_PGTABLE_LEVELS=3`, so user
VA is 2^39 = 512 GiB. `vaprobe.c` repeats the reservation of `recomp_init_runtime`
(`recomp_runtime.c:404-426`: `mmap(size)` with the address hint `size`, accepted only if the
mapping starts at or above `size`, same flags):

| Window | mmap | Address | Accepted by the runtime rule |
|---|---|---|---|
| 2048 GiB (upstream default) | **FAIL** | - | no |
| 1024 GiB | **FAIL** | - | no |
| 256 GiB | ok | 0x16db19a000 (below the hint) | no |
| 200 GiB | ok | 0x24db19a000 (below the hint) | no |
| 128 GiB | ok | 0x2000000000 | yes |
| 64 GiB | ok | 0x1000000000 | yes |

The upstream default cannot run on this phone; under the current host/guest pointer rule the
largest usable window lies between 128 and 200 GiB.
