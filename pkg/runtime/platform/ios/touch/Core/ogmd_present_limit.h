// SPDX-License-Identifier: GPL-2.0-or-later
//
// W3133: presentation-only FPS cap chip state and layout for the iOS touch
// overlay.  The core's ps4_metal_screen_set_present_limit() accepts 0 (off /
// original), 30 and 60 only.  45 is deliberately never part of this cycle.
#ifndef OGMD_PRESENT_LIMIT_H
#define OGMD_PRESENT_LIMIT_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Same NSUserDefaults key as the presenter loads at startup.
#define OGMD_PRESENT_LIMIT_KEY "moon_present_limit_fps"

enum {
    OGMD_PRESENT_LIMIT_ORIGINAL = 0,
    OGMD_PRESENT_LIMIT_30 = 30,
    OGMD_PRESENT_LIMIT_60 = 60
};

// True only for 0, 30 and 60.
bool ogmd_present_limit_supported(int fps);
// Unsupported values (including 45) read as 0 so the chip never invents a state.
int ogmd_present_limit_normalize(int fps);
// Chip tap order: original (0) -> 60 -> 30 -> original.
int ogmd_present_limit_next(int fps);
// UTF-8 chip label: "限帧 原" / "限帧 60" / "限帧 30".
const char *ogmd_present_limit_label(int fps);

// Top-left chip geometry in view points.  view_w/h are the overlay bounds,
// inset_* are UIView.safeAreaInsets (points), rtl mirrors the chip to the
// right safe edge.  The chip stays 8 pt inside the relevant safe edge and
// shrinks below 88 pt only on a very narrow view so it can never cross the
// safe-area / screen boundary.
typedef struct OgmdPresentLimitRect {
    float x, y, w, h;
} OgmdPresentLimitRect;

bool ogmd_present_limit_chip_rect(float view_w, float view_h, float inset_left, float inset_top,
                                  float inset_right, float inset_bottom, bool rtl,
                                  OgmdPresentLimitRect *out);

#ifdef __cplusplus
}
#endif

#endif // OGMD_PRESENT_LIMIT_H
