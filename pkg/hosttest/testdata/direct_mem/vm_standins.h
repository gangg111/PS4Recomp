// SPDX-License-Identifier: GPL-2.0-or-later

// Stand-ins for the runtime's guest VM allocator (core/recomp_runtime.c), for tests that link
// kernel/memory/ps4_direct_mem.c without the runtime: a bump allocator over a reserved guest
// range. recomp_vm_free records the ranges it gets and detaches their physical aliasing as the
// runtime's does, but keeps the extents; recomp_vm_unmapped_ranges reports the gaps between
// extents and the space after the last one.

#pragma once

#include "ps4_direct_mem.h"

#ifdef __cplusplus
extern "C" {
#endif

// A process context with `mem_size` bytes of inaccessible guest memory.
GuestContext *vm_standin_context(uint64_t mem_size);

// The ranges recomp_vm_free got, in order.
extern uint64_t vm_standin_freed[16][2];
extern int vm_standin_nfreed;

#ifdef __cplusplus
}
#endif
