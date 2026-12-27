// SPDX-License-Identifier: GPL-2.0-or-later
//
// Presentation-only output rate limit (W3131; historical/internal).
//
// W3203: this module is retained for the historical policy/unit checks only. It is no longer
// called from any Metal present path: the wheel's runtime limit now changes the guest
// flip-rate override instead, and the old PS4_PRESENT_LIMIT envs are retired.
//
// This only spaces frames that are actually handed to a drawable/presented. It never changes the
// guest's flip pacing, ps4_vblank_now_ns(), render content or the producer's acquisition path:
// the presenter drops the frames a cap does not admit, and the existing non-blocking slot/held
// path keeps producing them. 0 = off (the historical behaviour), 30 and 60 are the only limits.
// Time is host wall-monotonic nanoseconds (not the guest vblank timeline, which can run at 2x).
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

typedef struct ps4_present_limit {
    int fps;           // 0, 30 or 60
    bool has_next;     // next_ns is live (a frame was admitted since the last change)
    uint64_t next_ns;  // earliest wall time the next frame may be admitted
} ps4_present_limit;

// Up to this much scheduler/refresh rounding before next_ns is accepted. Admission keeps the
// old grid (next_ns += period) while within the slack, and re-anchors at now_ns after a late
// frame, so early jitter does not raise the long-term rate and missed deadlines are not caught up.
#define PS4_PRESENT_LIMIT_SLACK_NS 1000000ull

static inline bool ps4_present_limit_valid(int fps) {
    return fps == 0 || fps == 30 || fps == 60;
}

// Parses "0", "30" or "60"; returns the value or -1 for anything else (including empty/45).
static inline int ps4_present_limit_parse(const char *s) {
    if (!s || !*s) return -1;
    char *end = NULL;
    const long v = strtol(s, &end, 10);
    if (end == s || !end || *end || v < 0 || v > 1000000) return -1;
    const int fps = (int)v;
    return ps4_present_limit_valid(fps) ? fps : -1;
}

// Nanoseconds between admitted frames; 0 when off/invalid.
static inline uint64_t ps4_present_limit_period_ns(int fps) {
    // Floor: a display-paced 60 Hz stream is 60 * 1/60 s, so a 60 cap must not reject a frame
    // that is a few tens of nanoseconds short because the interval was rounded up.
    return fps == 30 || fps == 60 ? 1000000000ull / (uint64_t)fps : 0;
}

static inline void ps4_present_limit_init(ps4_present_limit *p, int fps) {
    if (!p) return;
    p->fps = ps4_present_limit_valid(fps) ? fps : 0;
    p->has_next = false;
    p->next_ns = 0;
}

// 0 accepted (a changed value starts a fresh grid), -1 invalid and leaves the current value.
static inline int ps4_present_limit_set(ps4_present_limit *p, int fps) {
    if (!p || !ps4_present_limit_valid(fps)) return -1;
    if (p->fps == fps) return 0;
    p->fps = fps;
    p->has_next = false;
    p->next_ns = 0;
    return 0;
}

// O(1), never blocks. True: admit this frame now and advance the grid. False: drop it.
static inline bool ps4_present_limit_admit(ps4_present_limit *p, uint64_t now_ns) {
    if (!p || p->fps == 0) return true;
    if (p->has_next) {
        const uint64_t earliest = p->next_ns > PS4_PRESENT_LIMIT_SLACK_NS
                                      ? p->next_ns - PS4_PRESENT_LIMIT_SLACK_NS : 0;
        if (now_ns < earliest) return false;
    }
    // Within the slack of the old deadline keep the old cadence; after a real miss start again
    // from now. Neither path accumulates credits, so a stall can never cause a catch-up burst.
    const uint64_t base = p->has_next && p->next_ns > now_ns ? p->next_ns : now_ns;
    p->next_ns = base + ps4_present_limit_period_ns(p->fps);
    p->has_next = true;
    return true;
}
