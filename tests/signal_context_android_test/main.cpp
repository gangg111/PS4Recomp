// SPDX-License-Identifier: GPL-2.0-or-later
//
// Checks shadps4-video's common/signal_context.cpp on Linux ARM64 (Android) with real faults:
// a read of a PROT_NONE page, a write to a PROT_READ page, a cache maintenance instruction
// (dc civac, which the CPU reports with WnR set) on a PROT_NONE page, and a jump into a
// non-executable page. The SIGSEGV handler records what IsWriteError, IsExecuteError and GetRip
// say, then makes the page accessible so the access completes.
//
//   signal_context_android_test [--negative]
// --negative expects the write to be reported as a read, and must fail.

#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

#include "common/signal_context.h"

static int g_failures;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                   \
            g_failures++;                                                                          \
        }                                                                                          \
    } while (0)

struct Fault {
    int count;
    void* addr;
    void* pc;
    bool write;
    bool execute;
};

static Fault g_fault;
static size_t g_page;

static void Handler(int, siginfo_t* info, void* ctx) {
    g_fault.count++;
    g_fault.addr = info->si_addr;
    g_fault.pc = Common::GetRip(ctx);
    g_fault.write = Common::IsWriteError(ctx);
    g_fault.execute = Common::IsExecuteError(ctx);
    auto* page = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(info->si_addr) & ~(g_page - 1));
    mprotect(page, g_page, PROT_READ | PROT_WRITE | PROT_EXEC);
}

[[gnu::noinline]] static uint32_t Read(volatile uint32_t* p) {
    return *p;
}

[[gnu::noinline]] static void Write(volatile uint32_t* p) {
    *p = 0x1234;
}

[[gnu::noinline]] static void CleanInvalidate(void* p) {
    asm volatile("dc civac, %0" ::"r"(p) : "memory");
}

// The handler changes g_fault behind the compiler's back: without this it may keep values from
// before the faulting call.
static void SignalFence() {
    std::atomic_signal_fence(std::memory_order_seq_cst);
}

// The access instruction lies in the first 64 bytes of the function.
static bool PcIn(void* pc, const void* fn) {
    const auto p = reinterpret_cast<uintptr_t>(pc);
    const auto f = reinterpret_cast<uintptr_t>(fn);
    return p >= f && p < f + 64;
}

int main(int argc, char** argv) {
    const bool negative = argc > 1 && !std::strcmp(argv[1], "--negative");
    g_page = static_cast<size_t>(sysconf(_SC_PAGESIZE));

    struct sigaction sa {};
    sa.sa_sigaction = Handler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    CHECK(sigaction(SIGSEGV, &sa, nullptr) == 0);

    auto* mem = static_cast<uint8_t*>(
        mmap(nullptr, 4 * g_page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    CHECK(mem != MAP_FAILED);

    // Read of a PROT_NONE page.
    auto* read_page = reinterpret_cast<volatile uint32_t*>(mem);
    *read_page = 7;
    mprotect(mem, g_page, PROT_NONE);
    g_fault = {};
    CHECK(Read(read_page + 3) == 0);
    SignalFence();
    CHECK(g_fault.count == 1 && g_fault.addr == (void*)(read_page + 3));
    CHECK(!g_fault.write && !g_fault.execute);
    CHECK(PcIn(g_fault.pc, reinterpret_cast<const void*>(&Read)));

    // Write to a PROT_READ page.
    auto* write_page = reinterpret_cast<volatile uint32_t*>(mem + g_page);
    mprotect(mem + g_page, g_page, PROT_READ);
    g_fault = {};
    Write(write_page + 5);
    SignalFence();
    CHECK(g_fault.count == 1 && g_fault.addr == (void*)(write_page + 5));
    CHECK(g_fault.write != negative);
    CHECK(!g_fault.execute);
    CHECK(PcIn(g_fault.pc, reinterpret_cast<const void*>(&Write)));
    CHECK(write_page[5] == 0x1234);

    // Cache maintenance on a PROT_NONE page: reported with WnR = 1, but not a write.
    mprotect(mem + 2 * g_page, g_page, PROT_NONE);
    g_fault = {};
    CleanInvalidate(mem + 2 * g_page + 64);
    SignalFence();
    std::printf("dc civac on PROT_NONE: %d fault(s)\n", g_fault.count);
    if (g_fault.count) {
        CHECK(!g_fault.write && !g_fault.execute);
        CHECK(PcIn(g_fault.pc, reinterpret_cast<const void*>(&CleanInvalidate)));
    }

    // Jump into a readable, non-executable page holding `ret`.
    auto* code = reinterpret_cast<uint32_t*>(mem + 3 * g_page);
    code[0] = 0xd65f03c0; // ret
    __builtin___clear_cache(reinterpret_cast<char*>(code), reinterpret_cast<char*>(code + 1));
    mprotect(mem + 3 * g_page, g_page, PROT_READ);
    g_fault = {};
    reinterpret_cast<void (*)()>(code)();
    SignalFence();
    CHECK(g_fault.count == 1 && g_fault.addr == code);
    CHECK(g_fault.execute && !g_fault.write);
    CHECK(g_fault.pc == code);

    if (g_failures) {
        std::fprintf(stderr, "signal_context_android_test: %d failures\n", g_failures);
        return 1;
    }
    std::printf("signal_context_android_test: passed\n");
    return 0;
}
