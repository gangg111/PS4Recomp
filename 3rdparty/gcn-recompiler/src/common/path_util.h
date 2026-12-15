// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <filesystem>
#include <optional>
#include <vector>

namespace Common::FS {

enum class PathType {
    UserDir,          // Where shadPS4 stores its data.
    LogDir,           // Where log files are stored.
    ScreenshotsDir,   // Where screenshots are stored.
    ShaderDir,        // Where shaders are stored.
    TempDataDir,      // Where game temp data is stored.
    GameDataDir,      // Where game data is stored.
    SysModuleDir,     // Where system modules are stored.
    DownloadDir,      // Where downloads/temp files are stored.
    CapturesDir,      // Where rdoc captures are stored.
    CheatsDir,        // Where cheats are stored.
    PatchesDir,       // Where patches are stored.
    MetaDataDir,      // Where game metadata (e.g. trophies and menu backgrounds) is stored.
    CustomTrophy,     // Where custom files for trophies are stored.
    CustomConfigs,    // Where custom files for different games are stored.
    CacheDir,         // Where pipeline and shader cache is stored.
    FontsDir,         // Where dumped system fonts are stored.
    TrophyDir,        // Where general trophy metadata is stored.
    HomeDir,          // PS4 home directory
    CustomModulesDir, // Where custom modules are stored.
    LicensesDir,      // Where license files are stored.
};

constexpr auto PORTABLE_DIR = "user";

// Sub-directories contained within a user data directory
constexpr auto LOG_DIR = "log";
constexpr auto SCREENSHOTS_DIR = "screenshots";
constexpr auto SHADER_DIR = "shader";
constexpr auto GAMEDATA_DIR = "data";
constexpr auto TEMPDATA_DIR = "temp";
constexpr auto SYSMODULES_DIR = "sys_modules";
constexpr auto DOWNLOAD_DIR = "download";
constexpr auto CAPTURES_DIR = "captures";
constexpr auto CHEATS_DIR = "cheats";
constexpr auto PATCHES_DIR = "patches";
constexpr auto METADATA_DIR = "game_data";
constexpr auto CUSTOM_TROPHY = "custom_trophy";
constexpr auto CUSTOM_CONFIGS = "custom_configs";
constexpr auto CACHE_DIR = "cache";
constexpr auto FONTS_DIR = "fonts";
constexpr auto TROPHY_DIR = "trophy";
constexpr auto HOME_DIR = "home";
constexpr auto CUSTOM_MODULES_DIR = "custom_modules";
constexpr auto LICENSES_DIR = "licenses";

// Filenames
constexpr auto LOG_FILE = "shad_log.txt";

/**
 * Validates a given path.
 *
 * A given path is valid if it meets these conditions:
 * - The path is not empty
 * - The path is not too long
 *
 * @param path Filesystem path
 *
 * @returns True if the path is valid, false otherwise.
 */
[[nodiscard]] bool ValidatePath(const std::filesystem::path& path);

/**
 * Converts a filesystem path to a UTF-8 encoded std::string.
 *
 * @param path Filesystem path
 *
 * @returns UTF-8 encoded std::string.
 */
[[nodiscard]] std::string PathToUTF8String(const std::filesystem::path& path);

/**
 * Gets the filesystem path associated with the PathType enum.
 *
 * @param user_path PathType enum
 *
 * @returns The filesystem path associated with the PathType enum.
 */
[[nodiscard]] const std::filesystem::path& GetUserPath(PathType user_path);

/**
 * Gets the filesystem path associated with the PathType enum as a UTF-8 encoded std::string.
 *
 * @param user_path PathType enum
 *
 * @returns The filesystem path associated with the PathType enum as a UTF-8 encoded std::string.
 */
[[nodiscard]] std::string GetUserPathString(PathType user_path);

/**
 * ps4recomp: sets every PathType to its sub-directory of user_dir, creating the directories, as
 * shadPS4 does at startup. Nothing is set before this or SetUserPath is called; GetUserPath of
 * an unset PathType asserts. See docs/gcn-recompiler-custom-patches.md, "User paths".
 *
 * @param user_dir Root of the user data, e.g. the app's files directory on Android
 */
void SetUserDir(const std::filesystem::path& user_dir);

/**
 * Sets a new filesystem path associated with the PathType enum.
 * If the filesystem object at new_path is not a directory, this function will not do anything.
 *
 * @param user_path PathType enum
 * @param new_path New filesystem path
 */
void SetUserPath(PathType user_path, const std::filesystem::path& new_path);

} // namespace Common::FS
