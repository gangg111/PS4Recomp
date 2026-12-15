### The runtime on Android

Status 2026-12-15. `pkg/runtime/android/CMakeLists.txt` builds the runtime (`pkg/runtime/core`,
`kernel`, `modules`: all 161 C and 6 C++ sources) for Android arm64-v8a with NDK r29, as the static
library `ps4_runtime`, with the Vulkan GPU backend (`pkg/runtime/vulkan`,
`docs/vulkan-renderer-port.md`) in place of the Metal renderer. Third-party libraries come from
`3rdparty/android-arm64` (FFmpeg, FreeType, curl, mbedTLS), `3rdparty/libatrac9` (built from its C
sources, as the CLI does) and `3rdparty/minimp3`. The 27 Objective-C sources are macOS only and
are not built: the Metal renderer (16, replaced by the Vulkan backend) and the macOS host layer
(11: pads, keyboard, camera, settings, system dialogs, IME).

    cmake -G Ninja -S pkg/runtime/android -B <build> -DPS4_RT_LINK_CHECK=ON \
      -DCMAKE_TOOLCHAIN_FILE=<ndk>/build/cmake/android.toolchain.cmake \
      -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-30 -DCMAKE_BUILD_TYPE=Release
    cmake --build <build> --target ps4_runtime

Compiler flags as the CLI's (`-ffp-contract=off`), and `-march=armv8.5-a+aes+sha2`: the oldest
supported SoC is Snapdragon 8 Gen 2 (ARMv9.0-A), as `-mcpu=apple-m1` is the floor on macOS.
`recomp_pclmulqdq` needs PMULL from the AES extension.

#### What building for Android changed in the runtime

A syntax check passes on every source; compiling them found what it does not:

| Source | Change |
|---|---|
| `modules/libSceFiber/ps4_fiber.c` | the fiber switch and trampoline labels in the object format of the target (`.private_extern _name` on Mach-O; `.globl`, `.hidden`, `.type` on ELF) |
| `kernel/vfs/ps4_vfs.c` | `realpath` output buffers of `PATH_MAX` bytes: 1024 is `PATH_MAX` on macOS, Linux writes up to 4096 |
| `modules/libSceJpegEnc/ps4_jpegenc.c` | stb_image_write not `static`: it is the program's one implementation, and the Vulkan presenter writes screenshots with `stbi_write_png_to_func` |
| `kernel/threading/ps4_threading.c` | the guest's destructor iteration count renamed `ORBIS_PTHREAD_DESTRUCTOR_ITERATIONS`: bionic's `limits.h` defines `PTHREAD_DESTRUCTOR_ITERATIONS` |
| `modules/libkernel/ps4_kernel_sys.c` | a `uint64_t` printed through `%llx` cast to `unsigned long long` (it is `unsigned long` on Linux) |

The library builds without warnings.

#### Link check

With `-DPS4_RT_LINK_CHECK=ON`, `tests/runtime_android_link` links the whole library into a program
(`--whole-archive`, and `--no-gc-sections`: the NDK links with `--gc-sections`, which drops the
sections nothing reaches from `main` together with their undefined references, so without it the
link passes while symbols are missing). The program stands in for the two functions a title
brings, the guest `setjmp` and `longjmp` the emitter writes into the title's trampoline assembly.
The link fails on 28 symbols, the macOS host layer's interface to the runtime:

| Runtime caller | Symbols (macOS source) |
|---|---|
| libSceMsgDialog | `ps4_msg_dialog_ui_show`, `_dismiss`, `_progress` (`ps4_msg_dialog_ui.m`) |
| libSceErrorDialog | `ps4_error_dialog_ui_show`, `_dismiss` (`ps4_error_dialog_ui.m`) |
| libSceGameCustomDataDialog | `ps4_gcdd_ui_show`, `_dismiss` (`ps4_game_custom_data_dialog_ui.m`) |
| libSceImeDialog | `ps4_ime_dialog_ui_show`, `_dismiss`, `_set_text` (`ps4_ime_dialog_ui.m`) |
| libSceIme | `ps4_ime_ui_show`, `_dismiss`, `_set_text`, `_set_caret` (`ps4_ime_ui.m`) |
| libSceInvitationDialog | `ps4_invitation_dialog_ui_show`, `_dismiss` (`ps4_invitation_dialog_ui.m`) |
| libSceNpCommerce | `ps4_np_commerce_ui_show`, `_dismiss`, `_icon` (`ps4_np_commerce_ui.m`) |
| libSceNpProfileDialog | `ps4_np_profile_dialog_ui_show`, `_dismiss` (`ps4_np_profile_dialog_ui.m`) |
| libSceCamera | `ps4_camera_capture_open`, `_close`, `_acquire`, `_device_count` (`ps4_camera_capture.m`) |
| libSceSystemService, libkernel | `ps4_host_choose_language`, `ps4_host_setting_pro_mode` (`ps4_settings.m`) |
| runtime core (exit) | `ps4_keyboard_destroy` (`ps4_keyboard.m`) |

The link check covers what the runtime calls. Library functions a title imports and that only the
macOS host layer defines are not referenced by the runtime, and a title links them: `scePad*` (21
functions) and `sceKernelGetOpenPsId` (`ps4_pad.m`), `sceKeyboard*` (6, `ps4_keyboard.m`),
`sceSaveDataDialog*` (10, `ps4_savedata_dialog.m`).

Not done: the Android host layer for all of the above; the emitter writes its trampoline assembly
for Mach-O (`%S%` symbol prefix, `pkg/emitter/asm_trampoline.go`) and the CLI builds for macOS,
so no title is built for Android yet; the runtime has not run on the device.
