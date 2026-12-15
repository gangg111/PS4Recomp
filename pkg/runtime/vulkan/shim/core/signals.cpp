// SPDX-License-Identifier: GPL-2.0-or-later

#include "core/signals.h"

#include <mutex>

#include "common/assert.h"
#include "core/ps4_guest_fault.h"

namespace Core {

void SignalDispatch::RegisterAccessViolationHandler(const AccessViolationHandler& handler,
                                                    u32 priority) {
    static std::mutex register_mutex;
    std::scoped_lock lock{register_mutex};
    const size_t n = count.load(std::memory_order_relaxed);
    ASSERT_MSG(n < MaxHandlers, "too many access violation handlers");
    // Insert in priority order; equal priorities keep registration order.
    size_t i = n;
    while (i > 0 && entries[i - 1].priority > priority) {
        entries[i] = entries[i - 1];
        --i;
    }
    entries[i] = Entry{handler, priority};
    count.store(n + 1, std::memory_order_release);
}

bool SignalDispatch::DispatchAccessViolation(void* context, void* fault_address) const {
    const size_t n = count.load(std::memory_order_acquire);
    for (size_t i = 0; i < n; ++i) {
        if (entries[i].handler(context, fault_address)) {
            return true;
        }
    }
    return false;
}

SignalDispatch* Signals::Instance() {
    static constinit SignalDispatch dispatch{};
    return &dispatch;
}

} // namespace Core

extern "C" bool ps4_guest_fault_hook(void* ucontext, uint64_t guest_addr) {
    return Core::Signals::Instance()->DispatchAccessViolation(
        ucontext, reinterpret_cast<void*>(static_cast<uintptr_t>(guest_addr)));
}
