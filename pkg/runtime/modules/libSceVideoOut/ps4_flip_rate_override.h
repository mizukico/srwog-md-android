// SPDX-License-Identifier: GPL-2.0-or-later
//
// W3179/W3180/W3203: pure policy for the guest-flip-rate override and the user-facing
// runtime "limit frame rate" mapping. The override only changes the presenter pacing rate;
// it does not change guest timing and there is no presentation-only FPS cap any more.
#ifndef PS4_FLIP_RATE_OVERRIDE_H
#define PS4_FLIP_RATE_OVERRIDE_H

#include <stdbool.h>

#define PS4_FLIP_RATE_NO_OVERRIDE (-1)

// Exact "0", "1" or "2"; anything else (NULL, empty, "3", "01", "on", ...) means no override.
static inline int ps4_flip_rate_override_parse(const char* s) {
    if (!s || s[0] < '0' || s[0] > '2' || s[1] != '\0') return PS4_FLIP_RATE_NO_OVERRIDE;
    return s[0] - '0';
}

// The override wins over whatever the guest last stored with sceVideoOutSetFlipRate.
static inline int ps4_flip_rate_effective(int guest_rate, int override_rate) {
    return (override_rate >= 0 && override_rate <= 2) ? override_rate : guest_rate;
}

// User-facing runtime limit values persisted as "moon_present_limit_fps" (the legacy key
// name is kept): 0 = original (let the guest decide), 60 = force 60 Hz, 30 = force 30 Hz.
// The UI deliberately has no 20 Hz state; override 2 is only a diagnostic value.
static inline bool ps4_runtime_limit_valid(int fps) {
    return fps == 0 || fps == 30 || fps == 60;
}

// 60 fps -> flip-rate override 0 (60 Hz); 30 fps -> override 1 (30 Hz); original/invalid ->
// no override. The returned value is suitable for g_guest_flip_rate_override.
static inline int ps4_runtime_limit_override_for_fps(int fps) {
    switch (fps) {
    case 60: return 0;
    case 30: return 1;
    default: return PS4_FLIP_RATE_NO_OVERRIDE;
    }
}

// Inverse mapping for the wheel label/state. Diagnostic override 2 (20 Hz) has no UI state:
// it degrades to "original" (0) rather than inventing a value or crashing; the actual pacing
// still uses override 2 until the user selects another wing value.
static inline int ps4_runtime_limit_fps_for_override(int override_rate) {
    switch (override_rate) {
    case 0: return 60;
    case 1: return 30;
    default: return 0;
    }
}

// Startup precedence: a valid diagnostic env override (-1 = absent, 0/1/2 = valid) wins over
// the persisted/default runtime limit for this launch. Otherwise the persisted fps maps to
// its override. *env_used (when non-NULL) reports which source won. This function is pure;
// callers still own reading getenv and NSUserDefaults.
static inline int ps4_runtime_limit_resolve_override(int saved_fps, int env_override, bool *env_used) {
    const bool use_env = env_override >= 0 && env_override <= 2;
    if (env_used) *env_used = use_env;
    return use_env ? env_override : ps4_runtime_limit_override_for_fps(saved_fps);
}

// W3213: the presenter's wall-clock pacing under the vblank time warp (ps4_vblank_speed).
// A runtime limit (runtime_limited=true) is a real wall-clock target: speed x must multiply
// the guest vblank divider so the wall interval stays the base divider / 60 (e.g. speed 2,
// runtime 30 -> 4 guest ticks = 66.7 guest ms = 33.3 wall ms). "Original" (false) does not
// cap by wall time: the guest's base divider is kept and its wall rate follows speed.
// speed <= 0 is clamped to 1 (the vblank clock itself currently clamps 1..2; policies are
// tested through 3 for a future 3x mode). base divider is guest_flip_rate+1 for 0..2, else 1.
static inline int ps4_flip_guest_divider_for_speed(int guest_flip_rate, int speed, bool runtime_limited) {
    const int base = (guest_flip_rate >= 0 && guest_flip_rate <= 2) ? guest_flip_rate + 1 : 1;
    if (speed < 1) speed = 1;
    return runtime_limited ? base * speed : base;
}

// Wall seconds between flips for that divider:
//   runtime_limited: base / 60 (independent of speed)
//   original:        base / (60 * speed)
static inline double ps4_flip_wall_period_for_speed(int guest_flip_rate, int speed, bool runtime_limited) {
    const int base = (guest_flip_rate >= 0 && guest_flip_rate <= 2) ? guest_flip_rate + 1 : 1;
    if (speed < 1) speed = 1;
    return runtime_limited ? (double)base / 60.0 : (double)base / (60.0 * (double)speed);
}

#endif // PS4_FLIP_RATE_OVERRIDE_H
