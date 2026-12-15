// SPDX-License-Identifier: GPL-2.0-or-later
//
// The settings shadps4-video reads, on Android. shadPS4's core/emulator_settings.h is a TOML/JSON
// configuration of the whole emulator (about 120 settings, per-game overrides, SDL dialogs); the
// video core reads 27 of them through the `EmulatorSettings` object. This header provides that
// object with those 27, shadPS4's defaults, and setters for the ones the host may change. The
// host sets them before the video core starts; they are not synchronised.
//
// gcn-recompiler has its own core/emulator_settings.h for the shader recompiler's sources; no
// header the video core includes reads settings, so each tree sees only its own.

#pragma once

#include <string>

#include "common/types.h"

namespace GcnShim {
bool DumpShadersEnabled();
}

// shadPS4's values (core/emulator_settings.h), compared unqualified by the buffer cache.
enum GpuReadbacksMode : int {
    Disabled,
    Relaxed,
    Precise,
};

namespace VideoShim {

class RendererSettings {
public:
    // Instance

    s32 GetGpuId() const {
        return gpu_id;
    }
    void SetGpuId(s32 v) {
        gpu_id = v;
    }

    bool IsVkValidationEnabled() const {
        return vk_validation;
    }
    void SetVkValidationEnabled(bool v) {
        vk_validation = v;
    }
    bool IsVkValidationCoreEnabled() const {
        return vk_validation_core;
    }
    void SetVkValidationCoreEnabled(bool v) {
        vk_validation_core = v;
    }
    bool IsVkValidationSyncEnabled() const {
        return vk_validation_sync;
    }
    void SetVkValidationSyncEnabled(bool v) {
        vk_validation_sync = v;
    }
    bool IsVkValidationGpuEnabled() const {
        return vk_validation_gpu;
    }
    void SetVkValidationGpuEnabled(bool v) {
        vk_validation_gpu = v;
    }
    bool IsVkCrashDiagnosticEnabled() const {
        return vk_crash_diagnostic;
    }
    void SetVkCrashDiagnosticEnabled(bool v) {
        vk_crash_diagnostic = v;
    }
    bool IsVkHostMarkersEnabled() const {
        return vk_host_markers;
    }
    void SetVkHostMarkersEnabled(bool v) {
        vk_host_markers = v;
    }
    bool IsVkGuestMarkersEnabled() const {
        return vk_guest_markers;
    }
    void SetVkGuestMarkersEnabled(bool v) {
        vk_guest_markers = v;
    }

    // RenderDoc is not loaded by the renderer; video_core/renderdoc.cpp only attaches to a
    // RenderDoc layer already loaded into the process, once LoadRenderDoc is called.
    constexpr bool IsRenderdocEnabled() const {
        return false;
    }

    // Presentation

    // "Mailbox", "Fifo" or "Immediate"; the swapchain falls back to Fifo when the surface does
    // not offer the requested mode.
    const std::string& GetPresentMode() const {
        return present_mode;
    }
    void SetPresentMode(std::string v) {
        present_mode = std::move(v);
    }
    u32 GetInternalScreenWidth() const {
        return internal_width;
    }
    u32 GetInternalScreenHeight() const {
        return internal_height;
    }
    void SetInternalScreenSize(u32 width, u32 height) {
        internal_width = width;
        internal_height = height;
    }
    // At least 30, as in shadPS4.
    u32 GetVblankFrequency() const {
        return vblank_frequency < 30 ? 30 : vblank_frequency;
    }
    void SetVblankFrequency(u32 v) {
        vblank_frequency = v;
    }
    bool IsHdrAllowed() const {
        return hdr_allowed;
    }
    void SetHdrAllowed(bool v) {
        hdr_allowed = v;
    }
    bool IsFsrEnabled() const {
        return fsr;
    }
    void SetFsrEnabled(bool v) {
        fsr = v;
    }
    bool IsRcasEnabled() const {
        return rcas;
    }
    void SetRcasEnabled(bool v) {
        rcas = v;
    }
    // Sharpening attenuation in thousandths (the presenter divides by 1000).
    int GetRcasAttenuation() const {
        return rcas_attenuation;
    }
    void SetRcasAttenuation(int v) {
        rcas_attenuation = v;
    }

    // GPU emulation

    bool IsNullGPU() const {
        return null_gpu;
    }
    void SetNullGPU(bool v) {
        null_gpu = v;
    }
    bool IsCopyGpuBuffers() const {
        return copy_gpu_buffers;
    }
    void SetCopyGpuBuffers(bool v) {
        copy_gpu_buffers = v;
    }
    // A GpuReadbacksMode value.
    u32 GetReadbacksMode() const {
        return readbacks_mode;
    }
    void SetReadbacksMode(GpuReadbacksMode v) {
        readbacks_mode = static_cast<u32>(v);
    }
    bool IsReadbackLinearImagesEnabled() const {
        return readback_linear_images;
    }
    void SetReadbackLinearImagesEnabled(bool v) {
        readback_linear_images = v;
    }
    bool IsUserfaultfdTracking() const {
        return userfaultfd;
    }
    void SetUserfaultfdTracking(bool v) {
        userfaultfd = v;
    }

    // Shaders and pipelines

    // One switch for the shader recompiler's and the video core's dumps: gcn_set_dump_dir.
    bool IsDumpShaders() const {
        return GcnShim::DumpShadersEnabled();
    }
    // Read-only in shadPS4 as well.
    constexpr bool IsPatchShaders() const {
        return false;
    }
    constexpr bool IsShaderCollect() const {
        return false;
    }
    bool IsPipelineCacheEnabled() const {
        return pipeline_cache;
    }
    void SetPipelineCacheEnabled(bool v) {
        pipeline_cache = v;
    }
    bool IsPipelineCacheArchived() const {
        return pipeline_cache_archived;
    }
    void SetPipelineCacheArchived(bool v) {
        pipeline_cache_archived = v;
    }

private:
    // shadPS4's defaults.
    s32 gpu_id = -1;
    bool vk_validation = false;
    bool vk_validation_core = true;
    bool vk_validation_sync = false;
    bool vk_validation_gpu = false;
    bool vk_crash_diagnostic = false;
    bool vk_host_markers = false;
    bool vk_guest_markers = false;
    std::string present_mode = "Mailbox";
    u32 internal_width = 1280;
    u32 internal_height = 720;
    u32 vblank_frequency = 60;
    bool hdr_allowed = false;
    bool fsr = false;
    bool rcas = true;
    int rcas_attenuation = 250;
    bool null_gpu = false;
    bool copy_gpu_buffers = false;
    u32 readbacks_mode = GpuReadbacksMode::Disabled;
    bool readback_linear_images = false;
    bool userfaultfd = false;
    bool pipeline_cache = false;
    bool pipeline_cache_archived = false;
};

inline RendererSettings& Settings() {
    static RendererSettings settings;
    return settings;
}

} // namespace VideoShim

#define EmulatorSettings (::VideoShim::Settings())
