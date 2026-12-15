// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Vulkan GPU backend of the Android build (pkg/runtime/vulkan/gpu_backend.cpp) run on the
// device's GPU through the runtime's GPU backend interface (pkg/runtime/core/ps4_gpu.h), the calls
// libSceGnmDriver and libSceVideoOut make. The video core draws into a window from AImageReader,
// whose images the test reads back.
//
// 1. Graphics: a command buffer in guest memory with EVENT_WRITE_EOP: the 64-bit fence value
//    lands in guest memory and the end-of-pipe interrupt reaches the runtime.
// 2. Compute: a ring mapped to compute queue slot 3 on pipe 2, with RELEASE_MEM: the label lands
//    in guest memory, the interrupt with the pipe's id reaches the runtime and the command
//    processor advances the queue's read pointer to the end of the packet.
// 3. A flip behind a command buffer that waits (WAIT_REG_MEM) for a label: the flip is not reached
//    while the wait holds; once the test writes the label, on_reached and then on_done run, and
//    the 1280x720 linear A8R8G8B8 buffer (left half red, right half blue) is on the 1600x720
//    window, letterboxed. ps4_gpu_destroy leaves on_done run exactly once.
//
// The test stands in for the rest of the runtime: guest memory (an anonymous mapping, all of it
// mapped), the GPU interrupt and flip label entry points, the SDK version, the guest clock and
// stb_image_write (the runtime's ps4_jpegenc.c defines it). The presenter's pacing is the
// runtime's own (ps4_present_queue.c, ps4_vblank_clock.c, linked in).
//
//   vk_renderer_android_test <scratch dir> [--negative]
// --negative drops the interrupts, sets the label the flip waits for in advance and fills the
// display buffer with green, so those checks must fail.
//
// Build: cmake -DPS4_VK_TESTS=ON for pkg/runtime/vulkan (see its CMakeLists.txt).

#include <android/hardware_buffer.h>
#include <media/NdkImage.h>
#include <media/NdkImageReader.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <sys/mman.h>
#include <thread>

#include "common/path_util.h"
#include "gpu_backend.h"
#include "ps4_gpu.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

namespace {

constexpr uint64_t kGuestSize = 64ull << 20;
uint8_t* g_guest = nullptr;
std::atomic<uint32_t> g_eop_interrupts{0};
std::atomic<uint32_t> g_compute_interrupts{0};

constexpr uint64_t kFenceAddr = 0x100000;
constexpr uint64_t kFenceValue = 0x1122334455667788ull;
constexpr uint64_t kWaitLabelAddr = 0x110000;
constexpr uint64_t kComputeLabelAddr = 0x120000;
constexpr uint32_t kComputeLabelValue = 0xC0FFEE01u;
constexpr uint64_t kReadPtrAddr = 0x130000;
constexpr uint64_t kGfxDcbAddr = 0x200000;
constexpr uint64_t kWaitDcbAddr = 0x210000;
constexpr uint64_t kRingAddr = 0x300000;
constexpr uint32_t kRingDw = 256;
constexpr uint32_t kComputeSlot = 3, kComputePipe = 2;
constexpr uint64_t kFrameAddr = 0x400000;
constexpr uint32_t kFrameW = 1280, kFrameH = 720;
constexpr int32_t kWindowW = 1600, kWindowH = 720;
constexpr uint32_t kA8R8G8B8Srgb = 0x80000000u, kLinear = 1;

using Clock = std::chrono::steady_clock;

template <typename F>
bool WaitFor(F&& done, std::chrono::milliseconds timeout) {
    const auto end = Clock::now() + timeout;
    while (!done()) {
        if (Clock::now() > end) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

constexpr uint32_t Type3(uint32_t opcode, uint32_t body_dw) {
    return (3u << 30) | ((body_dw - 1) << 16) | (opcode << 8);
}

// Writes `words` at guest address `addr`; returns its size in bytes.
template <size_t N>
uint32_t Put(uint64_t addr, const uint32_t (&words)[N]) {
    std::memcpy(g_guest + addr, words, sizeof(words));
    return uint32_t(sizeof(words));
}

struct FlipState {
    std::atomic<uint32_t> reached{0};
    std::atomic<uint32_t> done{0};
};
void OnReached(void* arg) {
    static_cast<FlipState*>(arg)->reached.fetch_add(1);
}
void OnDone(void* arg) {
    static_cast<FlipState*>(arg)->done.fetch_add(1);
}

} // namespace

// The runtime's interface, as the test provides it.
extern "C" {
uint8_t* ps4_guest_memory_base(uint64_t* size) {
    *size = kGuestSize;
    return g_guest;
}
uint64_t ps4_guest_backing(uint64_t guest, uint64_t len, uint8_t** host) {
    if (guest >= kGuestSize) {
        return 0;
    }
    *host = g_guest + guest;
    return std::min(len, kGuestSize - guest);
}
// All of the test's guest memory is mapped: no unmapped ranges, generation 0.
size_t recomp_vm_unmapped_ranges(GuestContext*, uint64_t (*)[2], size_t, uint64_t* gen) {
    if (gen) {
        *gen = 0;
    }
    return 0;
}
void ps4_gnm_signal_interrupt(uint32_t irq_id) {
    if (irq_id == 0x40) {
        g_eop_interrupts.fetch_add(1);
    } else if (irq_id == kComputePipe) {
        g_compute_interrupts.fetch_add(1);
    }
}
int ps4_videoout_is_flip_label(uint64_t) {
    return 0;
}
// SDK 5.05: the 3.50 hardware init sequence.
uint32_t ps4_compiled_sdk_version(const GuestContext*) {
    return 0x05050001u;
}
int32_t sceKernelIsNeoMode(void) {
    return 0;
}
uint64_t sceKernelGetTscFrequency(void) {
    return 1000000000ull;
}
uint64_t sceKernelReadTsc(void) {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
}
uint32_t sceGnmGetGpuCoreClockFrequency(void) {
    return 800000000u;
}
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <scratch dir> [--negative]\n", argv[0]);
        return 2;
    }
    const bool negative = argc > 2 && std::strcmp(argv[2], "--negative") == 0;
    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
        failures += !ok;
    };

    void* mem = mmap(nullptr, kGuestSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) {
        std::perror("mmap");
        return 2;
    }
    g_guest = static_cast<uint8_t*>(mem);
    static GuestContext ctx;
    ctx.mem_base = g_guest;
    ctx.mem_size = kGuestSize;

    AImageReader* reader = nullptr;
    if (AImageReader_newWithUsage(kWindowW, kWindowH, AIMAGE_FORMAT_RGBA_8888,
                                  AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT | AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, 6,
                                  &reader) != AMEDIA_OK) {
        std::fprintf(stderr, "AImageReader_newWithUsage failed\n");
        return 2;
    }
    ANativeWindow* native_window = nullptr;
    AImageReader_getWindow(reader, &native_window);

    Common::FS::SetUserDir(argv[1]);
    ps4_vk_set_window(native_window);
    check(ps4_gpu_screen_init(1920, 1080, "test") == 0, "screen created on the host's window");
    ps4_gpu_screen_set_guest_flip_rate(0);
    ps4_gpu_screen_set_guest_flip_mode(1);
    ps4_gpu_screen_set_hold_depth(2);

    // 1. EVENT_WRITE_EOP: 64-bit data, interrupt after the write is confirmed.
    const uint32_t int_sel = negative ? 0u : 2u;
    const uint32_t eop[] = {
        Type3(0x47, 5),
        (5u << 8) | 0x14u, // CACHE_FLUSH_AND_INV_TS_EVENT, index 5
        uint32_t(kFenceAddr),
        uint32_t(kFenceAddr >> 32) | (int_sel << 24) | (2u << 29), // int_sel, Data64
        uint32_t(kFenceValue),
        uint32_t(kFenceValue >> 32),
    };
    uint64_t dcb_addr = kGfxDcbAddr;
    uint32_t dcb_size = Put(kGfxDcbAddr, eop);
    ps4_gpu_process_command_buffers(&ctx, 1, &dcb_addr, &dcb_size, nullptr, nullptr);
    ps4_gpu_submit_done();
    auto* fence = reinterpret_cast<volatile uint64_t*>(g_guest + kFenceAddr);
    check(WaitFor([&] { return *fence == kFenceValue; }, std::chrono::seconds(5)),
          "graphics: EOP fence written to guest memory");
    check(WaitFor([&] { return g_eop_interrupts.load() > 0; }, std::chrono::seconds(1)),
          "graphics: EOP interrupt delivered to the runtime");

    // 2. RELEASE_MEM on a compute ring: 32-bit data, interrupt after the write is confirmed.
    const uint32_t release_mem[] = {
        Type3(0x49, 6),
        (5u << 8) | 0x14u,
        (int_sel << 24) | (1u << 29), // int_sel, Data32Low
        uint32_t(kComputeLabelAddr),
        uint32_t(kComputeLabelAddr >> 32),
        kComputeLabelValue,
        0u,
    };
    const uint32_t release_dw = Put(kRingAddr, release_mem) / 4;
    auto* read_ptr = reinterpret_cast<uint32_t*>(g_guest + kReadPtrAddr);
    const int advances = ps4_gpu_process_compute_packets(
        &ctx, reinterpret_cast<const uint32_t*>(g_guest + kRingAddr), release_dw, kComputePipe, kComputeSlot,
        read_ptr, kRingDw, 0);
    check(advances != 0, "compute: the backend advances the read pointer itself");
    auto* compute_label = reinterpret_cast<volatile uint32_t*>(g_guest + kComputeLabelAddr);
    check(WaitFor([&] { return *compute_label == kComputeLabelValue; }, std::chrono::seconds(5)),
          "compute: RELEASE_MEM label written to guest memory");
    check(WaitFor([&] { return g_compute_interrupts.load() > 0; }, std::chrono::seconds(1)),
          "compute: interrupt with the pipe's id delivered to the runtime");
    check(WaitFor([&] { return __atomic_load_n(read_ptr, __ATOMIC_ACQUIRE) == release_dw; },
                  std::chrono::seconds(1)),
          "compute: read pointer advanced past the packet");
    ps4_gpu_reset_compute_queue(kComputeSlot);

    // 3. A flip behind a wait for a label.
    auto* wait_label = reinterpret_cast<volatile uint32_t*>(g_guest + kWaitLabelAddr);
    *wait_label = negative ? 1u : 0u;
    const uint32_t wait[] = {
        Type3(0x3C, 6),
        3u | (1u << 4), // Equal, memory
        uint32_t(kWaitLabelAddr),
        uint32_t(kWaitLabelAddr >> 32),
        1u,          // reference
        0xFFFFFFFFu, // mask
        10u,         // poll interval
    };
    auto* pixels = reinterpret_cast<uint32_t*>(g_guest + kFrameAddr);
    for (uint32_t y = 0; y < kFrameH; ++y) {
        for (uint32_t x = 0; x < kFrameW; ++x) {
            pixels[y * kFrameW + x] = negative ? 0xFF00FF00u : (x < kFrameW / 2 ? 0xFFFF0000u : 0xFF0000FFu);
        }
    }
    dcb_addr = kWaitDcbAddr;
    dcb_size = Put(kWaitDcbAddr, wait);
    ps4_gpu_process_command_buffers(&ctx, 1, &dcb_addr, &dcb_size, nullptr, nullptr);
    FlipState flip;
    check(ps4_gpu_present(&ctx, kFrameAddr, kFrameW, kFrameH, kFrameW, kLinear, kA8R8G8B8Srgb, OnReached, OnDone,
                          &flip) == 1,
          "flip: queued");
    ps4_gpu_submit_done();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    check(flip.reached.load() == 0 && flip.done.load() == 0, "flip: not reached while the work before it waits");
    *wait_label = 1;
    check(WaitFor([&] { return flip.reached.load() == 1; }, std::chrono::seconds(5)),
          "flip: reached once the wait is satisfied");
    check(WaitFor([&] { return flip.done.load() == 1; }, std::chrono::seconds(5)), "flip: done");

    AImage* image = nullptr;
    WaitFor([&] { return AImageReader_acquireLatestImage(reader, &image) == AMEDIA_OK; }, std::chrono::seconds(5));
    check(image != nullptr, "presented image received from the swapchain");
    if (image) {
        uint8_t* data = nullptr;
        int len = 0, stride = 0;
        AImage_getPlaneData(image, 0, &data, &len);
        AImage_getPlaneRowStride(image, 0, &stride);
        auto rgb = [&](int x, int y) {
            const uint8_t* p = data + y * stride + x * 4;
            return (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | p[2];
        };
        const int y = kWindowH / 2;
        std::printf("pixels at y=%d: x=80 %06x, x=400 %06x, x=1200 %06x, x=1520 %06x\n", y, rgb(80, y), rgb(400, y),
                    rgb(1200, y), rgb(1520, y));
        check(rgb(80, y) == 0 && rgb(1520, y) == 0, "letterbox bars are black");
        check(rgb(400, y) == 0xFF0000, "left half of the frame is red");
        check(rgb(1200, y) == 0x0000FF, "right half of the frame is blue");
        check(rgb(165, y) == 0xFF0000 && rgb(1435, y) == 0x0000FF, "frame placed at x 160..1440");
        AImage_delete(image);
    }

    ps4_gpu_destroy();
    check(flip.reached.load() == 1 && flip.done.load() == 1, "flip: on_reached and on_done ran exactly once");
    AImageReader_delete(reader);

    if (failures) {
        std::printf("FAIL %d checks\n", failures);
        return 1;
    }
    std::printf("PASS\n");
    return 0;
}
