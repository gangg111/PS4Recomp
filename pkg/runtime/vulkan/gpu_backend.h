// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Android host's part of the Vulkan GPU backend (gpu_backend.cpp). The backend implements the
// runtime's GPU backend interface (pkg/runtime/core/ps4_gpu.h) with the Vulkan video core.

#pragma once

#include <android/native_window.h>

#ifdef __cplusplus
extern "C" {
#endif

// The window the game is shown in. The host sets it before the guest starts: the video core is
// created, on the first call of the backend, on this window. The backend holds a reference to it
// until ps4_gpu_destroy.
void ps4_vk_set_window(ANativeWindow* window);

// The directory the video core keeps its files in (pipeline and shader caches, logs, screenshots),
// created if missing. The host sets it, as the window, before the guest starts.
void ps4_vk_set_user_dir(const char* dir);

#ifdef __cplusplus
}
#endif
