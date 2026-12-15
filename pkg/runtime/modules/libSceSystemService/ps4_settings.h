// SPDX-License-Identifier: GPL-2.0-or-later
// Settings of the host application: the portable part (ps4_settings.c) and what each host layer
// provides (ps4_settings_mac.m on macOS, the Android host on Android). The runtime's own interface
// (ps4_host_settings_init, ps4_host_setting_*) is in recomp_runtime.h.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ps4_settings_file.h"

#ifdef __cplusplus
extern "C" {
#endif

// Options an environment variable sets: the user cannot change them in the settings window.
typedef struct {
    bool lang, pro, upscale, hud, vibration, metal;
} Ps4SettingsLocks;

// Portable part (ps4_settings.c).

// Languages with a speech pack in the game data, else those of its trophy packs; every language
// when the data has neither. A bit per Orbis language code.
uint32_t ps4_settings_available_langs(void);
const Ps4SettingsLocks *ps4_settings_locks(void);
// s with the value in use for each option the environment sets: what a settings window shows.
Ps4SettingsFile ps4_settings_shown(const Ps4SettingsFile *s);
// The stored choice of a running game, as the in-game settings window changes it.
Ps4SettingsFile ps4_settings_stored(void);
void ps4_settings_set_stored(const Ps4SettingsFile *s);
// Puts the options that change while the game runs (upscaling, FPS counter, vibration) of s in use.
void ps4_settings_apply_live(const Ps4SettingsFile *s);
// Whether s changes an option in use that changes only with a restart (language, Pro mode, Metal).
bool ps4_settings_needs_restart(const Ps4SettingsFile *s);
// Writes s to this game's settings file. Returns false on an I/O error (logged).
bool ps4_settings_save(const Ps4SettingsFile *s);

// Host layer.

// The Orbis code of the first of the user's system languages that is in set (ps4_language_pick).
int ps4_host_system_language(uint32_t set);
// The settings directory when PS4RECOMP_DATA_DIR is not set.
void ps4_host_settings_default_dir(char *out, size_t n);
// Asked once by ps4_host_settings_init before the guest starts (unless PS4_NO_DIALOGS or PS4_LANG
// is set), with the settings it would use; stored: whether the user's choice for this game is
// known. Shows the startup settings window when the host wants it, changes s to the user's choice,
// and stores it with ps4_settings_save when the user asks to (telling the user when that fails).
void ps4_host_startup_settings(Ps4SettingsFile *s, bool stored);

#ifdef __cplusplus
}
#endif
