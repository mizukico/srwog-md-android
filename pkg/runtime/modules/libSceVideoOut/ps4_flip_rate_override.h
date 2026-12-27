// SPDX-License-Identifier: GPL-2.0-or-later
//
// W3179/W3180: pure policy for the diagnostic guest-flip-rate override
// (PS4_GNM_FORCE_FLIP_RATE=0|1|2). It only affects the presenter pacing rate; it does not
// change guest timing or the old presentation-only FPS cap.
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

#endif // PS4_FLIP_RATE_OVERRIDE_H
