// SPDX-License-Identifier: GPL-2.0-or-later
// libSceKeyboard: the keyboard state the game reads, kept in USB HID usage codes. The host
// layer feeds it (ps4_keyboard_mac.m on macOS, the Android host on Android).
#include "ps4_keyboard.h"
#include "ps4_hle_stub.h"
#include <pthread.h>
#include <sys/time.h>
#include <string.h>
#include <stdio.h>

static int g_keyboard_inited = 0;
static int g_keyboard_opened = 0;
static pthread_mutex_t g_keyboard_mutex = PTHREAD_MUTEX_INITIALIZER;

static uint16_t g_active_keys[32];
static int g_num_active_keys = 0;
static uint32_t g_locks = 0;
static uint32_t g_mods = 0;

// HID usages 0xE0..0xE7 are left Ctrl, Shift, Alt, Meta, then the right ones: the order of the
// ORBIS_KEYBOARD_MOD_* bits.
void ps4_keyboard_hid_key(uint16_t hid, int is_down) {
    if (hid == 0) return;
    pthread_mutex_lock(&g_keyboard_mutex);
    if (hid >= 0xE0 && hid <= 0xE7) {
        const uint32_t bit = 1u << (hid - 0xE0);
        if (is_down) g_mods |= bit;
        else g_mods &= ~bit;
    }
    if (is_down) {
        int found = 0;
        for (int i = 0; i < g_num_active_keys; i++) {
            if (g_active_keys[i] == hid) {
                found = 1;
                break;
            }
        }
        if (!found && g_num_active_keys < 32) {
            g_active_keys[g_num_active_keys++] = hid;
        }
    } else {
        for (int i = 0; i < g_num_active_keys; i++) {
            if (g_active_keys[i] == hid) {
                for (int j = i; j < g_num_active_keys - 1; j++) {
                    g_active_keys[j] = g_active_keys[j + 1];
                }
                g_num_active_keys--;
                g_active_keys[g_num_active_keys] = 0;
                break;
            }
        }
    }
    pthread_mutex_unlock(&g_keyboard_mutex);
}

void ps4_keyboard_set_locks(uint32_t locks) {
    pthread_mutex_lock(&g_keyboard_mutex);
    g_locks = locks;
    pthread_mutex_unlock(&g_keyboard_mutex);
}

void ps4_keyboard_sync_mods(uint32_t held) {
    static const uint32_t groups[4][2] = {
        {ORBIS_KEYBOARD_MOD_LEFT_CTRL, ORBIS_KEYBOARD_MOD_RIGHT_CTRL},
        {ORBIS_KEYBOARD_MOD_LEFT_SHIFT, ORBIS_KEYBOARD_MOD_RIGHT_SHIFT},
        {ORBIS_KEYBOARD_MOD_LEFT_ALT, ORBIS_KEYBOARD_MOD_RIGHT_ALT},
        {ORBIS_KEYBOARD_MOD_LEFT_META, ORBIS_KEYBOARD_MOD_RIGHT_META},
    };
    pthread_mutex_lock(&g_keyboard_mutex);
    for (int i = 0; i < 4; i++) {
        const uint32_t both = groups[i][0] | groups[i][1];
        if (!(held & groups[i][0])) g_mods &= ~both;
        else if (!(g_mods & both)) g_mods |= groups[i][0];
    }
    pthread_mutex_unlock(&g_keyboard_mutex);
}

int32_t sceKeyboardInit(void) {
    pthread_mutex_lock(&g_keyboard_mutex);
    g_keyboard_inited = 1;
    pthread_mutex_unlock(&g_keyboard_mutex);
    return 0;
}

int32_t sceKeyboardOpen(int32_t userID, int32_t type, int32_t index, void* param) {
    (void)userID; (void)type; (void)index; (void)param;
    pthread_mutex_lock(&g_keyboard_mutex);
    g_keyboard_opened = 1;
    pthread_mutex_unlock(&g_keyboard_mutex);
    return 1; // Keyboard handle 1
}

int32_t sceKeyboardClose(int32_t handle) {
    (void)handle;
    pthread_mutex_lock(&g_keyboard_mutex);
    g_keyboard_opened = 0;
    pthread_mutex_unlock(&g_keyboard_mutex);
    return 0;
}

int32_t sceKeyboardGetHandle(int32_t userID, int32_t type, int32_t index) {
    (void)userID; (void)type; (void)index;
    pthread_mutex_lock(&g_keyboard_mutex);
    int opened = g_keyboard_opened;
    pthread_mutex_unlock(&g_keyboard_mutex);
    return opened ? 1 : -1;
}

int32_t sceKeyboardReadState(int32_t handle, OrbisKeyboardData* data) {
    if (!data) return -1;
    (void)handle;

    struct timeval tv;
    gettimeofday(&tv, NULL);
    uint32_t ts = (uint32_t)(tv.tv_sec * 1000000 + tv.tv_usec);

    pthread_mutex_lock(&g_keyboard_mutex);
    data->timestamp = ts;
    memset(data->padding, 0, sizeof(data->padding));
    data->unk1 = 1;
    data->nkeys = g_num_active_keys;
    data->locks = g_locks;
    data->mods = g_mods;
    memset(data->keycodes, 0, sizeof(data->keycodes));
    for (int i = 0; i < g_num_active_keys && i < 32; i++) {
        data->keycodes[i] = g_active_keys[i];
    }
    pthread_mutex_unlock(&g_keyboard_mutex);

    return 0;
}

int32_t sceKeyboardGetKey2Char(int32_t handle, bool unknown, int32_t locks, int32_t mods, int32_t keycode, OrbisKeyboardKey2Char* data) {
    (void)handle; (void)unknown;
    if (!data) return -1;

    data->ok = 0;
    data->ok2 = 0;
    data->keycode = 0;
    memset(data->unk, 0, sizeof(data->unk));

    bool shift = (mods & (ORBIS_KEYBOARD_MOD_LEFT_SHIFT | ORBIS_KEYBOARD_MOD_RIGHT_SHIFT)) != 0;
    bool caps = (locks & ORBIS_KEYBOARD_CAPS_LOCK) != 0;
    bool ctrl = (mods & (ORBIS_KEYBOARD_MOD_LEFT_CTRL | ORBIS_KEYBOARD_MOD_RIGHT_CTRL)) != 0;

    int ch = -1;

    // A-Z: USB HID 0x04 - 0x1D
    if (keycode >= 0x04 && keycode <= 0x1D) {
        int base = 'a' + (keycode - 0x04);
        if (ctrl) {
            ch = keycode - 0x04 + 1; // Ctrl+A = 1
        } else if (shift ^ caps) {
            ch = 'A' + (keycode - 0x04);
        } else {
            ch = base;
        }
    }
    // 1-0: USB HID 0x1E - 0x27
    else if (keycode >= 0x1E && keycode <= 0x27) {
        static const char unshifted_digits[] = "1234567890";
        static const char shifted_digits[]   = "!@#$%^&*()";
        int idx = keycode - 0x1E;
        ch = shift ? shifted_digits[idx] : unshifted_digits[idx];
    }
    // Return, Escape, Backspace, Tab, Space
    else if (keycode == 0x28) ch = '\n';
    else if (keycode == 0x29) ch = 27; // ESC
    else if (keycode == 0x2A) ch = '\b';
    else if (keycode == 0x2B) ch = '\t';
    else if (keycode == 0x2C) ch = ' ';
    // Symbols
    else if (keycode == 0x2D) ch = shift ? '_' : '-';
    else if (keycode == 0x2E) ch = shift ? '+' : '=';
    else if (keycode == 0x2F) ch = shift ? '{' : '[';
    else if (keycode == 0x30) ch = shift ? '}' : ']';
    else if (keycode == 0x31) ch = shift ? '|' : '\\';
    else if (keycode == 0x33) ch = shift ? ':' : ';';
    else if (keycode == 0x34) ch = shift ? '"' : '\'';
    else if (keycode == 0x35) ch = shift ? '~' : '`';
    else if (keycode == 0x36) ch = shift ? '<' : ',';
    else if (keycode == 0x37) ch = shift ? '>' : '.';
    else if (keycode == 0x38) ch = shift ? '?' : '/';
    // Keypad numbers
    else if (keycode >= 0x59 && keycode <= 0x61) {
        ch = '1' + (keycode - 0x59);
    } else if (keycode == 0x62) {
        ch = '0';
    } else if (keycode == 0x54) ch = '/';
    else if (keycode == 0x55) ch = '*';
    else if (keycode == 0x56) ch = '-';
    else if (keycode == 0x57) ch = '+';
    else if (keycode == 0x58) ch = '\n';
    else if (keycode == 0x63) ch = '.';

    if (ch >= 0) {
        data->ok = 1;
        data->keycode = ch;
    }

    return 0;
}

void ps4_keyboard_destroy(void) {
    pthread_mutex_lock(&g_keyboard_mutex);
    g_keyboard_inited = 0;
    g_keyboard_opened = 0;
    g_num_active_keys = 0;
    memset(g_active_keys, 0, sizeof(g_active_keys));
    g_locks = 0;
    g_mods = 0;
    pthread_mutex_unlock(&g_keyboard_mutex);
}

// Shims
void shim_sceKeyboardInit(GuestContext *ctx) {
    ctx->rax = (uint64_t)sceKeyboardInit();
    SHIM_RETURN();
}

void shim_sceKeyboardOpen(GuestContext *ctx) {
    void *param = ctx->rcx ? (void *)(ctx->mem_base + ctx->rcx) : NULL;
    ctx->rax = (uint64_t)(int64_t)sceKeyboardOpen((int32_t)ctx->rdi, (int32_t)ctx->rsi, (int32_t)ctx->rdx, param);
    SHIM_RETURN();
}

void shim_sceKeyboardClose(GuestContext *ctx) {
    ctx->rax = (uint64_t)(int64_t)sceKeyboardClose((int32_t)ctx->rdi);
    SHIM_RETURN();
}

void shim_sceKeyboardReadState(GuestContext *ctx) {
    OrbisKeyboardData *data = ctx->rsi ? (OrbisKeyboardData *)(ctx->mem_base + ctx->rsi) : NULL;
    ctx->rax = (uint64_t)(int64_t)sceKeyboardReadState((int32_t)ctx->rdi, data);
    SHIM_RETURN();
}

void shim_sceKeyboardGetKey2Char(GuestContext *ctx) {
    OrbisKeyboardKey2Char *data = ctx->r9 ? (OrbisKeyboardKey2Char *)(ctx->mem_base + ctx->r9) : NULL;
    ctx->rax = (uint64_t)(int64_t)sceKeyboardGetKey2Char((int32_t)ctx->rdi, (bool)ctx->rsi, (int32_t)ctx->rdx, (int32_t)ctx->rcx, (int32_t)ctx->r8, data);
    SHIM_RETURN();
}

void shim_sceKeyboardGetHandle(GuestContext *ctx) {
    ctx->rax = (uint64_t)(int64_t)sceKeyboardGetHandle((int32_t)ctx->rdi, (int32_t)ctx->rsi, (int32_t)ctx->rdx);
    SHIM_RETURN();
}

// Device management, raw reads and the debug keyboard: stubs in shadPS4 as well.
PS4_HLE_STUB(sceKeyboardConnectPort)
PS4_HLE_STUB(sceKeyboardDebugGetDeviceId)
PS4_HLE_STUB(sceKeyboardDeviceOpen)
PS4_HLE_STUB(sceKeyboardDisconnectDevice)
PS4_HLE_STUB(sceKeyboardDisconnectPort)
PS4_HLE_STUB(sceKeyboardGetConnection)
PS4_HLE_STUB(sceKeyboardGetDeviceInfo)
PS4_HLE_STUB(sceKeyboardMbusInit)
PS4_HLE_STUB(sceKeyboardRead)
PS4_HLE_STUB(sceKeyboardSetProcessFocus)
PS4_HLE_STUB(sceKeyboardSetProcessPrivilege)
PS4_HLE_STUB(Func_97BEA3A6D1DF8B33)
PS4_HLE_STUB(sceDbgKeyboardClose)
PS4_HLE_STUB(sceDbgKeyboardGetKey2Char)
PS4_HLE_STUB(sceDbgKeyboardInit)
PS4_HLE_STUB(sceDbgKeyboardOpen)
PS4_HLE_STUB(sceDbgKeyboardRead)
PS4_HLE_STUB(sceDbgKeyboardReadState)
