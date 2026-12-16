// SPDX-License-Identifier: GPL-2.0-or-later
//
// The high window of an Android title (pkg/emitter/highwindow.go, which has the same numbers;
// pkg/emitter/highwindow_test.go checks that they agree).
//
// Android's 39-bit address space leaves room for a 160 GiB guest space (PS4_HIGH_WINDOW_GUEST_TOP).
// The build moves the PS4 addresses [PS4_HIGH_WINDOW_LOW, PS4_HIGH_WINDOW_HIGH] the code names
// (64-bit immediates) down by PS4_HIGH_WINDOW_SHIFT, to [32 GiB, 144 GiB], where PS4 addresses
// the code uses as they are (Gran Turismo 7's GPU memory at 64 GiB) lie too. The runtime keeps
// the guest space from PS4_HIGH_WINDOW_POOL_END up for fixed mappings: the game asks for its
// addresses there, so dynamic allocations must not take them. The user pools take
// [32 GiB, PS4_HIGH_WINDOW_POOL_END), the moved image of PS4 [0xE000000000, 0xE300000000),
// below the first heap arena's header page at 0xE3FFFFC000.
#ifndef PS4_HIGH_WINDOW_H
#define PS4_HIGH_WINDOW_H

#define PS4_HIGH_WINDOW_LOW 0xE000000000ULL
#define PS4_HIGH_WINDOW_HIGH 0xFC00000000ULL
#define PS4_HIGH_WINDOW_SHIFT 0xD800000000ULL
#define PS4_HIGH_WINDOW_GUEST_TOP 0x2800000000ULL
#define PS4_HIGH_WINDOW_POOL_END 0xB00000000ULL /* 44 GiB */

#endif
