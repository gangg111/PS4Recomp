// SPDX-License-Identifier: GPL-2.0-or-later
//
// GPU interrupts of the Vulkan video core, delivered to the runtime (gpu_interrupts.cpp).

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Connects the video core's end-of-pipe and compute release-memory interrupts to the game's event
// queues (ps4_gnm_signal_interrupt). Called once before the video core starts; later calls do
// nothing.
void ps4_vk_connect_gpu_interrupts(void);

#ifdef __cplusplus
}
#endif
