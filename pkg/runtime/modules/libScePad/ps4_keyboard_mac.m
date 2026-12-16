// macOS keyboard input for libSceKeyboard (ps4_keyboard.c): Mac virtual key codes to USB HID
// usage codes, and the modifier and Caps Lock state of AppKit's event flags.
#import <Foundation/Foundation.h>
#include "ps4_keyboard.h"
#include "ps4_mac_keycodes.h"

static uint32_t caps_lock(uintptr_t modifierFlags) {
    return (modifierFlags & (1 << 16)) ? ORBIS_KEYBOARD_CAPS_LOCK : 0; // NSEventModifierFlagCapsLock
}

void ps4_keyboard_handle_key(unsigned short macCode, int isDown, uintptr_t modifierFlags) {
    ps4_keyboard_set_locks(caps_lock(modifierFlags));
    ps4_keyboard_hid_key(ps4_mac_keycode_to_hid(macCode), isDown); // a modifier key sets its own bit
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
