// SPDX-License-Identifier: GPL-2.0-or-later
//
// W3133: presentation-only FPS cap chip state and safe-area layout.
#include "ogmd_present_limit.h"

#include <math.h>

enum {
    kChipMargin = 8,
    kChipTopGap = 6,
    kChipWidth = 88,
    kChipHeight = 32
};

bool ogmd_present_limit_supported(int fps) {
    return fps == OGMD_PRESENT_LIMIT_ORIGINAL || fps == OGMD_PRESENT_LIMIT_30 ||
           fps == OGMD_PRESENT_LIMIT_60;
}

int ogmd_present_limit_normalize(int fps) {
    return ogmd_present_limit_supported(fps) ? fps : OGMD_PRESENT_LIMIT_ORIGINAL;
}

int ogmd_present_limit_next(int fps) {
    switch (ogmd_present_limit_normalize(fps)) {
    case OGMD_PRESENT_LIMIT_60:
        return OGMD_PRESENT_LIMIT_30;
    case OGMD_PRESENT_LIMIT_30:
        return OGMD_PRESENT_LIMIT_ORIGINAL;
    default:
        return OGMD_PRESENT_LIMIT_60;
    }
}

const char *ogmd_present_limit_label(int fps) {
    switch (ogmd_present_limit_normalize(fps)) {
    case OGMD_PRESENT_LIMIT_60:
        return "限帧 60";
    case OGMD_PRESENT_LIMIT_30:
        return "限帧 30";
    default:
        return "限帧 原";
    }
}

bool ogmd_present_limit_chip_rect(float view_w, float view_h, float inset_left, float inset_top,
                                  float inset_right, float inset_bottom, bool rtl,
                                  OgmdPresentLimitRect *out) {
    if (!out || !isfinite(view_w) || !isfinite(view_h) || view_w <= 0.0f || view_h <= 0.0f)
        return false;
    if (!isfinite(inset_left) || !isfinite(inset_top) || !isfinite(inset_right) ||
        !isfinite(inset_bottom))
        return false;
    if (inset_left < 0.0f) inset_left = 0.0f;
    if (inset_top < 0.0f) inset_top = 0.0f;
    if (inset_right < 0.0f) inset_right = 0.0f;
    if (inset_bottom < 0.0f) inset_bottom = 0.0f;

    const float inner_w = view_w - inset_left - inset_right;
    if (inner_w <= 0.0f) return false;
    // The chip is 88x32 pt by default (hit rect expanded 6 pt each side by the
    // overlay = 44 pt tall target).  Shrink only when the safe span is smaller
    // than the margins + chip, so a narrow split/rotation cannot cross it.
    float w = inner_w - 2.0f * kChipMargin;
    if (w > (float)kChipWidth) w = (float)kChipWidth;
    if (w < 1.0f) w = 1.0f;
    float h = (float)kChipHeight;

    float x = rtl ? (view_w - inset_right - kChipMargin - w) : (inset_left + kChipMargin);
    const float min_x = inset_left;
    const float max_x = view_w - inset_right - w;
    if (max_x < min_x) {
        x = min_x;
    } else {
        if (x < min_x) x = min_x;
        if (x > max_x) x = max_x;
    }

    float y = inset_top + kChipTopGap;
    const float max_y = view_h - inset_bottom - h;
    if (y > max_y) y = max_y;
    if (y < inset_top) y = inset_top;
    if (y + h > view_h) h = view_h - y;
    if (h < 1.0f) return false;

    out->x = x;
    out->y = y;
    out->w = w;
    out->h = h;
    return true;
}
