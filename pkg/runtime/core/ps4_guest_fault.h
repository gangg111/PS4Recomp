#pragma once

// Faults in guest memory that are not crashes.
//
// The Vulkan video core write-protects guest pages it holds copies of on the GPU, so a guest
// write to such a page raises SIGSEGV. The crash handler asks ps4_guest_fault_try_handle first;
// a fault it owns resumes the faulting instruction instead of ending the process.

#include <signal.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The host range guest memory occupies: guest address G is host address base + G. Set once when
// guest memory is reserved, before any guest code runs; read from signal handlers on any thread.
void ps4_guest_memory_set(uint8_t *base, uint64_t size);

// The host address of guest address 0, and in *size the size of guest memory; NULL before
// ps4_guest_memory_set.
uint8_t *ps4_guest_memory_base(uint64_t *size);

// Whether a SIGSEGV or SIGBUS at a host address inside guest memory was handled by
// ps4_guest_fault_hook, which has then made the access possible. Async-signal-safe apart from
// what the hook does.
bool ps4_guest_fault_try_handle(int sig, const siginfo_t *si, void *ucontext);

// Handles a fault at guest address guest_addr; ucontext is the signal's ucontext_t. Returns
// whether the fault belonged to it. The Vulkan video core provides the definition
// (pkg/runtime/vulkan/shim/core/signals.cpp); without it no guest page is ever protected, and
// recomp_runtime.c's weak default owns no fault.
bool ps4_guest_fault_hook(void *ucontext, uint64_t guest_addr);

#ifdef __cplusplus
}
#endif
