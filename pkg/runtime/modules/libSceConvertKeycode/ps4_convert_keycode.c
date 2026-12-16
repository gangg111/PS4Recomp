// SPDX-License-Identifier: GPL-2.0-or-later
//
// libSceConvertKeycode: the character a USB HID keycode types on one of the 39 keyboard types
// (sceConvertKeycodeGetCharacter). The layer selection, the Caps Lock, Num Lock, IME and
// alternate-layout rules, the Korean jamo and Arabic special cases and the SDK rules for the
// newer types are a port of AnyPS5 (github.com/boykopovar/AnyPS5, GPL-2.0,
// core/libs/prx/libSceConvertKeycode/Export.cpp), which recovered them from the firmware 13.42
// module; the character tables are in ps4_convert_keycode_tables.h. Every title this runtime runs
// is a PS4 title, which is what the SDK rules distinguish.
//
// state bits: 0x80 and 0x1100 and 0x2200 (Shift) are modifier keys, 0x4000 the AltGr layer,
// 0x10000 Num Lock, 0x20000 Caps Lock, 0x4000000 IME mode, 0x8000000 kana, 0x10000000 the
// alternate layout.

#include "ps4_convert_keycode.h"
#include "ps4_convert_keycode_tables.h"
#include "ps4_kernel_sys.h"

#define CONVERT_KEYCODE_ERROR_INVALID_KEYBOARD_TYPE ((int32_t)0x80BC001D)
#define CONVERT_KEYCODE_ERROR_INVALID_ADDRESS ((int32_t)0x80BC0031)

// The tables of each layout: base, Shift, AltGr, AltGr+Shift (0: none).
static const uint8_t k_layouts[41][4] = {
    {1, 2, 3, 0},       {4, 5, 6, 0},       {7, 8, 0, 0},       {9, 10, 0, 0},      {11, 12, 0, 0},
    {13, 14, 0, 0},     {15, 16, 0, 0},     {17, 18, 19, 0},    {20, 21, 22, 0},    {23, 24, 25, 0},
    {26, 27, 28, 29},   {30, 31, 32, 0},    {33, 34, 35, 0},    {36, 37, 0, 0},     {38, 39, 40, 41},
    {42, 43, 0, 0},     {44, 45, 46, 0},    {47, 48, 49, 0},    {50, 51, 52, 0},    {47, 48, 49, 0},
    {53, 54, 0, 55},    {56, 57, 0, 0},     {58, 54, 0, 55},    {59, 60, 3, 0},     {61, 62, 63, 0},
    {64, 65, 66, 67},   {68, 69, 70, 71},   {72, 73, 74, 0},    {75, 76, 77, 78},   {79, 80, 81, 0},
    {82, 83, 0, 0},     {84, 85, 0, 0},     {86, 87, 88, 0},    {89, 90, 91, 0},    {92, 93, 0, 0},
    {94, 95, 96, 97},   {98, 99, 100, 101}, {102, 103, 104, 0}, {105, 106, 107, 108}, {109, 109, 109, 109},
    {110, 110, 110, 110},
};

static const uint16_t k_korean_initial[19] = {12593, 12594, 12596, 12599, 12600, 12601, 12609, 12610, 12611, 12613,
                                              12614, 12615, 12616, 12617, 12618, 12619, 12620, 12621, 12622};
static const uint16_t k_korean_final[27] = {12593, 12594, 12595, 12596, 12597, 12598, 12599, 12601, 12602,
                                            12603, 12604, 12605, 12606, 12607, 12608, 12609, 12610, 12612,
                                            12613, 12614, 12615, 12616, 12618, 12619, 12620, 12621, 12622};

static unsigned layout_of(uint32_t type, uint32_t state) {
    static const uint8_t layouts[39] = {18, 7, 0, 1,  14, 8, 29, 17, 9, 25, 24, 23, 10, 11, 16, 26, 27, 12, 1, 19,
                                        28, 3, 3, 1,  1,  1, 1,  1,  1, 1,  14, 32, 14, 34, 35, 36, 37, 1,  1};
    const bool ime = (state & 0x4000000u) != 0;
    const bool alternate = (state & 0x10000000u) != 0;
    switch (type) {
    case 19: return ime ? 13 : 1;
    case 22: return alternate ? 2 : 3;
    case 23:
        if (!ime) return alternate ? 2 : 3;
        if ((state & 0x8000000u) == 0) return 6;
        return alternate ? 4 : 5;
    case 24: return ime ? 15 : 1;
    case 26:
        if (ime) return 20;
        return alternate ? 21 : 1;
    case 29:
    case 39:
        if (ime) return 22;
        return alternate ? 21 : 1;
    case 25:
    case 27:
    case 28: return alternate ? 21 : 1;
    case 30: return ime ? 30 : 1;
    case 31: return ime ? 31 : 14;
    case 33: return ime ? 33 : 14;
    case 38: return ime ? 38 : 1;
    default: return layouts[type - 1];
    }
}

static uint32_t entry_of(unsigned layout, unsigned layer, uint16_t keycode) {
    return keycode < 256 ? k_character_tables[k_layouts[layout][layer]][keycode] : 0;
}

uint16_t ps4_convert_keycode_character(uint16_t keycode, uint32_t state, uint32_t type) {
    if (keycode == 83 || (keycode & 0xFFF8u) == 224) return 0; // Num Lock and the modifier keys
    const unsigned layout = layout_of(type, state);
    const bool shifted = (state & 0x2200u) != 0;
    const bool caps = (state & 0x20000u) != 0;
    if (layout == 0 && caps) {
        if (keycode == 47) return shifted ? 200 : 220;
        if (keycode == 52) return shifted ? 192 : 196;
        if (keycode == 51) return shifted ? 201 : 214;
    }
    const uint8_t *layers = k_layouts[layout];
    if ((state & 0x4000u) != 0 && (layers[2] != 0 || layers[3] != 0)) { // AltGr
        uint32_t entry = entry_of(layout, shifted ? 3 : 2, keycode);
        if (entry == 0) return (uint16_t)entry_of(39, 0, keycode);
        if (caps && (entry & 0x10000u) != 0) {
            const uint32_t opposite = entry_of(layout, shifted ? 2 : 3, keycode);
            if (opposite != 0) entry = opposite;
        }
        return (uint16_t)entry;
    }
    uint32_t entry = entry_of(layout, shifted ? 1 : 0, keycode);
    if (entry == 0) return 0;
    if (caps) {
        if ((type == 26 || type == 29 || type == 39) && (state & 0x4000000u) != 0) {
            entry = entry_of(layout, shifted ? 3 : 0, keycode);
        } else if (type == 32 && !shifted && ((keycode >= 31 && keycode <= 39) || keycode == 47 || keycode == 51)) {
            entry = entry_of(40, 0, keycode);
        } else if ((entry & 0x10000u) != 0) {
            entry = entry_of(layout, shifted ? 0 : 1, keycode);
        }
        if (entry == 0) return 0;
    }
    if ((entry & 0x20000u) != 0) { // keypad
        const bool num_lock = (state & 0x10000u) != 0;
        if (!num_lock && keycode >= 89 && keycode <= 99) return 0;
        entry = entry_of(layout, num_lock ? 1 : 0, keycode);
        if (entry == 0) return 0;
    }
    uint16_t c = (uint16_t)entry;
    if ((state & 0x4000000u) != 0 && type == 24) { // Korean IME: compatibility jamo
        if ((c >= 12592 && c < 12688) || (c >= 44032 && c < 55216) || (c & 0xFF00u) == 0x1100) {
            if (c >= 4352 && c <= 4370) return k_korean_initial[c - 4352];
            if (c >= 4449 && c <= 4469) return (uint16_t)(c + 8174);
            if (c >= 4520 && c <= 4546) return k_korean_final[c - 4520];
            return 0;
        }
    }
    if ((state & 0x4000000u) != 0 && type == 30) { // Arabic IME
        if ((state & 0x80u) == 0) {
            if (keycode == 5) c = shifted ? 1570 : 1575;
            if (shifted && keycode == 10) c = 1571;
            if (shifted && keycode == 23) c = 1573;
        }
        const uint32_t modifiers = state & 0xFFF8FFFFu;
        if (modifiers == 67117312 || modifiers == 67121152 || modifiers == 67109632 || modifiers == 67113472) {
            static const uint16_t formatting[4] = {0x200D, 0x200C, 0x200E, 0x200F};
            return keycode >= 30 && keycode <= 33 ? formatting[keycode - 30] : 0;
        }
        if ((state & 0x1100u) != 0 && shifted) return 0;
    }
    return c;
}

// The keyboard types a PS4 title compiled with SDK sdk can use.
static bool type_available(uint32_t type, uint32_t sdk) {
    if (type >= 31 && sdk < 0x05000000u) return false;
    if (type >= 38 && sdk < 0x10000000u) return false;
    return type != 39;
}

int32_t ps4_convert_keycode_get_character(uint32_t sdk, uint16_t keycode, uint32_t state, uint32_t type,
                                          uint16_t *character) {
    if (!character) return CONVERT_KEYCODE_ERROR_INVALID_ADDRESS;
    if (type == 0 || type > 39 || !type_available(type, sdk)) return CONVERT_KEYCODE_ERROR_INVALID_KEYBOARD_TYPE;
    *character = ps4_convert_keycode_character(keycode, state, type);
    return 0;
}

// (uint16_t keycode, uint32_t state, uint32_t keyboard_type, char16_t *character)
void shim_sceConvertKeycodeGetCharacter(GuestContext *ctx) {
    uint16_t *out = ctx->rcx && ctx->rcx + 2 <= ctx->mem_size ? (uint16_t *)(ctx->mem_base + ctx->rcx) : NULL;
    ctx->rax = (uint64_t)(int64_t)ps4_convert_keycode_get_character(ps4_compiled_sdk_version(ctx), (uint16_t)ctx->rdi,
                                                                    (uint32_t)ctx->rsi, (uint32_t)ctx->rdx, out);
    SHIM_RETURN();
}
