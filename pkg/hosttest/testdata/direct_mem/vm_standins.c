// SPDX-License-Identifier: GPL-2.0-or-later

// Guest VM stand-ins (vm_standins.h).

#include "vm_standins.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #c); \
            exit(1);                                                              \
        }                                                                         \
    } while (0)

static uint64_t s_next = 0x100000000ULL;
uint64_t vm_standin_freed[16][2];
int vm_standin_nfreed;

int32_t sceKernelIsNeoMode(void) { return 0; }
// Each allocation is an extent of the process's list, in address order.
uint64_t recomp_vm_alloc_named_aligned(GuestContext *ctx, size_t size, size_t alignment, int prot, int flags,
                                       const char *name) {
    s_next = (s_next + alignment - 1) & ~(uint64_t)(alignment - 1);
    const uint64_t a = s_next;
    s_next += size;
    GuestVMExtent *e = calloc(1, sizeof(*e));
    CHECK(e);
    e->addr = a;
    e->size = size;
    e->prot = prot;
    e->flags = flags;
    e->is_reserved = strcmp(name, "reserved") == 0;
    strncpy(e->name, name, sizeof(e->name) - 1);
    GuestVMExtent **pp = &ctx->vm_extents;
    while (*pp) {
        e->prev = *pp;
        pp = &(*pp)->next;
    }
    *pp = e;
    return a;
}
uint64_t recomp_vm_alloc_fixed(GuestContext *ctx, uint64_t desired_addr, size_t size, int prot, int flags,
                               const char *name) {
    return (uint64_t)-1;
}
int recomp_vm_free(GuestContext *ctx, uint64_t addr, size_t size) {
    CHECK(vm_standin_nfreed < 16);
    vm_standin_freed[vm_standin_nfreed][0] = addr;
    vm_standin_freed[vm_standin_nfreed][1] = size;
    vm_standin_nfreed++;
    ps4_direct_mem_on_unmap(ctx, addr, size);
    return 0;
}
void ps4_gnm_guest_remapped(uint64_t addr, uint64_t size) {}
void ps4_gnm_notify_cpu_write(uint64_t addr, uint64_t size) {}
uint64_t ps4_hitch_now_ns(void) { return 0; }
void ps4_hitch_add_ns(int kind, uint64_t ns) {}
bool recomp_vm_split_extent_at(GuestContext *proc, uint64_t at) { return true; }
GuestVMExtent *recomp_vm_find(GuestContext *ctx, uint64_t addr) { return NULL; }
void recomp_vm_note_change(void) {}
int recomp_vm_pool_set_committed(GuestContext *ctx, uint64_t addr, size_t size, bool committed, int prot) { return 0; }
void ps4_guest_gpu_map(uint64_t addr, uint64_t size) {}
void ps4_guest_gpu_unmap(uint64_t addr, uint64_t size) {}

size_t recomp_vm_unmapped_ranges(GuestContext *ctx, uint64_t (*out)[2], size_t max, uint64_t *gen) {
    size_t n = 0;
    uint64_t at = 0;
    if (gen) *gen = 0;
    for (const GuestVMExtent *e = ctx->vm_extents;; e = e->next) {
        const uint64_t next = e ? e->addr : ctx->mem_size;
        if (next > at) {
            if (n < max) {
                out[n][0] = at;
                out[n][1] = next;
            }
            n++;
        }
        if (!e) break;
        at = e->addr + e->size;
    }
    return n;
}

GuestContext *vm_standin_context(uint64_t mem_size) {
    GuestContext *ctx = (GuestContext *)calloc(1, sizeof(GuestContext));
    CHECK(ctx);
    ctx->mem_size = mem_size;
    ctx->mem_base = mmap(NULL, mem_size, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
    CHECK(ctx->mem_base != MAP_FAILED);
    pthread_mutex_init(&ctx->vm_mutex, NULL);
    return ctx;
}
