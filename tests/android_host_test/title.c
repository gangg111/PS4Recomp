// SPDX-License-Identifier: GPL-2.0-or-later
//
// A test title for the Android host layer (pkg/runtime/android): it is built like a title
// (libps4title.so with the runtime, the Vulkan GPU backend and the host layer) and packaged by
// scripts/build-android-apk.py; tests/android_host_test/run.py drives it on the device.
//
// What it does, logging each step to logcat:
//   1. resolves the startup settings (ps4_host_settings_init: on the first launch the host's
//      startup window asks for them) and logs them;
//   2. initialises the runtime with 1 GiB of guest memory and presents a 1280x720 linear
//      A8R8G8B8 frame (left half red, right half blue) through ps4_gpu.h, from direct memory
//      mapped as a game maps its display buffers (the video core reads guest memory through its
//      physical pages, ps4_guest_backing);
//   3. opens the keyboard (sceKeyboardOpen) and logs every change of its state the game would read
//      (sceKeyboardReadState): keys as USB HID codes, modifiers, locks; the first press of B
//      presents a 2520x1080 (21:9) frame, the same halves, as a game rendering 21:9 would;
//   4. parks in ps4_host_run_main_loop, as a title's main() does.

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "ps4_direct_mem.h"
#include "ps4_gpu.h"
#include "ps4_keyboard.h"
#include "recomp_context.h"
#include "recomp_runtime.h"

// What the emitter writes into each title's trampoline assembly; this title has no guest code.
void recomp_enter_guest(GuestContext *ctx, uint64_t target_fn) {
    (void)ctx;
    (void)target_fn;
    __builtin_trap();
}

void recomp_guest_setjmp(void) { __builtin_trap(); }
void recomp_guest_do_longjmp(GuestContext *ctx, const GuestJmpRecord *rec, int val) {
    (void)ctx;
    (void)rec;
    (void)val;
    __builtin_trap();
}

enum { kLinear = 1 };
static const uint32_t kA8R8G8B8Srgb = 0x80000000u;
// CPU read and write, GPU read and write (ORBIS_KERNEL_PROT_*).
enum { kProtCpuRw = 0x3, kProtGpuRw = 0x30 };

static GuestContext *g_ctx;

// A width x height linear frame, left half red and right half blue, in direct memory mapped as a
// game maps its display buffers, presented. Its rows are as far apart as the GPU lays out a
// linear (display linear aligned) surface: the width rounded up to 16 pixels (64 bytes), which is
// the pitch the video core reads the buffer with. Returns 0 on success.
static int present_frame(int width, int height) {
    const int pitch = (width + 15) & ~15;
    const size_t size = (size_t)pitch * height * 4;
    off_t phys = 0;
    void *mapped = NULL;
    if (sceKernelAllocateDirectMemory(0, (off_t)sceKernelGetDirectMemorySize(), size, 64 * 1024, 3, &phys) != 0 ||
        sceKernelMapDirectMemory(g_ctx, &mapped, size, kProtCpuRw | kProtGpuRw, 0, phys, 64 * 1024) != 0) {
        printf("[host-test] FAIL: direct memory for the %dx%d frame\n", width, height);
        return -1;
    }
    const uint64_t addr = (uint64_t)(uintptr_t)mapped;
    uint32_t *frame = (uint32_t *)(g_ctx->mem_base + addr);
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < pitch; x++) frame[y * pitch + x] = x < width / 2 ? 0xFFFF0000u : 0xFF0000FFu;
    }
    if (ps4_gpu_present_now(g_ctx, addr, width, height, pitch, kLinear, kA8R8G8B8Srgb) != 0) {
        printf("[host-test] FAIL: present %dx%d\n", width, height);
        return -1;
    }
    printf("[host-test] presented %dx%d\n", width, height);
    return 0;
}

static void *keyboard_watch(void *arg) {
    (void)arg;
    bool wide = false;
    if (sceKeyboardInit() != 0 || sceKeyboardOpen(0, 0, 0, NULL) < 0) {
        printf("[host-test] keyboard: open failed\n");
        return NULL;
    }
    const int handle = sceKeyboardGetHandle(0, 0, 0);
    OrbisKeyboardData last;
    memset(&last, 0, sizeof(last));
    for (;;) {
        OrbisKeyboardData d;
        sceKeyboardReadState(handle, &d);
        if (d.nkeys != last.nkeys || d.mods != last.mods || d.locks != last.locks ||
            memcmp(d.keycodes, last.keycodes, sizeof(d.keycodes)) != 0) {
            char keys[200] = "";
            for (int i = 0; i < d.nkeys; i++) {
                char k[8];
                snprintf(k, sizeof(k), " %02x", d.keycodes[i]);
                strncat(keys, k, sizeof(keys) - strlen(keys) - 1);
            }
            printf("[host-test] keyboard: keys%s mods %02x locks %x\n", d.nkeys ? keys : " none", d.mods, d.locks);
            last = d;
            for (int i = 0; i < d.nkeys && !wide; i++) {
                if (d.keycodes[i] == 0x05) { // B
                    wide = true;
                    present_frame(2520, 1080);
                }
            }
        }
        const struct timespec ms = {0, 1000000};
        nanosleep(&ms, NULL);
    }
}

int main(int argc, char **argv) {
    (void)argc;
    // As the generated main() does.
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    ps4_host_settings_init();
    printf("[host-test] settings: language %d, pro %d, vibration %d\n", ps4_host_choose_language(),
           ps4_host_setting_pro_mode(), ps4_host_setting_vibration());

    GuestContext *ctx = recomp_init_runtime(1ull << 30, NULL, 0, argv[0]);
    g_ctx = ctx;
    if (!ctx) {
        printf("[host-test] FAIL: runtime init\n");
        return 1;
    }
    if (ps4_gpu_screen_init(1280, 720, "host test") != 0) {
        printf("[host-test] FAIL: screen init\n");
        return 1;
    }
    if (present_frame(1280, 720) != 0) return 1;

    pthread_t t;
    pthread_create(&t, NULL, keyboard_watch, NULL);
    ps4_host_run_main_loop();
    return 0;
}
