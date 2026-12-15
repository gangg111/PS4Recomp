// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Vulkan renderer of the Android build (pkg/runtime/vulkan, docs/vulkan-renderer-port.md)
// linked and run on the device's GPU: the command processor (AmdGpu::Liverpool) and the
// presenter (Vulkan::Presenter, with its rasterizer, texture cache and swapchain) over a window
// from AImageReader, whose images the test reads back.
//
// 1. A graphics command buffer with EVENT_WRITE_EOP: the command processor writes the 64-bit
//    fence value to guest memory and raises the end-of-pipe interrupt, which reaches the
//    runtime through ps4_gnm_signal_interrupt.
// 2. A 1280x720 linear A8R8G8B8 video out buffer in guest memory, left half red, right half
//    blue: the presenter reads it through the texture cache and presents it, letterboxed, into
//    a 1600x720 window; the presented image is read back (black bars, red, blue).
//
// The test stands in for the runtime: guest memory (an anonymous mapping, all of it mapped), the
// GPU interrupt and flip label entry points, the guest clock and stb_image_write (the runtime's
// ps4_jpegenc.c defines it).
//
//   vk_renderer_android_test <scratch dir> [--negative]
// --negative submits the fence without its interrupt and fills the video out buffer with green,
// so both checks must fail.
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
#include <span>
#include <sys/mman.h>
#include <thread>
#include <vector>

#include "common/path_util.h"
#include "core/libraries/videoout/buffer.h"
#include "core/libraries/videoout/driver.h"
#include "sdl_window.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/amdgpu/pm4_cmds.h"
#include "video_core/renderer_vulkan/vk_presenter.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

extern "C" void ps4_vk_connect_gpu_interrupts(void);
struct GuestContext;

namespace {

constexpr uint64_t kGuestSize = 64ull << 20;
uint8_t* g_guest = nullptr;
std::atomic<uint32_t> g_eop_interrupts{0};

constexpr uint64_t kFenceAddr = 0x100000;
constexpr uint64_t kFenceValue = 0x1122334455667788ull;
constexpr uint64_t kFrameAddr = 0x400000;
constexpr uint32_t kFrameW = 1280, kFrameH = 720;
constexpr int32_t kWindowW = 1600, kWindowH = 720;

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
    }
}
int ps4_videoout_is_flip_label(uint64_t) {
    return 0;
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

    void* mem = mmap(nullptr, kGuestSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS,
                     -1, 0);
    if (mem == MAP_FAILED) {
        std::perror("mmap");
        return 2;
    }
    g_guest = static_cast<uint8_t*>(mem);

    AImageReader* reader = nullptr;
    if (AImageReader_newWithUsage(kWindowW, kWindowH, AIMAGE_FORMAT_RGBA_8888,
                                  AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT |
                                      AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN,
                                  6, &reader) != AMEDIA_OK) {
        std::fprintf(stderr, "AImageReader_newWithUsage failed\n");
        return 2;
    }
    ANativeWindow* native_window = nullptr;
    AImageReader_getWindow(reader, &native_window);

    Common::FS::SetUserDir(argv[1]);
    ps4_vk_connect_gpu_interrupts();
    {
        auto liverpool = std::make_unique<AmdGpu::Liverpool>();
        liverpool->SetVoPort(&Libraries::VideoOut::RuntimeVoPort());
        Frontend::WindowSDL window{native_window};
        auto presenter = std::make_unique<Vulkan::Presenter>(window, liverpool.get());
        std::printf("presenter up\n");

        // 1. EVENT_WRITE_EOP: 64-bit data, interrupt after the write is confirmed.
        const u32 int_sel = negative ? 0u : 2u;
        const std::vector<u32> dcb = {
            (3u << 30) | (4u << 16) | (0x47u << 8),  // type 3, 5 body dwords, EVENT_WRITE_EOP
            (5u << 8) | 0x14u,                        // CACHE_FLUSH_AND_INV_TS_EVENT, index 5
            u32(kFenceAddr),                          // address_lo
            u32(kFenceAddr >> 32) | (int_sel << 24) | (2u << 29), // address_hi, int_sel, Data64
            u32(kFenceValue),
            u32(kFenceValue >> 32),
        };
        liverpool->SubmitGfx(dcb, {});
        liverpool->SubmitDone();
        auto* fence = reinterpret_cast<volatile u64*>(g_guest + kFenceAddr);
        check(WaitFor([&] { return *fence == kFenceValue; }, std::chrono::seconds(5)),
              "EOP fence written to guest memory");
        check(WaitFor([&] { return g_eop_interrupts.load() > 0; }, std::chrono::seconds(1)),
              "EOP interrupt delivered to the runtime");

        // 2. A video out buffer presented and read back.
        auto* pixels = reinterpret_cast<u32*>(g_guest + kFrameAddr);
        for (u32 y = 0; y < kFrameH; ++y) {
            for (u32 x = 0; x < kFrameW; ++x) {
                pixels[y * kFrameW + x] =
                    negative ? 0xFF00FF00u : (x < kFrameW / 2 ? 0xFFFF0000u : 0xFF0000FFu);
            }
        }
        Libraries::VideoOut::BufferAttributeGroup group{};
        group.is_occupied = true;
        group.attrib = {
            .pixel_format = Libraries::VideoOut::PixelFormat::A8R8G8B8Srgb,
            .tiling_mode = Libraries::VideoOut::TilingMode::Linear,
            .aspect_ratio = 0,
            .width = kFrameW,
            .height = kFrameH,
            .pitch_in_pixel = kFrameW,
        };
        // As the video out driver does: the frame is prepared on the command processor thread
        // and presented from another.
        std::atomic<Vulkan::Frame*> frame{nullptr};
        liverpool->SendCommand([&] { frame = presenter->PrepareFrame(group, kFrameAddr); });
        check(WaitFor([&] { return frame.load() != nullptr; }, std::chrono::seconds(5)),
              "frame prepared from guest memory");
        if (frame.load()) {
            presenter->Present(frame.load());
            AImage* image = nullptr;
            WaitFor([&] { return AImageReader_acquireLatestImage(reader, &image) == AMEDIA_OK; },
                    std::chrono::seconds(5));
            check(image != nullptr, "presented image received from the swapchain");
            if (image) {
                uint8_t* data = nullptr;
                int len = 0, stride = 0;
                AImage_getPlaneData(image, 0, &data, &len);
                AImage_getPlaneRowStride(image, 0, &stride);
                auto rgb = [&](int x, int y) {
                    const uint8_t* p = data + y * stride + x * 4;
                    return (u32(p[0]) << 16) | (u32(p[1]) << 8) | p[2];
                };
                const int y = kWindowH / 2;
                std::printf("pixels at y=%d: x=80 %06x, x=400 %06x, x=1200 %06x, x=1520 %06x\n",
                            y, rgb(80, y), rgb(400, y), rgb(1200, y), rgb(1520, y));
                check(rgb(80, y) == 0 && rgb(1520, y) == 0, "letterbox bars are black");
                check(rgb(400, y) == 0xFF0000, "left half of the frame is red");
                check(rgb(1200, y) == 0x0000FF, "right half of the frame is blue");
                check(rgb(165, y) == 0xFF0000 && rgb(1435, y) == 0x0000FF,
                      "frame placed at x 160..1440");
                AImage_delete(image);
            }
        }
        presenter.reset();
        liverpool.reset();
    }
    AImageReader_delete(reader);

    if (failures) {
        std::printf("FAIL %d checks\n", failures);
        return 1;
    }
    std::printf("PASS\n");
    return 0;
}
