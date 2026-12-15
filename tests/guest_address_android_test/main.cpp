// SPDX-License-Identifier: GPL-2.0-or-later
//
// Checks, on Linux ARM64 (Android), that the video core turns guest addresses into pointers into
// the guest view (pkg/runtime/vulkan/shim/core/guest_address.h): the real PM4 packet accessors of
// 3rdparty/shadps4-video (WRITE_DATA, WAIT_REG_MEM, DMA_DATA, INDIRECT_BUFFER, COND_EXEC) and
// gcn-recompiler's GetParams with a translated code pointer, over a guest memory placed at an
// arbitrary host address. Integer results stay guest addresses; guest address 0 is nullptr.
// The test stands in for ps4_guest_memory_base.
//
//   guest_address_android_test [--negative]
// --negative expects the identity mapping shadPS4 assumes, and must fail.
//
// Build (repository root, NDK r29; V=3rdparty/shadps4-video/src, G=3rdparty/gcn-recompiler):
//   clang++ --target=aarch64-linux-android30 -std=c++23 -O2 -DANDROID \
//     -DFMT_USE_NONTYPE_TEMPLATE_ARGS=0 -I pkg/runtime/vulkan/shim -I $V -I $G/src \
//     -isystem $G/externals/fmt/include -isystem $G/externals/magic_enum/include \
//     -isystem $G/externals/boost \
//     tests/guest_address_android_test/main.cpp $G/src/compat/shim.cpp \
//     $G/src/common/path_util.cpp $G/externals/fmt/src/format.cc \
//     -static-libstdc++ -o guest_address_android_test

#include <chrono>
#include <cstdio>
#include <cstring>
#include <span>
#include <vector>

#include "core/guest_address.h"
#include "video_core/amdgpu/pm4_cmds.h"
#include "video_core/amdgpu/regs_shader.h"

// Guest memory of 1 MiB; the test's guest addresses lie inside it.
alignas(4096) static u8 g_guest[1 << 20];

extern "C" uint8_t* ps4_guest_memory_base(uint64_t* size) {
    *size = sizeof(g_guest);
    return g_guest;
}

// Library functions pm4_cmds.h declares (GPU clock); not called by the checks.
extern "C" uint32_t sceGnmGetGpuCoreClockFrequency(void) {
    return 800000000u;
}
extern "C" uint64_t sceKernelGetTscFrequency(void) {
    return 1000000000u;
}
extern "C" uint64_t sceKernelReadTsc(void) {
    return 0;
}

int main(int argc, char** argv) {
    const bool negative = argc > 1 && std::strcmp(argv[1], "--negative") == 0;
    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        if (!ok) {
            std::fprintf(stderr, "FAIL %s\n", what);
            failures++;
        }
    };
    // What a pointer to guest address g must be: mem_base + g, or g itself under --negative.
    auto expected = [&](u64 g) -> const void* {
        return negative ? reinterpret_cast<const void*>(g) : g_guest + g;
    };

    // The helpers.
    check(Core::FromGuestAddress<u64*>(0) == nullptr, "guest address 0 is nullptr");
    check(Core::FromGuestAddress<u64>(0x1234) == 0x1234, "integer stays a guest address");
    check(Core::FromGuestAddress<const u8*>(0x1234) == expected(0x1234), "pointer to guest");
    check(Core::ToGuestAddress(g_guest + 0x4000) == 0x4000, "host pointer back to guest");

    // WRITE_DATA: the destination as a pointer and as an address.
    alignas(8) u32 words[32]{};
    auto* write_data = reinterpret_cast<AmdGpu::PM4CmdWriteData*>(words);
    write_data->addr64 = 0x2000;
    check(write_data->Address<u64*>() == expected(0x2000), "WRITE_DATA pointer");
    check(write_data->Address<VAddr>() == 0x2000, "WRITE_DATA address");

    // WAIT_REG_MEM: the poll reads guest memory.
    std::memset(words, 0, sizeof(words));
    auto* wait = reinterpret_cast<AmdGpu::PM4CmdWaitRegMem*>(words);
    wait->function.Assign(AmdGpu::PM4CmdWaitRegMem::Function::Equal);
    wait->mem_space.Assign(AmdGpu::PM4CmdWaitRegMem::MemSpace::Memory);
    wait->poll_addr_lo_raw = 0x3000;
    wait->poll_addr_hi = 0;
    wait->ref = 0xcafe;
    wait->mask = 0xffffffffu;
    check(wait->Address<const u32*>() == expected(0x3000), "WAIT_REG_MEM pointer");
    if (!negative) {
        const std::vector<u32> regs(16, 0);
        *reinterpret_cast<u32*>(g_guest + 0x3000) = 0xcafe;
        check(wait->Test(regs), "WAIT_REG_MEM sees the guest's value");
        *reinterpret_cast<u32*>(g_guest + 0x3000) = 0xbeef;
        check(!wait->Test(regs), "WAIT_REG_MEM sees the guest's new value");
    }

    // DMA_DATA: addresses stay guest addresses, pointers point into the guest view.
    std::memset(words, 0, sizeof(words));
    auto* dma = reinterpret_cast<AmdGpu::PM4DmaData*>(words);
    dma->src_addr_lo = 0x5000;
    dma->src_addr_hi = 0;
    dma->dst_addr_lo = 0x6000;
    dma->dst_addr_hi = 0;
    check(dma->SrcAddress<VAddr>() == 0x5000, "DMA_DATA source address");
    check(dma->DstAddress<u8*>() == expected(0x6000), "DMA_DATA destination pointer");

    // INDIRECT_BUFFER: the command buffer it calls.
    std::memset(words, 0, sizeof(words));
    auto* ib = reinterpret_cast<AmdGpu::PM4CmdIndirectBuffer*>(words);
    ib->ibase_lo = 0x7000;
    check(ib->Address<const u32>() == expected(0x7000), "INDIRECT_BUFFER pointer");

    // COND_EXEC: the condition.
    std::memset(words, 0, sizeof(words));
    auto* cond = reinterpret_cast<AmdGpu::PM4CmdCondExec*>(words);
    cond->bool_addr_lo.Assign(0x8000 >> 2);
    check(cond->Address() == expected(0x8000), "COND_EXEC pointer");

    // A shader program at guest address 0x10000: GetParams reads its binary info through the
    // translated pointer, as the pipeline cache's GetGuestParams does.
    if (!negative) {
        auto* code = reinterpret_cast<u32*>(g_guest + 0x10000);
        code[0] = 0xBEEB03FF; // s_mov_b32 vcc_hi, literal
        code[1] = 3;          // the binary info follows at code + (3 + 1) * 2
        auto* info = reinterpret_cast<AmdGpu::BinaryInfo*>(code + 8);
        info->signature = AmdGpu::BinaryInfo::signature_ref;
        info->length = 64;
        info->shader_hash = 0x1122334455667788ull;
        AmdGpu::ShaderProgram pgm{};
        pgm.address = 0x10000 >> 8;
        const auto params =
            AmdGpu::GetParams(pgm, Core::FromGuestAddress<const u32*>(pgm.Address<u64>()));
        check(params.code.data() == code, "program code in the guest view");
        check(params.code.size() == 16, "program length from its binary info");
        check(params.hash == 0x1122334455667788ull, "program hash from its binary info");
    }

    if (failures) {
        std::printf("FAIL %d checks\n", failures);
        return 1;
    }
    std::printf("PASS (guest memory at host %p)\n", static_cast<void*>(g_guest));
    return 0;
}
