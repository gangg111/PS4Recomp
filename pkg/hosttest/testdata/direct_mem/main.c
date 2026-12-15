// SPDX-License-Identifier: GPL-2.0-or-later

// Direct memory release (kernel/memory/ps4_direct_mem.c) against shadPS4's
// DmemManager::Free, over the real physical aliasing (mach_vm_remap) and stand-ins for the
// guest VM allocator.
//
//  release  releasing part of an allocation frees only that part: the rest stays allocated
//           and mapped, the next allocation does not reuse it (so it does not alias the memory
//           still in use), and the guest mappings of the released part are unmapped; the
//           checked form fails with ENOENT on a range not wholly allocated and both forms
//           with EINVAL on an unaligned one; releasing frees neighbouring parts together.
//  query    sceKernelVirtualQuery as shadPS4's MemoryManager::VirtualQuery: a reserved range
//           is neither committed nor accessible, direct memory is committed with its physical
//           offset (also inside the mapping) and memory type, flexible memory is committed;
//           an unmapped address is EACCES, or with flags bit 0 the next mapping; the info is
//           the 72-byte SceKernelVirtualQueryInfo with the name at 0x21.
//  flexible flexible memory has physical pages: ps4_guest_backing gives a host view of the same
//           memory, which a write-protected guest page does not affect; unmapping (also part of
//           a mapping) gives the pages back, and memory mapped again reads zeros.
//  pool     pool commits take the pool's physical pages (ENOMEM without enough, nothing left
//           behind), possibly in several pieces; decommit returns them as they were; neighbouring
//           commits merge into one host mapping (Linux); released pool memory leaves the pool.
//  direct   two guest mappings of the same direct memory share one host view.
//  negative expects memory mapped again to keep its old contents, and must fail.

#include "ps4_direct_mem.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #c); \
            exit(1);                                                              \
        }                                                                         \
    } while (0)

#define KB(n) ((uint64_t)(n) << 10)
#define MB(n) ((uint64_t)(n) << 20)
#define EINVAL_ 0x80020016
#define ENOENT_ 0x80020002

// ---- Guest VM stand-ins: a bump allocator over a reserved guest range; recomp_vm_free records
// the ranges and detaches their direct-memory aliasing as the runtime's does.
static uint64_t s_next = 0x100000000ULL;
static uint64_t s_freed[16][2];
static int s_nfreed;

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
    CHECK(s_nfreed < 16);
    s_freed[s_nfreed][0] = addr;
    s_freed[s_nfreed][1] = size;
    s_nfreed++;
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
int recomp_vm_pool_set_committed(GuestContext *ctx, uint64_t addr, size_t size, bool committed) { return 0; }

static GuestContext *g_ctx;

static uint64_t alloc_dmem(uint64_t len, uint64_t align) {
    off_t phys = -1;
    CHECK(sceKernelAllocateDirectMemory(0, 0x150000000LL, len, align, 0, &phys) == 0);
    return (uint64_t)phys;
}

static uint64_t map_dmem(uint64_t phys, uint64_t len) {
    void *va = NULL;
    CHECK(sceKernelMapDirectMemory(g_ctx, &va, len, 3, 0, (off_t)phys, KB(16)) == 0);
    return (uint64_t)va;
}

static void test_release(void) {
    // A heap-like allocation at phys 0, mapped and filled.
    const uint64_t heap = alloc_dmem(MB(256), MB(2));
    CHECK(heap == 0);
    const uint64_t heap_va = map_dmem(heap, MB(256));
    memset(g_ctx->mem_base + heap_va, 0x11, MB(20));

    // Unaligned ranges.
    CHECK((uint32_t)sceKernelCheckedReleaseDirectMemory(g_ctx, 0x1000, KB(16)) == EINVAL_);
    CHECK((uint32_t)sceKernelReleaseDirectMemory(g_ctx, 0, 0x1000) == EINVAL_);
    // A checked release of memory that is not wholly allocated.
    CHECK((uint32_t)sceKernelCheckedReleaseDirectMemory(g_ctx, (off_t)MB(255), MB(2)) == ENOENT_);
    CHECK(s_nfreed == 0);

    // Release the first 2 MiB of the allocation: only they are unmapped and freed.
    CHECK(sceKernelCheckedReleaseDirectMemory(g_ctx, 0, MB(2)) == 0);
    CHECK(s_nfreed == 1 && s_freed[0][0] == heap_va && s_freed[0][1] == MB(2));
    // Released again: no longer allocated.
    CHECK((uint32_t)sceKernelCheckedReleaseDirectMemory(g_ctx, 0, KB(64)) == ENOENT_);

    // The next allocations come from past the allocation (the freed 2 MiB are too small for
    // them), so writing them leaves the memory of the allocation still in use alone.
    for (int i = 0; i < 6; i++) {
        const uint64_t phys = alloc_dmem(MB(3), KB(16));
        CHECK(phys >= MB(256));
        const uint64_t va = map_dmem(phys, MB(3));
        memset(g_ctx->mem_base + va, 0x80, MB(3));
    }
    for (uint64_t off = MB(2); off < MB(20); off += KB(4)) {
        CHECK(g_ctx->mem_base[heap_va + off] == 0x11);
    }
    // A 64 KiB allocation reuses the released 2 MiB.
    CHECK(alloc_dmem(KB(64), KB(64)) == 0);

    // The unchecked form frees the allocated parts of a range that is partly free, and
    // neighbouring free parts merge: [64K, 2M) was free, [2M, 4M) is released with it.
    CHECK(sceKernelReleaseDirectMemory(g_ctx, (off_t)KB(64), MB(4) - KB(64)) == 0);
    CHECK(alloc_dmem(MB(4) - KB(64), KB(64)) == KB(64));
}

static uint8_t *backing(uint64_t va, uint64_t len, uint64_t *n) {
    uint8_t *host = NULL;
    *n = ps4_guest_backing(va, len, &host);
    return host;
}

static uint64_t map_flex(uint64_t len) {
    void *va = NULL;
    CHECK(sceKernelMapNamedFlexibleMemory(g_ctx, &va, len, 3, 0, "flex") == 0);
    return (uint64_t)va;
}

static void test_flexible(bool negative) {
    const uint64_t va = map_flex(KB(64));
    uint8_t *g = g_ctx->mem_base + va;
    uint64_t n = 0;
    uint8_t *h = backing(va + KB(4), KB(64), &n);
    CHECK(h && n == KB(60));
    g[KB(4)] = 0x42;
    CHECK(h[0] == 0x42);
    h[1] = 0x43;
    CHECK(g[KB(4) + 1] == 0x43);
    // A write-protected guest page: the host view writes it without a fault.
    const long page = sysconf(_SC_PAGESIZE);
    CHECK(mprotect(g + KB(16), (size_t)page, PROT_READ) == 0);
    uint8_t *h16 = backing(va + KB(16), 8, &n);
    CHECK(n == 8);
    h16[3] = 0x77;
    CHECK(g[KB(16) + 3] == 0x77);
    CHECK(mprotect(g + KB(16), (size_t)page, PROT_READ | PROT_WRITE) == 0);
    memset(g, 0x5a, KB(64));

    // Unmapped: no backing; mapped again (first fit gives the same pages): zeros in both views.
    CHECK(recomp_vm_free(g_ctx, va, KB(64)) == 0);
    CHECK(backing(va, KB(64), &n) == NULL || n == 0);
    const uint64_t va2 = map_flex(KB(64));
    uint8_t *h2 = backing(va2, KB(64), &n);
    CHECK(n == KB(64));
    bool zero = true;
    for (uint64_t i = 0; i < KB(64); i++) zero = zero && h2[i] == 0 && g_ctx->mem_base[va2 + i] == 0;
    CHECK(zero != negative);

    // Unmapping the middle of a mapping frees only the middle.
    const uint64_t va3 = map_flex(KB(48));
    memset(g_ctx->mem_base + va3, 0x31, KB(48));
    CHECK(recomp_vm_free(g_ctx, va3 + KB(16), KB(16)) == 0);
    CHECK(backing(va3, KB(48), &n) && n == KB(16));
    CHECK(backing(va3 + KB(16), KB(16), &n) == NULL || n == 0);
    uint8_t *tail = backing(va3 + KB(32), KB(16), &n);
    CHECK(tail && n == KB(16) && tail[0] == 0x31 && tail[KB(16) - 1] == 0x31);
}

static int count_backing_maps(void) {
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f) return -1;
    char line[512];
    int c = 0;
    while (fgets(line, sizeof line, f)) c += strstr(line, "ps4-phys") != NULL;
    fclose(f);
    return c;
}

static void test_pool(void) {
    void *res = NULL;
    CHECK(sceKernelMemoryPoolReserve(g_ctx, NULL, MB(4), MB(2), 0, &res) == 0);
    const uint64_t pv = (uint64_t)res;
    uint64_t n = 0;
    // Nothing in the pool yet.
    CHECK((uint32_t)sceKernelMemoryPoolCommit(g_ctx, res, KB(64), 0, 3, 0) == 0x8002000c);

    off_t p1 = -1, p2 = -1;
    CHECK(sceKernelMemoryPoolExpand(g_ctx, 0, 0x150000000LL, KB(128), KB(64), &p1) == 0);
    const uint64_t gap = alloc_dmem(KB(64), KB(64)); // keeps the next pool range apart
    CHECK(gap == (uint64_t)p1 + KB(128));
    CHECK(sceKernelMemoryPoolExpand(g_ctx, 0, 0x150000000LL, KB(128), KB(64), &p2) == 0);
    CHECK((uint64_t)p2 == gap + KB(64));

    // Too much: ENOMEM and nothing left mapped.
    CHECK((uint32_t)sceKernelMemoryPoolCommit(g_ctx, res, KB(320), 0, 3, 0) == 0x8002000c);
    CHECK(backing(pv, KB(320), &n) == NULL || n == 0);

    // A commit over both ranges: two physical pieces.
    CHECK(sceKernelMemoryPoolCommit(g_ctx, res, KB(192), 0, 3, 0) == 0);
    uint8_t *a = backing(pv, KB(192), &n);
    CHECK(a && n == KB(128));
    uint8_t *b = backing(pv + KB(128), KB(64), &n);
    CHECK(b && n == KB(64) && b == a + KB(192)); // p2 lies 192 KiB above p1 in the view
    memset(g_ctx->mem_base + pv, 0x66, KB(192));
    CHECK(a[KB(127)] == 0x66 && b[KB(63)] == 0x66);

    // Decommit returns the pages unchanged; the next commit gets them back.
    CHECK(sceKernelMemoryPoolDecommit(g_ctx, res, KB(192), 0) == 0);
    CHECK(backing(pv, KB(192), &n) == NULL || n == 0);
    CHECK(sceKernelMemoryPoolCommit(g_ctx, (void *)(pv + MB(1)), KB(64), 0, 3, 0) == 0);
    uint8_t *c = backing(pv + MB(1), KB(64), &n);
    CHECK(c == a && n == KB(64) && c[0] == 0x66);
    CHECK(sceKernelMemoryPoolDecommit(g_ctx, (void *)(pv + MB(1)), KB(64), 0) == 0);

#if defined(__linux__)
    // Sixteen 16 KiB commits next to each other: pieces that follow in the pool and in the guest
    // merge into one host mapping, so a pool does not use a mapping per commit.
    const int before = count_backing_maps();
    for (int i = 0; i < 16; i++) CHECK(sceKernelMemoryPoolCommit(g_ctx, (void *)(pv + MB(2) + KB(16) * i), KB(16), 0, 3, 0) == 0);
    const int after = count_backing_maps();
    printf("backing mappings: %d before, %d after 16 commits\n", before, after);
    CHECK(before >= 0 && after - before <= 2);
    CHECK(sceKernelMemoryPoolDecommit(g_ctx, (void *)(pv + MB(2)), KB(256), 0) == 0);
#endif

    // Released pool memory leaves the pool: only the second range is left.
    CHECK(sceKernelReleaseDirectMemory(g_ctx, p1, KB(128)) == 0);
    CHECK((uint32_t)sceKernelMemoryPoolCommit(g_ctx, res, KB(192), 0, 3, 0) == 0x8002000c);
    CHECK(sceKernelMemoryPoolCommit(g_ctx, res, KB(128), 0, 3, 0) == 0);
    CHECK(backing(pv, KB(128), &n) == b && n == KB(128));
}

static void test_direct(void) {
    const uint64_t phys = alloc_dmem(KB(64), KB(64));
    const uint64_t va1 = map_dmem(phys, KB(64)), va2 = map_dmem(phys, KB(64));
    uint64_t n1 = 0, n2 = 0;
    uint8_t *h1 = backing(va1 + KB(8), KB(8), &n1), *h2 = backing(va2 + KB(8), KB(8), &n2);
    CHECK(h1 && h1 == h2 && n1 == KB(8) && n2 == KB(8));
    g_ctx->mem_base[va1 + KB(8)] = 9;
    CHECK(h1[0] == 9 && g_ctx->mem_base[va2 + KB(8)] == 9);
}

static void test_query(void) {
    OrbisKernelVirtualQueryInfo q;
    CHECK(sizeof(q) == 72);

    void *res = NULL;
    CHECK(sceKernelReserveVirtualRange(g_ctx, &res, KB(256), 0, KB(256)) == 0);
    memset(&q, 0xcc, sizeof(q));
    CHECK(sceKernelVirtualQuery(g_ctx, res, 0, &q, sizeof(q)) == 0);
    CHECK(q.start == res && (uint64_t)q.end == (uint64_t)res + KB(256));
    CHECK(!q.isCommitted && !q.isDirectMemory && !q.isFlexibleMemory && q.prot == 0 && q.offset == 0);
    CHECK(strcmp(q.name, "reserved") == 0);

    alloc_dmem(MB(2), KB(64)); // the mapping's offset is then not 0
    const uint64_t phys = alloc_dmem(MB(1), KB(64));
    CHECK(phys == MB(2));
    const uint64_t va = map_dmem(phys, MB(1));
    CHECK(sceKernelVirtualQuery(g_ctx, (void *)(va + KB(48)), 0, &q, sizeof(q)) == 0);
    CHECK(q.isDirectMemory && q.isCommitted && !q.isFlexibleMemory);
    CHECK((uint64_t)q.start == va && (uint64_t)q.end == va + MB(1) && (uint64_t)q.offset == phys);
    CHECK(q.memoryType == 0);

    void *flex = NULL;
    CHECK(sceKernelMapNamedFlexibleMemory(g_ctx, &flex, KB(64), 3, 0, "flex") == 0);
    CHECK(sceKernelVirtualQuery(g_ctx, flex, 0, &q, sizeof(q)) == 0);
    CHECK(q.isFlexibleMemory && q.isCommitted && !q.isDirectMemory && q.prot == 3);

    // Below every mapping: EACCES, or the first mapping with flags bit 0.
    CHECK((uint32_t)sceKernelVirtualQuery(g_ctx, (void *)0x10000, 0, &q, sizeof(q)) == 0x8002000d);
    CHECK(sceKernelVirtualQuery(g_ctx, (void *)0x10000, 1, &q, sizeof(q)) == 0);
    CHECK(q.start == res && !q.isCommitted);
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    g_ctx = (GuestContext *)calloc(1, sizeof(GuestContext));
    g_ctx->mem_size = 1ULL << 36;
    g_ctx->mem_base = mmap(NULL, g_ctx->mem_size, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
    CHECK(g_ctx->mem_base != MAP_FAILED);
    pthread_mutex_init(&g_ctx->vm_mutex, NULL);
    CHECK(ps4_direct_mem_init() == 0);
    if (strcmp(argv[1], "release") == 0) {
        test_release();
    } else if (strcmp(argv[1], "query") == 0) {
        test_query();
    } else if (strcmp(argv[1], "flexible") == 0) {
        test_flexible(false);
    } else if (strcmp(argv[1], "pool") == 0) {
        test_pool();
    } else if (strcmp(argv[1], "direct") == 0) {
        test_direct();
    } else if (strcmp(argv[1], "negative") == 0) {
        test_flexible(true);
    } else {
        return 2;
    }
    printf("PASS %s\n", argv[1]);
    return 0;
}
