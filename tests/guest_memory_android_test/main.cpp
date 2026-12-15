// SPDX-License-Identifier: GPL-2.0-or-later
//
// Checks the video core's memory facade (pkg/runtime/vulkan/shim/core/memory.cpp) over the
// runtime's real guest memory code (kernel/memory/ps4_direct_mem.c), on Linux ARM64 (Android):
// - TryWriteBacking writes a page the guest view has write-protected, without a fault, and the
//   guest view sees the data; a guest write to that page still faults;
// - CopySparseMemory reads flexible and direct memory through the host view and zeros where the
//   guest has no physical pages, without touching the inaccessible guest view there;
// - TryWriteBacking fails where there are no physical pages and stops where they end;
// - ClampRangeSize, IsValidGpuMapping and GetUsableRegions as shadPS4's.
//
// The guest VM allocator is the stand-in of pkg/hosttest/testdata/direct_mem/vm_standins.c.
//
//   guest_memory_android_test [--negative]
// --negative tells the facade guest memory starts one page later, so Protect protects the wrong
// page and the test must fail.
//
// Build (repository root, NDK r29; V=3rdparty/shadps4-video/src, G=3rdparty/gcn-recompiler,
// D=pkg/hosttest/testdata/direct_mem, INC = -I of every directory under pkg/runtime/core,
// pkg/runtime/kernel and pkg/runtime/modules/libkernel):
//   clang --target=aarch64-linux-android30 -O2 -D_GNU_SOURCE $INC -I $D -c \
//     $D/vm_standins.c pkg/runtime/kernel/memory/ps4_direct_mem.c pkg/runtime/core/ps4_guest_fault.c
//   clang++ --target=aarch64-linux-android30 -std=c++23 -O2 -DANDROID -D_GNU_SOURCE \
//     -DFMT_USE_NONTYPE_TEMPLATE_ARGS=0 -I pkg/runtime/vulkan/shim -I $V -I $G/src $INC -I $D \
//     -isystem $G/externals/fmt/include -isystem $G/externals/magic_enum/include \
//     -isystem 3rdparty/shadps4-video-deps/ext-boost tests/guest_memory_android_test/main.cpp \
//     pkg/runtime/vulkan/shim/core/memory.cpp $G/src/compat/shim.cpp $G/src/common/path_util.cpp \
//     $G/externals/fmt/src/format.cc vm_standins.o ps4_direct_mem.o ps4_guest_fault.o \
//     -static-libstdc++ -o guest_memory_android_test

#include <csetjmp>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

#include "core/memory.h"
#include "ps4_direct_mem.h"
#include "ps4_guest_fault.h"
#include "vm_standins.h"

static int g_failures;

#define CHECK(c)                                                                \
    do {                                                                        \
        if (!(c)) {                                                             \
            std::fprintf(stderr, "%s:%d: FAIL %s\n", __FILE__, __LINE__, #c);   \
            g_failures++;                                                       \
        }                                                                       \
    } while (0)

// The faults the guest view raises: the handler counts one and jumps back.
static sigjmp_buf g_jump;
static volatile sig_atomic_t g_faults;

static void OnFault(int, siginfo_t*, void*) {
    g_faults = g_faults + 1;
    siglongjmp(g_jump, 1);
}

// Writes a byte through the guest view; whether that faulted.
static bool GuestStoreFaults(volatile u8* p, u8 v) {
    const sig_atomic_t before = g_faults;
    if (sigsetjmp(g_jump, 1) == 0) {
        *p = v;
    }
    return g_faults != before;
}

// The runtime's crash handler passes guest faults to this hook; the test owns none.
extern "C" bool ps4_guest_fault_hook(void*, uint64_t) {
    return false;
}

static GuestContext* g_ctx;

static u64 MapFlexible(u64 len) {
    void* va = nullptr;
    CHECK(sceKernelMapNamedFlexibleMemory(g_ctx, &va, len, 3, 0, "flex") == 0);
    return reinterpret_cast<u64>(va);
}

static u64 MapDirect(u64 len) {
    off_t phys = -1;
    CHECK(sceKernelAllocateDirectMemory(0, 0x150000000LL, len, 0x10000, 0, &phys) == 0);
    void* va = nullptr;
    CHECK(sceKernelMapDirectMemory(g_ctx, &va, len, 3, 0, phys, 0x4000) == 0);
    return reinterpret_cast<u64>(va);
}

int main(int argc, char** argv) {
    const bool negative = argc > 1 && std::strcmp(argv[1], "--negative") == 0;
    const u64 page = static_cast<u64>(sysconf(_SC_PAGESIZE));
    g_ctx = vm_standin_context(1ULL << 36);
    ps4_guest_memory_set(g_ctx->mem_base + (negative ? page : 0), g_ctx->mem_size);
    if (ps4_direct_mem_init() != 0) {
        std::fprintf(stderr, "ps4_direct_mem_init failed\n");
        return 1;
    }
    struct sigaction sa{};
    sa.sa_sigaction = OnFault;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);

    auto* memory = Core::Memory::Instance();
    memory->SetGuest(g_ctx);
    u8* g = g_ctx->mem_base;

    // Clamping, before anything is reserved: the extents are contiguous from the first one.
    const u64 flex = MapFlexible(0x10000);
    const u64 direct = MapDirect(0x8000);
    CHECK(memory->ClampRangeSize(flex, 0x1000) == 0x1000);
    CHECK(memory->ClampRangeSize(flex, 2ULL << 30) == direct + 0x8000 - flex);
    CHECK(memory->ClampRangeSize(direct + 0x100, 1ULL << 30) == 0x8000 - 0x100);
    CHECK(memory->IsValidGpuMapping(0xFFFFFFF000ULL, 0x1000 - 1));
    CHECK(!memory->IsValidGpuMapping(0xFFFFFFF000ULL, 0x1000));
    const auto regions = memory->GetAddressSpace().GetUsableRegions();
    CHECK(regions.iterative_size() == 1 && regions.begin()->lower() == 0 &&
          regions.begin()->upper() == g_ctx->mem_size);

    // A write-protected page: written through the host view without a fault.
    std::memset(g + flex, 0x11, 0x10000);
    memory->GetAddressSpace().Protect(flex, page, Core::MemoryPermission::Read);
    u8 data[200];
    std::memset(data, 0x5c, sizeof data);
    const sig_atomic_t faults_before = g_faults;
    CHECK(memory->TryWriteBacking(reinterpret_cast<void*>(flex + 100), data, sizeof data));
    CHECK(g_faults == faults_before);
    CHECK(g[flex + 99] == 0x11 && g[flex + 100] == 0x5c && g[flex + 299] == 0x5c &&
          g[flex + 300] == 0x11);
    CHECK(GuestStoreFaults(g + flex + 8, 1));
    CHECK(!GuestStoreFaults(g + flex + page + 8, 1));
    memory->GetAddressSpace().Protect(flex, page, Core::MemoryPermission::ReadWrite);
    CHECK(!GuestStoreFaults(g + flex + 8, 2));

    // A read over flexible memory, a reservation without physical pages (its guest view is
    // inaccessible) and direct memory.
    void* hole = nullptr;
    CHECK(sceKernelReserveVirtualRange(g_ctx, &hole, 0x8000, 0, 0x8000) == 0);
    const u64 flex2 = MapFlexible(0x8000);
    const u64 hole_va = reinterpret_cast<u64>(hole);
    CHECK(hole_va == direct + 0x8000 && flex2 == hole_va + 0x8000);
    std::memset(g + direct, 0x22, 0x8000);
    std::memset(g + flex2, 0x33, 0x8000);
    static u8 out[0x18000];
    std::memset(out, 0xee, sizeof out);
    memory->CopySparseMemory(direct, out, sizeof out);
    CHECK(out[0] == 0x22 && out[0x7fff] == 0x22);
    CHECK(out[0x8000] == 0 && out[0xffff] == 0);
    CHECK(out[0x10000] == 0x33 && out[0x17fff] == 0x33);

    // No physical pages: no write. Physical pages then none: the write stops at their end.
    CHECK(!memory->TryWriteBacking(reinterpret_cast<void*>(hole_va), data, sizeof data));
    CHECK(memory->TryWriteBacking(reinterpret_cast<void*>(hole_va - 100), data, sizeof data));
    CHECK(g[hole_va - 101] == 0x22 && g[hole_va - 100] == 0x5c && g[hole_va - 1] == 0x5c);

    if (g_failures) {
        std::printf("FAIL %d checks\n", g_failures);
        return 1;
    }
    std::printf("PASS\n");
    return 0;
}
