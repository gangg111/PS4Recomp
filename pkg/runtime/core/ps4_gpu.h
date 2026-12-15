// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * PS4Recomp - the GPU backend interface of the runtime.
 *
 * libSceGnmDriver (ps4_gnmdriver.c), libSceVideoOut (ps4_videoout.c) and the runtime core hand the
 * guest's GPU work and its display to one backend through these functions:
 *   - macOS: the Metal renderer (modules/libSceGnmDriver/ps4_gnm_metal.mm) and the Metal screen
 *     (modules/libSceVideoOut/ps4_metal_screen.m);
 *   - Android: the Vulkan video core (pkg/runtime/vulkan/gpu_backend.cpp,
 *     docs/vulkan-renderer-port.md).
 * A build links exactly one of them. The contracts below are what the callers rely on; where a
 * backend meets one in its own way, its source says how.
 *
 * Command buffers and rings are read where the guest wrote them, in guest memory, possibly after
 * the call returned (as the GPU reads them): the guest keeps them until their work is done, which
 * it learns from the labels and interrupts in the stream.
 */
#ifndef PS4_GPU_H
#define PS4_GPU_H

#include "recomp_runtime.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Queue `count` pairs of draw (DCB) and constant (CCB) command buffers on the graphics ring, in
// order, behind the work queued before them. Addresses are guest addresses; a CCB address or size
// of 0 means none. Labels, fences and interrupts in the stream (EVENT_WRITE_EOP, RELEASE_MEM,
// WRITE_DATA, ...) take effect in stream order; end-of-pipe interrupts reach the runtime through
// ps4_gnm_signal_interrupt. Returns 0.
int32_t ps4_gpu_process_command_buffers(GuestContext *ctx, uint32_t count, const uint64_t *dcb_gpu_addrs,
                                        const uint32_t *dcb_sizes_in_bytes, const uint64_t *ccb_gpu_addrs,
                                        const uint32_t *ccb_sizes_in_bytes);

// sceGnmSubmitDone: the guest has submitted the work of its frame. A backend that holds work back
// for the end of the frame starts it now.
void ps4_gpu_submit_done(void);

// Queue a span of a compute (MEC/ASC) ring: `words`, `size_dw` dwords at dword `read_base_dw` of
// the ring of the compute queue in `queue_slot` (sceGnmMapComputeQueue's vqid - 1), on pipe
// `pipe_id`, whose ring holds `ring_size_dw` dwords. Interrupts of RELEASE_MEM and EVENT_WRITE_EOS
// have the irq id of the pipe. `read_ptr` (may be NULL) is the queue's read pointer in guest
// memory. Returns 0 when the span has been executed and the caller sets the read pointer to the
// end of what it submitted; nonzero when the backend advances the read pointer itself, as the
// packets complete ((read_base_dw + consumed) % ring_size_dw), and the caller leaves it alone.
int32_t ps4_gpu_process_compute_packets(GuestContext *ctx, const uint32_t *words, uint32_t size_dw,
                                        uint32_t pipe_id, uint32_t queue_slot, uint32_t *read_ptr,
                                        uint32_t ring_size_dw, uint32_t read_base_dw);

// The compute queue in `queue_slot` was mapped again or unmapped: none of its submissions may run
// on the new mapping (they point into the old ring). The caller holds its compute queue lock.
void ps4_gpu_reset_compute_queue(uint32_t queue_slot);

// Present the display buffer at guest address `addr` (width, height, pitch in pixels; tiling_mode
// and pixel_format as given to sceVideoOutSetBufferAttribute) behind the GPU work queued before
// it, without waiting. Returns 1 when queued: on_reached(arg) (if non-NULL) runs when the command
// processor reaches the flip, after the command buffers submitted before it, also when they wait
// (WAIT_REG_MEM) behind other work; then on_done(arg) (if non-NULL) runs exactly once, when the
// flip is over: its picture is on the display or it was dropped (ps4_gpu_screen_set_hold_depth).
// Both may run on another thread, possibly before this function returns, and must not wait for
// the thread that called it. Returns 0 when the caller must present from guest memory instead
// (ps4_gpu_present_now); on_done then does not run, on_reached may have.
int ps4_gpu_present(GuestContext *ctx, uint64_t addr, uint32_t width, uint32_t height, uint32_t pitch,
                    uint32_t tiling_mode, uint32_t pixel_format, void (*on_reached)(void *),
                    void (*on_done)(void *), void *arg);

// Present the display buffer at `addr` (as for ps4_gpu_present) from guest memory before
// returning: the flip that ps4_gpu_present did not queue (it returned 0, or the caller had no
// memory to track the flip). Returns 0 when it was shown, -1 when it could not be (no screen,
// unknown format).
int ps4_gpu_present_now(GuestContext *ctx, uint64_t addr, uint32_t width, uint32_t height, uint32_t pitch,
                        uint32_t tiling_mode, uint32_t pixel_format);

// A flip completed and cleared a VideoOut flip label (ps4_videoout.c): a graphics queue suspended
// at sceGnmInsertWaitFlipDone continues at once. Any thread; takes only the backend's own wait
// lock.
void ps4_gpu_flip_label_released(void);

// Shut down the GPU backend (ps4_gnmdriver_destroy).
void ps4_gpu_destroy(void);

// The game screen. ps4_gpu_screen_init creates it (sceVideoOutOpen; later calls do nothing);
// returns 0, or -1 when it cannot be created.
int ps4_gpu_screen_init(int width, int height, const char *title);
// Output gamma from sceVideoOutAdjustColor (1.0 = plain sRGB).
void ps4_gpu_screen_set_gamma(float gamma);
// sceVideoOutSetFlipRate (0 = 60 Hz, 1 = 30 Hz, 2 = 20 Hz) and the flip mode of the last
// sceVideoOutSubmitFlip: a frame stays on the display for at least the flip rate's interval,
// immediate (hsync) flips are not held (ps4_flip_pacer_plan in ps4_present_queue.h).
void ps4_gpu_screen_set_guest_flip_rate(int flip_rate);
void ps4_gpu_screen_set_guest_flip_mode(int flip_mode);
// Hold depth from the buffer count of the flipped buffer's set (sceVideoOutRegisterBuffers; set
// by sceVideoOutSubmitFlip): min(3, buffers - 1), at least 1, frames may wait for the display, so
// the guest cannot run further ahead of the display than the buffers it flips between allow.
void ps4_gpu_screen_set_hold_depth(int display_buffers);
void ps4_gpu_screen_destroy(void);

#ifdef __cplusplus
}
#endif

#endif // PS4_GPU_H
