// SPDX-License-Identifier: GPL-2.0-or-later
//
// iOS replacement for modules/libSceSystemService/ps4_settings.m.
// It keeps the same C interface and the same stored/env-derived values as the macOS settings
// file, but there is no AppKit form on iOS yet. The values are read once before the guest starts
// (ps4_host_settings_init is called by the generated ios boot function).

#import <Foundation/Foundation.h>

#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "ps4_game_key.h"
#include "ps4_language.h"
#include "ps4_settings_file.h"
#include "ps4_vfs.h"
#include "recomp_runtime.h"

static atomic_bool g_upscale, g_hud, g_vibration;
static int g_lang = PS4_LANG_ENGLISH_US;
static int g_pro = 1;
static int g_metal = 3;
static bool g_settings_ready;
static struct { bool lang, pro, upscale, hud, vibration, metal; } g_locked;

static Ps4SettingsFile g_stored = {
    .lang = -1, .pro = 1, .upscale = 0, .hud = 0, .vibration = 0, .metal = 3,
};

static bool env_set(const char *name) {
    const char *e = getenv(name);
    return e && *e;
}

static void settings_dir(char *out, size_t n) {
    const char *data_dir = getenv("PS4RECOMP_DATA_DIR");
    if (data_dir && *data_dir) {
        snprintf(out, n, "%s/settings", data_dir);
        return;
    }
    const char *home = getenv("HOME");
    snprintf(out, n, "%s/Library/Application Support/PS4Recomp/settings", home ? home : ".");
}

static void game_key(char *out, size_t n) {
    if (!ps4_current_game_key(out, n)) snprintf(out, n, "default");
}

static int system_language(void) {
    @autoreleasepool {
        const char *locales[32];
        int n = 0;
        for (NSString *l in [NSLocale preferredLanguages]) {
            if (n < 32) locales[n++] = l.UTF8String;
        }
        return ps4_language_pick(locales, n, PS4_LANG_ALL);
    }
}

int ps4_host_ui_language(void) {
    static int lang;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        const int env_lang = ps4_language_from_name(getenv("PS4_LANG"));
        lang = env_lang >= 0 ? env_lang : system_language();
    });
    return lang;
}

void ps4_host_settings_init(void) {
    if (g_settings_ready) return;

    char dir[1500], key[256], base[256];
    settings_dir(dir, sizeof(dir));
    game_key(key, sizeof(key));
    if (!ps4_game_key_for_root(NULL, ps4_vfs_get_app_root(), base, sizeof(base)))
        snprintf(base, sizeof(base), "default");

    Ps4SettingsFile s = g_stored;
    // The settings file is optional on iOS: there is no settings UI to edit it yet, but a config
    // imported into Documents/PS4Recomp/settings is honoured exactly like on the desktop hosts.
    const bool stored = ps4_settings_file_load(dir, key, base, &s);
    (void)stored;
    if (s.metal != 3 && s.metal != 4) s.metal = 3;
    if (s.lang < 0 || s.lang >= PS4_LANG_COUNT) s.lang = ps4_host_ui_language();

    // Environment overrides (the same names as the macOS ps4_settings.m).
    const int env_lang = ps4_language_from_name(getenv("PS4_LANG"));
    g_locked.lang = env_lang >= 0;
    g_locked.pro = env_set("PS4_PRO") || env_set("PS4_NEO_MODE");
    g_locked.metal = env_set("PS4_GNM_METAL");
    g_locked.upscale = env_set("PS4_UPSCALE");
    g_locked.hud = env_set("MTL_HUD_ENABLED");
    g_locked.vibration = env_set("PS4_VIBRATION");
    g_lang = env_lang;
    g_pro = env_set("PS4_NEO_MODE") ? getenv("PS4_NEO_MODE")[0] == '1'
                                    : (g_locked.pro && strcmp(getenv("PS4_PRO"), "0") != 0);
    g_metal = g_locked.metal && env_set("PS4_GNM_METAL")
                  ? (atoi(getenv("PS4_GNM_METAL")) == 4 ? 4 : 3)
                  : 3;
    atomic_store(&g_upscale, g_locked.upscale && strcasecmp(getenv("PS4_UPSCALE"), "metalfx") == 0);
    atomic_store(&g_hud, g_locked.hud && strcmp(getenv("MTL_HUD_ENABLED"), "0") != 0);
    atomic_store(&g_vibration, g_locked.vibration && strcmp(getenv("PS4_VIBRATION"), "0") != 0);

    g_stored = s;
    if (!g_locked.lang) g_lang = s.lang;
    if (!g_locked.pro) g_pro = s.pro;
    if (!g_locked.metal) g_metal = s.metal;
    if (!g_locked.upscale) atomic_store(&g_upscale, s.upscale != 0);
    if (!g_locked.hud) atomic_store(&g_hud, s.hud != 0);
    if (!g_locked.vibration) atomic_store(&g_vibration, s.vibration != 0);
    g_settings_ready = true;

    fprintf(stderr,
            "[ps4-settings] ios: language %d, PS4 Pro mode %s, MetalFX upscaling %s, FPS HUD %s, "
            "vibration %s, renderer Metal %d\n",
            g_lang, g_pro ? "on" : "off", atomic_load(&g_upscale) ? "on" : "off",
            atomic_load(&g_hud) ? "on" : "off", atomic_load(&g_vibration) ? "on" : "off", g_metal);
}

bool ps4_host_settings_available(void) { return false; } // no iOS settings UI in I1

void ps4_host_settings_show(void *ns_window, void (*closed)(void)) {
    (void)ns_window;
    ps4_host_settings_init();
    if (closed) closed();
}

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
