#include "ps4_direct_mem.h"
#include "ps4_hitch.h"
#include "ps4_guest_fault.h"
#include "ps4_kernel_sys.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <errno.h>
#include <sys/mman.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

typedef struct DirectMemBlock {
    off_t phys_offset;
    size_t size;
    int is_free;
    int memory_type;
    uint64_t mapped_guest_vaddr;
    struct DirectMemBlock *next;
    struct DirectMemBlock *prev;
} DirectMemBlock;

static DirectMemBlock *g_direct_blocks = NULL;
static pthread_mutex_t g_direct_mutex = PTHREAD_MUTEX_INITIALIZER;

// ---------------------------------------------------------------------------------
// Physical backing for direct memory. Every direct-memory page lives at
// physAddr of a lazily committed host object: on macOS the region at g_phys_base, on Linux
// the memory file g_phys_fd. sceKernelMapDirectMemory aliases guest virtual ranges onto it
// (macOS: mach_vm_remap, shared; Linux: a shared mapping of the file), so the same physical
// pages can be mapped at several guest addresses, unmapped and re-mapped elsewhere
// with their contents intact (Naughty Dog's memory linearizer relies on this).
// ---------------------------------------------------------------------------------
// Flexible memory and committed pool memory have physical pages too, so that every guest page the
// GPU can use has a host view the guest view's protection does not affect (ps4_guest_backing):
// flexible memory from its own region of the backing (PS4_PHYS_FLEXIBLE_BASE), freed when it is
// unmapped; pool commits from the direct memory sceKernelMemoryPoolExpand gave the pool, returned
// to the pool on decommit, as shadPS4's MemoryManager::PoolCommit and PoolDecommit.
enum { DM_DIRECT, DM_FLEXIBLE, DM_POOL };

typedef struct DirectMapping {
    uint64_t vaddr;
    uint64_t size;
    uint64_t phys;
    int kind; // DM_*
    struct DirectMapping *next;
} DirectMapping;

static DirectMapping *g_dmaps = NULL; // protected by g_direct_mutex
// g_dmaps sorted by vaddr (the mappings do not overlap), for the lookups of every GPU read of
// guest memory (ps4_guest_backing). Rebuilt on the first lookup after g_dmaps changes
// (dmap_changed). Under g_direct_mutex.
static DirectMapping **g_dmap_index = NULL;
static size_t g_dmap_index_len, g_dmap_index_cap;
static bool g_dmap_index_valid;

static void dmap_changed(void) { g_dmap_index_valid = false; }

static int dmap_cmp(const void *a, const void *b) {
    const uint64_t x = (*(DirectMapping *const *)a)->vaddr, y = (*(DirectMapping *const *)b)->vaddr;
    return x < y ? -1 : x > y;
}

// The mapping that contains guest address `addr`, or NULL. Caller holds g_direct_mutex.
static DirectMapping *dmap_find(uint64_t addr) {
    if (!g_dmap_index_valid) {
        size_t n = 0;
        for (DirectMapping *m = g_dmaps; m; m = m->next) n++;
        if (n > g_dmap_index_cap) {
            size_t cap = g_dmap_index_cap ? g_dmap_index_cap : 256;
            while (cap < n) cap *= 2;
            DirectMapping **grown = (DirectMapping **)realloc(g_dmap_index, cap * sizeof *grown);
            if (!grown) {
                // Out of memory for the index: search the list.
                for (DirectMapping *m = g_dmaps; m; m = m->next)
                    if (addr >= m->vaddr && addr < m->vaddr + m->size) return m;
                return NULL;
            }
            g_dmap_index = grown;
            g_dmap_index_cap = cap;
        }
        n = 0;
        for (DirectMapping *m = g_dmaps; m; m = m->next) g_dmap_index[n++] = m;
        qsort(g_dmap_index, n, sizeof *g_dmap_index, dmap_cmp);
        static bool overlap_reported;
        for (size_t i = 1; i < n && !overlap_reported; i++) {
            const DirectMapping *prev = g_dmap_index[i - 1];
            if (prev->vaddr + prev->size > g_dmap_index[i]->vaddr) {
                fprintf(stderr, "[ps4-mem] ERROR: direct mappings overlap at 0x%llx\n",
                        (unsigned long long)g_dmap_index[i]->vaddr);
                overlap_reported = true;
            }
        }
        g_dmap_index_len = n;
        g_dmap_index_valid = true;
    }
    // The last mapping that starts at or below addr.
    size_t lo = 0, hi = g_dmap_index_len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (g_dmap_index[mid]->vaddr <= addr) lo = mid + 1;
        else hi = mid;
    }
    if (lo == 0) return NULL;
    DirectMapping *m = g_dmap_index[lo - 1];
    return addr < m->vaddr + m->size ? m : NULL;
}
// Free and used physical ranges of flexible memory, and the pool's: the ranges
// sceKernelMemoryPoolExpand added, free or committed. Same block lists as g_direct_blocks, under
// g_direct_mutex.
static DirectMemBlock *g_flex_blocks = NULL;
static DirectMemBlock *g_pool_blocks = NULL;
#if defined(__APPLE__)
static uint8_t *g_phys_base = NULL;
#else
static int g_phys_fd = -1;
#endif
static size_t g_phys_size = 0;
// The host view of the whole backing: on macOS the region itself, on Linux a second shared mapping
// of the memory file. Nothing ever protects it.
static uint8_t *g_phys_view = NULL;

// ---- Physical block lists (g_direct_blocks, g_flex_blocks, g_pool_blocks). Blocks are kept in
// address order; a list may have gaps (the pool's). Callers hold g_direct_mutex.

// Splits the block holding phys at phys, so that a block starts there. False when out of memory.
static bool blk_split_at(DirectMemBlock **head, off_t phys) {
    for (DirectMemBlock *b = *head; b; b = b->next) {
        if (phys <= b->phys_offset || phys >= b->phys_offset + (off_t)b->size) continue;
        DirectMemBlock *tail = (DirectMemBlock *)calloc(1, sizeof(*tail));
        if (!tail) return false;
        *tail = *b;
        tail->phys_offset = phys;
        tail->size = b->size - (size_t)(phys - b->phys_offset);
        tail->prev = b;
        if (b->next) b->next->prev = tail;
        b->next = tail;
        b->size -= tail->size;
        return true;
    }
    return true;
}

// Merges neighbouring free blocks that touch.
static void blk_coalesce(DirectMemBlock **head) {
    for (DirectMemBlock *b = *head; b && b->next;) {
        DirectMemBlock *next = b->next;
        if (b->is_free && next->is_free && b->phys_offset + (off_t)b->size == next->phys_offset) {
            b->size += next->size;
            b->next = next->next;
            if (next->next) next->next->prev = b;
            free(next);
        } else {
            b = next;
        }
    }
}

// First fit of `len` bytes aligned to `align` (a power of two) inside [from, to). The block is
// returned allocated; NULL when nothing fits or memory for the split is unavailable.
static DirectMemBlock *blk_alloc(DirectMemBlock **head, size_t from_, size_t to, size_t len, size_t align) {
    DirectMemBlock *best = NULL;
    size_t alloc_start = 0;
    for (DirectMemBlock *curr = *head; curr; curr = curr->next) {
        if (!curr->is_free) continue;
        const size_t block_start = (size_t)curr->phys_offset, block_end = block_start + curr->size;
        const size_t from = block_start > from_ ? block_start : from_;
        const size_t start = (from + align - 1) & ~(align - 1);
        if (start < from || start + len > block_end) continue;
        if (start + len > to) break; // blocks are in address order
        best = curr;
        alloc_start = start;
        break;
    }
    if (!best) return NULL;
    // Bookkeeping for the split: a leading free block and a trailing one, made before any change.
    const size_t front_pad = alloc_start - (size_t)best->phys_offset;
    DirectMemBlock *pad_block = front_pad ? (DirectMemBlock *)calloc(1, sizeof(DirectMemBlock)) : NULL;
    DirectMemBlock *tail = best->size - front_pad > len ? (DirectMemBlock *)calloc(1, sizeof(DirectMemBlock)) : NULL;
    if ((front_pad && !pad_block) || (best->size - front_pad > len && !tail)) {
        free(pad_block);
        free(tail);
        return NULL;
    }
    if (pad_block) {
        pad_block->phys_offset = best->phys_offset;
        pad_block->size = front_pad;
        pad_block->is_free = 1;
        pad_block->prev = best->prev;
        pad_block->next = best;
        if (best->prev) best->prev->next = pad_block;
        else *head = pad_block;
        best->prev = pad_block;
        best->phys_offset = (off_t)alloc_start;
        best->size -= front_pad;
    }
    if (tail) {
        tail->phys_offset = best->phys_offset + (off_t)len;
        tail->size = best->size - len;
        tail->is_free = 1;
        tail->prev = best;
        tail->next = best->next;
        if (best->next) best->next->prev = tail;
        best->next = tail;
        best->size = len;
    }
    best->is_free = 0;
    return best;
}

// Allocates from the first free block as much of `max_len` as it holds (16 KiB pages), for
// commits that may take several physical pieces. NULL when the list has nothing free.
static DirectMemBlock *blk_alloc_upto(DirectMemBlock **head, size_t max_len) {
    for (DirectMemBlock *b = *head; b; b = b->next) {
        if (!b->is_free || b->size < 16384) continue;
        size_t take = b->size < max_len ? b->size : max_len;
        take &= ~(size_t)0x3fff;
        return blk_alloc(head, (size_t)b->phys_offset, (size_t)b->phys_offset + take, take, 16384);
    }
    return NULL;
}

// Marks the allocated parts of [start, end) free. False when out of memory.
static bool blk_free_range(DirectMemBlock **head, off_t start, off_t end) {
    if (!blk_split_at(head, start) || !blk_split_at(head, end)) return false;
    for (DirectMemBlock *b = *head; b; b = b->next) {
        if (b->phys_offset >= start && b->phys_offset < end) {
            b->is_free = 1;
            b->mapped_guest_vaddr = 0;
        }
    }
    blk_coalesce(head);
    return true;
}

// Adds [start, start + len) as a free block. False when out of memory.
static bool blk_insert_free(DirectMemBlock **head, off_t start, size_t len) {
    DirectMemBlock *n = (DirectMemBlock *)calloc(1, sizeof(*n));
    if (!n) return false;
    n->phys_offset = start;
    n->size = len;
    n->is_free = 1;
    DirectMemBlock *prev = NULL, *at = *head;
    while (at && at->phys_offset < start) {
        prev = at;
        at = at->next;
    }
    n->prev = prev;
    n->next = at;
    if (prev) prev->next = n;
    else *head = n;
    if (at) at->prev = n;
    blk_coalesce(head);
    return true;
}

// Removes [start, end) from the list. False when out of memory.
static bool blk_cut_range(DirectMemBlock **head, off_t start, off_t end) {
    if (!blk_split_at(head, start) || !blk_split_at(head, end)) return false;
    for (DirectMemBlock *b = *head; b;) {
        DirectMemBlock *next = b->next;
        if (b->phys_offset >= start && b->phys_offset < end) {
            if (b->prev) b->prev->next = next;
            else *head = next;
            if (next) next->prev = b->prev;
            free(b);
        }
        b = next;
    }
    return true;
}

static void blk_free_list(DirectMemBlock **head) {
    while (*head) {
        DirectMemBlock *next = (*head)->next;
        free(*head);
        *head = next;
    }
}

// Gives the pages of physical [phys, phys + len) back to the host; they read as zeros when used
// again (madvise(MADV_DONTNEED) does not free them on macOS; on Linux a hole punched in the memory
// file does). No guest range may map them any more.
static void phys_drop(uint64_t phys, uint64_t len) {
#if defined(__APPLE__)
    if (g_phys_base && phys + len <= g_phys_size &&
        mmap(g_phys_base + phys, len, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_ANON | MAP_PRIVATE, -1, 0) == MAP_FAILED)
#else
    if (g_phys_fd >= 0 && phys + len <= g_phys_size &&
        fallocate(g_phys_fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, (off_t)phys, (off_t)len) != 0)
#endif
        fprintf(stderr, "[ps4-mem] ERROR: cannot release physical memory 0x%llx+0x%llx: %d\n",
                (unsigned long long)phys, (unsigned long long)len, errno);
}

// Whether direct memory is backed by aliasable physical pages.
static bool dm_phys_ready(void) {
#if defined(__APPLE__)
    return g_phys_base != NULL;
#else
    return g_phys_fd >= 0;
#endif
}

void ps4_gnm_guest_remapped(uint64_t addr, uint64_t size) __attribute__((weak));

static void dm_phys_init(void) {
    if (dm_phys_ready() || getenv("PS4_NO_PHYS_ALIAS")) return;
    size_t sz = PS4_PHYS_SIZE; // virtual only; pages are committed on first touch
#if defined(__APPLE__)
    void *p = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (p == MAP_FAILED) {
        fprintf(stderr, "[ps4-mem] WARNING: cannot reserve physical backing (%d); direct memory aliasing disabled\n", errno);
        return;
    }
    g_phys_base = (uint8_t *)p;
    g_phys_view = g_phys_base;
#else
    // A sparse memory file: no address space and no memory until pages are touched.
    const int fd = memfd_create("ps4-phys", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)sz) != 0) {
        fprintf(stderr, "[ps4-mem] WARNING: cannot create physical backing (%d); direct memory aliasing disabled\n", errno);
        if (fd >= 0) close(fd);
        return;
    }
    void *view = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (view == MAP_FAILED) {
        fprintf(stderr, "[ps4-mem] WARNING: cannot map the physical backing (%d); direct memory aliasing disabled\n", errno);
        close(fd);
        return;
    }
    g_phys_fd = fd;
    g_phys_view = (uint8_t *)view;
#endif
    g_phys_size = sz;
}

// Map guest [vaddr, vaddr+len) onto physical [phys, phys+len). Caller holds g_direct_mutex.
static int dm_alias(GuestContext *ctx, uint64_t vaddr, uint64_t phys, size_t len, int kind) {
#if defined(__APPLE__)
    GuestContext *proc = ctx->process_ctx ? ctx->process_ctx : ctx;
    if (!g_phys_base || ((vaddr | phys | len) & 0x3fffULL) || phys + len > g_phys_size ||
        vaddr + len > proc->mem_size)
        return -1;
    mach_vm_address_t target = (mach_vm_address_t)(uintptr_t)(proc->mem_base + vaddr);
    vm_prot_t cur = 0, max = 0;
    kern_return_t kr;
    PS4_HITCH_TIMED(PS4_HITCH_VM, kr = mach_vm_remap(mach_task_self(), &target, len, 0,
                                                     VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
                                                     (mach_vm_address_t)(uintptr_t)(g_phys_base + phys), FALSE,
                                                     &cur, &max, VM_INHERIT_SHARE));
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "[ps4-mem] mach_vm_remap(va=0x%llx phys=0x%llx len=0x%zx) failed: %d\n",
                (unsigned long long)vaddr, (unsigned long long)phys, len, kr);
        return -1;
    }
    DirectMapping *m = (DirectMapping *)calloc(1, sizeof(*m));
    if (m) {
        m->vaddr = vaddr;
        m->size = len;
        m->phys = phys;
        m->kind = kind;
        m->next = g_dmaps;
        g_dmaps = m;
        dmap_changed();
    }
    if (ps4_gnm_guest_remapped) ps4_gnm_guest_remapped(vaddr, len);
    return 0;
#else
    GuestContext *proc = ctx->process_ctx ? ctx->process_ctx : ctx;
    if (g_phys_fd < 0 || ((vaddr | phys | len) & 0x3fffULL) || phys + len > g_phys_size || vaddr + len > proc->mem_size)
        return -1;
    void *p;
    PS4_HITCH_TIMED(PS4_HITCH_VM, p = mmap(proc->mem_base + vaddr, len, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED,
                                           g_phys_fd, (off_t)phys));
    if (p == MAP_FAILED) {
        fprintf(stderr, "[ps4-mem] mmap(va=0x%llx phys=0x%llx len=0x%zx) of the physical backing failed: %d\n",
                (unsigned long long)vaddr, (unsigned long long)phys, len, errno);
        return -1;
    }
    DirectMapping *m = (DirectMapping *)calloc(1, sizeof(*m));
    if (m) {
        m->vaddr = vaddr;
        m->size = len;
        m->phys = phys;
        m->kind = kind;
        m->next = g_dmaps;
        g_dmaps = m;
        dmap_changed();
    }
    if (ps4_gnm_guest_remapped) ps4_gnm_guest_remapped(vaddr, len);
    return 0;
#endif
}

// Called by recomp_vm_free (without vm_mutex held): detach guest [addr, addr+size) from
// physical memory so the virtual range no longer aliases it.
void ps4_direct_mem_on_unmap(GuestContext *ctx, uint64_t addr, size_t size) {
    if (!ctx || size == 0) return;
    GuestContext *proc = ctx->process_ctx ? ctx->process_ctx : ctx;
    uint64_t end = addr + size;
    pthread_mutex_lock(&g_direct_mutex);
    dmap_changed();
    DirectMapping **pp = &g_dmaps;
    while (*pp) {
        DirectMapping *m = *pp;
        uint64_t mend = m->vaddr + m->size;
        if (m->vaddr >= end || mend <= addr) { pp = &m->next; continue; }
        uint64_t ostart = m->vaddr > addr ? m->vaddr : addr;
        uint64_t oend = mend < end ? mend : end;
        // Replace the overlap with fresh private zero pages.
        PS4_HITCH_TIMED(PS4_HITCH_VM, mmap(proc->mem_base + ostart, oend - ostart, PROT_READ | PROT_WRITE,
                                           MAP_FIXED | MAP_ANON | MAP_PRIVATE, -1, 0));
        if (ps4_gnm_guest_remapped) ps4_gnm_guest_remapped(ostart, oend - ostart);
        // Only the overlap's physical pages go back, and only now that no guest range maps them:
        // flexible memory to its free list, zeroed; pool memory to the pool, as it was.
        const uint64_t pstart = m->phys + (ostart - m->vaddr), pend = pstart + (oend - ostart);
        if (m->kind == DM_FLEXIBLE) {
            phys_drop(pstart, pend - pstart);
            if (!blk_free_range(&g_flex_blocks, (off_t)pstart, (off_t)pend))
                fprintf(stderr, "[ps4-mem] ERROR: out of memory freeing flexible memory 0x%llx\n",
                        (unsigned long long)pstart);
        } else if (m->kind == DM_POOL) {
            if (!blk_free_range(&g_pool_blocks, (off_t)pstart, (off_t)pend))
                fprintf(stderr, "[ps4-mem] ERROR: out of memory returning pool memory 0x%llx\n",
                        (unsigned long long)pstart);
        }
        if (ostart > m->vaddr && oend < mend) {
            DirectMapping *tail = (DirectMapping *)calloc(1, sizeof(*tail));
            if (tail) {
                tail->vaddr = oend;
                tail->size = mend - oend;
                tail->phys = m->phys + (oend - m->vaddr);
                tail->kind = m->kind;
                tail->next = m->next;
                m->next = tail;
            }
            m->size = ostart - m->vaddr;
            pp = &m->next;
        } else if (ostart > m->vaddr) {
            m->size = ostart - m->vaddr;
            pp = &m->next;
        } else if (oend < mend) {
            m->phys += oend - m->vaddr;
            m->size = mend - oend;
            m->vaddr = oend;
            pp = &m->next;
        } else {
            *pp = m->next;
            free(m);
        }
    }
    pthread_mutex_unlock(&g_direct_mutex);
}

// Physical address backing guest address `addr`, if it is mapped direct memory.
static bool dm_lookup(uint64_t addr, uint64_t *start, uint64_t *end, uint64_t *phys) {
    bool ok = false;
    pthread_mutex_lock(&g_direct_mutex);
    const DirectMapping *m = dmap_find(addr);
    if (m && m->kind == DM_DIRECT) {
        *start = m->vaddr;
        *end = m->vaddr + m->size;
        *phys = m->phys;
        ok = true;
    }
    pthread_mutex_unlock(&g_direct_mutex);
    return ok;
}
uint64_t ps4_guest_backing(uint64_t guest, uint64_t len, uint8_t **host) {
    uint64_t n = 0;
    pthread_mutex_lock(&g_direct_mutex);
    if (g_phys_view) {
        const DirectMapping *m = dmap_find(guest);
        if (m) {
            *host = g_phys_view + m->phys + (guest - m->vaddr);
            n = m->vaddr + m->size - guest;
            if (n > len) n = len;
        }
    }
    pthread_mutex_unlock(&g_direct_mutex);
    return n;
}

static int g_direct_inited = 0;
static size_t g_direct_size;       // set by ps4_direct_mem_configure
static bool g_direct_configured;  // ps4_direct_mem_configure ran

// Flexible memory of a process: its flexible_memory_size plus the base, or the default.
static uint64_t flexible_mem_size(int has_flex, uint64_t flex) {
    return has_flex ? flex + (PS4_MEM_FLEXIBLE_BASE_MIB << 20) : (PS4_MEM_FLEXIBLE_DEFAULT_MIB << 20);
}

uint64_t ps4_direct_mem_size_rule(uint32_t sdk, int neo, int has_flex, uint64_t flex, int ext1, int ext2) {
    const uint64_t mib = 1ULL << 20;
    uint64_t total = (neo ? PS4_MEM_TOTAL_NEO_MIB : PS4_MEM_TOTAL_MIB) * mib;
    const uint64_t flexible = flexible_mem_size(has_flex, flex);
    if (sdk >= PS4_MEM_SDK_EXTENDED_ALWAYS) {
        ext1 = 1;
        ext2 = 1;
    }
    if (neo && !ext1) total -= PS4_MEM_NO_EXTENDED_1_NEO_MIB * mib;
    if (!neo && !ext2) total -= PS4_MEM_NO_EXTENDED_2_BASE_MIB * mib;
    return flexible < total ? total - flexible : 0;
}

// PS4_DIRECT_MEM_SIZE=<n>[k|m|g]: an explicit size in place of the process's (not console behaviour).
static size_t direct_mem_size_override(void) {
    const char *env = getenv("PS4_DIRECT_MEM_SIZE");
    if (!env || !*env) return 0;
    char *end = NULL;
    unsigned long long val = strtoull(env, &end, 0);
    if (end && *end) {
        if (*end == 'g' || *end == 'G') val *= 1024ULL * 1024 * 1024;
        else if (*end == 'm' || *end == 'M') val *= 1024ULL * 1024;
        else if (*end == 'k' || *end == 'K') val *= 1024ULL;
    }
    return (size_t)val;
}

// Direct memory lies below the flexible region of the physical backing.
static size_t clamp_direct_size(size_t size) {
    if (size <= PS4_PHYS_FLEXIBLE_BASE) return size;
    fprintf(stderr, "[ps4-mem] ERROR: direct memory %zu MiB does not fit below the flexible region; %llu MiB\n",
            size >> 20, (unsigned long long)(PS4_PHYS_FLEXIBLE_BASE >> 20));
    return (size_t)PS4_PHYS_FLEXIBLE_BASE;
}

// The size before ps4_direct_mem_configure ran is the one of a process without parameters.
static size_t get_total_direct_mem_size(void) {
    if (g_direct_configured) return g_direct_size;
    size_t over = direct_mem_size_override();
    if (over) return clamp_direct_size(over);
    return (size_t)ps4_direct_mem_size_rule(0, sceKernelIsNeoMode() != 0, 0, 0, 0, 0);
}

// Reads `n` bytes of guest memory at `addr` into `out`; false when the range is outside it.
static bool guest_read(const GuestContext *proc, uint64_t addr, void *out, size_t n) {
    if (!proc || !proc->mem_base || addr == 0 || addr > proc->mem_size || n > proc->mem_size - addr) return false;
    memcpy(out, proc->mem_base + addr, n);
    return true;
}

void ps4_direct_mem_configure(GuestContext *ctx, uint64_t proc_param_addr) {
    const GuestContext *proc = ctx ? (ctx->process_ctx ? ctx->process_ctx : ctx) : NULL;
    uint64_t pp_size = 0, sdk = 0, mp_addr = 0, mp_size = 0, flex_ptr = 0, flex = 0, ext1_ptr = 0, ext2_ptr = 0;
    uint8_t ext1 = 0, ext2 = 0;
    int has_flex = 0;
    if (guest_read(proc, proc_param_addr, &pp_size, 8)) {
        if (pp_size >= 0x18) guest_read(proc, proc_param_addr + 0x10, &sdk, 8);
        if (pp_size >= 0x48) guest_read(proc, proc_param_addr + 0x40, &mp_addr, 8);
    }
    if (guest_read(proc, mp_addr, &mp_size, 8)) {
        if (mp_size >= 0x18 && guest_read(proc, mp_addr + 0x10, &flex_ptr, 8))
            has_flex = guest_read(proc, flex_ptr, &flex, 8);
        if (mp_size >= 0x20 && guest_read(proc, mp_addr + 0x18, &ext1_ptr, 8)) guest_read(proc, ext1_ptr, &ext1, 1);
        if (mp_size >= 0x30 && guest_read(proc, mp_addr + 0x28, &ext2_ptr, 8)) guest_read(proc, ext2_ptr, &ext2, 1);
    }
    const int neo = sceKernelIsNeoMode() != 0;
    const int sdk_ext = (uint32_t)sdk >= PS4_MEM_SDK_EXTENDED_ALWAYS;
    const int use_ext1 = sdk_ext || ext1 != 0, use_ext2 = sdk_ext || ext2 != 0;
    const uint64_t size = ps4_direct_mem_size_rule((uint32_t)sdk, neo, has_flex, flex, ext1 != 0, ext2 != 0);
    const uint64_t flexible = flexible_mem_size(has_flex, flex);
    printf("[ps4-mem] direct memory %llu MiB (sdk 0x%llx, flexible %llu MiB, ext1 %d, ext2 %d)\n",
           (unsigned long long)(size >> 20), (unsigned long long)sdk, (unsigned long long)(flexible >> 20), use_ext1,
           use_ext2);
    size_t total = (size_t)size;
    const size_t over = direct_mem_size_override();
    if (over) {
        printf("[ps4-mem] PS4_DIRECT_MEM_SIZE: direct memory %zu MiB instead (not console behaviour)\n", over >> 20);
        total = clamp_direct_size(over);
    }
    fflush(stdout);

    pthread_mutex_lock(&g_direct_mutex);
    const size_t old_total = get_total_direct_mem_size();
    if (g_direct_inited && total != old_total) {
        // Direct memory already exists: resize its free end, as the kernel does when it sets up
        // the process's regions. When the end is in use, the size stays what the blocks cover.
        DirectMemBlock *last = g_direct_blocks;
        while (last && last->next) last = last->next;
        if (last && last->is_free && (size_t)last->phys_offset + last->size == old_total &&
            (total > old_total || last->size >= old_total - total)) {
            last->size = total - (size_t)last->phys_offset;
        } else {
            fprintf(stderr, "[ps4-mem] ERROR: cannot resize direct memory from %zu to %zu MiB: its end is in use\n",
                    old_total >> 20, total >> 20);
            total = old_total;
        }
    }
    g_direct_size = total;
    g_direct_configured = true;
    pthread_mutex_unlock(&g_direct_mutex);
}

int ps4_direct_mem_init(void) {
    pthread_mutex_lock(&g_direct_mutex);
    if (!g_direct_inited) {
        g_direct_blocks = (DirectMemBlock *)calloc(1, sizeof(DirectMemBlock));
        if (!g_direct_blocks) {
            pthread_mutex_unlock(&g_direct_mutex);
            return -1;
        }
        g_direct_blocks->phys_offset = 0;
        g_direct_blocks->size = get_total_direct_mem_size();
        g_direct_blocks->is_free = 1;
        g_direct_blocks->mapped_guest_vaddr = 0;
        g_direct_blocks->next = NULL;
        g_direct_blocks->prev = NULL;
        g_direct_inited = 1;
        dm_phys_init();
        if (!g_flex_blocks) blk_insert_free(&g_flex_blocks, (off_t)PS4_PHYS_FLEXIBLE_BASE, PS4_PHYS_SIZE - PS4_PHYS_FLEXIBLE_BASE);
    }
    pthread_mutex_unlock(&g_direct_mutex);
    return 0;
}

void ps4_direct_mem_destroy(void) {
    pthread_mutex_lock(&g_direct_mutex);
    DirectMemBlock *curr = g_direct_blocks;
    while (curr) {
        DirectMemBlock *next = curr->next;
        free(curr);
        curr = next;
    }
    g_direct_blocks = NULL;
    blk_free_list(&g_flex_blocks);
    blk_free_list(&g_pool_blocks);
    g_direct_inited = 0;
    pthread_mutex_unlock(&g_direct_mutex);
}

size_t sceKernelGetDirectMemorySize(void) {
    return get_total_direct_mem_size();
}

size_t sceKernelAvailableDirectMemorySize(void) {
    ps4_direct_mem_init();
    pthread_mutex_lock(&g_direct_mutex);
    size_t free_total = 0;
    DirectMemBlock *curr = g_direct_blocks;
    while (curr) {
        if (curr->is_free) {
            free_total += curr->size;
        }
        curr = curr->next;
    }
    pthread_mutex_unlock(&g_direct_mutex);
    return free_total;
}

// Direct memory covers [0, sceKernelGetDirectMemorySize()) and never grows. An allocation is the
// lowest aligned range of `length` bytes in a free block within [searchStart, searchEnd), as in
// shadPS4's MemoryManager::Allocate. Errors as shadPS4's sceKernelAllocateDirectMemory: EINVAL for
// a negative bound, EAGAIN for a range smaller than the length or when nothing fits.
int sceKernelAllocateDirectMemory(off_t searchStart, off_t searchEnd, size_t length, size_t alignment, int type, off_t *physAddrOut) {
    (void)type;
    printf("[ps4-mem] sceKernelAllocateDirectMemory: start=0x%llx end=0x%llx len=%zu (%.2f MB) align=%zu type=%d\n",
           (unsigned long long)searchStart, (unsigned long long)searchEnd, length, (double)length / (1024.0 * 1024.0), alignment, type);
    fflush(stdout);

    if (!physAddrOut || length == 0 || searchStart < 0 || searchEnd < 0) return 0x80020016; // ORBIS_KERNEL_ERROR_EINVAL
    // The PS4 page is 16 KiB, and physical aliasing (dm_alias) maps whole 16 KiB pages.
    if (alignment < 16384) alignment = 16384;
    const size_t aligned_len = (length + alignment - 1) & ~(alignment - 1);
    if (searchEnd <= searchStart || (size_t)(searchEnd - searchStart) < aligned_len)
        return 0x80020023; // ORBIS_KERNEL_ERROR_EAGAIN

    ps4_direct_mem_init();

    pthread_mutex_lock(&g_direct_mutex);
    DirectMemBlock *best = blk_alloc(&g_direct_blocks, (size_t)searchStart, (size_t)searchEnd, aligned_len, alignment);
    if (!best) {
        pthread_mutex_unlock(&g_direct_mutex);
        fprintf(stderr, "[ps4-mem] sceKernelAllocateDirectMemory: no free %zu MiB in [0x%llx, 0x%llx) of %zu MiB\n",
                aligned_len >> 20, (unsigned long long)searchStart, (unsigned long long)searchEnd,
                get_total_direct_mem_size() >> 20);
        return 0x80020023; // ORBIS_KERNEL_ERROR_EAGAIN
    }

    best->memory_type = type;
    *physAddrOut = best->phys_offset;
    pthread_mutex_unlock(&g_direct_mutex);

    return 0;
}

int sceKernelMapDirectMemory(GuestContext *ctx, void **addrInOut, size_t length, int prot, int flags, off_t physAddr, size_t alignment) {
    if (!ctx || !addrInOut || length == 0) return 0x80020016; // ORBIS_KERNEL_ERROR_EINVAL
    // The PS4 page is 16 KiB, and physical aliasing (dm_alias) maps whole 16 KiB pages.
    if (alignment < 16384) alignment = 16384;
    // The length rounds to the 16 KiB page, not to the alignment: rounding it to the alignment (64 KiB by
    // default) made a fixed 16 KiB request replace 64 KiB and unmap live neighbouring pages. The alignment
    // only places non-fixed requests.
    size_t aligned_len = (length + 16383) & ~(size_t)16383;

    ps4_direct_mem_init();

    pthread_mutex_lock(&g_direct_mutex);
    DirectMemBlock *curr = g_direct_blocks;
    DirectMemBlock *found = NULL;
    while (curr) {
        // Any sub-range of an allocated block may be mapped (not only its start).
        if (!curr->is_free && physAddr >= curr->phys_offset &&
            (uint64_t)physAddr + length <= (uint64_t)curr->phys_offset + curr->size) {
            found = curr;
            break;
        }
        curr = curr->next;
    }

    if (!found) {
        fprintf(stderr, "[ps4-mem] ERROR: sceKernelMapDirectMemory: physAddr 0x%llx (len 0x%zx) not in an allocated block!\n", (unsigned long long)physAddr, length);
        pthread_mutex_unlock(&g_direct_mutex);
        return 0x80020016; // ORBIS_KERNEL_ERROR_EINVAL
    }

    uint64_t vaddr = (uint64_t)-1;
    // Check if fixed address was requested
    if (*addrInOut != NULL) {
        uint64_t req_vaddr = (uint64_t)*addrInOut;
        vaddr = recomp_vm_alloc_fixed(ctx, req_vaddr, aligned_len, prot, flags, "direct_mem");
    }

    // If no fixed address requested or fixed mapping failed, allocate dynamically with alignment (unless MAP_FIXED was required)
    if (vaddr == (uint64_t)-1 && !(flags & 0x10)) {
        vaddr = recomp_vm_alloc_named_aligned(ctx, aligned_len, alignment, prot, flags, "direct_mem");
    }

    if (vaddr == (uint64_t)-1 && *addrInOut != NULL && (flags & 0x10) && !(flags & 0x80)) {
        // MAP_FIXED without MAP_NO_OVERWRITE replaces what is mapped there, as on the console.
        // recomp_vm_free takes g_direct_mutex (ps4_direct_mem_on_unmap), so drop it, free the
        // range and map again once; MAP_NO_OVERWRITE on the retry keeps it from looping.
        pthread_mutex_unlock(&g_direct_mutex);
        if (recomp_vm_free(ctx, (uint64_t)*addrInOut, aligned_len) != 0) return 0x8002000c;
        return sceKernelMapDirectMemory(ctx, addrInOut, length, prot, flags | 0x80, physAddr, alignment);
    }

    if (vaddr == (uint64_t)-1) {
        fprintf(stderr, "[ps4-mem] ERROR: sceKernelMapDirectMemory failed to allocate VM extent! addr=0x%llx len=%zu align=%zu prot=0x%x flags=0x%x phys=0x%llx\n",
                (unsigned long long)(uintptr_t)*addrInOut, aligned_len, alignment, prot, flags, (unsigned long long)physAddr);
        pthread_mutex_unlock(&g_direct_mutex);
        return 0x8002000c; // ORBIS_KERNEL_ERROR_ENOMEM
    }

    found->mapped_guest_vaddr = vaddr;
    *addrInOut = (void *)vaddr;
    // PS4_TRACE_DMEM=1 logs every direct mapping (sceKernelBatchMap's too) and the guest code
    // that asked for it.
    static int trace = -1;
    if (trace < 0) trace = getenv("PS4_TRACE_DMEM") && getenv("PS4_TRACE_DMEM")[0] == '1';
    if (trace)
        fprintf(stderr, "[ps4-mem] direct mapping 0x%llx len 0x%zx phys 0x%llx prot 0x%x flags 0x%x, called from guest 0x%llx\n",
                (unsigned long long)vaddr, length, (unsigned long long)physAddr, prot, flags,
                (unsigned long long)*(uint64_t *)(ctx->mem_base + ctx->rsp));
    if (dm_alias(ctx, vaddr, (uint64_t)physAddr, (length + 0x3fffULL) & ~0x3fffULL, DM_DIRECT) != 0 && dm_phys_ready()) {
        fprintf(stderr, "[ps4-mem] WARNING: direct mapping 0x%llx (phys 0x%llx) is not physically aliased\n",
                (unsigned long long)vaddr, (unsigned long long)physAddr);
    }

    pthread_mutex_unlock(&g_direct_mutex);
    return 0;
}

// Releases direct memory [physAddr, physAddr + length), as shadPS4's DmemManager::Free: start
// and length must be 16 KiB aligned; the checked form fails with ENOENT unless the whole range
// is allocated. Every guest mapping of the range is unmapped first (UnmapPhysical), then the
// allocated parts of the range, and only those, become free; the rest of their blocks stays
// allocated.
static int dm_release(GuestContext *ctx, off_t physAddr, size_t length, bool checked) {
    if (physAddr < 0 || ((uint64_t)physAddr & 0x3fffULL) || (length & 0x3fffULL)) return 0x80020016; // EINVAL
    if (length == 0) return 0;
    ps4_direct_mem_init();
    const off_t start = physAddr, end = physAddr + (off_t)length;

    pthread_mutex_lock(&g_direct_mutex);
    if (checked) {
        off_t cursor = start;
        for (DirectMemBlock *b = g_direct_blocks; b && cursor < end; b = b->next) {
            const off_t bend = b->phys_offset + (off_t)b->size;
            if (bend <= cursor) continue;
            if (b->phys_offset > cursor || b->is_free) break;
            cursor = bend;
        }
        if (cursor < end) {
            pthread_mutex_unlock(&g_direct_mutex);
            return 0x80020002; // ENOENT
        }
    }
    // The guest ranges that map the physical range.
    size_t n = 0;
    for (DirectMapping *m = g_dmaps; m; m = m->next) {
        if (m->phys < (uint64_t)end && m->phys + m->size > (uint64_t)start) n++;
    }
    uint64_t (*unmap)[2] = n ? (uint64_t (*)[2])malloc(n * sizeof *unmap) : NULL;
    if (n && !unmap) {
        pthread_mutex_unlock(&g_direct_mutex);
        return 0x8002000c; // ENOMEM
    }
    size_t k = 0;
    for (DirectMapping *m = g_dmaps; m && k < n; m = m->next) {
        const uint64_t pstart = m->phys > (uint64_t)start ? m->phys : (uint64_t)start;
        const uint64_t pend = m->phys + m->size < (uint64_t)end ? m->phys + m->size : (uint64_t)end;
        if (pstart >= pend) continue;
        unmap[k][0] = m->vaddr + (pstart - m->phys);
        unmap[k][1] = pend - pstart;
        k++;
    }
    pthread_mutex_unlock(&g_direct_mutex);
    // recomp_vm_free detaches the aliasing (ps4_direct_mem_on_unmap takes g_direct_mutex).
    for (size_t i = 0; i < k; i++) {
        if (ctx) recomp_vm_free(ctx, unmap[i][0], (size_t)unmap[i][1]);
    }
    free(unmap);

    pthread_mutex_lock(&g_direct_mutex);
    if (!blk_split_at(&g_direct_blocks, start) || !blk_split_at(&g_direct_blocks, end)) {
        pthread_mutex_unlock(&g_direct_mutex);
        return 0x8002000c; // ENOMEM
    }
    for (DirectMemBlock *b = g_direct_blocks; b; b = b->next) {
        if (b->phys_offset >= start && b->phys_offset < end && !b->is_free) {
            phys_drop((uint64_t)b->phys_offset, b->size);
            b->is_free = 1;
            b->mapped_guest_vaddr = 0;
        }
    }
    blk_coalesce(&g_direct_blocks);
    // Released pool memory leaves the pool; its commits were unmapped above, which gave their
    // pieces back to the pool first.
    if (!blk_cut_range(&g_pool_blocks, start, end)) {
        pthread_mutex_unlock(&g_direct_mutex);
        return 0x8002000c; // ENOMEM
    }
    pthread_mutex_unlock(&g_direct_mutex);
    return 0;
}

int sceKernelReleaseDirectMemory(GuestContext *ctx, off_t physAddr, size_t length) {
    return dm_release(ctx, physAddr, length, false);
}

int sceKernelMapNamedFlexibleMemory(GuestContext *ctx, void **addrInOut, size_t length, int prot, int flags, const char *name) {
    printf("[ps4-mem] sceKernelMapNamedFlexibleMemory (%s): in=%p len=%zu (%.2f MB) prot=0x%x flags=0x%x\n",
           name ? name : "null", addrInOut ? *addrInOut : NULL, length, (double)length / (1024.0 * 1024.0), prot, flags);
    fflush(stdout);

    if (!ctx || !addrInOut || length == 0) return 0x80020016; // ORBIS_KERNEL_ERROR_EINVAL
    const char *tag = (name && *name) ? name : "flexible_mem";

    // In Orbis OS, flexible memory allocations are aligned to 64KB (0x10000)
    size_t alignment = 65536;
    // The length rounds to the 16 KiB page, not to the alignment: rounding it to the alignment (64 KiB by
    // default) made a fixed 16 KiB request replace 64 KiB and unmap live neighbouring pages. The alignment
    // only places non-fixed requests.
    size_t aligned_len = (length + 16383) & ~(size_t)16383;

    uint64_t vaddr = (uint64_t)-1;
    if (*addrInOut != NULL) {
        uint64_t req_vaddr = (uint64_t)*addrInOut;
        vaddr = recomp_vm_alloc_fixed(ctx, req_vaddr, aligned_len, prot, flags, tag);
        if (vaddr == (uint64_t)-1 && (flags & 0x10) && !(flags & 0x80) &&
            recomp_vm_free(ctx, req_vaddr, aligned_len) == 0) {
            // MAP_FIXED without MAP_NO_OVERWRITE replaces what is mapped there, as on the console.
            vaddr = recomp_vm_alloc_fixed(ctx, req_vaddr, aligned_len, prot, flags, tag);
        }
    }

    if (vaddr == (uint64_t)-1 && !(flags & 0x10)) {
        vaddr = recomp_vm_alloc_named_aligned(ctx, aligned_len, alignment, prot, flags, tag);
    }

    if (vaddr == (uint64_t)-1) {
        fprintf(stderr, "[vmm] sceKernelMapNamedFlexibleMemory FAILED: tag=%s, len=%zu (0x%zx), in_addr=%p\n",
                tag, length, length, *addrInOut);
        return 0x8002000c; // ORBIS_KERNEL_ERROR_ENOMEM
    }

    // Physical pages from the flexible region, so the memory has a host view (ps4_guest_backing).
    ps4_direct_mem_init();
    pthread_mutex_lock(&g_direct_mutex);
    if (dm_phys_ready()) {
        DirectMemBlock *b = blk_alloc(&g_flex_blocks, (size_t)PS4_PHYS_FLEXIBLE_BASE, (size_t)PS4_PHYS_SIZE, aligned_len, 16384);
        if (!b || dm_alias(ctx, vaddr, (uint64_t)b->phys_offset, aligned_len, DM_FLEXIBLE) != 0) {
            if (b) blk_free_range(&g_flex_blocks, b->phys_offset, b->phys_offset + (off_t)aligned_len);
            pthread_mutex_unlock(&g_direct_mutex);
            fprintf(stderr, "[ps4-mem] sceKernelMapNamedFlexibleMemory: no physical memory for %zu KiB\n", aligned_len >> 10);
            recomp_vm_free(ctx, vaddr, aligned_len);
            return 0x8002000c; // ORBIS_KERNEL_ERROR_ENOMEM
        }
        b->mapped_guest_vaddr = vaddr;
    }
    pthread_mutex_unlock(&g_direct_mutex);

    *addrInOut = (void *)vaddr;
    printf("[ps4-mem] sceKernelMapNamedFlexibleMemory SUCCESS: out=%p\n", (void *)vaddr);
    fflush(stdout);
    return 0;
}

int sceKernelMapFlexibleMemory(GuestContext *ctx, void **addrInOut, size_t length, int prot, int flags) {
    return sceKernelMapNamedFlexibleMemory(ctx, addrInOut, length, prot, flags, "flexible_mem");
}

int sceKernelReserveVirtualRange(GuestContext *ctx, void **addrInOut, size_t length, int flags, size_t alignment) {
    printf("[ps4-mem] sceKernelReserveVirtualRange: in=%p len=%zu (%.2f MB) flags=0x%x align=%zu\n",
           addrInOut ? *addrInOut : NULL, length, (double)length / (1024.0 * 1024.0), flags, alignment);
    fflush(stdout);

    if (!ctx || !addrInOut || length == 0) return 0x80020016; // ORBIS_KERNEL_ERROR_EINVAL
    if (alignment == 0) alignment = 65536;
    // The length rounds to the 16 KiB page, not to the alignment: rounding it to the alignment (64 KiB by
    // default) made a fixed 16 KiB request replace 64 KiB and unmap live neighbouring pages. The alignment
    // only places non-fixed requests.
    size_t aligned_len = (length + 16383) & ~(size_t)16383;

    uint64_t vaddr = (uint64_t)-1;
    if (*addrInOut != NULL) {
        uint64_t req_vaddr = (uint64_t)*addrInOut;
        vaddr = recomp_vm_alloc_fixed(ctx, req_vaddr, aligned_len, PROT_NONE, flags, "reserved");
        // MAP_FIXED (0x10) without MAP_NO_OVERWRITE (0x80) replaces whatever is mapped there, as
        // mmap does on the console: a game may reserve a range again over its own mappings.
        if (vaddr == (uint64_t)-1 && (flags & 0x10) && !(flags & 0x80) &&
            recomp_vm_free(ctx, req_vaddr, aligned_len) == 0) {
            vaddr = recomp_vm_alloc_fixed(ctx, req_vaddr, aligned_len, PROT_NONE, flags, "reserved");
        }
    }

    if (vaddr == (uint64_t)-1 && !(flags & 0x10)) {
        vaddr = recomp_vm_alloc_named_aligned(ctx, aligned_len, alignment, PROT_NONE, flags, "reserved");
    }

    if (vaddr == (uint64_t)-1) {
        fprintf(stderr, "[ps4-mem] ERROR: sceKernelReserveVirtualRange FAILED! in=%p len=%zu align=%zu\n",
                addrInOut ? *addrInOut : NULL, length, alignment);
        return 0x8002000c; // ORBIS_KERNEL_ERROR_ENOMEM
    }

    *addrInOut = (void *)vaddr;
    printf("[ps4-mem] sceKernelReserveVirtualRange SUCCESS: out=%p\n", (void *)vaddr);
    fflush(stdout);
    return 0;
}

int sceKernelConfiguredFlexibleMemorySize(GuestContext *ctx, uint64_t *sizeOut) {
    if (!sizeOut) return -EINVAL;
    uint64_t min_fmem = 4ULL * 1024 * 1024 * 1024; // 4 GB minimum flexible memory budget for 64-bit recompiled titles
    uint64_t from_param = 0;
    if (ctx && ctx->mem_base) {
        GuestContext *proc = ctx->process_ctx ? ctx->process_ctx : ctx;
        if (proc->proc_param_addr != 0 && proc->proc_param_addr + 0x48 <= proc->mem_size) {
            // OrbisProcParam has mem_param pointer at offset +0x40
            uint64_t mem_param_addr = *(uint64_t *)(proc->mem_base + proc->proc_param_addr + 0x40ULL);
            if (mem_param_addr != 0 && mem_param_addr + 0x18 <= proc->mem_size) {
                // OrbisKernelMemParam has flexible_memory_size pointer at offset +0x10
                uint64_t flex_ptr = *(uint64_t *)(proc->mem_base + mem_param_addr + 0x10ULL);
                if (flex_ptr != 0 && flex_ptr + 8 <= proc->mem_size) {
                    uint64_t flex_extra = *(uint64_t *)(proc->mem_base + flex_ptr);
                    if (flex_extra > 0 && flex_extra < 32ULL * 1024 * 1024 * 1024) {
                        // Base flexible memory is 272MB (0x11000000)
                        from_param = flex_extra + (272ULL * 1024 * 1024);
                    }
                }
            }
        }
    }
    if (from_param > min_fmem) {
        *sizeOut = from_param;
    } else {
        *sizeOut = min_fmem;
    }
    printf("[ps4-mem] sceKernelConfiguredFlexibleMemorySize: %llu (%.2f MB)\n",
           (unsigned long long)*sizeOut, (double)*sizeOut / (1024.0 * 1024.0));
    fflush(stdout);
    return 0;
}

size_t sceKernelAvailableFlexibleMemorySize(GuestContext *ctx) {
    if (!ctx) return 0;
    GuestContext *proc = ctx->process_ctx ? ctx->process_ctx : ctx;
    uint64_t total_fmem = 4ULL * 1024 * 1024 * 1024;
    sceKernelConfiguredFlexibleMemorySize(ctx, &total_fmem);

    pthread_mutex_lock(&proc->vm_mutex);
    size_t used = 0;
    GuestVMExtent *curr = proc->vm_extents;
    while (curr) {
        if (!curr->is_free && strstr(curr->name, "flexible")) {
            used += curr->size;
        }
        curr = curr->next;
    }
    pthread_mutex_unlock(&proc->vm_mutex);

    if (used >= total_fmem) return 0;
    return (size_t)(total_fmem - used);
}

// As shadPS4 MemoryManager::VirtualQuery: the mapping that holds addr (with flags bit 0, the
// next one above an unmapped addr; EACCES without). Direct memory is committed, with its
// physical offset and the memory type of its allocation, its range limited to that allocation;
// any other mapping is committed flexible memory; a reserved range has no flags and no access.
int sceKernelVirtualQuery(GuestContext *ctx, const void *addr, int flags, OrbisKernelVirtualQueryInfo *info, size_t infoSize) {
    if (!ctx || !info || infoSize < sizeof(OrbisKernelVirtualQueryInfo)) {
        return 0x80020016; // ORBIS_KERNEL_ERROR_EINVAL
    }
    GuestContext *proc = ctx->process_ctx ? ctx->process_ctx : ctx;
    uint64_t vaddr = (uint64_t)addr;
    GuestVMExtent e;
    bool found = false, have_next = false;
    GuestVMExtent next;
    pthread_mutex_lock(&proc->vm_mutex);
    for (GuestVMExtent *c = proc->vm_extents; c; c = c->next) {
        if (c->is_free) continue;
        if (vaddr >= c->addr && vaddr < c->addr + c->size) {
            e = *c;
            found = true;
            break;
        }
        if (c->addr > vaddr && (!have_next || c->addr < next.addr)) {
            next = *c;
            have_next = true;
        }
    }
    pthread_mutex_unlock(&proc->vm_mutex);
    if (!found) {
        if (!(flags & 1) || !have_next) return 0x8002000d; // ORBIS_KERNEL_ERROR_EACCES
        e = next;
        vaddr = e.addr;
    }

    memset(info, 0, sizeof(*info));
    strncpy(info->name, e.name, sizeof(info->name) - 1);
    info->start = (void *)e.addr;
    info->end = (void *)(e.addr + e.size);
    const bool reserved = e.is_reserved || strstr(e.name, "reserved") != NULL;
    info->prot = reserved ? 0 : e.prot;

    uint64_t ds, de, dp;
    if (dm_lookup(vaddr, &ds, &de, &dp)) {
        info->isDirectMemory = 1;
        info->isCommitted = 1;
        // Limit the range to the allocation (merged with neighbours of its type) that backs it.
        const int64_t relofs = (int64_t)dp - (int64_t)ds;
        int32_t mtype = 0;
        void *as = NULL, *ae = NULL;
        uint64_t start = ds, end = de;
        if (sceKernelGetDirectMemoryType((off_t)(vaddr + relofs), &mtype, &as, &ae) == 0) {
            const uint64_t lo = (uint64_t)((int64_t)(uintptr_t)as - relofs);
            const uint64_t hi = (uint64_t)((int64_t)(uintptr_t)ae - relofs);
            if (lo > start) start = lo;
            if (hi < end) end = hi;
            info->memoryType = mtype;
        }
        info->start = (void *)start;
        info->end = (void *)end;
        info->offset = (off_t)((int64_t)start + relofs);
        return 0;
    }
    if (!reserved) {
        info->isFlexibleMemory = 1;
        info->isCommitted = 1;
        info->isStack = strstr(e.name, "stack") != NULL;
        info->isPooledMemory = strstr(e.name, "pool") != NULL;
    }
    return 0;
}

int sceKernelQueryMemoryProtection(GuestContext *ctx, const void *addr, void **start, void **end, int *prot) {
    if (!ctx) return -EINVAL;
    uint64_t vaddr = (uint64_t)addr;
    GuestVMExtent *extent = recomp_vm_find(ctx, vaddr);
    if (!extent) {
        return -EFAULT;
    }
    if (start) *start = (void *)extent->addr;
    if (end) *end = (void *)(extent->addr + extent->size);
    if (prot) *prot = extent->prot ? extent->prot : (PROT_READ | PROT_WRITE);
    return 0;
}

int sceKernelAllocateMainDirectMemory(size_t length, size_t alignment, int type, off_t *physAddrOut) {
    printf("[ps4-mem] sceKernelAllocateMainDirectMemory: len=%zu (%.2f MB) align=%zu type=%d\n",
           length, (double)length / (1024.0 * 1024.0), alignment, type);
    fflush(stdout);
    // shadPS4 (and the SDK's description): the whole direct memory is the search range.
    return sceKernelAllocateDirectMemory(0, (off_t)sceKernelGetDirectMemorySize(), length, alignment, type, physAddrOut);
}

// Memory Pool implementation
int sceKernelMemoryPoolReserve(GuestContext *ctx, void *addrIn, size_t len, size_t alignment, int flags, void **addrOut) {
    printf("[ps4-mem] sceKernelMemoryPoolReserve: in=%p len=%zu (%.2f MB) align=%zu flags=0x%x\n",
           addrIn, len, (double)len / (1024.0 * 1024.0), alignment, flags);
    fflush(stdout);

    if (!ctx || !addrOut || len == 0) return 0x80020016; // ORBIS_KERNEL_ERROR_EINVAL
    if (alignment == 0) alignment = 2ULL * 1024 * 1024; // 2MB default alignment
    size_t aligned_size = (len + alignment - 1) & ~(alignment - 1);

    uint64_t vaddr = (uint64_t)-1;
    if (addrIn != NULL) {
        uint64_t req_vaddr = (uint64_t)addrIn;
        vaddr = recomp_vm_alloc_fixed(ctx, req_vaddr, aligned_size, PROT_READ | PROT_WRITE, flags, "pool_reserved");
        if (vaddr == (uint64_t)-1) {
            // In case the guest requested a fixed virtual reservation that is outside
            // the initial linear window, accept the requested virtual base.
            vaddr = req_vaddr;
        }
    } else {
        vaddr = recomp_vm_alloc_named_aligned(ctx, aligned_size, alignment, PROT_READ | PROT_WRITE, flags, "pool_reserved");
    }

    if (vaddr == (uint64_t)-1) {
        fprintf(stderr, "[ps4-mem] ERROR: sceKernelMemoryPoolReserve FAILED: in=%p len=%zu align=%zu\n",
                addrIn, len, alignment);
        return 0x8002000c; // ORBIS_KERNEL_ERROR_ENOMEM
    }

    *addrOut = (void *)vaddr;
    printf("[ps4-mem] sceKernelMemoryPoolReserve SUCCESS: out=%p\n", (void *)vaddr);
    fflush(stdout);
    return 0; // ORBIS_OK
}

int sceKernelMemoryPoolExpand(GuestContext *ctx, off_t searchStart, off_t searchEnd, size_t len, size_t alignment, off_t *physAddrOut) {
    (void)ctx;
    printf("[ps4-mem] sceKernelMemoryPoolExpand: start=0x%llx end=0x%llx len=%zu (%.2f MB) align=%zu\n",
           (unsigned long long)searchStart, (unsigned long long)searchEnd, len, (double)len / (1024.0 * 1024.0), alignment);
    fflush(stdout);
    // Errors as shadPS4's sceKernelMemoryPoolExpand: EINVAL for a bad range, ENOMEM when nothing fits.
    if (len == 0 || !physAddrOut || searchStart < 0 || searchEnd <= searchStart) return 0x80020016;
    if (alignment == 0) alignment = 64ULL * 1024; // 64KB default alignment
    const int rc = sceKernelAllocateDirectMemory(searchStart, searchEnd, len, alignment, 3 /* POOLED */, physAddrOut);
    if (rc != 0) return rc == (int)0x80020023 ? (int)0x8002000c : rc; // EAGAIN -> ORBIS_KERNEL_ERROR_ENOMEM
    // The allocation joins the pool, from which sceKernelMemoryPoolCommit takes its pages.
    pthread_mutex_lock(&g_direct_mutex);
    size_t size = 0;
    for (DirectMemBlock *b = g_direct_blocks; b; b = b->next) {
        if (b->phys_offset == *physAddrOut) {
            size = b->size;
            break;
        }
    }
    const bool ok = size && blk_insert_free(&g_pool_blocks, *physAddrOut, size);
    pthread_mutex_unlock(&g_direct_mutex);
    return ok ? 0 : (int)0x8002000c; // ORBIS_KERNEL_ERROR_ENOMEM
}

// As shadPS4's MemoryManager::PoolCommit: the commit takes physical pages from the pool, first fit
// and possibly in several pieces, and fails with ENOMEM when the pool has too few. Without a
// physical backing (PS4_NO_PHYS_ALIAS) the reservation's own pages stay, as before.
int sceKernelMemoryPoolCommit(GuestContext *ctx, void *addr, size_t len, int type, int prot, int flags) {
    (void)type;
    (void)flags;
    if (!ctx || !addr) return -EINVAL;
    if (len == 0) return 0; // ORBIS_OK for zero-length commit
    const uint64_t va = (uint64_t)addr;
    const size_t aligned_len = (len + 0x3fffULL) & ~(size_t)0x3fff;
    if (va & 0x3fffULL) return 0x80020016; // ORBIS_KERNEL_ERROR_EINVAL
    ps4_direct_mem_init();
    pthread_mutex_lock(&g_direct_mutex);
    if (dm_phys_ready()) {
        size_t done = 0;
        while (done < aligned_len) {
            DirectMemBlock *b = blk_alloc_upto(&g_pool_blocks, aligned_len - done);
            if (!b || dm_alias(ctx, va + done, (uint64_t)b->phys_offset, b->size, DM_POOL) != 0) {
                if (b) blk_free_range(&g_pool_blocks, b->phys_offset, b->phys_offset + (off_t)b->size);
                pthread_mutex_unlock(&g_direct_mutex);
                fprintf(stderr, "[ps4-mem] sceKernelMemoryPoolCommit: the pool has too little memory for %zu KiB at 0x%llx\n",
                        aligned_len >> 10, (unsigned long long)va);
                // Give back what this commit took (ps4_direct_mem_on_unmap takes g_direct_mutex).
                if (done) ps4_direct_mem_on_unmap(ctx, va, done);
                return 0x8002000c; // ORBIS_KERNEL_ERROR_ENOMEM
            }
            b->mapped_guest_vaddr = va + done;
            done += b->size;
        }
    }
    pthread_mutex_unlock(&g_direct_mutex);
    return recomp_vm_pool_set_committed(ctx, va, len, true, prot) == 0 ? 0 : (int)0x8002000c; // ENOMEM
}

int sceKernelMemoryPoolDecommit(GuestContext *ctx, void *addr, size_t len, int flags) {
    (void)flags;
    if (!ctx || !addr || len == 0) return -EINVAL;
    GuestContext *proc = ctx->process_ctx ? ctx->process_ctx : ctx;
    uint64_t vaddr = (uint64_t)addr;
    // The committed pages go back to the pool (shadPS4's PoolDecommit).
    ps4_direct_mem_on_unmap(ctx, vaddr, len);
    if (proc->mem_base && vaddr + len <= proc->mem_size) {
#if defined(__APPLE__) || defined(__linux__)
        madvise(proc->mem_base + vaddr, len, MADV_DONTNEED);
#endif
    }
    return recomp_vm_pool_set_committed(ctx, vaddr, len, false, 0) == 0 ? 0 : (int)0x8002000c; // ENOMEM
}

// Shims for guest execution
void shim_sceKernelAllocateDirectMemory(GuestContext *ctx) {
    off_t searchStart = (off_t)ctx->rdi;
    off_t searchEnd = (off_t)ctx->rsi;
    size_t length = (size_t)ctx->rdx;
    size_t alignment = (size_t)ctx->rcx;
    int type = (int)ctx->r8;
    uint64_t physAddrOutGuest = ctx->r9;

    off_t physAddr = 0;
    // This local CUSA00104 build treats physical page zero as an invalid allocation.
    if (!searchStart) searchStart = 16384;
    int rc = sceKernelAllocateDirectMemory(searchStart, searchEnd, length, alignment, type, &physAddr);
    if (rc == 0 && physAddrOutGuest != 0) {
        *(off_t *)(ctx->mem_base + physAddrOutGuest) = physAddr;
    }
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}

void shim_sceKernelAllocateMainDirectMemory(GuestContext *ctx) {
    size_t length = (size_t)ctx->rdi;
    size_t alignment = (size_t)ctx->rsi;
    int type = (int)ctx->rdx;
    uint64_t physAddrOutGuest = ctx->rcx;

    off_t physAddr = 0;
    int rc = sceKernelAllocateMainDirectMemory(length, alignment, type, &physAddr);
    if (rc == 0 && physAddrOutGuest != 0) {
        *(off_t *)(ctx->mem_base + physAddrOutGuest) = physAddr;
    }
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}

int sceKernelGetDirectMemoryType(off_t addr, int32_t *directMemoryTypeOut, void **directMemoryStartOut, void **directMemoryEndOut) {
    if (addr < 0 || (size_t)addr >= get_total_direct_mem_size()) {
        return 0x80020002; // ORBIS_KERNEL_ERROR_ENOENT
    }

    ps4_direct_mem_init();

    pthread_mutex_lock(&g_direct_mutex);
    DirectMemBlock *curr = g_direct_blocks;
    DirectMemBlock *found = NULL;
    while (curr) {
        if (!curr->is_free && addr >= curr->phys_offset &&
            (size_t)addr < (size_t)curr->phys_offset + curr->size) {
            found = curr;
            break;
        }
        curr = curr->next;
    }

    if (!found) {
        pthread_mutex_unlock(&g_direct_mutex);
        return 0x80020002; // ORBIS_KERNEL_ERROR_ENOENT
    }

    off_t start = found->phys_offset;
    off_t end = found->phys_offset + (off_t)found->size;
    int mem_type = found->memory_type;

    for (DirectMemBlock *b = found->prev; b && !b->is_free && b->memory_type == mem_type; b = b->prev) {
        start = b->phys_offset;
    }
    for (DirectMemBlock *b = found->next; b && !b->is_free && b->memory_type == mem_type; b = b->next) {
        end = b->phys_offset + (off_t)b->size;
    }

    pthread_mutex_unlock(&g_direct_mutex);

    if (directMemoryStartOut) *directMemoryStartOut = (void *)(uintptr_t)start;
    if (directMemoryEndOut) *directMemoryEndOut = (void *)(uintptr_t)end;
    if (directMemoryTypeOut) *directMemoryTypeOut = mem_type;

    return 0; // ORBIS_OK
}

void shim_sceKernelGetDirectMemoryType(GuestContext *ctx) {
    off_t addr = (off_t)ctx->rdi;
    int32_t *typeOut = ctx->rsi ? (int32_t *)(ctx->mem_base + ctx->rsi) : NULL;
    void **startOut = ctx->rdx ? (void **)(ctx->mem_base + ctx->rdx) : NULL;
    void **endOut = ctx->rcx ? (void **)(ctx->mem_base + ctx->rcx) : NULL;
    ctx->rax = (uint64_t)(int64_t)sceKernelGetDirectMemoryType(addr, typeOut, startOut, endOut);
    SHIM_RETURN();
}

void shim_sceKernelGetDirectMemorySize(GuestContext *ctx) {
    ctx->rax = (uint64_t)sceKernelGetDirectMemorySize();
    SHIM_RETURN();
}

void shim_sceKernelAvailableDirectMemorySize(GuestContext *ctx) {
    uint64_t startOutGuest = ctx->rcx;
    uint64_t sizeOutGuest = ctx->r8;

    if (startOutGuest != 0 || sizeOutGuest != 0) {
        // PS4 SDK convention:
        // int sceKernelAvailableDirectMemorySize(off_t searchStart, off_t searchEnd, size_t alignment, off_t *startOut, size_t *sizeOut)
        // Returns 0 on success, writes free block start and size.
        // Returns 0x8002000c (SCE_KERNEL_ERROR_ENOMEM) if no free block is available in range.
        uint64_t searchStart = ctx->rdi;
        uint64_t searchEnd = ctx->rsi;
        uint64_t alignment = ctx->rdx;

        ps4_direct_mem_init();
        pthread_mutex_lock(&g_direct_mutex);
        size_t total_size = get_total_direct_mem_size();
        if (searchEnd == 0 || searchEnd > total_size) {
            searchEnd = total_size;
        }

        uint64_t best_start = 0;
        uint64_t best_size = 0;

        if (searchStart < searchEnd) {
            DirectMemBlock *curr = g_direct_blocks;
            while (curr) {
                if (curr->is_free) {
                    uint64_t b_start = (uint64_t)curr->phys_offset;
                    uint64_t b_end = b_start + curr->size;

                    if (b_end > searchStart && b_start < searchEnd) {
                        uint64_t cand_start = b_start < searchStart ? searchStart : b_start;
                        if (alignment > 0) {
                            cand_start = (cand_start + alignment - 1) & ~(alignment - 1);
                        }
                        uint64_t cand_end = b_end > searchEnd ? searchEnd : b_end;
                        if (cand_start < cand_end) {
                            best_start = cand_start;
                            best_size = cand_end - cand_start;
                            break;
                        }
                    }
                }
                curr = curr->next;
            }
        }
        pthread_mutex_unlock(&g_direct_mutex);

        if (startOutGuest && startOutGuest + sizeof(uint64_t) <= ctx->mem_size) {
            *(uint64_t *)(ctx->mem_base + startOutGuest) = best_start;
        }
        if (sizeOutGuest && sizeOutGuest + sizeof(uint64_t) <= ctx->mem_size) {
            *(uint64_t *)(ctx->mem_base + sizeOutGuest) = best_size;
        }
        if (best_size == 0) {
            ctx->rax = 0x8002000cULL; // SCE_KERNEL_ERROR_ENOMEM
        } else {
            ctx->rax = 0; // SCE_OK
        }
    } else {
        ctx->rax = (uint64_t)sceKernelAvailableDirectMemorySize();
    }
    SHIM_RETURN();
}

void shim_sceKernelMapDirectMemory(GuestContext *ctx) {
    uint64_t addrInOutGuest = ctx->rdi;
    size_t length = (size_t)ctx->rsi;
    int prot = (int)ctx->rdx;
    int flags = (int)ctx->rcx;
    off_t physAddr = (off_t)ctx->r8;
    size_t alignment = (size_t)ctx->r9;

    void *mappedAddr = NULL;
    if (addrInOutGuest != 0) {
        mappedAddr = (void *)*(uint64_t *)(ctx->mem_base + addrInOutGuest);
    }
    int rc = sceKernelMapDirectMemory(ctx, &mappedAddr, length, prot, flags, physAddr, alignment);
    if (rc == 0 && addrInOutGuest != 0) {
        *(uint64_t *)(ctx->mem_base + addrInOutGuest) = (uint64_t)mappedAddr;
    }
    if (rc != 0)
        fprintf(stderr, "[ps4-mem] sceKernelMapDirectMemory = 0x%x, called from guest 0x%llx\n", rc,
                (unsigned long long)*(uint64_t *)(ctx->mem_base + ctx->rsp));
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}

// int sceKernelMapDirectMemory2(void **addr, size_t len, int type, int prot, int flags,
//                               off_t directMemoryStart, size_t alignment)
//
// Same as sceKernelMapDirectMemory with a memory type before prot, so prot, flags and the
// physical address move one register down and the alignment is the first stack argument.
// The type is applied with sceKernelMtypeprotect once the range is mapped.
void shim_sceKernelMapDirectMemory2(GuestContext *ctx) {
    uint64_t addrInOutGuest = ctx->rdi;
    size_t length = (size_t)ctx->rsi;
    int type = (int)ctx->rdx;
    int prot = (int)ctx->rcx;
    int flags = (int)ctx->r8;
    off_t physAddr = (off_t)ctx->r9;
    size_t alignment = (size_t)*(uint64_t *)(ctx->mem_base + ctx->rsp + 8);

    void *mappedAddr = NULL;
    if (addrInOutGuest != 0) {
        mappedAddr = (void *)*(uint64_t *)(ctx->mem_base + addrInOutGuest);
    }
    int rc = sceKernelMapDirectMemory(ctx, &mappedAddr, length, prot, flags, physAddr, alignment);
    if (rc == 0) {
        sceKernelMtypeprotect(ctx, (const void *)mappedAddr, length, type, prot);
        if (addrInOutGuest != 0) {
            *(uint64_t *)(ctx->mem_base + addrInOutGuest) = (uint64_t)mappedAddr;
        }
    }
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}

void shim_sceKernelReleaseDirectMemory(GuestContext *ctx) {
    off_t physAddr = (off_t)ctx->rdi;
    size_t length = (size_t)ctx->rsi;
    ctx->rax = (uint64_t)(int64_t)sceKernelReleaseDirectMemory(ctx, physAddr, length);
    SHIM_RETURN();
}

void shim_sceKernelMapFlexibleMemory(GuestContext *ctx) {
    uint64_t addrInOutGuest = ctx->rdi;
    size_t length = (size_t)ctx->rsi;
    int prot = (int)ctx->rdx;
    int flags = (int)ctx->rcx;

    void *mappedAddr = NULL;
    if (addrInOutGuest != 0 && ctx->mem_base && addrInOutGuest + sizeof(uint64_t) <= ctx->mem_size) {
        mappedAddr = (void *)*(uint64_t *)(ctx->mem_base + addrInOutGuest);
    }
    int rc = sceKernelMapFlexibleMemory(ctx, &mappedAddr, length, prot, flags);
    if (rc == 0 && addrInOutGuest != 0 && ctx->mem_base && addrInOutGuest + sizeof(uint64_t) <= ctx->mem_size) {
        *(uint64_t *)(ctx->mem_base + addrInOutGuest) = (uint64_t)mappedAddr;
    }
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}

void shim_sceKernelMapNamedFlexibleMemory(GuestContext *ctx) {
    uint64_t addrInOutGuest = ctx->rdi;
    size_t length = (size_t)ctx->rsi;
    int prot = (int)ctx->rdx;
    int flags = (int)ctx->rcx;
    uint64_t nameGuest = ctx->r8;

    char name[32] = {0};
    if (nameGuest != 0 && ctx->mem_base && nameGuest < ctx->mem_size) {
        strncpy(name, (const char *)(ctx->mem_base + nameGuest), sizeof(name) - 1);
    }

    void *mappedAddr = NULL;
    if (addrInOutGuest != 0 && ctx->mem_base && addrInOutGuest + sizeof(uint64_t) <= ctx->mem_size) {
        mappedAddr = (void *)*(uint64_t *)(ctx->mem_base + addrInOutGuest);
    }
    int rc = sceKernelMapNamedFlexibleMemory(ctx, &mappedAddr, length, prot, flags, name[0] ? name : "flexible_mem");
    if (rc == 0 && addrInOutGuest != 0 && ctx->mem_base && addrInOutGuest + sizeof(uint64_t) <= ctx->mem_size) {
        *(uint64_t *)(ctx->mem_base + addrInOutGuest) = (uint64_t)mappedAddr;
    }
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}

void shim_sceKernelReserveVirtualRange(GuestContext *ctx) {
    uint64_t addrInOutGuest = ctx->rdi;
    size_t length = (size_t)ctx->rsi;
    int flags = (int)ctx->rdx;
    size_t alignment = (size_t)ctx->rcx;

    void *mappedAddr = NULL;
    if (addrInOutGuest != 0 && ctx->mem_base && addrInOutGuest + sizeof(uint64_t) <= ctx->mem_size) {
        mappedAddr = (void *)*(uint64_t *)(ctx->mem_base + addrInOutGuest);
    }
    int rc = sceKernelReserveVirtualRange(ctx, &mappedAddr, length, flags, alignment);
    if (rc == 0 && addrInOutGuest != 0 && ctx->mem_base && addrInOutGuest + sizeof(uint64_t) <= ctx->mem_size) {
        *(uint64_t *)(ctx->mem_base + addrInOutGuest) = (uint64_t)mappedAddr;
    }
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}

void shim_sceKernelConfiguredFlexibleMemorySize(GuestContext *ctx) {
    uint64_t sizeOutGuest = ctx->rdi;
    uint64_t cfg_size = 512ULL * 1024 * 1024;
    int rc = sceKernelConfiguredFlexibleMemorySize(ctx, &cfg_size);
    if (sizeOutGuest == 0) {
        ctx->rax = (uint64_t)(int64_t)-EINVAL;
    } else if (ctx->mem_base && sizeOutGuest + sizeof(uint64_t) <= ctx->mem_size) {
        *(uint64_t *)(ctx->mem_base + sizeOutGuest) = cfg_size;
        ctx->rax = (uint64_t)(int64_t)rc;
    } else {
        ctx->rax = (uint64_t)(int64_t)-EFAULT;
    }
    SHIM_RETURN();
}

void shim_sceKernelAvailableFlexibleMemorySize(GuestContext *ctx) {
    size_t avail = sceKernelAvailableFlexibleMemorySize(ctx);
    uint64_t sizeOutGuest = ctx->rdi;
    if (sizeOutGuest != 0 && ctx->mem_base && sizeOutGuest + sizeof(uint64_t) <= ctx->mem_size) {
        *(uint64_t *)(ctx->mem_base + sizeOutGuest) = (uint64_t)avail;
        ctx->rax = 0; // ORBIS_OK
    } else {
        ctx->rax = (uint64_t)avail;
    }
    SHIM_RETURN();
}

void shim_sceKernelVirtualQuery(GuestContext *ctx) {
    uint64_t addr = ctx->rdi;
    int flags = (int)ctx->rsi;
    uint64_t infoGuest = ctx->rdx;
    size_t infoSize = (size_t)ctx->rcx;

    if (!infoGuest) {
        ctx->rax = (uint64_t)(int64_t)(int32_t)0x80020016; // ORBIS_KERNEL_ERROR_EINVAL
        SHIM_RETURN();
    }

    OrbisKernelVirtualQueryInfo info = {0};
    int rc = sceKernelVirtualQuery(ctx, (const void *)addr, flags, &info, sizeof(info));
    if (rc == 0) {
        size_t copy_sz = infoSize < sizeof(info) ? infoSize : sizeof(info);
        memcpy(ctx->mem_base + infoGuest, &info, copy_sz);
    }
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}

void shim_sceKernelQueryMemoryProtection(GuestContext *ctx) {
    uint64_t addr = ctx->rdi;
    uint64_t startGuest = ctx->rsi;
    uint64_t endGuest = ctx->rdx;
    uint64_t protGuest = ctx->rcx;

    void *start = NULL;
    void *end = NULL;
    int prot = 0;
    int rc = sceKernelQueryMemoryProtection(ctx, (const void *)addr, &start, &end, &prot);
    if (rc == 0) {
        if (startGuest) *(uint64_t *)(ctx->mem_base + startGuest) = (uint64_t)start;
        if (endGuest) *(uint64_t *)(ctx->mem_base + endGuest) = (uint64_t)end;
        if (protGuest) *(int *)(ctx->mem_base + protGuest) = prot;
    }
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}

void shim_sceKernelMemoryPoolReserve(GuestContext *ctx) {
    // PS4 ABI: sceKernelMemoryPoolReserve(void* addr_in, u64 len, u64 alignment, s32 flags, void** addr_out)
    // RDI: addr_in, RSI: len, RDX: alignment, RCX: flags, R8: addr_out
    void *addr_in = (void *)ctx->rdi;
    size_t len = (size_t)ctx->rsi;
    size_t alignment = (size_t)ctx->rdx;
    int flags = (int)ctx->rcx;
    uint64_t addrOutGuest = ctx->r8;

    // Handle compatibility with old 3-arg stub (addr_out in RDI) if R8 == 0
    if (addrOutGuest == 0 && ctx->rdi != 0 && ctx->rsi != 0 && ctx->rdx != 0 && ctx->rcx == 0) {
        addrOutGuest = ctx->rdi;
        addr_in = NULL;
        flags = (int)ctx->rdx;
    }

    void *addrOut = NULL;
    int rc = sceKernelMemoryPoolReserve(ctx, addr_in, len, alignment, flags, &addrOut);
    if (rc == 0 && addrOutGuest != 0 && addrOutGuest < ctx->mem_size) {
        *(uint64_t *)(ctx->mem_base + addrOutGuest) = (uint64_t)addrOut;
    }
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}

void shim_sceKernelMemoryPoolExpand(GuestContext *ctx) {
    // PS4 ABI: sceKernelMemoryPoolExpand(u64 searchStart, u64 searchEnd, u64 len, u64 alignment, u64* physAddrOut)
    // RDI: searchStart, RSI: searchEnd, RDX: len, RCX: alignment, R8: physAddrOut
    off_t searchStart = (off_t)ctx->rdi;
    off_t searchEnd = (off_t)ctx->rsi;
    size_t len = (size_t)ctx->rdx;
    size_t alignment = (size_t)ctx->rcx;
    uint64_t physAddrOutGuest = ctx->r8;

    off_t physAddr = 0;
    int rc = sceKernelMemoryPoolExpand(ctx, searchStart, searchEnd, len, alignment, &physAddr);
    if (rc == 0 && physAddrOutGuest != 0 && physAddrOutGuest < ctx->mem_size) {
        *(uint64_t *)(ctx->mem_base + physAddrOutGuest) = (uint64_t)physAddr;
    }
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}

void shim_sceKernelMemoryPoolCommit(GuestContext *ctx) {
    // PS4 ABI: sceKernelMemoryPoolCommit(void* addr, u64 len, s32 type, s32 prot, s32 flags)
    // RDI: addr, RSI: len, RDX: type, RCX: prot, R8: flags
    void *addr = (void *)ctx->rdi;
    size_t len = (size_t)ctx->rsi;
    int type = (int)ctx->rdx;
    int prot = (int)ctx->rcx;
    int flags = (int)ctx->r8;
    int rc = sceKernelMemoryPoolCommit(ctx, addr, len, type, prot, flags);
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}

void shim_sceKernelMemoryPoolDecommit(GuestContext *ctx) {
    // PS4 ABI: sceKernelMemoryPoolDecommit(void* addr, u64 len, s32 flags)
    // RDI: addr, RSI: len, RDX: flags
    void *addr = (void *)ctx->rdi;
    size_t len = (size_t)ctx->rsi;
    int flags = (int)ctx->rdx;
    int rc = sceKernelMemoryPoolDecommit(ctx, addr, len, flags);
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}

int sceKernelSetVirtualRangeName(GuestContext *ctx, const void *addr, size_t len, const char *name) {
    if (!name) return 0x8002000e; // ORBIS_KERNEL_ERROR_EFAULT
    if (strlen(name) >= 32) return 0x8002003f; // ORBIS_KERNEL_ERROR_ENAMETOOLONG
    if (!ctx) return 0x80020016; // ORBIS_KERNEL_ERROR_EINVAL

    GuestContext *proc = ctx->process_ctx ? ctx->process_ctx : ctx;
    uint64_t vaddr = (uint64_t)addr;
    uint64_t vend = vaddr + len;

    pthread_mutex_lock(&proc->vm_mutex);
    recomp_vm_split_extent_at(proc, vaddr);
    recomp_vm_split_extent_at(proc, vend);
    GuestVMExtent *curr = proc->vm_extents;
    while (curr) {
        uint64_t cstart = curr->addr;
        uint64_t cend = curr->addr + curr->size;
        if (!curr->is_free && cstart >= vaddr && cend <= vend) {
            strncpy(curr->name, name, sizeof(curr->name) - 1);
            curr->name[sizeof(curr->name) - 1] = '\0';
        }
        curr = curr->next;
    }
    recomp_vm_note_change();
    pthread_mutex_unlock(&proc->vm_mutex);

    printf("[ps4-mem] sceKernelSetVirtualRangeName: addr=%p len=%zu name='%s'\n", addr, len, name);
    fflush(stdout);
    return 0;
}

void shim_sceKernelSetVirtualRangeName(GuestContext *ctx) {
    void *addr = (void *)ctx->rdi;
    size_t len = (size_t)ctx->rsi;
    uint64_t nameGuest = ctx->rdx;
    const char *name = (nameGuest && ctx->mem_base) ? (const char *)(ctx->mem_base + nameGuest) : NULL;
    int rc = sceKernelSetVirtualRangeName(ctx, addr, len, name);
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}

int sceKernelDirectMemoryQuery(off_t offset, int flags, OrbisDirectMemoryQueryInfo *info, size_t infoSize) {
    if (!info || infoSize < sizeof(OrbisDirectMemoryQueryInfo)) {
        return 0x80020016; // ORBIS_KERNEL_ERROR_EINVAL
    }
    ps4_direct_mem_init();

    pthread_mutex_lock(&g_direct_mutex);
    DirectMemBlock *curr = g_direct_blocks;
    DirectMemBlock *target = NULL;

    while (curr) {
        off_t bstart = curr->phys_offset;
        off_t bend = curr->phys_offset + curr->size;
        if (flags == 1) { // find_next allocated region
            if (!curr->is_free && bend > offset) {
                target = curr;
                break;
            }
        } else {
            if (offset >= bstart && offset < bend) {
                target = curr;
                break;
            }
        }
        curr = curr->next;
    }

    if (!target || target->is_free) {
        pthread_mutex_unlock(&g_direct_mutex);
        return 0x8002000d; // ORBIS_KERNEL_ERROR_EACCES
    }

    info->start = (uint64_t)target->phys_offset;
    info->end = (uint64_t)(target->phys_offset + target->size);
    info->memoryType = 0; // Standard direct memory
    pthread_mutex_unlock(&g_direct_mutex);

    return 0;
}

void shim_sceKernelDirectMemoryQuery(GuestContext *ctx) {
    off_t offset = (off_t)ctx->rdi;
    int flags = (int)ctx->rsi;
    uint64_t infoGuest = ctx->rdx;
    size_t infoSize = (size_t)ctx->rcx;

    if (!infoGuest) {
        ctx->rax = (uint64_t)0x80020016;
        SHIM_RETURN();
    }

    OrbisDirectMemoryQueryInfo info = {0};
    int rc = sceKernelDirectMemoryQuery(offset, flags, &info, sizeof(info));
    if (rc == 0) {
        size_t copy_sz = infoSize < sizeof(info) ? infoSize : sizeof(info);
        memcpy(ctx->mem_base + infoGuest, &info, copy_sz);
    }
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}

int sceKernelCheckedReleaseDirectMemory(GuestContext *ctx, off_t physAddr, size_t length) {
    printf("[ps4-mem] sceKernelCheckedReleaseDirectMemory: phys=0x%llx len=%zu\n",
           (unsigned long long)physAddr, length);
    fflush(stdout);
    return dm_release(ctx, physAddr, length, true);
}

void shim_sceKernelCheckedReleaseDirectMemory(GuestContext *ctx) {
    off_t physAddr = (off_t)ctx->rdi;
    size_t length = (size_t)ctx->rsi;
    int rc = sceKernelCheckedReleaseDirectMemory(ctx, physAddr, length);
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}

int sceKernelMprotect(GuestContext *ctx, const void *addr, size_t size, int prot) {
    if (!ctx) return 0x80020016;
    if (size == 0) return 0;

    uint64_t vaddr = (uint64_t)addr;
    uint64_t aligned_addr = vaddr & ~0x3fffULL; // 16KB align down
    size_t aligned_size = ((size + (vaddr - aligned_addr)) + 0x3fffULL) & ~0x3fffULL;

    GuestContext *proc = ctx->process_ctx ? ctx->process_ctx : ctx;
    // Extents whose GPU access the new protection gives or takes away, told to the GPU backend
    // after vm_mutex is released (ps4_guest_gpu_map): a guest protects few extents at a time.
    enum { GPU_CHANGES = 16 };
    struct { uint64_t addr, size; bool map; } changes[GPU_CHANGES];
    size_t nchanges = 0;
    bool more = false;
    pthread_mutex_lock(&proc->vm_mutex);
    GuestVMExtent *curr = proc->vm_extents;
    while (curr) {
        uint64_t cstart = curr->addr;
        uint64_t cend = curr->addr + curr->size;
        if (!curr->is_free && cstart < (aligned_addr + aligned_size) && cend > aligned_addr) {
            const bool was_gpu = !curr->is_reserved && ps4_guest_gpu_mapping(curr->prot, cstart, curr->size);
            const bool is_gpu = !curr->is_reserved && ps4_guest_gpu_mapping(prot, cstart, curr->size);
            if (was_gpu != is_gpu) {
                if (nchanges < GPU_CHANGES) {
                    changes[nchanges].addr = cstart;
                    changes[nchanges].size = curr->size;
                    changes[nchanges].map = is_gpu;
                    nchanges++;
                } else {
                    more = true;
                    break;
                }
            }
            curr->prot = prot;
        }
        curr = curr->next;
    }
    pthread_mutex_unlock(&proc->vm_mutex);
    for (size_t i = 0; i < nchanges; i++) {
        if (changes[i].map) ps4_guest_gpu_map(changes[i].addr, changes[i].size);
        else ps4_guest_gpu_unmap(changes[i].addr, changes[i].size);
    }
    // The extents after the last one told have not been changed yet: protect them in turn.
    if (more) return sceKernelMprotect(ctx, addr, size, prot);

    return 0;
}

void shim_sceKernelMprotect(GuestContext *ctx) {
    const void *addr = (const void *)ctx->rdi;
    size_t size = (size_t)ctx->rsi;
    int prot = (int)ctx->rdx;
    int rc = sceKernelMprotect(ctx, addr, size, prot);
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}


// ---------------------------------------------------------------------------------
// sceKernelMtypeprotect / sceKernelBatchMap
// ---------------------------------------------------------------------------------

void ps4_gnm_notify_cpu_write(uint64_t addr, uint64_t size) __attribute__((weak));

// int sceKernelMtypeprotect(void *addr, size_t len, int mtype, int prot)
//
// Changes the protection and the memory type (cache attribute: 0 WB_ONION, 3 WC_GARLIC,
// 10 WB_GARLIC ...) of the mapped part of [addr, addr+len). Behaviour follows shadPS4
// (libraries/kernel/memory.cpp sceKernelMtypeprotect): the range is widened to 16 KiB pages,
// the protection is applied, the type is recorded, GPU-visible copies are invalidated. A range
// without any mapping fails with EINVAL. The host maps guest memory once with full rights
// (there is no per-range host mprotect, see sceKernelMprotect), so protection and type are
// bookkeeping that sceKernelVirtualQuery and later calls observe; extents are split at the
// range edges so a small range inside a large mapping does not retag the whole mapping.
int sceKernelMtypeprotect(GuestContext *ctx, const void *addr, size_t size, int mtype, int prot) {
    if (!ctx) return 0x80020016; // ORBIS_KERNEL_ERROR_EINVAL
    if (size == 0) return 0;

    uint64_t vaddr = (uint64_t)addr;
    uint64_t start = vaddr & ~0x3fffULL;
    uint64_t span = (size + (vaddr - start) + 0x3fffULL) & ~0x3fffULL;
    uint64_t end = start + span;
    GuestContext *proc = ctx->process_ctx ? ctx->process_ctx : ctx;
    if (end < start || end > proc->mem_size) return 0x80020016;

    uint64_t covered = 0;
    pthread_mutex_lock(&proc->vm_mutex);
    for (GuestVMExtent *e = proc->vm_extents; e; e = e->next) {
        if (!e->is_free && e->addr < end && e->addr + e->size > start) covered++;
    }
    if (covered) {
        if (!recomp_vm_split_extent_at(proc, start) || !recomp_vm_split_extent_at(proc, end)) {
            pthread_mutex_unlock(&proc->vm_mutex);
            return 0x8002000c; // ORBIS_KERNEL_ERROR_ENOMEM: bookkeeping for the split is unavailable
        }
        for (GuestVMExtent *e = proc->vm_extents; e; e = e->next) {
            if (e->is_free || e->addr < start || e->addr + e->size > end) continue;
            e->prot = prot;
            e->mtype = mtype;
        }
    }
    pthread_mutex_unlock(&proc->vm_mutex);
    if (!covered) return 0x80020016;

    if (ps4_gnm_notify_cpu_write) ps4_gnm_notify_cpu_write(start, span);
    return 0;
}

void shim_sceKernelMtypeprotect(GuestContext *ctx) {
    int rc = sceKernelMtypeprotect(ctx, (const void *)ctx->rdi, (size_t)ctx->rsi, (int)ctx->rdx, (int)ctx->rcx);
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}

// int sceKernelBatchMap(SceKernelBatchMapEntry *entries, int numEntries, int *numEntriesOut)
//
// Runs the entries in order until the first failure. *numEntriesOut (may be NULL) receives the
// number of entries that completed, written on failure too; the failed entry is not counted.
// The result is the failed entry's error, or 0. Entry layout, operation numbers and the
// failure rules follow shadPS4 (libraries/kernel/memory.cpp sceKernelBatchMap2, SDK struct
// SceKernelBatchMapEntry): length == 0 or an unknown operation fails with EINVAL, a NULL
// array with a positive count too. The map operations pass MAP_FIXED (0x10), exactly like
// sceKernelBatchMap does on the console; `start` is the requested address (0 = anywhere) and
// receives the mapped address.
// The map operations pass MAP_FIXED. When an address was requested and the allocator placed the
// mapping elsewhere (it falls back to any free range when the requested one is taken) the
// console fails the entry; undo the stray mapping and fail it too.
static int batch_fixed_result(GuestContext *ctx, int result, uint64_t requested, void *mapped, uint64_t length) {
    if (result != 0 || requested == 0 || (uint64_t)mapped == requested) return result;
    recomp_vm_free(ctx, (uint64_t)mapped, (size_t)length);
    return 0x8002000c; // ORBIS_KERNEL_ERROR_ENOMEM
}

int sceKernelBatchMap(GuestContext *ctx, OrbisKernelBatchMapEntry *entries, int numEntries, int *numEntriesOut) {
    return sceKernelBatchMap2(ctx, entries, numEntries, numEntriesOut, 0x10 /* MAP_FIXED */);
}

// int sceKernelBatchMap2(SceKernelBatchMapEntry *entries, int numEntries, int *numEntriesOut, int flags)
//
// sceKernelBatchMap with the map flags given by the caller (as in shadPS4) instead of MAP_FIXED.
int sceKernelBatchMap2(GuestContext *ctx, OrbisKernelBatchMapEntry *entries, int numEntries, int *numEntriesOut,
                       int flags) {
    int result = 0;
    int processed = 0;
    for (int i = 0; i < numEntries; i++) {
        OrbisKernelBatchMapEntry *e = entries ? &entries[i] : NULL;
        if (!e || e->length == 0 || (uint32_t)e->operation > ORBIS_KERNEL_BATCH_MAP_TYPE_PROTECT) {
            result = 0x80020016; // ORBIS_KERNEL_ERROR_EINVAL
            break;
        }
        const int prot = (uint8_t)e->protection;
        void *mapped = (void *)e->start;
        switch (e->operation) {
        case ORBIS_KERNEL_BATCH_MAP_DIRECT:
            result = sceKernelMapDirectMemory(ctx, &mapped, (size_t)e->length, prot, flags,
                                              (off_t)e->offset, 0);
            result = batch_fixed_result(ctx, result, e->start, mapped, e->length);
            if (result == 0) e->start = (uint64_t)mapped;
            break;
        case ORBIS_KERNEL_BATCH_MAP_UNMAP:
            result = recomp_vm_free(ctx, e->start, (size_t)e->length) == 0 ? 0 : 0x80020016;
            break;
        case ORBIS_KERNEL_BATCH_MAP_PROTECT:
            result = sceKernelMprotect(ctx, (const void *)e->start, (size_t)e->length, prot);
            break;
        case ORBIS_KERNEL_BATCH_MAP_FLEXIBLE:
            result = sceKernelMapNamedFlexibleMemory(ctx, &mapped, (size_t)e->length, prot, flags, "anon");
            result = batch_fixed_result(ctx, result, e->start, mapped, e->length);
            if (result == 0) e->start = (uint64_t)mapped;
            break;
        case ORBIS_KERNEL_BATCH_MAP_TYPE_PROTECT:
            result = sceKernelMtypeprotect(ctx, (const void *)e->start, (size_t)e->length, (uint8_t)e->type, prot);
            break;
        }
        if (result != 0) break;
        processed++;
    }
    if (numEntriesOut) *numEntriesOut = processed;
    return result;
}

void shim_sceKernelBatchMap(GuestContext *ctx) {
    OrbisKernelBatchMapEntry *entries =
        ctx->rdi ? (OrbisKernelBatchMapEntry *)(ctx->mem_base + ctx->rdi) : NULL;
    int *out = ctx->rdx ? (int *)(ctx->mem_base + ctx->rdx) : NULL;
    int rc = sceKernelBatchMap(ctx, entries, (int)ctx->rsi, out);
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}

void shim_sceKernelBatchMap2(GuestContext *ctx) {
    OrbisKernelBatchMapEntry *entries =
        ctx->rdi ? (OrbisKernelBatchMapEntry *)(ctx->mem_base + ctx->rdi) : NULL;
    int *out = ctx->rdx ? (int *)(ctx->mem_base + ctx->rdx) : NULL;
    int rc = sceKernelBatchMap2(ctx, entries, (int)ctx->rsi, out, (int)ctx->rcx);
    ctx->rax = (uint64_t)(int64_t)rc;
    SHIM_RETURN();
}
