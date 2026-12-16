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

// Whether a mapping of [addr, addr + size) with guest protection `prot` is one the GPU can use, as
// shadPS4's VmMapEntry::IsGpuMapping: it has GPU read or write access (ORBIS_KERNEL_PROT_GPU_READ
// 0x10, ORBIS_KERNEL_PROT_GPU_WRITE 0x20) and lies below the GPU's 40-bit address limit.
static inline bool ps4_guest_gpu_mapping(int prot, uint64_t addr, uint64_t size) {
  return (prot & 0x30) != 0 && size != 0 && addr + size > addr && addr + size <= 0x10000000000ULL;
}

// The guest's memory map tells the GPU backend which guest memory the GPU can use: the GPU can use
// [addr, addr + size) from now on (ps4_guest_gpu_map: it was mapped, or its protection gained GPU
// access) or no longer can (ps4_guest_gpu_unmap: it is about to be unmapped, or its protection lost
// GPU access), as shadPS4's VmMap calls Rasterizer::MapMemory and UnmapMemory. The Vulkan video
// core's page tracker resumes a fault only in memory the GPU can use. Any thread, never with the
// process's vm_mutex held. The Vulkan video core provides the definitions
// (pkg/runtime/vulkan/gpu_backend.cpp); recomp_runtime.c's weak defaults do nothing, as a build
// without the video core protects no guest page.
void ps4_guest_gpu_map(uint64_t addr, uint64_t size);
void ps4_guest_gpu_unmap(uint64_t addr, uint64_t size);

#ifdef __cplusplus
}
#endif
