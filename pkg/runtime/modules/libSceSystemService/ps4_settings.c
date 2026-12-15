// SPDX-License-Identifier: GPL-2.0-or-later
// Settings of the host application, resolved once before the guest starts
// (ps4_host_settings_init, called from main()):
//   - system language (sceSystemServiceParamGetInt(ORBIS_SYSTEM_SERVICE_PARAM_ID_LANG)),
//   - PS4 Pro (Neo) mode reported to the game (sceKernelIsNeoMode; on by default),
//   - MetalFX upscaling of the presented frame (macOS),
//   - the FPS counter (macOS),
//   - controller vibration (scePadSetVibration; off by default).
// Values come from <settings dir>/<game key>.cfg (ps4_settings_file.h); the settings directory is
// PS4RECOMP_DATA_DIR/settings, else the host's (ps4_host_settings_default_dir). The host layer
// (ps4_settings.h) may ask for them in a startup window. The game reads the language and Pro mode
// many times and keeps what it derives from them, so those two change with a restart; the others
// change at once. Environment variables override the stored values: PS4_LANG, PS4_PRO=0|1 (or
// PS4_NEO_MODE), PS4_UPSCALE=off|metalfx, MTL_HUD_ENABLED=0|1, PS4_VIBRATION=0|1, PS4_GNM_METAL=3|4;
// PS4_NO_DIALOGS=1 never shows a settings window.
//
// The language is the console system language. Games typically use it only as the default
// for a new profile: e.g. The Last of Us Remastered stores its text/subtitle/speech language
// in its profile save, so once a save exists, the in-game Options menu changes the language.

#include "ps4_settings.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "ps4_game_key.h"
#include "ps4_language.h"
#include "ps4_vfs.h"
#include "recomp_runtime.h"

uint32_t ps4_settings_available_langs(void) {
    const char *root = ps4_vfs_get_app_root();
    uint32_t set = 0;
    for (int i = 0; i < PS4_LANG_COUNT; i++) {
        char p[2300];
        struct stat st;
        snprintf(p, sizeof(p), "%s/build/ps4/main/sound1/streams/speech/%s-sp.psarc", root ? root : ".",
                 ps4_languages[i].pack);
        bool ok = stat(p, &st) == 0;
        if (!ok) {
            snprintf(p, sizeof(p), "%s/build/ps4/main/sound1/streams/speech/%s", root ? root : ".",
                     ps4_languages[i].pack);
            ok = stat(p, &st) == 0;
        }
        if (ok) set |= 1u << i;
    }
    if (set) return set;
    for (int i = 0; i < 100; i++) {
        char guest[64], host[1024];
        snprintf(guest, sizeof(guest), "/app0/sce_sys/trophy/trophy%02d.trp", i);
        if (ps4_vfs_resolve(guest, host, sizeof(host)) != 0) break;
        struct stat st;
        if (stat(host, &st) != 0) break;
        set |= ps4_language_trp(host);
    }
    return set ? set : PS4_LANG_ALL;
}

static int g_ui_lang;
static void ui_language_once(void) { g_ui_lang = ps4_host_system_language(PS4_LANG_ALL); }

int ps4_host_ui_language(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, ui_language_once);
    return g_ui_lang;
}

// The stored choice, and the values in use: environment variables override the choice, and a
// changed language or Pro mode is in use after a restart.
static Ps4SettingsFile g_stored = {.lang = -1, .pro = 1, .upscale = 0, .hud = 1, .vibration = 0, .metal = 3};
static int g_lang, g_pro, g_metal;
static atomic_bool g_upscale, g_hud, g_vibration;
static bool g_settings_ready;
static Ps4SettingsLocks g_locked; // set by the environment

static bool env_set(const char *name) {
    const char *e = getenv(name);
    return e && *e;
}

static void settings_dir(char *out, size_t n) {
    // Follows the save data location (PS4RECOMP_DATA_DIR), so a separate data dir
    // also has its own settings.
    const char *data_dir = getenv("PS4RECOMP_DATA_DIR");
    if (data_dir && *data_dir) {
        snprintf(out, n, "%s/settings", data_dir);
        return;
    }
    ps4_host_settings_default_dir(out, n);
}

static void game_key(char *out, size_t n) {
    if (!ps4_current_game_key(out, n)) snprintf(out, n, "default");
}

bool ps4_settings_save(const Ps4SettingsFile *s) {
    char dir[1500], key[256], path[2048];
    settings_dir(dir, sizeof(dir));
    if (ps4_vfs_host_mkdir_p(dir) != 0) {
        fprintf(stderr, "[ps4-settings] could not create %s\n", dir);
        return false;
    }
    game_key(key, sizeof(key));
    snprintf(path, sizeof(path), "%s/%s.cfg", dir, key);
    if (ps4_settings_file_write(path, s)) return true;
    fprintf(stderr, "[ps4-settings] could not write %s\n", path);
    return false;
}

const Ps4SettingsLocks *ps4_settings_locks(void) { return &g_locked; }

Ps4SettingsFile ps4_settings_shown(const Ps4SettingsFile *stored) {
    Ps4SettingsFile s = *stored;
    if (g_locked.lang) s.lang = g_lang;
    if (g_locked.pro) s.pro = g_pro;
    if (g_locked.metal) s.metal = g_metal;
    if (g_locked.upscale) s.upscale = atomic_load(&g_upscale);
    if (g_locked.hud) s.hud = atomic_load(&g_hud);
    if (g_locked.vibration) s.vibration = atomic_load(&g_vibration);
    return s;
}

Ps4SettingsFile ps4_settings_stored(void) { return g_stored; }
void ps4_settings_set_stored(const Ps4SettingsFile *s) { g_stored = *s; }

void ps4_settings_apply_live(const Ps4SettingsFile *s) {
    if (!g_locked.upscale) atomic_store(&g_upscale, s->upscale != 0);
    if (!g_locked.hud) atomic_store(&g_hud, s->hud != 0);
    if (!g_locked.vibration) atomic_store(&g_vibration, s->vibration != 0);
}

bool ps4_settings_needs_restart(const Ps4SettingsFile *s) {
    return (!g_locked.lang && s->lang != g_lang) || (!g_locked.pro && s->pro != g_pro) ||
           (!g_locked.metal && s->metal != g_metal);
}

void ps4_host_settings_init(void) {
    if (g_settings_ready) return;
    char dir[1500], key[256], base[256];
    settings_dir(dir, sizeof(dir));
    game_key(key, sizeof(key));
    if (!ps4_game_key_for_root(NULL, ps4_vfs_get_app_root(), base, sizeof(base))) snprintf(base, sizeof(base), "default");
    Ps4SettingsFile s = g_stored;
    const bool stored = ps4_settings_file_load(dir, key, base, &s);
    if (s.metal != 3 && s.metal != 4) s.metal = 3;
    if (s.lang < 0 || s.lang >= PS4_LANG_COUNT) s.lang = ps4_host_system_language(ps4_settings_available_langs());

    // Environment overrides.
    const int env_lang = ps4_language_from_name(getenv("PS4_LANG"));
    g_locked.lang = env_lang >= 0;
    g_locked.pro = env_set("PS4_PRO") || env_set("PS4_NEO_MODE");
    g_locked.metal = env_set("PS4_GNM_METAL");
    g_locked.upscale = env_set("PS4_UPSCALE");
    g_locked.hud = env_set("MTL_HUD_ENABLED");
    g_locked.vibration = env_set("PS4_VIBRATION");
    g_lang = env_lang;
    g_pro = env_set("PS4_NEO_MODE") ? getenv("PS4_NEO_MODE")[0] == '1'
                                    : g_locked.pro && strcmp(getenv("PS4_PRO"), "0") != 0;
    g_metal = g_locked.metal && env_set("PS4_GNM_METAL") ? (atoi(getenv("PS4_GNM_METAL")) == 4 ? 4 : 3) : 3;
    atomic_store(&g_upscale, g_locked.upscale && strcasecmp(getenv("PS4_UPSCALE"), "metalfx") == 0);
    atomic_store(&g_hud, g_locked.hud && strcmp(getenv("MTL_HUD_ENABLED"), "0") != 0);
    atomic_store(&g_vibration, g_locked.vibration && strcmp(getenv("PS4_VIBRATION"), "0") != 0);

    if (ps4_host_settings_available() && !getenv("PS4_LANG")) ps4_host_startup_settings(&s, stored);
    g_stored = s;
    if (!g_locked.lang) g_lang = s.lang;
    if (!g_locked.pro) g_pro = s.pro;
    if (!g_locked.metal) g_metal = s.metal;
    if (!g_locked.upscale) atomic_store(&g_upscale, s.upscale != 0);
    if (!g_locked.hud) atomic_store(&g_hud, s.hud != 0);
    if (!g_locked.vibration) atomic_store(&g_vibration, s.vibration != 0);
    g_settings_ready = true;
    fprintf(stderr, "[ps4-settings] language %d, PS4 Pro mode %s, MetalFX upscaling %s, FPS HUD %s, vibration %s\n",
            g_lang, g_pro ? "on" : "off", atomic_load(&g_upscale) ? "on" : "off", atomic_load(&g_hud) ? "on" : "off",
            atomic_load(&g_vibration) ? "on" : "off");
}

bool ps4_host_settings_available(void) { return getenv("PS4_NO_DIALOGS") == NULL; }

int ps4_host_choose_language(void) {
    ps4_host_settings_init();
    return g_lang;
}

int ps4_host_setting_pro_mode(void) {
    ps4_host_settings_init();
    return g_pro;
}

int ps4_host_setting_upscale(void) {
    ps4_host_settings_init();
    return atomic_load(&g_upscale);
}

int ps4_host_setting_metal(void) {
    ps4_host_settings_init();
    return g_metal;
}

int ps4_host_setting_hud(void) {
    ps4_host_settings_init();
    return atomic_load(&g_hud);
}

int ps4_host_setting_vibration(void) {
    ps4_host_settings_init();
    return atomic_load(&g_vibration);
}
