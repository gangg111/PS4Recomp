// SPDX-License-Identifier: GPL-2.0-or-later
//
// Link check of the runtime for Android (pkg/runtime/android, PS4_RT_LINK_CHECK=ON): the whole
// runtime library is linked into this program (--whole-archive, --no-gc-sections), so the link
// succeeds only when every symbol the runtime uses is defined, by the runtime, the Vulkan backend
// or the Android libraries. The program does not run anything.
//
// The functions below are what a recompiled title brings: the emitter writes the guest entry and
// the guest setjmp and longjmp into each title's trampoline assembly
// (pkg/emitter/asm_trampoline.go). These stand for the title's and are never called.

#include "recomp_context.h"

void recomp_enter_guest(GuestContext *ctx, uint64_t target_fn) {
    (void)ctx;
    (void)target_fn;
    __builtin_trap();
}

void recomp_guest_setjmp(void) { __builtin_trap(); }

void recomp_guest_do_longjmp(GuestContext *ctx, const GuestJmpRecord *rec, int val) {
    (void)ctx;
    (void)rec;
    (void)val;
    __builtin_trap();
}

int main(void) {
    return 0;
}
