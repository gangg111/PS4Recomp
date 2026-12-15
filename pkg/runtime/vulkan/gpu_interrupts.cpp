// SPDX-License-Identifier: GPL-2.0-or-later
//
// GPU interrupts of the Vulkan video core, delivered to the runtime.
//
// The video core's command processor (video_core/amdgpu/liverpool.cpp) raises interrupts through
// shadPS4's Platform::IrqC (core/platform.h): end of pipe on the graphics queue (GfxEop), release
// memory on a compute queue (Compute0RelMem..Compute6RelMem), a flip packet (GfxFlip) and the
// graphics queue going idle (GpuIdle). The game waits for the first two on event queues it
// registered with sceGnmAddEqEvent; the runtime delivers them there (ps4_gnm_signal_interrupt in
// pkg/runtime/modules/libSceGnmDriver/ps4_gnmdriver.c), with the same ids as the interrupts.
//
// GfxFlip is the GPU backend's own (gpu_backend.cpp): it raises it for the flip packets it puts
// on the ring itself (the runtime replaces the guest's flip requests in command buffers with plain
// NOP packets). GpuIdle is not connected: the runtime ends a submission on the submitting thread
// (sceGnmSubmitDone).

#include "gpu_interrupts.h"

#include <mutex>

#include "core/platform.h"

extern "C" void ps4_gnm_signal_interrupt(uint32_t irq_id);

namespace {

void Deliver(Platform::InterruptId irq) {
    ps4_gnm_signal_interrupt(static_cast<uint32_t>(irq));
}

// The registrations' owner, as IrqController::Register requires one.
int g_owner;

} // namespace

extern "C" void ps4_vk_connect_gpu_interrupts(void) {
    static std::once_flag once;
    std::call_once(once, [] {
        auto* irq = Platform::IrqC::Instance();
        irq->Register(Platform::InterruptId::GfxEop, Deliver, &g_owner);
        for (u32 pipe = static_cast<u32>(Platform::InterruptId::Compute0RelMem);
             pipe <= static_cast<u32>(Platform::InterruptId::Compute6RelMem); ++pipe) {
            irq->Register(static_cast<Platform::InterruptId>(pipe), Deliver, &g_owner);
        }
    });
}
