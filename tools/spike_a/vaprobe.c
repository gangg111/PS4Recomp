// SPDX-License-Identifier: GPL-2.0-or-later
// Reproduces the guest memory reservation of recomp_init_runtime (recomp_runtime.c:404-426):
// mmap(size) with the address hint `size`, accepted only if the mapping lies at or above `size`.
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>

int main(void) {
    const uint64_t gib = 1ull << 30;
    const uint64_t sizes[] = {2048 * gib, 1024 * gib, 256 * gib, 200 * gib, 128 * gib, 64 * gib};
    for (unsigned i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        uint64_t sz = sizes[i];
        void *p = mmap((void *)(uintptr_t)sz, sz, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        int ok = p != MAP_FAILED && (uint64_t)(uintptr_t)p >= sz;
        printf("size=%4llu GiB mmap=%s addr=%p end=0x%llx runtime_accepts=%d\n", (unsigned long long)(sz / gib),
               p == MAP_FAILED ? "FAIL" : "ok", p, p == MAP_FAILED ? 0ull : (unsigned long long)((uintptr_t)p + sz), ok);
        if (p != MAP_FAILED) munmap(p, sz);
    }
    return 0;
}
