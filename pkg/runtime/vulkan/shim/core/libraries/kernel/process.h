// SPDX-License-Identifier: GPL-2.0-or-later
//
// Replaces shadPS4's core/libraries/kernel/process.h for the video core (docs/shadps4-video-custom-patches.md,
// "Library functions the video core calls"). The runtime implements the library itself
// (pkg/runtime/modules/libkernel/ps4_kernel_sys.c); these are its functions under shadPS4's names.

#pragma once

#include "common/types.h"

extern "C" {
int32_t sceKernelIsNeoMode(void);
}

namespace Libraries::Kernel {
/// Whether the game runs in PS4 Pro (Neo) mode.
inline s32 sceKernelIsNeoMode() {
    return ::sceKernelIsNeoMode();
}
} // namespace Libraries::Kernel
