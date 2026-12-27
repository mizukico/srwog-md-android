// SPDX-License-Identifier: GPL-2.0-or-later
//
// W3134/W3203: runtime guest flip-rate limit wing state for the iOS radial
// command wheel (the legacy "present_limit" names are kept to avoid churn).
// The core's ps4_metal_screen_set_runtime_limit_fps() accepts 0 (original /
// no override), 30 and 60 only; 60 forces flip-rate override 0 (60 Hz) and
// 30 forces override 1 (30 Hz).  There is no presentation-only cap anymore.
// 45 is deliberately never part of this cycle.
#ifndef OGMD_PRESENT_LIMIT_H
#define OGMD_PRESENT_LIMIT_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Same NSUserDefaults key as the presenter loads at startup (legacy name kept).
#define OGMD_PRESENT_LIMIT_KEY "moon_present_limit_fps"

enum {
    OGMD_PRESENT_LIMIT_ORIGINAL = 0,
    OGMD_PRESENT_LIMIT_30 = 30,
    OGMD_PRESENT_LIMIT_60 = 60
};

// True only for 0, 30 and 60.
bool ogmd_present_limit_supported(int fps);
// Unsupported values (including 45) read as 0 so the wing never invents a state.
int ogmd_present_limit_normalize(int fps);
// Wing tap order: original (0) -> 60 -> 30 -> original.
int ogmd_present_limit_next(int fps);
// UTF-8 wing label: "限帧 原" / "限帧 60" / "限帧 30".
const char *ogmd_present_limit_label(int fps);

#ifdef __cplusplus
}
#endif

#endif // OGMD_PRESENT_LIMIT_H
