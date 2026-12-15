// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * PS4 GNM Metal Graphics Backend for PS4Recomp.
 * Translates AMD GCN Liverpool PM4 command streams directly to Apple Metal API.
 */

#ifndef PS4_GNM_METAL_H
#define PS4_GNM_METAL_H

#include "recomp_runtime.h"
#include "ps4_gpu.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
// ps4_host_quit: writes a frame capture in progress (waits up to timeout_s for the CP lock).
void ps4_gnm_capture_save_for_quit(double timeout_s);
#endif

// Initialize the Metal Command Processor subsystem
int ps4_gnm_metal_init(GuestContext *ctx);

// The GPU backend interface (ps4_gpu.h) on Metal: ps4_gpu_process_command_buffers,
// ps4_gpu_submit_done, ps4_gpu_process_compute_packets, ps4_gpu_reset_compute_queue,
// ps4_gpu_present, ps4_gpu_present_now, ps4_gpu_flip_label_released and ps4_gpu_destroy are in
// ps4_gnm_metal.mm. On Metal:
// - compute: RELEASE_MEM / EVENT_WRITE_EOS / WRITE_DATA / INDIRECT_BUFFER are honored (labels +
//   compute interrupts with irq id == pipe_id), other packets are skipped; queue_slot selects the
//   queue's COMPUTE_* register state; a reset drops the queue's submissions that still wait;
// - present: the display buffer is presented from the Metal texture the GPU rendered it into;
//   0 is returned when it was not rendered by the GPU (all GPU work has then completed), and
//   on_done runs once the GPU has executed the presentation, in order with the GPU fences;
// - the flip label wakes the command processor's wait thread.

// Flip-label waits so far: suspensions of the graphics queue, waits given up, wake-ups by a
// released label (any out pointer may be NULL; no lock).
void ps4_gnm_metal_flip_wait_stats(uint64_t *suspends, uint64_t *timeouts, uint64_t *wakes);

// Synchronize / wait for GPU to become idle
void ps4_gnm_metal_wait_gpu_idle(void);
// Test hook: the renderer's GPU work from now on hangs (ps4draw::DebugStallGpu). Only when the
// process started with PS4_TEST_HOOKS=1 (read once, by ps4_gnm_metal_init); otherwise it refuses.
// Returns 0 when the GPU was stalled, -1 when refused.
int ps4_gnm_metal_debug_stall_gpu(void);
// Test hook: ends the stall (ps4draw::DebugReleaseGpu): the stalled work completes. Same
// PS4_TEST_HOOKS=1 rule; returns 0, or -1 when refused.
int ps4_gnm_metal_debug_release_gpu(void);

#ifdef __cplusplus
}
#endif

#endif // PS4_GNM_METAL_H
