// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Replaces shadPS4's core/debug_state.h for the video core (docs/shadps4-video-custom-patches.md,
// "Debug state"). shadPS4's DebugStateImpl serves two things: the GPU debugger of its devtools
// (frame, queue and register dumps, shader collection, pausing guest threads), which depends on
// its kernel and its ImGui overlay and is not built here, and the frame statistics the overlay
// shows. Only the statistics remain, with shadPS4's code; the debugger's call sites are removed
// from the video core.

#pragma once

#include <atomic>
#include <utility>

#include "common/types.h"

namespace DebugStateType {

class DebugStateImpl {
public:
    // Written by the presenter, read by whoever shows them.
    std::pair<u32, u32> game_resolution{};
    std::pair<u32, u32> output_resolution{};
    bool is_using_fsr{};

    /// Called once per frame shown: folds the frame's draw and dispatch counts into the averages.
    void IncFlipFrameNum() {
        // Low weight on the newest frame, so the average settles instead of jumping around.
        static constexpr float smoothing = 0.05f;
        const auto draws = draw_call_count.exchange(0, std::memory_order_relaxed);
        const auto draws_avg = draw_call_count_avg.load(std::memory_order_relaxed);
        draw_call_count_avg.store(draws_avg + (float(draws) - draws_avg) * smoothing,
                                  std::memory_order_relaxed);

        const auto dispatches = dispatch_count.exchange(0, std::memory_order_relaxed);
        const auto dispatches_avg = dispatch_count_avg.load(std::memory_order_relaxed);
        dispatch_count_avg.store(dispatches_avg + (float(dispatches) - dispatches_avg) * smoothing,
                                 std::memory_order_relaxed);
        ++flip_frame_count;
    }

    void IncDrawCall() noexcept {
        draw_call_count.fetch_add(1, std::memory_order_relaxed);
    }

    void IncDispatch() noexcept {
        dispatch_count.fetch_add(1, std::memory_order_relaxed);
    }

    [[nodiscard]] float GetDrawCallsAvg() const noexcept {
        return draw_call_count_avg.load(std::memory_order_relaxed);
    }

    [[nodiscard]] float GetDispatchesAvg() const noexcept {
        return dispatch_count_avg.load(std::memory_order_relaxed);
    }

    [[nodiscard]] u32 GetFrameNum() const {
        return flip_frame_count;
    }

private:
    std::atomic_int32_t flip_frame_count = 0;
    std::atomic_int32_t draw_call_count = 0;
    std::atomic<float> draw_call_count_avg = 0.0f;
    std::atomic_int32_t dispatch_count = 0;
    std::atomic<float> dispatch_count_avg = 0.0f;
};

} // namespace DebugStateType

inline DebugStateType::DebugStateImpl DebugState;
