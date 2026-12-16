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
//      the first press of D opens a Yes/No message dialog (sceMsgDialogOpen, its parameters in
//      guest memory as a game passes them), polls it as a game does and logs its result; the
//      first press of S opens a save data list (the "new saved data" item and a directory that
//      does not exist), logs its result, then shows a progress bar dialog for two seconds and
//      closes it as a game does when the copy is done;
//   4. opens the pad (scePadOpen) and logs every change of the state the game would read
//      (scePadReadState): buttons, sticks, triggers; the first press of Triangle sets the rumble
//      (scePadSetVibration) and the light bar (scePadSetLightBar) as a game does, and logs both;
//   5. parks in ps4_host_run_main_loop, as a title's main() does.

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "ps4_direct_mem.h"
#include "ps4_gpu.h"
#include "ps4_keyboard.h"
#include "ps4_common_dialog.h"
#include "ps4_msg_dialog.h"
#include "ps4_pad.h"
#include "ps4_savedata_dialog.h"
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

// A Yes/No message dialog, its parameters in direct memory as a game's are in guest memory;
// waits for it to finish as a game polls it, and logs the result.
static void *msg_dialog(void *arg) {
    (void)arg;
    static const char kMsg[] = "Host test: press No";
    const size_t size = 16 * 1024;
    off_t phys = 0;
    void *mapped = NULL;
    // As a game does: the common dialog system first, then the dialog's library.
    const int32_t common = sceCommonDialogInitialize();
    const int32_t init = common ? common : sceMsgDialogInitialize();
    const int32_t alloc =
        sceKernelAllocateDirectMemory(0, (off_t)sceKernelGetDirectMemorySize(), size, 16 * 1024, 3, &phys);
    const int32_t map = alloc ? alloc : sceKernelMapDirectMemory(g_ctx, &mapped, size, kProtCpuRw, 0, phys, 16 * 1024);
    if (init || alloc || map) {
        printf("[host-test] FAIL: msg dialog setup: initialize %#x, allocate %#x, map %#x\n", (unsigned)init,
               (unsigned)alloc, (unsigned)map);
        return NULL;
    }
    const uint64_t addr = (uint64_t)(uintptr_t)mapped;
    uint8_t *guest = g_ctx->mem_base + addr;
    OrbisMsgDialogUserMessageParam user;
    memset(&user, 0, sizeof(user));
    user.buttonType = MSG_DIALOG_BUTTON_TYPE_YESNO;
    user.msg = addr + sizeof(user);
    memcpy(guest, &user, sizeof(user));
    memcpy(guest + sizeof(user), kMsg, sizeof(kMsg));
    OrbisMsgDialogParam param;
    memset(&param, 0, sizeof(param));
    param.baseParam.size = sizeof(param.baseParam);
    param.size = sizeof(param);
    param.mode = MSG_DIALOG_MODE_USER_MSG;
    param.userMsgParam = addr;
    if (sceMsgDialogOpen(g_ctx->mem_base, &param) != 0) {
        printf("[host-test] FAIL: sceMsgDialogOpen\n");
        return NULL;
    }
    while (sceMsgDialogUpdateStatus() == MSG_DIALOG_STATUS_RUNNING) {
        const struct timespec ms = {0, 16000000};
        nanosleep(&ms, NULL);
    }
    OrbisMsgDialogResult r;
    memset(&r, 0, sizeof(r));
    const int32_t rc = sceMsgDialogGetResult(&r);
    printf("[host-test] msg dialog: rc %d result %d button %u\n", rc, r.result, r.buttonId);
    sceMsgDialogTerminate();
    return NULL;
}

// Calls a save data dialog shim as guest code does: arguments in registers, guest addresses.
static int32_t sdd_call(GuestContext *ctx, void (*shim)(GuestContext *), uint64_t a0, uint64_t a1) {
    ctx->rsp = 0x1000;
    ctx->rdi = a0;
    ctx->rsi = a1;
    shim(ctx);
    return (int32_t)ctx->rax;
}

static void sdd_wait(GuestContext *ctx) {
    while (sdd_call(ctx, shim_sceSaveDataDialogUpdateStatus, 0, 0) == ORBIS_COMMON_DIALOG_STATUS_RUNNING) {
        const struct timespec ms = {0, 16000000};
        nanosleep(&ms, NULL);
    }
}

// A save data list, then a progress bar, their parameters in direct memory as a game passes them
// (the guest layouts of libSceSaveDataDialog's items and new item, and the progress bar).
static void *savedata_dialog(void *arg) {
    (void)arg;
    const size_t size = 16 * 1024;
    off_t phys = 0;
    void *mapped = NULL;
    const int32_t common = sceCommonDialogInitialize(); // the message dialog may have done it
    const int32_t init = common && common != ORBIS_COMMON_DIALOG_ERROR_ALREADY_SYSTEM_INITIALIZED
                             ? common
                             : sceSaveDataDialogInitialize();
    const int32_t alloc =
        sceKernelAllocateDirectMemory(0, (off_t)sceKernelGetDirectMemorySize(), size, 16 * 1024, 3, &phys);
    const int32_t map = alloc ? alloc : sceKernelMapDirectMemory(g_ctx, &mapped, size, kProtCpuRw, 0, phys, 16 * 1024);
    if (init || alloc || map) {
        printf("[host-test] FAIL: save data dialog setup: initialize %#x, allocate %#x, map %#x\n", (unsigned)init,
               (unsigned)alloc, (unsigned)map);
        return NULL;
    }
    GuestContext ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.mem_base = g_ctx->mem_base;
    ctx.mem_size = g_ctx->mem_size;
    const uint64_t base = (uint64_t)(uintptr_t)mapped;
    uint8_t *g = g_ctx->mem_base + base;
    memset(g, 0, size);
    const uint64_t param = base, items = base + 0x200, new_item = base + 0x300, new_title = base + 0x380,
                   dirs = base + 0x400, bar = base + 0x500, bar_msg = base + 0x580, result = base + 0x600,
                   result_dir = base + 0x700;

    // The list: SAVE, a "new saved data" item, and HOSTTEST0, which does not exist.
    memcpy(g + (new_title - base), "Host test save", 15);
    *(uint64_t *)(g + (new_item - base)) = new_title;
    memcpy(g + (dirs - base), "HOSTTEST0", 10);
    uint8_t *it = g + (items - base);
    *(int32_t *)(it + 0) = 1;       // userId
    *(uint64_t *)(it + 16) = dirs;  // dirName
    *(uint32_t *)(it + 24) = 1;     // dirNameNum
    *(uint64_t *)(it + 32) = new_item;
    OrbisSaveDataDialogParam *p = (OrbisSaveDataDialogParam *)(g + (param - base));
    p->baseParam.size = sizeof(p->baseParam);
    p->size = sizeof(*p);
    p->mode = ORBIS_SAVE_DATA_DIALOG_MODE_LIST;
    p->dispType = ORBIS_SAVE_DATA_DIALOG_TYPE_SAVE;
    p->items = (void *)(uintptr_t)items;
    int32_t rc = sdd_call(&ctx, shim_sceSaveDataDialogOpen, param, 0);
    if (rc != 0) {
        printf("[host-test] FAIL: save data list open %#x\n", (unsigned)rc);
        return NULL;
    }
    sdd_wait(&ctx);
    OrbisSaveDataDialogResult *r = (OrbisSaveDataDialogResult *)(g + (result - base));
    memset(r, 0, sizeof(*r));
    memset(g + (result_dir - base), 0x55, 32);
    r->dirName = (void *)(uintptr_t)result_dir;
    rc = sdd_call(&ctx, shim_sceSaveDataDialogGetResult, result, 0);
    printf("[host-test] save data list: rc %d mode %d result %d dir '%.31s'\n", rc, r->mode, r->result,
           (const char *)(g + (result_dir - base)));

    // The progress bar: up until the game closes it.
    memset(p, 0, sizeof(*p));
    p->baseParam.size = sizeof(p->baseParam);
    p->size = sizeof(*p);
    p->mode = ORBIS_SAVE_DATA_DIALOG_MODE_PROGRESS_BAR;
    p->dispType = ORBIS_SAVE_DATA_DIALOG_TYPE_SAVE;
    memcpy(g + (bar_msg - base), "Host test: copying", 19);
    *(uint64_t *)(g + (bar - base) + 8) = bar_msg;
    p->progressBarParam = (void *)(uintptr_t)bar;
    rc = sdd_call(&ctx, shim_sceSaveDataDialogOpen, param, 0);
    const int32_t set = sdd_call(&ctx, shim_sceSaveDataDialogProgressBarSetValue, 0, 40);
    printf("[host-test] save data progress: open %d set %d status %d\n", rc, set,
           sdd_call(&ctx, shim_sceSaveDataDialogUpdateStatus, 0, 0));
    const struct timespec two = {2, 0};
    nanosleep(&two, NULL);
    const int32_t closed = sdd_call(&ctx, shim_sceSaveDataDialogClose, 0, 0);
    printf("[host-test] save data progress closed: %d status %d\n", closed,
           sdd_call(&ctx, shim_sceSaveDataDialogGetStatus, 0, 0));
    sdd_call(&ctx, shim_sceSaveDataDialogTerminate, 0, 0);
    return NULL;
}

static void *keyboard_watch(void *arg) {
    (void)arg;
    bool wide = false, dialog = false, save_dialog = false;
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
            for (int i = 0; i < d.nkeys; i++) {
                if (d.keycodes[i] == 0x05 && !wide) { // B
                    wide = true;
                    present_frame(2520, 1080);
                }
                if (d.keycodes[i] == 0x07 && !dialog) { // D
                    dialog = true;
                    pthread_t t;
                    pthread_create(&t, NULL, msg_dialog, NULL);
                }
                if (d.keycodes[i] == 0x16 && !save_dialog) { // S
                    save_dialog = true;
                    pthread_t t;
                    pthread_create(&t, NULL, savedata_dialog, NULL);
                }
            }
        }
        const struct timespec ms = {0, 1000000};
        nanosleep(&ms, NULL);
    }
}

static void *pad_watch(void *arg) {
    (void)arg;
    if (scePadInit() != 0) {
        printf("[host-test] pad: init failed\n");
        return NULL;
    }
    const int32_t handle = scePadOpen(1, 0, 0, NULL);
    if (handle < 0) {
        printf("[host-test] pad: open failed %d\n", handle);
        return NULL;
    }
    bool rumbled = false;
    OrbisPadData last;
    memset(&last, 0, sizeof(last));
    for (;;) {
        OrbisPadData d;
        if (scePadReadState(handle, &d) != 0) {
            printf("[host-test] pad: read failed\n");
            return NULL;
        }
        if (d.buttons != last.buttons || d.leftStick.x != last.leftStick.x || d.leftStick.y != last.leftStick.y ||
            d.rightStick.x != last.rightStick.x || d.rightStick.y != last.rightStick.y ||
            d.analogButtons.l2 != last.analogButtons.l2 || d.analogButtons.r2 != last.analogButtons.r2) {
            printf("[host-test] pad: buttons %05x left %d %d right %d %d l2 %d r2 %d\n", d.buttons, d.leftStick.x,
                   d.leftStick.y, d.rightStick.x, d.rightStick.y, d.analogButtons.l2, d.analogButtons.r2);
            last = d;
            if ((d.buttons & ORBIS_PAD_BUTTON_TRIANGLE) && !rumbled) {
                rumbled = true;
                const OrbisPadVibrationParam v = {200, 100};
                const OrbisPadColor c = {255, 64, 0, 0};
                const int rv = scePadSetVibration(handle, &v);
                const int rl = scePadSetLightBar(handle, &c);
                printf("[host-test] pad: vibration rc %d light bar rc %d\n", rv, rl);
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
    pthread_create(&t, NULL, pad_watch, NULL);
    ps4_host_run_main_loop();
    return 0;
}
