// SPDX-License-Identifier: GPL-2.0-or-later
//
// The video out port of the Vulkan video core (shim/core/libraries/videoout/driver.h), backed by
// the runtime's flip labels (pkg/runtime/modules/libSceVideoOut/ps4_videoout.c).

#include "core/libraries/videoout/driver.h"

extern "C" {
uint8_t* ps4_guest_memory_base(uint64_t* size);
int ps4_videoout_is_flip_label(uint64_t addr);
void ps4_vk_flip_label_released(void);
}

namespace Libraries::VideoOut {

bool VideoOutPort::IsVoLabel(const u64* address) const {
    uint64_t size = 0;
    const uint8_t* base = ps4_guest_memory_base(&size);
    const auto* p = reinterpret_cast<const uint8_t*>(address);
    if (!base || p < base || p >= base + size) {
        return false;
    }
    return ps4_videoout_is_flip_label(static_cast<uint64_t>(p - base)) != 0;
}

VideoOutPort& RuntimeVoPort() {
    static VideoOutPort port;
    return port;
}

} // namespace Libraries::VideoOut

// Called by ps4_videoout.c after it clears a flip label (a release store), from the thread that
// completes the flip.
extern "C" void ps4_vk_flip_label_released(void) {
    Libraries::VideoOut::RuntimeVoPort().SignalVoLabel();
}
