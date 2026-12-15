// SPDX-License-Identifier: GPL-2.0-or-later
//
// The window shadps4-video presents to, on Android. shadPS4's video core names its window type
// Frontend::WindowSDL and includes it as "sdl_window.h"; this header provides that type over an
// ANativeWindow instead of an SDL window, so the video core's sources keep their includes and
// type names. The renderer uses only the size (the presenter recreates the swapchain when it
// changes) and WindowSystemInfo (vk_platform.cpp turns it into a VkSurfaceKHR).

#pragma once

#include <android/native_window.h>

#include "common/types.h"

namespace Frontend {

// shadPS4's values, plus Android.
enum class WindowSystemType : u8 {
    Headless,
    Windows,
    X11,
    Wayland,
    Metal,
    Android,
};

struct WindowSystemInfo {
    // Connection to a display server (X11, Wayland); unused on Android.
    void* display_connection = nullptr;

    // Native window handle: the ANativeWindow on Android.
    void* render_surface = nullptr;

    float render_surface_scale = 1.0f;

    WindowSystemType type = WindowSystemType::Headless;
};

class WindowSDL {
public:
    // Holds a reference to `window` for the lifetime of this object.
    explicit WindowSDL(ANativeWindow* window) : window{window} {
        ANativeWindow_acquire(window);
    }

    ~WindowSDL() {
        ANativeWindow_release(window);
    }

    WindowSDL(const WindowSDL&) = delete;
    WindowSDL& operator=(const WindowSDL&) = delete;

    // Current size of the window's buffers in pixels; ANativeWindow reports a negative value on
    // error, which the presenter would treat as a size change, so it is reported as 0.
    s32 GetWidth() const {
        const s32 width = ANativeWindow_getWidth(window);
        return width > 0 ? width : 0;
    }

    s32 GetHeight() const {
        const s32 height = ANativeWindow_getHeight(window);
        return height > 0 ? height : 0;
    }

    WindowSystemInfo GetWindowInfo() const {
        return WindowSystemInfo{
            .render_surface = window,
            .type = WindowSystemType::Android,
        };
    }

private:
    ANativeWindow* window;
};

} // namespace Frontend
