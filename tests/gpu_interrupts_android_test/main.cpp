// SPDX-License-Identifier: GPL-2.0-or-later
//
// Checks, on Linux ARM64 (Android), how the video core's command processor reaches the runtime:
// - pkg/runtime/vulkan/gpu_interrupts.cpp: the interrupts raised through shadPS4's Platform::IrqC
//   (core/platform.h) reach ps4_gnm_signal_interrupt with their ids, on the thread that raises
//   them; GfxFlip and GpuIdle do not; connecting twice registers once.
// - pkg/runtime/vulkan/video_out_port.cpp: IsVoLabel recognises a flip label by its host pointer
//   and nothing outside guest memory, and WaitVoLabel returns once another thread clears the label
//   and calls ps4_vk_flip_label_released, as ps4_videoout.c does.
// The test stands in for ps4_gnm_signal_interrupt, ps4_guest_memory_base and
// ps4_videoout_is_flip_label, so it checks the connections, not the runtime's event queues or
// video out.
//
//   gpu_interrupts_android_test [--negative]
// --negative expects GfxFlip to be delivered and a pointer outside guest memory to be a label,
// and must fail.
//
// Build (repository root, NDK r29; V=3rdparty/shadps4-video/src, G=3rdparty/gcn-recompiler):
//   clang++ --target=aarch64-linux-android30 -std=c++23 -O2 -DANDROID \
//     -DFMT_USE_NONTYPE_TEMPLATE_ARGS=0 -I pkg/runtime/vulkan/shim -I pkg/runtime/vulkan -I $V \
//     -I $G/src -isystem $G/externals/fmt/include -isystem $G/externals/magic_enum/include \
//     -isystem $G/externals/boost \
//     tests/gpu_interrupts_android_test/main.cpp pkg/runtime/vulkan/gpu_interrupts.cpp \
//     pkg/runtime/vulkan/video_out_port.cpp \
//     $G/src/compat/shim.cpp $G/src/common/path_util.cpp $G/externals/fmt/src/format.cc \
//     -static-libstdc++ -o gpu_interrupts_android_test

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

#include "core/libraries/videoout/driver.h"
#include "core/platform.h"
#include "gpu_interrupts.h"

static std::vector<std::pair<uint32_t, std::thread::id>> g_delivered;

extern "C" void ps4_gnm_signal_interrupt(uint32_t irq_id) {
    g_delivered.emplace_back(irq_id, std::this_thread::get_id());
}

// Guest memory of 64 KiB, with 16 flip labels at guest address 0x1000.
alignas(8) static uint8_t g_guest[0x10000];
constexpr uint64_t kLabels = 0x1000;

extern "C" uint8_t* ps4_guest_memory_base(uint64_t* size) {
    *size = sizeof(g_guest);
    return g_guest;
}

extern "C" int ps4_videoout_is_flip_label(uint64_t addr) {
    return addr >= kLabels && addr < kLabels + 16 * 8 && (addr - kLabels) % 8 == 0;
}

extern "C" void ps4_vk_flip_label_released(void);

int main(int argc, char** argv) {
    const bool negative = argc > 1 && std::strcmp(argv[1], "--negative") == 0;
    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        if (!ok) {
            std::fprintf(stderr, "FAIL %s\n", what);
            failures++;
        }
    };

    ps4_vk_connect_gpu_interrupts();
    ps4_vk_connect_gpu_interrupts();

    using Platform::InterruptId;
    const InterruptId raised[] = {
        InterruptId::GfxEop,         InterruptId::GfxFlip,        InterruptId::GpuIdle,
        InterruptId::Compute0RelMem, InterruptId::Compute1RelMem, InterruptId::Compute2RelMem,
        InterruptId::Compute3RelMem, InterruptId::Compute4RelMem, InterruptId::Compute5RelMem,
        InterruptId::Compute6RelMem,
    };
    std::thread::id gpu_thread;
    std::thread gpu([&] {
        gpu_thread = std::this_thread::get_id();
        for (const auto irq : raised) {
            Platform::IrqC::Instance()->Signal(irq);
        }
    });
    gpu.join();

    std::vector<uint32_t> expected{0x40, 0, 1, 2, 3, 4, 5, 6};
    if (negative) {
        expected.insert(expected.begin() + 1, 0x08);
    }
    check(g_delivered.size() == expected.size(), "one delivery per connected interrupt");
    for (size_t i = 0; i < g_delivered.size() && i < expected.size(); ++i) {
        check(g_delivered[i].first == expected[i], "interrupt id");
        check(g_delivered[i].second == gpu_thread, "delivered on the raising thread");
    }

    // Video out port.
    auto& port = Libraries::VideoOut::RuntimeVoPort();
    auto* labels = reinterpret_cast<std::atomic<uint64_t>*>(g_guest + kLabels);
    check(port.IsVoLabel(reinterpret_cast<const u64*>(g_guest + kLabels)), "first label");
    check(port.IsVoLabel(reinterpret_cast<const u64*>(g_guest + kLabels + 15 * 8)), "last label");
    check(!port.IsVoLabel(reinterpret_cast<const u64*>(g_guest + kLabels + 16 * 8)),
          "after the labels");
    static u64 outside = 0;
    check(port.IsVoLabel(&outside) == negative, "outside guest memory");

    labels[3].store(1, std::memory_order_relaxed);
    std::thread flip([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        labels[3].store(0, std::memory_order_release);
        ps4_vk_flip_label_released();
    });
    const auto t0 = std::chrono::steady_clock::now();
    port.WaitVoLabel([&] { return labels[3].load(std::memory_order_acquire) == 0; });
    const auto waited = std::chrono::steady_clock::now() - t0;
    flip.join();
    check(labels[3].load() == 0, "label cleared when the wait returns");
    check(waited >= std::chrono::milliseconds(40), "the wait blocked until the flip");

    if (failures) {
        std::printf("FAIL %d checks\n", failures);
        return 1;
    }
    std::printf("PASS (%zu interrupts delivered, label wait %lld ms)\n", g_delivered.size(),
                static_cast<long long>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(waited).count()));
    return 0;
}
