// SPDX-FileCopyrightText: Copyright 2026 PS4Recomp contributors
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Checks common/path_util and common/io_file as gcn-recompiler and shadps4-video share them:
// no user path exists before the host sets one, SetDumpDir sets the shader dump directory,
// SetUserDir creates shadPS4's directory tree, and IOFile writes and reads a file back.
//
//   paths_test <empty scratch dir>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "common/io_file.h"
#include "common/path_util.h"
#include "compat/shim.h"

namespace fs = std::filesystem;
using namespace Common::FS;

static int g_failures;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                   \
            g_failures++;                                                                          \
        }                                                                                          \
    } while (0)

// GetUserPath of an unset type must fail (gcn-recompiler's ASSERT throws CompileError).
static bool UserPathFails(PathType type) {
    try {
        (void)GetUserPath(type);
    } catch (const std::exception&) {
        return true;
    }
    return false;
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <empty scratch dir>\n", argv[0]);
        return 2;
    }
    const fs::path root{argv[1]};
    CHECK(fs::is_directory(root) && fs::is_empty(root));

    // Loading the library created nothing and set nothing.
    CHECK(UserPathFails(PathType::ShaderDir));
    CHECK(UserPathFails(PathType::CacheDir));
    CHECK(fs::is_empty(root));

    // gcn_set_dump_dir: dumps go to <dir>/dumps.
    const fs::path dump_dir = root / "dump";
    GcnShim::SetDumpDir(dump_dir.string().c_str());
    CHECK(!UserPathFails(PathType::ShaderDir) && GetUserPath(PathType::ShaderDir) == dump_dir);
    CHECK(fs::is_directory(dump_dir / "dumps"));
    CHECK(UserPathFails(PathType::CacheDir));

    // SetUserDir: every PathType, each an existing directory under the root.
    const fs::path user_dir = root / "user";
    SetUserDir(user_dir);
    int dirs = 0;
    for (const PathType type :
         {PathType::UserDir, PathType::LogDir, PathType::ScreenshotsDir, PathType::ShaderDir,
          PathType::TempDataDir, PathType::GameDataDir, PathType::SysModuleDir,
          PathType::DownloadDir, PathType::CapturesDir, PathType::CheatsDir, PathType::PatchesDir,
          PathType::MetaDataDir, PathType::CustomTrophy, PathType::CustomConfigs,
          PathType::CacheDir, PathType::FontsDir, PathType::TrophyDir, PathType::HomeDir,
          PathType::CustomModulesDir, PathType::LicensesDir}) {
        CHECK(!UserPathFails(type));
        const fs::path& p = GetUserPath(type);
        CHECK(fs::is_directory(p));
        CHECK(type == PathType::UserDir ? p == user_dir : p.parent_path() == user_dir);
        dirs++;
    }
    CHECK(dirs == 20);
    CHECK(GetUserPath(PathType::CacheDir) == user_dir / CACHE_DIR);
    CHECK(GetUserPathString(PathType::ShaderDir) == (user_dir / SHADER_DIR).string());

    // IOFile: write, size, read back, append.
    const fs::path file = GetUserPath(PathType::CacheDir) / "probe.bin";
    std::vector<u32> words(4096);
    for (u32 i = 0; i < words.size(); i++) {
        words[i] = i * 2654435761u;
    }
    {
        const IOFile out{file, FileAccessMode::Create};
        CHECK(out.IsOpen());
        CHECK(out.WriteSpan(std::span<const u32>{words}) == words.size());
    }
    {
        const IOFile in{file, FileAccessMode::Read};
        CHECK(in.IsOpen());
        CHECK(in.GetSize() == words.size() * sizeof(u32));
        std::vector<u32> back(words.size());
        CHECK(in.ReadSpan(std::span<u32>{back}) == back.size());
        CHECK(back == words);
    }
    {
        const IOFile app{file, FileAccessMode::Append};
        CHECK(app.WriteString(std::string_view{"tail"}) == 4);
    }
    {
        const IOFile in{file, FileAccessMode::Read};
        CHECK(in.GetSize() == words.size() * sizeof(u32) + 4);
        CHECK(in.Seek(words.size() * sizeof(u32)));
        CHECK(in.ReadString(4) == "tail");
    }
    // A missing file does not open.
    CHECK(!IOFile(root / "missing" / "x", FileAccessMode::Read).IsOpen());

    if (g_failures) {
        std::fprintf(stderr, "paths_test: %d failures\n", g_failures);
        return 1;
    }
    std::printf("paths_test: passed (%d user paths)\n", dirs);
    return 0;
}
