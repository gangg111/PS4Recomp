// macOS keyboard input for libSceKeyboard (ps4_keyboard.c): Mac virtual key codes to USB HID
// usage codes, and the modifier and Caps Lock state of AppKit's event flags.
#import <Foundation/Foundation.h>
#include "ps4_keyboard.h"

// Mapping macOS virtual key codes (Carbon / HIToolbox) to USB HID key codes
static uint16_t mac_keycode_to_hid(unsigned short macCode) {
    switch (macCode) {
        // Letters A-Z
        case 0x00: return 0x04; // A
        case 0x0B: return 0x05; // B
        case 0x08: return 0x06; // C
        case 0x02: return 0x07; // D
        case 0x0E: return 0x08; // E
        case 0x03: return 0x09; // F
        case 0x05: return 0x0A; // G
        case 0x04: return 0x0B; // H
        case 0x22: return 0x0C; // I
        case 0x26: return 0x0D; // J
        case 0x28: return 0x0E; // K
        case 0x25: return 0x0F; // L
        case 0x2E: return 0x10; // M
        case 0x2D: return 0x11; // N
        case 0x1F: return 0x12; // O
        case 0x23: return 0x13; // P
        case 0x0C: return 0x14; // Q
        case 0x0F: return 0x15; // R
        case 0x01: return 0x16; // S
        case 0x11: return 0x17; // T
        case 0x20: return 0x18; // U
        case 0x09: return 0x19; // V
        case 0x0D: return 0x1A; // W
        case 0x07: return 0x1B; // X
        case 0x10: return 0x1C; // Y
        case 0x06: return 0x1D; // Z

        // Numbers 1-0
        case 0x12: return 0x1E; // 1
        case 0x13: return 0x1F; // 2
        case 0x14: return 0x20; // 3
        case 0x15: return 0x21; // 4
        case 0x17: return 0x22; // 5
        case 0x16: return 0x23; // 6
        case 0x1A: return 0x24; // 7
        case 0x1C: return 0x25; // 8
        case 0x19: return 0x26; // 9
        case 0x1D: return 0x27; // 0

        // Whitespace and Control
        case 0x24: return 0x28; // Return / Enter
        case 0x35: return 0x29; // Escape
        case 0x33: return 0x2A; // Backspace (Delete)
        case 0x30: return 0x2B; // Tab
        case 0x31: return 0x2C; // Space

        // Symbols
        case 0x1B: return 0x2D; // -
        case 0x18: return 0x2E; // =
        case 0x21: return 0x2F; // [
        case 0x1E: return 0x30; // ]
        case 0x2A: return 0x31; // \
        case 0x29: return 0x33; // ;
        case 0x27: return 0x34; // '
        case 0x32: return 0x35; // `
        case 0x2B: return 0x36; // ,
        case 0x2F: return 0x37; // .
        case 0x2C: return 0x38; // /

        // Function keys F1-F12
        case 0x7A: return 0x3A; // F1
        case 0x78: return 0x3B; // F2
        case 0x63: return 0x3C; // F3
        case 0x76: return 0x3D; // F4
        case 0x60: return 0x3E; // F5
        case 0x61: return 0x3F; // F6
        case 0x62: return 0x40; // F7
        case 0x64: return 0x41; // F8
        case 0x65: return 0x42; // F9
        case 0x6D: return 0x43; // F10
        case 0x67: return 0x44; // F11
        case 0x6F: return 0x45; // F12

        // Navigation
        case 0x72: return 0x49; // Insert (Help)
        case 0x73: return 0x4A; // Home
        case 0x74: return 0x4B; // PageUp
        case 0x75: return 0x4C; // Forward Delete
        case 0x77: return 0x4D; // End
        case 0x79: return 0x4E; // PageDown
        case 0x7C: return 0x4F; // Right Arrow
        case 0x7B: return 0x50; // Left Arrow
        case 0x7D: return 0x51; // Down Arrow
        case 0x7E: return 0x52; // Up Arrow

        // Keypad
        case 0x47: return 0x53; // NumLock / Clear
        case 0x4B: return 0x54; // Keypad /
        case 0x43: return 0x55; // Keypad *
        case 0x4E: return 0x56; // Keypad -
        case 0x45: return 0x57; // Keypad +
        case 0x4C: return 0x58; // Keypad Enter
        case 0x53: return 0x59; // Keypad 1
        case 0x54: return 0x5A; // Keypad 2
        case 0x55: return 0x5B; // Keypad 3
        case 0x56: return 0x5C; // Keypad 4
        case 0x57: return 0x5D; // Keypad 5
        case 0x58: return 0x5E; // Keypad 6
        case 0x59: return 0x5F; // Keypad 7
        case 0x5B: return 0x60; // Keypad 8
        case 0x5C: return 0x61; // Keypad 9
        case 0x52: return 0x62; // Keypad 0
        case 0x41: return 0x63; // Keypad .

        // Modifiers as keycodes
        case 0x39: return 0x39; // CapsLock
        case 0x38: return 0xE1; // Left Shift
        case 0x3C: return 0xE5; // Right Shift
        case 0x3B: return 0xE0; // Left Control
        case 0x3E: return 0xE4; // Right Control
        case 0x3A: return 0xE2; // Left Alt / Option
        case 0x3D: return 0xE6; // Right Alt / Option
        case 0x37: return 0xE3; // Left Command / Meta
        case 0x36: return 0xE7; // Right Command / Meta

        default: return 0;
    }
}

static uint32_t caps_lock(uintptr_t modifierFlags) {
    return (modifierFlags & (1 << 16)) ? ORBIS_KEYBOARD_CAPS_LOCK : 0; // NSEventModifierFlagCapsLock
}

void ps4_keyboard_handle_key(unsigned short macCode, int isDown, uintptr_t modifierFlags) {
    ps4_keyboard_set_locks(caps_lock(modifierFlags));
    ps4_keyboard_hid_key(mac_keycode_to_hid(macCode), isDown); // a modifier key sets its own bit
}

// A flags-changed event: the modifier groups held now, by NSEventModifierFlag bit.
void ps4_keyboard_handle_flags(uintptr_t modifierFlags) {
    ps4_keyboard_set_locks(caps_lock(modifierFlags));
    uint32_t held = 0;
    if (modifierFlags & (1 << 17)) held |= ORBIS_KEYBOARD_MOD_LEFT_SHIFT; // Shift
    if (modifierFlags & (1 << 18)) held |= ORBIS_KEYBOARD_MOD_LEFT_CTRL;  // Control
    if (modifierFlags & (1 << 19)) held |= ORBIS_KEYBOARD_MOD_LEFT_ALT;   // Option
    if (modifierFlags & (1 << 20)) held |= ORBIS_KEYBOARD_MOD_LEFT_META;  // Command
    ps4_keyboard_sync_mods(held);
}
