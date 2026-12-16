// SPDX-License-Identifier: GPL-2.0-or-later
//
// The runtime's GPU backend interface (pkg/runtime/core/ps4_gpu.h) on the Vulkan video core
// (docs/vulkan-renderer-port.md): shadPS4's command processor (AmdGpu::Liverpool) runs the guest's
// command buffers and rings, its presenter (Vulkan::Presenter) shows the display buffers.
//
// Graphics: each DCB/CCB pair becomes a Liverpool::SubmitGfx of spans into the guest view, after
// the hardware init sequence that the PS4 driver puts in front of the first submission of a frame
// (as shadPS4's libSceGnmDriver does). sceGnmSubmitDone ends the frame (Liverpool::SubmitDone:
// the rasterizer flushes).
//
// Compute: the runtime's compute queue slot i is a queue of Liverpool's asc_queues, inserted on
// the slot's first span and erased on a reset; spans go to Liverpool::SubmitAsc, and the command
// processor advances the queue's read pointer as the packets complete.
//
// Flips: ps4_gpu_present puts a flip packet (a NOP with the PatchedFlip payload) on the graphics
// ring, behind the work queued before it; the command processor raises GfxFlip when it reaches it,
// and the backend's GfxFlip handler (on the command processor thread) runs on_reached and prepares
// the frame from guest memory (Presenter::PrepareFrame, as shadPS4's video out driver does for an
// end-of-pipe flip). The present thread shows prepared frames in order, paced to the guest's flip
// rate on the guest vblank timeline (ps4_flip_pacer_plan, the pacing of the Metal presenter), and
// runs on_done for each. No frame is dropped: when hold depth frames wait for the display, the
// command processor waits at the next flip, as a GPU whose flip queue is full.

#include "gpu_backend.h"
#include "common/path_util.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <thread>

#include <boost/icl/interval_set.hpp>

#include "common/elf_info.h"
#include "common/slot_vector.h"
#include "common/thread.h"
#include "core/guest_address.h"
#include "core/libraries/gnmdriver/gnmdriver_init.h"
#include "core/libraries/videoout/buffer.h"
#include "core/libraries/videoout/driver.h"
#include "core/platform.h"
#include "gpu_interrupts.h"
#include "ps4_gpu.h"
#include "ps4_guest_fault.h"
#include "ps4_present_queue.h"
#include "ps4_vblank_clock.h"
#include "sdl_window.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/amdgpu/pm4_cmds.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"

extern "C" {
uint32_t ps4_compiled_sdk_version(const GuestContext* ctx);
int32_t sceKernelIsNeoMode(void);
}

namespace {

using Libraries::VideoOut::BufferAttributeGroup;
using Libraries::VideoOut::PixelFormat;
using Libraries::VideoOut::TilingMode;

// The flip packet: a type-3 NOP with two payload dwords, the first the PatchedFlip marker
// (Liverpool ignores a NOP without payload).
constexpr std::array<u32, 3> kFlipPacket{
    (3u << 30) | (1u << 16) | (u32(AmdGpu::PM4ItOpcode::Nop) << 8),
    AmdGpu::PM4CmdNop::PayloadType::PatchedFlip,
    0u,
};

constexpr u32 kComputeQueues = AmdGpu::Liverpool::NumComputeRings;

struct Flip {
    uint64_t addr;
    BufferAttributeGroup group;
    void (*on_reached)(void*);
    void (*on_done)(void*);
    void* arg;
};

struct Shown {
    Vulkan::Frame* frame;
    void (*on_done)(void*);
    void* arg;
};

struct Backend {
    std::unique_ptr<AmdGpu::Liverpool> liverpool;
    std::unique_ptr<Frontend::WindowSDL> window;
    std::unique_ptr<Vulkan::Presenter> presenter;

    // Under submit_mu: what the guest's submitting threads change.
    std::mutex submit_mu;
    bool send_init_packet = true;
    std::array<std::optional<Common::SlotId>, kComputeQueues> compute{};
    std::array<u32, kComputeQueues> compute_read{}; // read pointer of a queue mapped without one

    // Flips on the ring that the command processor has not reached yet, in ring order.
    std::mutex flip_mu;
    std::deque<Flip> flips;

    // Prepared frames waiting for the display, in flip order.
    std::mutex show_mu;
    std::condition_variable show_cv;
    std::deque<Shown> shown;
    uint64_t queued_total = 0; // frames ever put on `shown`
    uint64_t shown_total = 0;  // of them, presented (or given up at shutdown)
    bool stop = false;
    std::thread present_thread;

    std::atomic<int> flip_rate{0};
    std::atomic<int> flip_mode{PS4_FLIP_MODE_VSYNC};
    std::atomic<int> hold_depth{1};
    std::atomic<float> gamma{1.0f};
};

std::mutex g_mu; // creation and destruction of the backend
ANativeWindow* g_window = nullptr;
bool g_user_dir_set = false;
std::unique_ptr<Backend> g;
int g_irq_owner; // the GfxFlip registration's owner
// Guest memory the GPU can use (ps4_guest_gpu_map) while there is no backend: the guest maps it
// before its first GPU call. Get() hands it to the rasterizer. Under g_mu.
boost::icl::interval_set<uint64_t> g_gpu_memory_early;

void ShowFrames(Backend* b) {
    Common::SetCurrentThreadName("ps4:Present");
    ps4_flip_pacer pacer;
    ps4_flip_pacer_init(&pacer, ps4_vblank_epoch_ns());
    // The display's refresh rate is not known to the backend: the pacer takes 60 Hz.
    const ps4_display_info display{.hz = 0.0, .variable = false};
    uint64_t last_shown_ns = 0;
    for (;;) {
        Shown next;
        {
            std::unique_lock lk{b->show_mu};
            b->show_cv.wait(lk, [b] { return b->stop || !b->shown.empty(); });
            if (b->shown.empty()) {
                return;
            }
            next = b->shown.front();
        }
        const ps4_present_plan plan =
            ps4_flip_pacer_plan(&pacer, PS4_PRESENT_VSYNC, b->flip_rate.load(), b->flip_mode.load(), display,
                                ps4_vblank_now_ns());
        uint64_t due = plan.not_before_ns;
        if (plan.min_duration > 0.0 && last_shown_ns != 0) {
            due = std::max(due, last_shown_ns + uint64_t(plan.min_duration * 1e9));
        }
        ps4_vblank_wait_until_ns(due);
        b->presenter->GetPPSettingsRef().gamma = b->gamma.load();
        b->presenter->Present(next.frame);
        last_shown_ns = ps4_vblank_now_ns();
        {
            std::scoped_lock lk{b->show_mu};
            b->shown.pop_front();
            ++b->shown_total;
        }
        b->show_cv.notify_all();
        if (next.on_done) {
            next.on_done(next.arg);
        }
    }
}

// The command processor reached a flip packet (its thread).
void OnFlipReached(Platform::InterruptId) {
    Backend* b = g.get();
    Flip flip;
    {
        std::scoped_lock lk{b->flip_mu};
        if (b->flips.empty()) {
            std::fprintf(stderr, "[ps4-vk] GfxFlip without a queued flip\n");
            std::abort();
        }
        flip = b->flips.front();
        b->flips.pop_front();
    }
    if (flip.on_reached) {
        flip.on_reached(flip.arg);
    }
    {
        std::unique_lock lk{b->show_mu};
        b->show_cv.wait(lk, [b] {
            return b->stop || b->shown.size() < size_t(std::max(1, b->hold_depth.load()));
        });
    }
    Vulkan::Frame* frame = b->presenter->PrepareFrame(flip.group, flip.addr);
    {
        std::scoped_lock lk{b->show_mu};
        b->shown.push_back({frame, flip.on_done, flip.arg});
        ++b->queued_total;
    }
    b->show_cv.notify_all();
}

// The backend, created on first use on the host's window.
Backend* Get() {
    std::scoped_lock lk{g_mu};
    if (g) {
        return g.get();
    }
    if (!g_window) {
        std::fprintf(stderr, "[ps4-vk] no window: the host calls ps4_vk_set_window before the guest runs\n");
        std::abort();
    }
    if (!g_user_dir_set) {
        std::fprintf(stderr, "[ps4-vk] no user directory: the host calls ps4_vk_set_user_dir before the guest runs\n");
        std::abort();
    }
    ps4_vk_connect_gpu_interrupts();
    auto b = std::make_unique<Backend>();
    b->liverpool = std::make_unique<AmdGpu::Liverpool>();
    b->liverpool->SetVoPort(&Libraries::VideoOut::RuntimeVoPort());
    b->window = std::make_unique<Frontend::WindowSDL>(g_window);
    b->presenter = std::make_unique<Vulkan::Presenter>(*b->window, b->liverpool.get());
    for (const auto& range : g_gpu_memory_early) {
        const uint64_t first = boost::icl::first(range);
        b->presenter->GetRasterizer().MapMemory(first, boost::icl::last_next(range) - first);
    }
    g_gpu_memory_early.clear();
    g = std::move(b);
    Platform::IrqC::Instance()->Register(Platform::InterruptId::GfxFlip, OnFlipReached, &g_irq_owner);
    g->present_thread = std::thread{ShowFrames, g.get()};
    return g.get();
}

// A guest span of `size` bytes at `addr`, as a span into the guest view; empty if it is not in
// guest memory.
std::span<const u32> GuestSpan(const GuestContext* ctx, uint64_t addr, uint32_t size) {
    if (!ctx || !ctx->mem_base || addr == 0 || addr >= ctx->mem_size || size > ctx->mem_size - addr) {
        return {};
    }
    return {reinterpret_cast<const u32*>(ctx->mem_base + addr), size / 4};
}

// The hardware init sequence of the guest's SDK, as shadPS4's libSceGnmDriver submits it.
std::span<const u32> HwInitSequence(const GuestContext* ctx) {
    namespace Gnm = Libraries::GnmDriver;
    const u32 sdk = ps4_compiled_sdk_version(ctx);
    const bool neo = sceKernelIsNeoMode() != 0;
    if (sdk < Common::ElfInfo::FW_200) {
        return Gnm::InitSequence;
    }
    if (sdk < Common::ElfInfo::FW_400) {
        return neo ? std::span<const u32>{Gnm::InitSequence200Neo} : std::span<const u32>{Gnm::InitSequence200};
    }
    return neo ? std::span<const u32>{Gnm::InitSequence350Neo} : std::span<const u32>{Gnm::InitSequence350};
}

BufferAttributeGroup DisplayBuffer(uint32_t width, uint32_t height, uint32_t pitch, uint32_t tiling_mode,
                                   uint32_t pixel_format) {
    BufferAttributeGroup group{};
    group.is_occupied = true;
    group.attrib = {
        .pixel_format = PixelFormat(pixel_format),
        .tiling_mode = TilingMode(tiling_mode),
        .aspect_ratio = 0,
        .width = width,
        .height = height,
        .pitch_in_pixel = pitch,
    };
    return group;
}

bool KnownFormat(uint32_t pixel_format) {
    switch (PixelFormat(pixel_format)) {
    case PixelFormat::A8R8G8B8Srgb:
    case PixelFormat::A8B8G8R8Srgb:
    case PixelFormat::A2R10G10B10:
    case PixelFormat::A2R10G10B10Srgb:
    case PixelFormat::A2R10G10B10Bt2020Pq:
    case PixelFormat::A16R16G16B16Float:
        return true;
    default:
        return false;
    }
}

} // namespace

extern "C" void ps4_vk_set_window(ANativeWindow* window) {
    std::scoped_lock lk{g_mu};
    g_window = window;
}

extern "C" void ps4_vk_set_user_dir(const char* dir) {
    std::scoped_lock lk{g_mu};
    Common::FS::SetUserDir(dir);
    g_user_dir_set = true;
}

extern "C" int32_t ps4_gpu_process_command_buffers(GuestContext* ctx, uint32_t count, const uint64_t* dcb_gpu_addrs,
                                                   const uint32_t* dcb_sizes_in_bytes, const uint64_t* ccb_gpu_addrs,
                                                   const uint32_t* ccb_sizes_in_bytes) {
    if (!ctx || count == 0) {
        return 0;
    }
    Backend* b = Get();
    std::scoped_lock lk{b->submit_mu};
    if (b->send_init_packet) {
        b->liverpool->SubmitGfx(HwInitSequence(ctx), {});
        b->send_init_packet = false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const auto dcb = GuestSpan(ctx, dcb_gpu_addrs[i], dcb_sizes_in_bytes[i]);
        const auto ccb = ccb_gpu_addrs && ccb_sizes_in_bytes
                             ? GuestSpan(ctx, ccb_gpu_addrs[i], ccb_sizes_in_bytes[i])
                             : std::span<const u32>{};
        if (dcb.empty() && ccb.empty()) {
            std::fprintf(stderr, "[ps4-vk] command buffer %u (dcb 0x%llx) outside guest memory; skipped\n", i,
                         (unsigned long long)dcb_gpu_addrs[i]);
            continue;
        }
        b->liverpool->SubmitGfx(dcb, ccb);
    }
    return 0;
}

extern "C" void ps4_gpu_submit_done(void) {
    Backend* b = Get();
    std::scoped_lock lk{b->submit_mu};
    b->liverpool->SubmitDone();
    b->send_init_packet = true;
}

extern "C" int32_t ps4_gpu_process_compute_packets(GuestContext* ctx, const uint32_t* words, uint32_t size_dw,
                                                   uint32_t pipe_id, uint32_t queue_slot, uint32_t* read_ptr,
                                                   uint32_t ring_size_dw, uint32_t read_base_dw) {
    (void)ctx;
    if (queue_slot >= kComputeQueues) {
        std::fprintf(stderr, "[ps4-vk] compute queue slot %u out of range\n", queue_slot);
        std::abort();
    }
    Backend* b = Get();
    std::scoped_lock lk{b->submit_mu};
    auto& id = b->compute[queue_slot];
    if (!id) {
        const VAddr ring = Core::ToGuestAddress(words) - VAddr(read_base_dw) * 4;
        u32* read = read_ptr ? read_ptr : &b->compute_read[queue_slot];
        *read = read_base_dw;
        id = b->liverpool->asc_queues.Insert(ring, read, ring_size_dw, pipe_id);
    }
    b->liverpool->SubmitAsc(id->index + 1, {words, size_dw});
    return 1;
}

extern "C" void ps4_gpu_reset_compute_queue(uint32_t queue_slot) {
    if (queue_slot >= kComputeQueues) {
        return;
    }
    Backend* b = Get();
    std::scoped_lock lk{b->submit_mu};
    auto& id = b->compute[queue_slot];
    if (!id) {
        return;
    }
    // Liverpool cannot drop a queue's submissions: they run out first (as in shadPS4's
    // sceGnmUnmapComputeQueue).
    b->liverpool->WaitGpuIdle();
    b->liverpool->asc_queues.Erase(*id);
    id.reset();
    b->compute_read[queue_slot] = 0;
}

extern "C" int ps4_gpu_present(GuestContext* ctx, uint64_t addr, uint32_t width, uint32_t height, uint32_t pitch,
                               uint32_t tiling_mode, uint32_t pixel_format, void (*on_reached)(void*),
                               void (*on_done)(void*), void* arg) {
    if (!ctx || !KnownFormat(pixel_format) || GuestSpan(ctx, addr, 4).empty()) {
        return 0;
    }
    Backend* b = Get();
    std::scoped_lock lk{b->submit_mu};
    {
        std::scoped_lock flk{b->flip_mu};
        b->flips.push_back({addr, DisplayBuffer(width, height, pitch, tiling_mode, pixel_format), on_reached,
                            on_done, arg});
    }
    b->liverpool->SubmitGfx(kFlipPacket, {});
    return 1;
}

extern "C" int ps4_gpu_present_now(GuestContext* ctx, uint64_t addr, uint32_t width, uint32_t height,
                                   uint32_t pitch, uint32_t tiling_mode, uint32_t pixel_format) {
    if (!ctx || !KnownFormat(pixel_format) || GuestSpan(ctx, addr, 4).empty()) {
        return -1;
    }
    Backend* b = Get();
    const BufferAttributeGroup group = DisplayBuffer(width, height, pitch, tiling_mode, pixel_format);
    Vulkan::Frame* frame = nullptr;
    // The texture cache is the command processor's: the frame is prepared on its thread; the
    // present thread shows it, after the frames before it.
    b->liverpool->SendCommand<true>([&] { frame = b->presenter->PrepareFrame(group, addr); });
    std::unique_lock lk{b->show_mu};
    if (b->stop) {
        return -1;
    }
    b->shown.push_back({frame, nullptr, nullptr});
    const uint64_t mine = ++b->queued_total;
    b->show_cv.notify_all();
    b->show_cv.wait(lk, [&] { return b->shown_total >= mine; });
    return 0;
}

// The guest's memory map: the rasterizer's page tracker resumes a fault on a page it protected
// only in memory it knows the GPU can use (Rasterizer::IsMapped), as shadPS4's VmMap tells it.
// g_mu is held throughout, so the backend cannot be destroyed meanwhile.
extern "C" void ps4_guest_gpu_map(uint64_t addr, uint64_t size) {
    std::scoped_lock lk{g_mu};
    if (g) {
        g->presenter->GetRasterizer().MapMemory(addr, size);
    } else {
        g_gpu_memory_early += boost::icl::interval<uint64_t>::right_open(addr, addr + size);
    }
}

extern "C" void ps4_guest_gpu_unmap(uint64_t addr, uint64_t size) {
    std::scoped_lock lk{g_mu};
    if (g) {
        g->presenter->GetRasterizer().UnmapMemory(addr, size);
    } else {
        g_gpu_memory_early -= boost::icl::interval<uint64_t>::right_open(addr, addr + size);
    }
}

extern "C" void ps4_gpu_flip_label_released(void) {
    Libraries::VideoOut::RuntimeVoPort().SignalVoLabel();
}

// The screen is the host's window (ps4_vk_set_window): its size and title are the host's.
extern "C" int ps4_gpu_screen_init(int width, int height, const char* title) {
    (void)width;
    (void)height;
    (void)title;
    {
        std::scoped_lock lk{g_mu};
        if (!g && !g_window) {
            return -1;
        }
    }
    Get();
    return 0;
}

extern "C" void ps4_gpu_screen_set_gamma(float gamma) {
    Get()->gamma = gamma;
}

extern "C" void ps4_gpu_screen_set_guest_flip_rate(int flip_rate) {
    Get()->flip_rate = flip_rate;
}

extern "C" void ps4_gpu_screen_set_guest_flip_mode(int flip_mode) {
    Get()->flip_mode = flip_mode;
}

extern "C" void ps4_gpu_screen_set_hold_depth(int display_buffers) {
    Backend* b = Get();
    b->hold_depth = std::max(1, std::min(3, display_buffers - 1));
    b->show_cv.notify_all();
}

// Stops the presenter thread. Flips the command processor has not reached, and frames not shown,
// are over: their on_reached and on_done run.
extern "C" void ps4_gpu_screen_destroy(void) {
    std::scoped_lock lk{g_mu};
    if (!g) {
        return;
    }
    Backend* b = g.get();
    {
        std::scoped_lock slk{b->show_mu};
        if (b->stop) {
            return;
        }
        b->stop = true;
    }
    b->show_cv.notify_all();
    b->present_thread.join();
    Platform::IrqC::Instance()->Unregister(Platform::InterruptId::GfxFlip, &g_irq_owner);
    {
        std::scoped_lock slk{b->show_mu};
        for (const Shown& s : b->shown) {
            if (s.on_done) {
                s.on_done(s.arg);
            }
        }
        b->shown_total += b->shown.size();
        b->shown.clear();
    }
    b->show_cv.notify_all();
    std::scoped_lock flk{b->flip_mu};
    for (const Flip& f : b->flips) {
        if (f.on_reached) {
            f.on_reached(f.arg);
        }
        if (f.on_done) {
            f.on_done(f.arg);
        }
    }
    b->flips.clear();
}

extern "C" void ps4_gpu_destroy(void) {
    ps4_gpu_screen_destroy();
    std::scoped_lock lk{g_mu};
    if (!g) {
        return;
    }
    g->presenter.reset();
    g->liverpool.reset();
    g->window.reset();
    g.reset();
}
