// SPDX-License-Identifier: GPL-2.0-or-later
//
// Replaces shadPS4's core/libraries/kernel/time.h for the video core (docs/shadps4-video-custom-patches.md,
// "Library functions the video core calls"). The runtime implements the library itself
// (pkg/runtime/modules/libkernel/ps4_kernel_time.c); these are its functions under shadPS4's names.

#pragma once

#include "common/types.h"

extern "C" {
uint64_t sceKernelGetTscFrequency(void);
uint64_t sceKernelReadTsc(void);
}

namespace Libraries::Kernel {
/// The guest TSC frequency, in Hz.
inline u64 sceKernelGetTscFrequency() {
    return ::sceKernelGetTscFrequency();
}
/// The guest TSC.
inline u64 sceKernelReadTsc() {
    return ::sceKernelReadTsc();
}
} // namespace Libraries::Kernel
