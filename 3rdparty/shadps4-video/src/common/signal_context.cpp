// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/arch.h"
#include "common/signal_context.h"

#ifdef _WIN32
#include <windows.h>
#elif defined(__FreeBSD__)
#include <machine/npx.h>
#include <sys/ucontext.h>
#else
#include <sys/ucontext.h>
#endif

// ps4recomp: Linux ARM64 (Android) fault context (docs/shadps4-video-custom-patches.md,
// "Linux ARM64 fault context").
#if defined(__linux__) && defined(ARCH_ARM64)
#include <cstring>
#include <asm/sigcontext.h>
#include "common/assert.h"
#endif

namespace Common {

#if defined(__linux__) && defined(ARCH_ARM64)
// The ESR the kernel saved for a data or instruction abort: an esr_context record among the
// records in uc_mcontext.__reserved, which ends with a record of magic 0. The kernel writes it
// for every fault it delivers as SIGSEGV or SIGBUS; without it a write cannot be told from a read.
static u64 GetEsr(void* ctx) {
    const auto& mc = static_cast<ucontext_t*>(ctx)->uc_mcontext;
    const u8* reserved = reinterpret_cast<const u8*>(mc.__reserved);
    size_t offset = 0;
    while (offset + sizeof(_aarch64_ctx) <= sizeof(mc.__reserved)) {
        _aarch64_ctx head;
        std::memcpy(&head, reserved + offset, sizeof(head));
        if (head.magic == 0 || head.size < sizeof(head)) {
            break;
        }
        if (head.magic == ESR_MAGIC && offset + sizeof(esr_context) <= sizeof(mc.__reserved)) {
            esr_context esr;
            std::memcpy(&esr, reserved + offset, sizeof(esr));
            return esr.esr;
        }
        offset += head.size;
    }
    UNREACHABLE_MSG("no ESR record in the signal context");
}

// ESR_EL1 fields (Arm ARM D17.2.40).
static constexpr u64 EsrEcShift = 26;
static constexpr u64 EsrEcInstructionAbortLowerEl = 0x20;
static constexpr u64 EsrWnR = 1ULL << 6; // Data abort: write, not read.
static constexpr u64 EsrCm = 1ULL << 8;  // Data abort: cache maintenance (reports WnR = 1).
#endif

void* GetRip(void* ctx) {
#if defined(_WIN32)
    return (void*)((EXCEPTION_POINTERS*)ctx)->ContextRecord->Rip;
#elif defined(__APPLE__) && defined(ARCH_X86_64)
    return (void*)((ucontext_t*)ctx)->uc_mcontext->__ss.__rip;
#elif defined(__APPLE__) && defined(ARCH_ARM64)
    return (void*)((ucontext_t*)ctx)->uc_mcontext->__ss.__pc;
#elif defined(__FreeBSD__)
    return (void*)((ucontext_t*)ctx)->uc_mcontext.mc_rip;
#elif defined(ARCH_X86_64)
    return (void*)((ucontext_t*)ctx)->uc_mcontext.gregs[REG_RIP];
#elif defined(__linux__) && defined(ARCH_ARM64)
    return (void*)((ucontext_t*)ctx)->uc_mcontext.pc;
#else
#error "Unsupported architecture"
#endif
}

bool IsWriteError(void* ctx) {
#if defined(_WIN32)
    return ((EXCEPTION_POINTERS*)ctx)->ExceptionRecord->ExceptionInformation[0] == 1;
#elif defined(__APPLE__) && defined(ARCH_X86_64)
    return ((ucontext_t*)ctx)->uc_mcontext->__es.__err & 0x2;
#elif defined(__APPLE__) && defined(ARCH_ARM64)
    return ((ucontext_t*)ctx)->uc_mcontext->__es.__esr & 0x40;
#elif defined(__FreeBSD__) && defined(ARCH_X86_64)
    return ((ucontext_t*)ctx)->uc_mcontext.mc_err & 0x2;
#elif defined(ARCH_X86_64)
    return ((ucontext_t*)ctx)->uc_mcontext.gregs[REG_ERR] & 0x2;
#elif defined(__linux__) && defined(ARCH_ARM64)
    // As the kernel's is_write_abort(): cache maintenance reports WnR but is not a write.
    const u64 esr = GetEsr(ctx);
    return (esr & EsrWnR) && !(esr & EsrCm);
#else
#error "Unsupported architecture"
#endif
}

bool IsExecuteError(void* ctx) {
#if defined(_WIN32)
    return ((EXCEPTION_POINTERS*)ctx)->ExceptionRecord->ExceptionInformation[0] == 0xf;
#elif defined(__APPLE__) && defined(ARCH_X86_64)
    return ((ucontext_t*)ctx)->uc_mcontext->__es.__err & 0x10;
#elif defined(__FreeBSD__) && defined(ARCH_X86_64)
    return ((ucontext_t*)ctx)->uc_mcontext.mc_err & 0x10;
#elif defined(ARCH_X86_64)
    return ((ucontext_t*)ctx)->uc_mcontext.gregs[REG_ERR] & 0x10;
#elif defined(__linux__) && defined(ARCH_ARM64)
    return ((GetEsr(ctx) >> EsrEcShift) & 0x3f) == EsrEcInstructionAbortLowerEl;
#else
#error "Unsupported architecture"
#endif
}

} // namespace Common
