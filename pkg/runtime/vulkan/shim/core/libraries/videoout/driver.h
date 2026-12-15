// SPDX-License-Identifier: GPL-2.0-or-later
//
// Replaces shadPS4's core/libraries/videoout/driver.h for the video core
// (docs/shadps4-video-custom-patches.md, "Video out port"). The runtime implements libSceVideoOut
// itself (pkg/runtime/modules/libSceVideoOut/ps4_videoout.c), so shadPS4's video out HLE is not
// built. What the command processor (video_core/amdgpu/liverpool.cpp) needs from it is the video
// out port's flip labels: a WAIT_REG_MEM on one of them waits until the runtime clears the label
// when the flip after that buffer's completes.

#pragma once

#include <condition_variable>
#include <cstdint>
#include <mutex>

#include "common/types.h"

namespace Libraries::VideoOut {

struct VideoOutPort {
    /// Whether `address`, a host pointer into guest memory, is one of the runtime's flip labels.
    bool IsVoLabel(const u64* address) const;

    /// Blocks until `pred` holds, testing it again each time the runtime clears a flip label.
    void WaitVoLabel(auto&& pred) {
        std::unique_lock lk{vo_mutex};
        vo_cv.wait(lk, pred);
    }

    /// Wakes the waiters of WaitVoLabel; the runtime calls it after clearing a flip label.
    void SignalVoLabel() {
        std::scoped_lock lk{vo_mutex};
        vo_cv.notify_all();
    }

private:
    std::mutex vo_mutex;
    std::condition_variable vo_cv;
};

/// The port of the runtime's video out, which the command processor is given (SetVoPort).
VideoOutPort& RuntimeVoPort();

} // namespace Libraries::VideoOut
