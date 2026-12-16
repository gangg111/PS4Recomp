// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef PS4_CONVERT_KEYCODE_H
#define PS4_CONVERT_KEYCODE_H

#include <stdbool.h>
#include <stdint.h>

#include "recomp_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

// The UTF-16 character keycode (USB HID) types with modifier/lock state `state` on keyboard type
// `type` (1-39), 0 if none.
uint16_t ps4_convert_keycode_character(uint16_t keycode, uint32_t state, uint32_t type);
// sceConvertKeycodeGetCharacter for a PS4 title compiled with SDK version sdk.
int32_t ps4_convert_keycode_get_character(uint32_t sdk, uint16_t keycode, uint32_t state, uint32_t type,
                                          uint16_t *character);

void shim_sceConvertKeycodeGetCharacter(GuestContext *ctx);

#ifdef __cplusplus
}
#endif

#endif // PS4_CONVERT_KEYCODE_H
