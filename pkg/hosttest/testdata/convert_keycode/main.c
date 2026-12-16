// SPDX-License-Identifier: GPL-2.0-or-later

// libSceConvertKeycode: characters of USB HID keycodes on Latin and Korean layouts, with Shift,
// Caps Lock, Num Lock and AltGr, and the argument and SDK checks of
// sceConvertKeycodeGetCharacter. The expected characters are what the keys print: the Korean ones
// are the dubeolsik layout (R types U+3131, Shift+R U+3132, E U+3137).
#include "ps4_convert_keycode.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #c); \
            exit(1);                                                              \
        }                                                                         \
    } while (0)

// The shim reads the SDK version of the title; this program calls the core with its own.
uint32_t ps4_compiled_sdk_version(const GuestContext *ctx) { return 0x05050000u; }

#define SHIFT 0x200u
#define ALTGR 0x4000u
#define NUM_LOCK 0x10000u
#define CAPS 0x20000u
#define IME 0x4000000u
#define LATIN 4 // a keyboard type on layout 1 (tables 4, 5, 6)
#define KOREAN 24

enum { KEY_A = 4, KEY_E = 8, KEY_R = 21, KEY_1 = 30, KEY_ENTER = 40, KEY_NUM_LOCK = 83, KEY_PAD_1 = 89,
       KEY_LEFT_CTRL = 224 };

static void case_chars(void) {
    CHECK(ps4_convert_keycode_character(KEY_A, 0, LATIN) == 'a');
    CHECK(ps4_convert_keycode_character(KEY_A, SHIFT, LATIN) == 'A');
    CHECK(ps4_convert_keycode_character(KEY_A, CAPS, LATIN) == 'A');
    CHECK(ps4_convert_keycode_character(KEY_A, CAPS | SHIFT, LATIN) == 'a');
    CHECK(ps4_convert_keycode_character(KEY_1, 0, LATIN) == '1');
    CHECK(ps4_convert_keycode_character(KEY_1, SHIFT, LATIN) == '!');
    CHECK(ps4_convert_keycode_character(KEY_1, CAPS, LATIN) == '1'); // Caps Lock leaves digits
    CHECK(ps4_convert_keycode_character(KEY_PAD_1, 0, LATIN) == 0);  // keypad without Num Lock
    CHECK(ps4_convert_keycode_character(KEY_PAD_1, NUM_LOCK, LATIN) == '1');
    CHECK(ps4_convert_keycode_character(KEY_NUM_LOCK, NUM_LOCK, LATIN) == 0);
    CHECK(ps4_convert_keycode_character(KEY_LEFT_CTRL, 0, LATIN) == 0);
    // AltGr on a key without an AltGr character: the common table's Enter.
    CHECK(ps4_convert_keycode_character(KEY_ENTER, ALTGR, LATIN) == '\n');
    CHECK(ps4_convert_keycode_character(KEY_R, IME, KOREAN) == 0x3131);
    CHECK(ps4_convert_keycode_character(KEY_R, IME | SHIFT, KOREAN) == 0x3132);
    CHECK(ps4_convert_keycode_character(KEY_E, IME, KOREAN) == 0x3137);
    CHECK(ps4_convert_keycode_character(KEY_R, 0, KOREAN) == 'r'); // Korean keyboard outside the IME
}

static void case_errors(void) {
    uint16_t c = 0xffff;
    CHECK(ps4_convert_keycode_get_character(0x05050000u, KEY_A, 0, LATIN, NULL) == (int32_t)0x80BC0031);
    CHECK(ps4_convert_keycode_get_character(0x05050000u, KEY_A, 0, 0, &c) == (int32_t)0x80BC001D);
    CHECK(ps4_convert_keycode_get_character(0x05050000u, KEY_A, 0, 40, &c) == (int32_t)0x80BC001D);
    CHECK(ps4_convert_keycode_get_character(0x04500000u, KEY_A, 0, 31, &c) == (int32_t)0x80BC001D);
    CHECK(ps4_convert_keycode_get_character(0x09000000u, KEY_A, 0, 38, &c) == (int32_t)0x80BC001D);
    CHECK(ps4_convert_keycode_get_character(0x10000000u, KEY_A, 0, 39, &c) == (int32_t)0x80BC001D);
    CHECK(c == 0xffff);
    CHECK(ps4_convert_keycode_get_character(0x05000000u, KEY_A, SHIFT, 31, &c) == 0 && c == 'A');
    CHECK(ps4_convert_keycode_get_character(0x10000000u, KEY_A, 0, 38, &c) == 0 && c == 'a');
    CHECK(ps4_convert_keycode_get_character(0x05050000u, KEY_LEFT_CTRL, 0, LATIN, &c) == 0 && c == 0);
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    if (strcmp(argv[1], "chars") == 0) {
        case_chars();
    } else if (strcmp(argv[1], "errors") == 0) {
        case_errors();
    } else {
        return 2;
    }
    printf("PASS %s\n", argv[1]);
    return 0;
}
