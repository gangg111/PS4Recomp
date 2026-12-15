// SPDX-License-Identifier: GPL-2.0-or-later
//
// Replaces shadPS4's core/signals.h for the video core (docs/shadps4-video-custom-patches.md,
// "Signals"). shadPS4 installs its own SIGSEGV handler; here the runtime's crash handler passes
// faults in guest memory on (pkg/runtime/core/ps4_guest_fault.h), and this dispatch hands them to
// the handlers the video core registered, with the GUEST address of the fault: the page tracker
// keys its pages by guest address.

#pragma once

#include <atomic>
#include <array>

#include "common/types.h"

namespace Core {

using AccessViolationHandler = bool (*)(void* context, void* fault_address);

class SignalDispatch {
public:
    /// Registers a handler for access violations in guest memory; lower priority runs first.
    /// Registration must finish before guest pages are protected: a fault in progress reads the
    /// table without a lock.
    void RegisterAccessViolationHandler(const AccessViolationHandler& handler, u32 priority);

    /// Calls the handlers in priority order until one handles the fault. fault_address is the
    /// guest address. Called from a signal handler.
    bool DispatchAccessViolation(void* context, void* fault_address) const;

private:
    struct Entry {
        AccessViolationHandler handler;
        u32 priority;
    };
    // The video core registers one handler (the page tracker).
    static constexpr size_t MaxHandlers = 4;
    std::array<Entry, MaxHandlers> entries{};
    std::atomic<size_t> count{0};
};

/// The process's signal dispatch, as shadPS4's Common::Singleton<SignalDispatch>, but without an
/// allocation on first use: the first use may be in a signal handler.
struct Signals {
    static SignalDispatch* Instance();
};

} // namespace Core
