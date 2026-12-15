#include "ps4_guest_fault.h"

#include <stdatomic.h>

static _Atomic(uintptr_t) g_guest_base;
static _Atomic(uint64_t) g_guest_size;

void ps4_guest_memory_set(uint8_t *base, uint64_t size) {
  atomic_store_explicit(&g_guest_size, size, memory_order_relaxed);
  atomic_store_explicit(&g_guest_base, (uintptr_t)base, memory_order_release);
}

uint8_t *ps4_guest_memory_base(uint64_t *size) {
  const uintptr_t base = atomic_load_explicit(&g_guest_base, memory_order_acquire);
  *size = atomic_load_explicit(&g_guest_size, memory_order_relaxed);
  return (uint8_t *)base;
}

bool ps4_guest_fault_try_handle(int sig, const siginfo_t *si, void *ucontext) {
  if ((sig != SIGSEGV && sig != SIGBUS) || !si)
    return false;
  const uintptr_t base = atomic_load_explicit(&g_guest_base, memory_order_acquire);
  const uint64_t size = atomic_load_explicit(&g_guest_size, memory_order_relaxed);
  const uintptr_t addr = (uintptr_t)si->si_addr;
  if (!base || addr < base || addr - base >= size)
    return false;
  return ps4_guest_fault_hook(ucontext, (uint64_t)(addr - base));
}
