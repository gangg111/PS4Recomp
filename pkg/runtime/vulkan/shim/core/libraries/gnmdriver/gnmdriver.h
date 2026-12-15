// SPDX-License-Identifier: GPL-2.0-or-later
//
// Replaces shadPS4's core/libraries/gnmdriver/gnmdriver.h for the video core (docs/shadps4-video-custom-patches.md,
// "Library functions the video core calls"). The runtime implements the library itself
// (pkg/runtime/modules/libSceGnmDriver/ps4_gnmdriver.c); these are its functions under shadPS4's names.

#pragma once

#include "common/types.h"

extern "C" {
uint32_t sceGnmGetGpuCoreClockFrequency(void);
}

namespace Libraries::GnmDriver {
/// The GPU core clock, in Hz.
inline u32 sceGnmGetGpuCoreClockFrequency() {
    return ::sceGnmGetGpuCoreClockFrequency();
}
} // namespace Libraries::GnmDriver
