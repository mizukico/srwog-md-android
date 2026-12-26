// SPDX-License-Identifier: GPL-2.0-or-later
//
// iOS port of android/native/aot_direct_touch.cpp (CUSA04712, app 01.01).
//
// A queued single-finger tap is resolved at the root guest input import, with
// the guest VM mutex held, into one of:
//   * Intermission root menu row jump (7 rows)          [guest vtable + row]
//   * Tactical command menu row jump (empty tile, 7)      [guest heap object]
//   * Unit command menu d-pad step queue (up to 5 rows)   [guest heap object]
//   * Tactical map 3D ground-plane ray cast -> cursor     [view-proj + cursor]
//   * plain CIRCLE pulse (already selected row, same tile, non-resolvable tap)
//
// All guest addresses and numeric thresholds are identical to the Android
// release at commit 25343f3.  Only the host/Android glue changed: lifecycle,
// scene and presented-viewport queries come from OgmdTouchHost callbacks so
// the module links on iOS and in host tests without SDL, JNI or Vulkan.
#ifndef OGMD_DIRECT_TOUCH_H
#define OGMD_DIRECT_TOUCH_H

#include <stdbool.h>
#include <stdint.h>

#include "ogmd_viewport.h"

#ifdef __cplusplus
extern "C" {
#endif

struct GuestContext;

// Verified CUSA04712 (The Moon Dwellers) AOT guest addresses.
enum {
    OGMD_ADDR_VIEW_PROJ        = 0x01047090, // float[16], column-major (static ELF .bss)
    OGMD_ADDR_MAP_CURSOR_X     = 0x1037b320, // float, tile N + 0.5f
    OGMD_ADDR_MAP_CURSOR_Y     = 0x1037b324, // float, ground elevation
    OGMD_ADDR_MAP_CURSOR_Z     = 0x1037b328, // float, tile M + 0.5f
    OGMD_ADDR_INTERM_VTABLE    = 0x19a3d690, // == 0x00e675f8 while Intermission loaded
    OGMD_ADDR_INTERM_SUBSTATE  = 0x19a3d6a8, // == 0 at root menu
    OGMD_ADDR_INTERM_ROW       = 0x19a3d6ac, // int32_t [0..6]
    OGMD_ADDR_TACT_MENU_ROOT   = 0x19a87838, // heap ptr -> tactical menu object
};

// The two signatures loaded from guest memory (PS4 ELF image base dependent).
#define OGMD_INTERM_VTABLE_SIG 0x00e675f8ULL
#define OGMD_UNIT_MENU_VTABLE_SIG 0x00e69798ULL

typedef struct OgmdTouchHost {
    void *user; // passed back to every callback

    // 0 = hidden/logos/movies/title/mode select, 1 = gameplay map, 2 = 3D battle.
    // Direct touch only runs in state 1 (same as nativeGetSceneState()).
    int (*scene_state)(void *user);
    // Non-zero while the app is not the active foreground owner.
    int (*is_background)(void *user);
    // Non-zero while the Metal drawable/surface is valid (set false on loss).
    int (*surface_fresh)(void *user);
    // Presented viewport snapshot.  May be NULL; then the module's own
    // ogmd_viewport store is read instead.
    bool (*read_presented)(void *user, OgmdPresentedViewport *vp, uint64_t *revision);
    // Optional clock; NULL = ogmd_now_us().  Only used to timestamp taps.
    uint64_t (*now_us)(void *user);
    // Optional diagnostics sink (enabled iff non-NULL), replaces __android_log_print.
    void (*diag)(void *user, const char *line);
} OgmdTouchHost;

// Reset queues/suppression and install the host callbacks.  May be called once
// before the overlay is created; a NULL host disables direct touch.
void ogmd_direct_touch_configure(const OgmdTouchHost *host);

// Suppress while an overlay (wheel, edge handle, badges, virtual pad, picker)
// or a physical gamepad owns input.  Suppressing drops queued taps.
void ogmd_direct_touch_set_suppressed(bool suppressed);

// Single-finger short tap in normalised window coordinates (0,0 = top-left) of
// the presentation surface whose drawable size is win_w x win_h.  Converts to
// normalised game-image coordinates through the published viewport and queues
// at most 8 pending taps (a saturated queue returns true but drops the tap,
// never turning it into a confirm).  Returns false when the tap is outside the
// direct-touch safe zone, the scene is not gameplay, the surface is stale, or
// unprojection fails.
bool ogmd_direct_touch_on_tap(float norm_x, float norm_y, int win_w, int win_h);

// Drop every queued tap (gesture cancelled, focus lost, wheel opened).
void ogmd_direct_touch_cancel_pending(void);

// Apply the oldest queued tap at the root guest pad read.  Must be called from
// the root guest thread with the guest VM mutex NOT held: this function takes
// context->vm_mutex itself.  `now_us` is passed explicitly so host tests are
// deterministic; the pad shim calls ogmd_direct_touch_consume(ctx, ogmd_now_us()).
void ogmd_direct_touch_consume(struct GuestContext *context, uint64_t now_us);

// Number of taps waiting (diagnostics/tests).
int ogmd_direct_touch_pending_count(void);

// Provisional iOS scene hint (0 = unknown / not an interactive touch scene,
// 1 = an interactive map/menu state recognized from the same guest fields
// the resolver uses).  It is intentionally conservative: the iOS host has no
// draw-metric scene classifier yet.  A worker/root pad read refreshes it via
// ogmd_direct_touch_observe_scene(); the UI polls this accessor.
int ogmd_direct_touch_scene_hint(void);
void ogmd_direct_touch_observe_scene(struct GuestContext *context);

#ifdef __cplusplus
}
#endif

#endif // OGMD_DIRECT_TOUCH_H
