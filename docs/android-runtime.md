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
| `core/recomp_runtime.c` | the default guest reservation is the largest the address space takes, from 2 TB down by halves (see below), mapped `MAP_NORESERVE`; the guest image can come from a file descriptor the host gives (`recomp_set_guest_image_fd`) |
| `core/ps4_log.c` | an app's stdout and stderr are `/dev/null`: the drain thread of the log pipe writes the output to logcat (tag `ps4recomp`, one entry per line) instead of the original file, and `PS4_SYNC_LOG` is not honoured |

The library builds without warnings.

#### Link check

With `-DPS4_RT_LINK_CHECK=ON`, `tests/runtime_android_link` links the whole library into a program
(`--whole-archive`, and `--no-gc-sections`: the NDK links with `--gc-sections`, which drops the
sections nothing reaches from `main` together with their undefined references, so without it the
link passes while symbols are missing). The program stands in for the two functions a title
brings, the guest `setjmp` and `longjmp` the emitter writes into the title's trampoline assembly.
The Android host layer (below) is linked in, and the link passes. The host layer's interface to
the runtime, which the Android host layer implements (`host/ps4_android_ui.c`,
`host/ps4_android_camera.c`, below):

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
| libSceSaveDataDialog | `ps4_savedata_dialog_ui_show`, `_progress`, `_dismiss` (`ps4_savedata_dialog_ui.m`) |

The link check covers what the runtime calls. Library functions a title imports and that only the
macOS host layer defined were not referenced by the runtime, so it did not see them missing: the
pad functions (`scePad*`, 21, and `sceKernelGetOpenPsId`), the keyboard ones (`sceKeyboard*`, 6)
and the save data dialog (`sceSaveDataDialog*`, 10). All three are now a portable core and a host
part (`ps4_pad.c`, `ps4_keyboard.c`, below, and `ps4_savedata_dialog.c`).

#### Settings, keyboard and pad: a portable core and a host part

The startup settings (`libSceSystemService`), the keyboard and the pad (`libScePad`) were Objective-C files
of which most was portable C. They are split like the GPU backend (`ps4_gpu.h`): a portable core
every platform builds, and a host part.

| Portable core | macOS host part | What the host part does |
|---|---|---|
| `ps4_settings.c`, `ps4_settings.h` | `ps4_settings_mac.m` | the user's system languages (`ps4_host_system_language`), the default settings directory (`ps4_host_settings_default_dir`), the startup window (`ps4_host_startup_settings`) and the live settings window |
| `ps4_keyboard.c`, `ps4_keyboard.h` | `ps4_keyboard_mac.m` | macOS key codes and modifier flags to USB HID codes, into `ps4_keyboard_hid_key`, `ps4_keyboard_set_locks`, `ps4_keyboard_sync_mods` |
| `ps4_pad.c`, `ps4_pad.h`, `ps4_pad_host.h` | `ps4_pad_mac.m` | the controllers (`ps4_pad_host_read`: GameController, the one used last, its touch pad fingers and motion), rumble (`ps4_pad_host_rumble`, CoreHaptics), the light bar (`ps4_pad_host_lightbar`, `GCDeviceLight`), the `PS4_PAD_CTL` captures and quit, and the keyboard to pad layout by macOS key code (`ps4_pad_handle_key`, `ps4_pad_handle_flags`) |

The macOS key code table is `ps4_mac_keycodes.c` (plain C), which both macOS host parts use. The
pad's keyboard layout is a table of USB HID codes in the core (`ps4_pad_key_hid`), so the Android
host feeds it from a hardware keyboard too. Moving the table out showed a bug of the old one: the
backslash key's comment ended in `\`, which made the next line, the semicolon key, part of the
comment, so the semicolon never reached the game on macOS. The core also merges the on-screen
controls of a touch screen host (`ps4_pad_screen_controls`) like the keyboard: they never take the
pad from a controller. The light bar, a no-op on macOS before, now sets the controller's light.

The core keeps the settings file, the environment overrides, the choice the game reads, the
keyboard state `sceKeyboardReadState` returns and the pad state `scePadReadState` returns. The
macOS parts are not compiled on this machine (Windows): the split is checked by reading only, a
build on macOS and its darwin host tests (`pad_control`, `pad_keyboard`, now built from
`ps4_pad.c`, `ps4_pad_mac.m` and `ps4_mac_keycodes.c`) are still owed.

#### The Android host layer

`pkg/runtime/android/host/ps4_android_host.c` (object library `ps4_android_host`) and the activity
`pkg/runtime/android/app` (`org.ps4recomp.host.GameActivity`, Java, no Gradle). A title is a shared
library, `libps4title.so` (`ps4_add_android_title` in the CMake file), that the activity loads;
`scripts/build-android-apk.py` packages it with the activity (javac, d8, aapt2, `zipalign -P 16`,
apksigner; by default signed with the Android debug key, a test build).

- Start: on the activity's first surface, `nativeStart` gives the window to the Vulkan backend
  (`ps4_vk_set_window`, and `ps4_vk_set_user_dir` with `<internal files dir>/gpu` for the video
  core's files), sets `PS4_APP_DIR` (`<external files dir>/game`) and `PS4RECOMP_DATA_DIR` (the
  internal files dir) and runs the title's `main()` on its own thread. stdout and stderr reach
  logcat through the runtime's log pipe (`core/ps4_log.c`): the runtime redirects them when the
  library loads, so the host must not redirect them again (a second redirection ends the first
  pipe, whose drain thread then points fd 1 and 2 back at `/dev/null`). What is written after the
  last drain, the crash handler's report above all, goes to `last_exit_log.txt` beside the game
  directory (`ps4_log_set_exit_file`), where `adb shell cat` reads it; before, it went to
  `/dev/null`. Lines `NAME=VALUE` of `env.txt` there become environment variables before the
  runtime starts, for the runtime's debug switches (`PS4_WATCH`, `PS4_TRACE_DMEM=1`, which logs
  every direct mapping with the guest code that asked for it, and `PS4_STALL_WATCHDOG=<ms>`, which
  lists every guest thread when no frame has been presented for that long: its last shim, the
  guest code that called it, the callers along the guest frame pointer chain, and the kernel
  thread's state from `/proc`; the macOS stall profiler needs Mach calls and stays macOS only). `ps4_host_run_main_loop` parks
  that thread: the activity's UI thread is the event loop.
- Settings: the system languages come from the activity's locale list; the startup window is an
  `AlertDialog` (language, PS4 Pro mode, vibration, remember), with the texts the macOS window
  uses (`ps4_settings_text`), shown on the first launch only (no Option key to bring it back).
  The thread that asked waits for the answer. The Metal options (renderer, MetalFX) are not shown.
- Keyboard: key events from alphabetic hardware keyboards only (gamepads send key events too),
  Android key codes to USB HID codes; Caps, Num and Scroll Lock from the event's meta state. The
  keys also drive the pad's keyboard layout (WASD, arrows, Space, as on macOS).
- Pads (`host/ps4_pad_android.c`, `app/.../Gamepads.java`): the key and joystick events of every
  game controller (an event or device with the gamepad or joystick source) become that
  controller's whole state, sent to native code on each change; the pad follows the controller
  used last (`ps4_pad_select`) and drops one that is removed. Android names face buttons by
  position (AOSP key layout files: a DualSense's Cross is `BUTTON_A`, Square `BUTTON_X`), so
  `BUTTON_A`/`B`/`X`/`Y` are Cross, Circle, Square, Triangle on any controller. The d-pad comes as
  keys or as hat axes, kept apart so that one does not release the other; the triggers from
  `AXIS_LTRIGGER`/`AXIS_BRAKE` (and `RTRIGGER`/`GAS`) and their keys; the right stick from
  `AXIS_Z`/`AXIS_RZ`, or `AXIS_RX`/`AXIS_RY` on a controller without Z. Start is Options, Select
  (and Back from a controller) Options too, a Nintendo pad's Select the touch pad click, as the
  macOS mapping does. Nothing stays held when the activity pauses or loses focus, and while a
  system dialog is open the controllers drive the dialog. Rumble plays on the followed
  controller's vibrators (`VibratorManager`, two motors as two vibrators, a level held as a
  repeating waveform), the light bar on its RGB light (`LightsManager`); both move with the
  controller. Not read: the DualSense and DualShock 4 touch pad (a separate Linux input device)
  and controller motion sensors (the virtual pad's motion is reported, as on macOS for a
  controller without them). The `PS4_PAD_CTL` captures are not available (the Vulkan renderer has
  none) and say so; its close and terminate quit as leaving the app does.
- On-screen controls (`app/.../TouchPad.java`, `GameMenu.java`): a PS4 pad drawn over the game,
  both sticks, the d-pad, the face buttons, L1 L2 R1 R2, L3 R3, Options and the touch pad click,
  taken from the author's Need for Speed: Most Wanted Android port (its overlay and menus). Each
  finger is tracked on its own; a finger between two neighbouring face buttons or d-pad arrows
  holds both, fingers slide from button to button, a stick belongs to the finger that took it, and
  a finger whose lift was lost is let go on the next event; pause and focus loss let go of all.
  The state goes to the pad core as one more input (`nativeScreenControls`, merged like the
  keyboard), which latches presses so a tap shorter than the game's polling is still read once.
  Using a controller hides the controls until the screen is touched (the menu can keep them always
  or never). A menu button opens the controls' menu (edit layout, show, opacity, vibrate on press,
  frame rate), drawn like the port's menus; a controller and Back drive it. The editor moves controls on a grid,
  sizes them (a slider or a pixel at a time) and hides them; positions are kept as distances from
  the nearest edge, so a layout fits the folded and the unfolded screen. The fonts (Saira, Pirata
  One, SIL Open Font License, the licences beside them) are packed from `app/assets`.
  The frame rate readout (on by default, under the touch pad) shows the game's frames a second:
  the flips it submitted (`g_ps4_videoout_flip_count`, read through `nativeFlipCount`) over the
  last half second, shown whether or not the controls are, green from 55, amber from 28, red below.
- Lifecycle: when the surface is destroyed (the activity is left), the game quits as a quit the
  user asked for (`ps4_host_quit_user`, which waits for a save being written). Progress since the
  last save is lost: pausing the game and keeping it across a new surface is not done.
- 16 KiB pages: the title library is linked with `max-page-size=16384` and stored uncompressed and
  aligned in the APK. Orientation is landscape.

`tests/android_host_test` is a test title (`-DPS4_ANDROID_HOST_TEST=ON`) and `run.py` its device
test: the settings window on the first launch and not on the second, the settings the runtime
reports, a 1280x720 frame on the screen (read back with screencap from the display that is on),
keyboard keys as HID codes, game controller buttons, d-pad, trigger and stick in `scePadReadState`
(and the keyboard's W as the left stick), a rumble and light bar the title sets on Triangle reaching
the followed controller, a 2520x1080 (21:9) frame the title presents on B, a Yes/No message
dialog the title opens on D (`sceMsgDialogOpen` with its parameters in guest memory; the test taps
No on the screen and the title reads result OK, button 2), and the quit when the activity is left. The frames are in direct memory the title allocates and maps
(`sceKernelAllocateDirectMemory`, `sceKernelMapDirectMemory`), as a game's display buffers: the
video core reads guest memory through its physical pages (`ps4_guest_backing`) and reads zeros
where a guest address has none, so a frame written at an unallocated guest address shows black.
Their rows are as far apart as the GPU lays out a linear surface (the width rounded up to 16
pixels), the pitch the video core reads display buffers with.

On a Galaxy Z Fold7 (Snapdragon 8 Elite, Android 17) all 17 checks pass folded (outer display,
2520x1080, 21:9): the 16:9 frame is pillarboxed and the 21:9 frame fills the whole display.
Without the presenter change for a new aspect ratio (`docs/shadps4-video-custom-patches.md`) the
21:9 frame was pillarboxed as 16:9 and two checks fail. The checker rejects frames with their
halves swapped, and the frame check failed on the black frame of the unallocated address.
With the message dialog, unfolded, all 20 checks that apply pass. With the pads, folded, all 42
checks pass. The controller events are injected (`adb shell input gamepad`, `input joystick`):
they go through the activity as a controller's do, but not through a kernel driver and key layout
file, and the injecting device has no vibrator and no light, so rumble and light are checked as
far as the controller they are sent to. A physical controller has not been tested yet. Before it, unfolded (inner
display, 2184x1968) all 16 checks that apply there passed: both frames are
letterboxed, the 21:9 one with taller bars.

A game is 21:9 only if it renders 21:9: its frame, projection and HUD. That is a change to each
game, not to the runtime; the host and the presenter show such a frame on the whole display.

- System dialogs (`host/ps4_android_ui.c`): the message, error, IME, IME dialog, invitation, store
  (NpCommerce), profile and game custom data dialogs, with the titles, texts, buttons and results
  of the macOS panels. Each is a panel of the activity (`GameActivity.showPanel`): a non-modal
  dialog over the game (touches outside it reach the game) with a text, a row of buttons and, as
  the dialog needs, a progress bar, the game's thumbnail, a text field (single or multi-line,
  password, length limit, the enter label on the soft keyboard) and a note line. One panel per
  dialog kind: a new one replaces a panel the game left open, and updates name the dialog's serial,
  so an update for an earlier dialog is dropped. Java calls back with the serial and the action of
  the pressed button; native code finishes the dialog and answers whether the panel closes (the
  IME panels close when the game closes the IME). The back gesture presses the Cancel or Close
  button where the macOS window's close button does. Text edits and caret moves of the IME panels
  reach `ps4_ime_text_edited`, `ps4_ime_caret_moved` and `ps4_ime_dialog_text_edited` in UTF-16
  units; the game's own `sceImeSetText` and `sceImeSetCaret` are not reported back. The store
  icon is a drawn 52 dp badge near the bottom edge of the game view that follows its size.
- Camera (`host/ps4_android_camera.c`): the NDK camera (`camera2ndk`) streams YUV_420_888 frames
  into an `AImageReader`, at the smallest size that covers 1280x800, and each frame is scaled to
  1280x800 YUY2, the frame the library hands out. Built-in cameras are listed before external
  ones. The CAMERA permission is asked for the first time a game opens the camera
  (`GameActivity.cameraPermission`, the game's thread waits for the answer); the APK declares it,
  and the camera hardware as optional. As on macOS the library uses no camera unless
  `PS4_CAMERA` names one.
- Native threads that call into Java are detached from the VM when they exit.

- Save data dialog (`libSceSaveDataDialog`): `ps4_savedata_dialog.c` is the portable core (the
  dialog's state, its texts in the languages of the macOS panels, the list of saves with their
  title, details, date and size, and the answers); `ps4_savedata_dialog_ui.m` (macOS) and
  `ps4_android_ui.c` (Android) only show it. On Android the list is a radio list in the panel,
  the confirm button on the right, Back the second button; a confirm with nothing selected does
  nothing. The progress bar dialog updates its bar and closes when the game closes it. Without a
  window (`PS4_RECOMP_HEADLESS`, or `PS4_SAVEDATA_DIALOG=auto`) the dialog answers as before: the
  first save, the affirmative button.

Of the dialogs the device test covers the message dialog and the save data dialog (key S: a save
list with a new item, then a progress bar); on the Fold7 all 65 checks of `run.py` pass. The others
and the camera have no device test yet.

#### Gran Turismo 7 imports

GT7 (CUSA24767, v1.63) imports 38 functions no runtime library had. They are implemented, and
the game builds with 0 unresolved imports (1223 host shims), and the runtime library defines all
865 host shims the game's import stubs call, so none falls back to the weak `unimplemented host
shim` (counted with `llvm-nm` on the build's `libps4_runtime.a` against the `shim_` names in the
emitted stubs). Where a
function needs something a host does not have, it reports what the console reports without it:

- `libSceConvertKeycode` (new): `sceConvertKeycodeGetCharacter`, the character a USB HID keycode
  types on keyboard types 1 to 39 with Shift, Caps Lock, Num Lock, AltGr and the Korean and Arabic
  IME rules. Tables, layouts and rules are AnyPS5's (GPL-2.0, recovered from the firmware module);
  the tables are generated from its source into `ps4_convert_keycode_tables.h`.
- `libSceUsbStorageDialog` (new, 7 functions): Open checks the common dialog base parameter, the
  user and the path as the firmware does. The dialog finishes with
  `COMMON_DIALOG_RESULT_USER_CANCELED`: what the console reports for a confirmed device is not
  known, so the game takes the path it takes when the player backs out.
- `libSceContentExport`: Start, FromData and Finish. FromData pulls the content from the game's
  callback and writes it to `<data>/Exported/<title>.<type>` (`<data>` is
  `PS4RECOMP_DATA_DIR`), mounted for the game at `/av_contents/content`; the console's capture
  gallery is not there.
- `libSceJson2`: `InitParameterRtti`, the parameter of a title built without RTTI, whose
  allocation functions then serve every allocation.
- `sceNpGetAccountLanguage2` (the profile language as a BCP 47 tag, `en-US`),
  `sceAudioOutDeviceIdOpen` (no device IDs are issued, so it refuses every one as an invalid port;
  the default output is `sceAudioOutOpen`'s), and 23 more in `libScePad`, `libSceUsbd`,
  `libSceNpWebApi`, `libSceNpManager`, `libSceNpSessionSignaling`, `libSceCoredump`, `libSceFont`
  and POSIX `pread`.

`sceVideoOutSubmitEopFlip` is a known shim without an implementation; GT7 does not import it (no
import stub of the game or of its modules calls it), so it stays unimplemented until a game that
does shows what it needs.

The host tests `convert_keycode`, `usb_storage_dialog`, `content_export` and `json2` (case
`rtti`) were built with the NDK and run on the Fold7.

#### Building a recompiled title for Android

    ps4-recomp build -target android-arm64 -ndk <ndk> -o <out> <game-dir | eboot.bin>

needs cmake, ninja, Python 3 and javac (JDK 11 or newer) on PATH and the Android SDK (as for
`scripts/build-android-apk.py`), and the source tree: the runtime is compiled from
`pkg/runtime/android` with the third-party libraries in `3rdparty/android-arm64`. The CLI emits the
game as for macOS (ELF assembly), writes `<out>/android/CMakeLists.txt`, a project of the game's
sources in `ps4_add_android_title` with the runtime's project as a subdirectory, builds it with the
NDK in `<out>/android/build` (the runtime is compiled once per output directory, then only what
changed) and packages `<out>/<name>.apk` with the guest memory image `guest_image.bin`. The package
is `org.ps4recomp.<TITLE_ID>` from `sce_sys/param.sfo`, else from the file name. `-compile=false`
writes the CMake project only. `-run`, `-standalone` and `-asan` are macOS only.

- Launcher icon: an adaptive icon on a black background, made from the game's
  `sce_sys/icon0.png`, or from the PNG `-icon <png>` names. The CLI crops the picture to its middle
  square and scales it (box filter) into the 72 dp the launcher shows of the 108 dp layer
  (`pkg/cli/android_icon.go`, 432 px for xxxhdpi), so the launcher's mask rounds its corners and
  cuts none of it away. Without either the APK has the system's default icon.

- Exports: the title library exports `JNI_OnLoad` only (`pkg/runtime/android/title.map`). The
  game's assembly addresses runtime data and guest functions with `adrp`/`add`, which a shared
  library allows only for symbols that bind within it.
- Guest image: an asset of the APK, stored uncompressed and 16 KiB aligned (`apksigner
  --alignment-preserved`; by default apksigner aligns every entry but the libraries to 4 bytes).
  The host opens it with `AAsset_openFileDescriptor64` and gives the runtime the APK's file
  descriptor and the image's offset (`recomp_set_guest_image_fd`), and the runtime maps it from
  the APK as it maps the file on macOS: nothing is copied.
- Guest reservation: the host mapping lies above every guest address, so a reservation of n bytes
  needs addresses up to 2n. Android arm64 has a 39-bit (512 GiB) user address space (measured on
  the Fold7: 4 KiB pages, stack at 0x7f..); a 256 GiB reservation is placed below guest address
  256 GiB, a 128 GiB one at 0x2000000000. `recomp_init_runtime` without a size now takes the
  largest reservation, from 2 TB down by halves, that lands above the guest addresses: 2 TB on
  macOS as before, 128 GiB on the Fold7 (flexible memory below 32 GiB and memory pools from
  64 GiB, as on macOS). `MAP_NORESERVE`: the reservation is address space, not memory.
  An Android title takes the high window's 160 GiB guest space first (below).
- High window (`pkg/emitter/highwindow.go`, `core/ps4_high_window.h`): PS4 games name addresses
  near the top of the PS4 user space, which a 39-bit host cannot reach: Gran Turismo 7's malloc
  maps `MAP_FIXED` at 0xe3ffffc000 and keeps three 32 GiB heap arenas from 0xe400000000 (before,
  that mapping failed with ENOMEM and the game stopped at its first allocation). For
  `-target android-arm64` the build moves the PS4 range [0xE000000000, 0xFC00000000] down by
  0xD800000000 (27 times 32 GiB), to [32 GiB, 144 GiB], in the only place such addresses come
  from: the 64-bit immediates of `MOV r64, imm64`. An immediate moves when it is a 16 KiB page
  boundary (or the byte before one, or the negation of either: an offset from a base) and the
  code is seen using it as an address: following the value through register copies and branches
  of its function, a memory operand, ADD, SUB, CMP or a call argument uses it, or a load of a
  global it was stored to does. A use as a mask (TEST or a bit test of it, AND, OR or XOR of it
  into other bits) keeps it, and so does finding no use: a moved mask would compute wrong results
  without a sign, while an address left in place faults at once, above 39 bits. The build writes
  every site and the reason to `high_window.txt` and counts page-aligned window values in data,
  which are not moved. Gran Turismo 7: 41 moved (the heap's fixed page and bases, 34 offsets from
  the heap base, libc's PS4 user maximum 0xfbffc00000), 4 kept (two packed values, a bit test of
  0xfc00000000, and 0xfc00000000 stored among pairs of 32-bit sizes). The shift keeps differences
  and alignments up to 32 GiB. The moved range overlaps PS4 addresses code uses as they are: Gran
  Turismo 7 maps its GPU memory at 0x1000000000 (64 GiB). With this shift the arenas begin at 48,
  80 and 112 GiB and grow up by at most the console's 5.5 GiB of direct memory, so they do not
  meet it; a shift of 0xD400000000 put the first arena at 64 GiB, and the GPU mapping replaced
  the heap's first pages (the free lists read zero and the game read its own code as pointers).
  The runtime reserves 160 GiB at 0x2800000000 (measured in the app process on the Fold7; 176 GiB
  does not fit), takes [32 GiB, 44 GiB) for the user pools and keeps the rest for fixed mappings.
  macOS builds are unchanged.

`tests/android_title_test/run.py` installs a title's APK, confirms the settings window and checks
the log. hello_world.elf, on the Fold7: the guest image is mapped from the APK
(`Loading guest memory image (1146880 bytes at offset 0x8d0000)`), the guest reservation is
128 GiB at 0x2000000000, the recompiled `_start` runs and prints `Hello world!` (run.py: all
checks pass). The generated `guest_modules.c` defines every host shim the game imports as a weak
fallback that reports `unimplemented host shim`; a static runtime library would supply its
definitions only for symbols still undefined, so `ps4_add_android_title` links the whole runtime
(`--whole-archive`), as macOS links the runtime's objects one by one. Before, `shim_write`,
`shim_memcpy` and the others resolved to the fallbacks and nothing was printed.
