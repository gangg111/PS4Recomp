// SPDX-License-Identifier: GPL-2.0-or-later
// macOS virtual key codes (Carbon / HIToolbox kVK_*) to USB HID usage codes (page 7).
#ifndef PS4_MAC_KEYCODES_H
#define PS4_MAC_KEYCODES_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The HID usage of a key, 0 for a key without one.
uint16_t ps4_mac_keycode_to_hid(unsigned short macCode);

#ifdef __cplusplus
}
#endif

#endif // PS4_MAC_KEYCODES_H
