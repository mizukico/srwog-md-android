// SPDX-License-Identifier: GPL-2.0-or-later
//
// W3172 POC: controlled alternate-frame render skip.  The guest side still runs its normal
// 60 Hz flip/logic cycle; only graphic draw calls of selected frames are dropped from the
// renderer.  All compute dispatches, CP DMA/writes, labels/fences, copies and the guest's
// flip completion are still processed.  The presenter shows the previous frame again by not
// presenting the skipped frame (the last presented drawable stays on screen).
//
// This header is pure C so the policy can be host-tested.  Defaults are off; the env switch
// is parsed by the GNM driver, not here.
#ifndef PS4_GNM_RENDER_SKIP_H
#define PS4_GNM_RENDER_SKIP_H

#include <stdbool.h>
#include <stdint.h>

typedef struct ps4_gnm_render_skip_poc {
    bool enabled;       // PS4_GNM_RENDER_SKIP enabled (default false)
    bool allow_compute; // PS4_GNM_RENDER_SKIP_ALLOW_COMPUTE=1: draw-only skip with compute present
    bool have_rendered; // at least one full frame has been rendered since enable
    bool skip_next;     // an eligible frame would be skipped (alternation)
} ps4_gnm_render_skip_poc;

static inline bool ps4_gnm_render_skip_env_enabled(const char* value) {
    if (!value || !*value) return false;
    return value[0] != '0' || value[1] != '\0';
}

static inline void ps4_gnm_render_skip_init(ps4_gnm_render_skip_poc* p, bool enabled, bool allow_compute) {
    if (!p) return;
    p->enabled = enabled;
    p->allow_compute = allow_compute;
    p->have_rendered = false;
    p->skip_next = false;
}

// Decide whether the next submission may drop its graphic draws.  has_draw/has_compute/has_dma
// are the conservative profile of the submitted DCB(s), computed before any GPU work is encoded.
static inline bool ps4_gnm_render_skip_wants_skip(const ps4_gnm_render_skip_poc* p, bool diagnostics_active,
                                                   bool has_compute, bool has_dma, bool has_draw) {
    if (!p || !p->enabled) return false;
    if (!p->have_rendered || !p->skip_next) return false;
    if (diagnostics_active || has_dma || !has_draw) return false;
    if (has_compute && !p->allow_compute) return false;
    return true;
}

static inline void ps4_gnm_render_skip_note_rendered(ps4_gnm_render_skip_poc* p) {
    if (!p) return;
    p->have_rendered = true;
    p->skip_next = true;
}

static inline void ps4_gnm_render_skip_note_skipped(ps4_gnm_render_skip_poc* p) {
    if (!p) return;
    p->skip_next = false;
}

#endif // PS4_GNM_RENDER_SKIP_H
