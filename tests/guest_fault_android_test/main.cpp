// SPDX-License-Identifier: GPL-2.0-or-later
//
// Checks the path a fault in guest memory takes on Linux ARM64 (Android), with real faults:
// pkg/runtime/core/ps4_guest_fault.c (the crash handler's first step) and the video core's
// Core::Signals (pkg/runtime/vulkan/shim/core/signals.cpp), with shadps4-video's
// common/signal_context.cpp telling writes from reads.
//
// The test's SIGSEGV handler stands in for recomp_runtime.c's crash_handler, whose first
// statement is the same ps4_guest_fault_try_handle call; a fault that call does not own is
// counted here instead of ending the process.
//
//   guest_fault_android_test [--negative]
// --negative registers guest memory one page off, so the handlers see wrong guest addresses and
// the test must fail.
//
// Build (repository root, NDK r29 clang++; V=3rdparty/shadps4-video/src,
// G=3rdparty/gcn-recompiler):
//   clang++ --target=aarch64-linux-android30 -std=c++23 -O2 -DANDROID \
//     -DFMT_USE_NONTYPE_TEMPLATE_ARGS=0 -I pkg/runtime/vulkan/shim -I pkg/runtime -I $V \
//     -I $G/src -isystem $G/externals/fmt/include -isystem $G/externals/magic_enum/include \
//     -isystem $G/externals/boost tests/guest_fault_android_test/main.cpp \
//     -x c pkg/runtime/core/ps4_guest_fault.c -x none pkg/runtime/vulkan/shim/core/signals.cpp \
//     $V/common/signal_context.cpp $G/src/compat/shim.cpp $G/src/common/path_util.cpp \
//     $G/externals/fmt/src/format.cc -static-libstdc++ -o guest_fault_android_test

#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <sys/mman.h>
#include <unistd.h>

#include "common/signal_context.h"
#include "core/ps4_guest_fault.h"
#include "core/signals.h"

static int g_failures;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                   \
            g_failures++;                                                                          \
        }                                                                                          \
    } while (0)

static size_t g_page;
static uint8_t* g_mem;         // the reservation guest memory lives in
static uint8_t* g_outside;     // a host page outside it
static uint64_t g_declined;    // guest page the tracker handler declines

struct Seen {
    std::atomic<int> count;
    std::atomic<uint64_t> addr;
    std::atomic<bool> write;
};
static Seen g_tracker, g_second, g_unowned;
// A handler that unprotects the wrong page makes the same store fault again forever; past this
// many faults the test unprotects the faulting page itself and fails.
static constexpr int FaultBudget = 64;
static std::atomic<int> g_faults, g_over_budget;
static std::atomic<int> g_order; // 1 = tracker ran before the second handler for the declined page

static void Unprotect(void* host) {
    auto* page = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(host) & ~(g_page - 1));
    mprotect(page, g_page, PROT_READ | PROT_WRITE);
}

// Priority 0, as the page tracker registers itself (page_manager.cpp, SignalImpl).
static bool TrackerHandler(void* context, void* fault_address) {
    const auto guest = reinterpret_cast<uint64_t>(fault_address);
    if ((guest & ~(g_page - 1)) == g_declined) {
        g_order.store(1);
        return false;
    }
    g_tracker.count++;
    g_tracker.addr = guest;
    g_tracker.write = Common::IsWriteError(context);
    Unprotect(g_mem + guest);
    return true;
}

static bool SecondHandler(void* context, void* fault_address) {
    const auto guest = reinterpret_cast<uint64_t>(fault_address);
    g_second.count++;
    g_second.addr = guest;
    g_second.write = Common::IsWriteError(context);
    if (g_order.load() == 1) {
        g_order.store(2);
    }
    Unprotect(g_mem + guest);
    return true;
}

static void Handler(int sig, siginfo_t* info, void* ctx) {
    if (++g_faults > FaultBudget) {
        g_over_budget++;
        Unprotect(info->si_addr);
        return;
    }
    if (ps4_guest_fault_try_handle(sig, info, ctx)) {
        return;
    }
    g_unowned.count++;
    g_unowned.addr = reinterpret_cast<uint64_t>(info->si_addr);
    Unprotect(info->si_addr);
}

static void SignalFence() {
    std::atomic_signal_fence(std::memory_order_seq_cst);
}

int main(int argc, char** argv) {
    const bool negative = argc > 1 && !std::strcmp(argv[1], "--negative");
    g_page = static_cast<size_t>(sysconf(_SC_PAGESIZE));

    constexpr size_t GuestPages = 8;
    g_mem = static_cast<uint8_t*>(mmap(nullptr, GuestPages * g_page, PROT_READ | PROT_WRITE,
                                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    g_outside = static_cast<uint8_t*>(
        mmap(nullptr, g_page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    CHECK(g_mem != MAP_FAILED && g_outside != MAP_FAILED);
    ps4_guest_memory_set(negative ? g_mem + g_page : g_mem, GuestPages * g_page);

    // Registered out of order: dispatch must still run priority 0 first.
    Core::Signals::Instance()->RegisterAccessViolationHandler(SecondHandler, 5);
    Core::Signals::Instance()->RegisterAccessViolationHandler(TrackerHandler, 0);

    struct sigaction sa {};
    sa.sa_sigaction = Handler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    CHECK(sigaction(SIGSEGV, &sa, nullptr) == 0);

    // 1. A guest write to a write-protected guest page: the tracker gets the guest address and a
    //    write, and the store completes after it returns.
    const uint64_t guest1 = 2 * g_page + 0x123;
    auto* p1 = reinterpret_cast<volatile uint8_t*>(g_mem + guest1);
    mprotect(g_mem + 2 * g_page, g_page, PROT_READ);
    *p1 = 0x5a;
    SignalFence();
    CHECK(g_tracker.count == 1);
    CHECK(g_tracker.addr == guest1);
    CHECK(g_tracker.write);
    CHECK(*p1 == 0x5a);
    CHECK(g_unowned.count == 0);

    // 2. A read of a no-access guest page: reported as a read.
    const uint64_t guest2 = 3 * g_page + 8;
    auto* p2 = reinterpret_cast<volatile uint32_t*>(g_mem + guest2);
    *p2 = 77;
    mprotect(g_mem + 3 * g_page, g_page, PROT_NONE);
    CHECK(*p2 == 77);
    SignalFence();
    CHECK(g_tracker.count == 2);
    CHECK(g_tracker.addr == guest2);
    CHECK(!g_tracker.write);

    // 3. A page the tracker declines goes to the next handler, after the tracker.
    g_declined = 4 * g_page;
    const uint64_t guest3 = 4 * g_page + 0x40;
    mprotect(g_mem + 4 * g_page, g_page, PROT_READ);
    *reinterpret_cast<volatile uint64_t*>(g_mem + guest3) = 1;
    SignalFence();
    CHECK(g_second.count == 1);
    CHECK(g_second.addr == guest3);
    CHECK(g_second.write);
    CHECK(g_order.load() == 2);
    g_declined = ~0ULL;

    // 4. A fault outside guest memory is not dispatched.
    const int tracker_before = g_tracker.count, second_before = g_second.count;
    mprotect(g_outside, g_page, PROT_READ);
    *reinterpret_cast<volatile uint8_t*>(g_outside + 5) = 1;
    SignalFence();
    CHECK(g_unowned.count == 1);
    CHECK(g_unowned.addr == reinterpret_cast<uint64_t>(g_outside + 5));
    CHECK(g_tracker.count == tracker_before && g_second.count == second_before);

    // 5. Two threads store to the same protected page at once; both stores land.
    const uint64_t guest5 = 5 * g_page;
    mprotect(g_mem + 5 * g_page, g_page, PROT_READ);
    auto* p5 = reinterpret_cast<volatile uint32_t*>(g_mem + guest5);
    std::atomic<bool> go{false};
    auto writer = [&](int slot) {
        while (!go.load()) {
        }
        p5[slot * 16] = 0x1000 + slot;
    };
    std::thread a{writer, 0}, b{writer, 1};
    go.store(true);
    a.join();
    b.join();
    CHECK(p5[0] == 0x1000 && p5[16] == 0x1001);
    CHECK(g_tracker.count >= tracker_before + 1 && g_tracker.count <= tracker_before + 2);
    CHECK(g_unowned.count == 1);

    CHECK(g_over_budget == 0);

    if (g_failures) {
        std::fprintf(stderr, "guest_fault_android_test: %d failures\n", g_failures);
        return 1;
    }
    std::printf("guest_fault_android_test: passed (tracker faults %d)\n", g_tracker.count.load());
    return 0;
}
