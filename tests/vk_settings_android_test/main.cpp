// SPDX-License-Identifier: GPL-2.0-or-later
//
// Checks pkg/runtime/vulkan/shim/core/emulator_settings.h, the settings shadps4-video reads on
// Android: the shader dump switch is gcn-recompiler's (gcn_set_dump_dir), the vblank frequency is
// at least 30 as in shadPS4, and the setters change what the video core reads.
//
//   vk_settings_android_test <empty scratch dir> [--negative]
// --negative expects a dump switch that ignores gcn_set_dump_dir, and must fail.

#include <cstdio>
#include <cstring>
#include <filesystem>

#include "compat/shim.h"
#include "core/emulator_settings.h"

static int g_failures;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                   \
            g_failures++;                                                                          \
        }                                                                                          \
    } while (0)

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <empty scratch dir> [--negative]\n", argv[0]);
        return 2;
    }
    const bool negative = argc > 2 && !std::strcmp(argv[2], "--negative");
    const std::filesystem::path dir{argv[1]};

    // Dumps follow gcn_set_dump_dir.
    CHECK(!EmulatorSettings.IsDumpShaders());
    GcnShim::SetDumpDir(dir.string().c_str());
    CHECK(EmulatorSettings.IsDumpShaders() != negative);
    GcnShim::SetDumpDir(nullptr);
    CHECK(!EmulatorSettings.IsDumpShaders());

    // Vblank frequency: at least 30.
    CHECK(EmulatorSettings.GetVblankFrequency() == 60);
    EmulatorSettings.SetVblankFrequency(10);
    CHECK(EmulatorSettings.GetVblankFrequency() == 30);
    EmulatorSettings.SetVblankFrequency(120);
    CHECK(EmulatorSettings.GetVblankFrequency() == 120);

    // Setters reach the getters the video core calls.
    CHECK(EmulatorSettings.GetReadbacksMode() == GpuReadbacksMode::Disabled);
    EmulatorSettings.SetReadbacksMode(GpuReadbacksMode::Precise);
    CHECK(EmulatorSettings.GetReadbacksMode() == GpuReadbacksMode::Precise);
    CHECK(EmulatorSettings.GetPresentMode() == "Mailbox");
    EmulatorSettings.SetPresentMode("Fifo");
    CHECK(EmulatorSettings.GetPresentMode() == "Fifo");
    EmulatorSettings.SetInternalScreenSize(2176, 1812);
    CHECK(EmulatorSettings.GetInternalScreenWidth() == 2176 &&
          EmulatorSettings.GetInternalScreenHeight() == 1812);
    CHECK(!EmulatorSettings.IsRenderdocEnabled());

    if (g_failures) {
        std::fprintf(stderr, "vk_settings_android_test: %d failures\n", g_failures);
        return 1;
    }
    std::printf("vk_settings_android_test: passed\n");
    return 0;
}
