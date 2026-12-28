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

#include "ogmd_map_grid.h"
#include "ogmd_viewport.h"

#ifdef __cplusplus
extern "C" {
#endif

struct GuestContext;

// Verified CUSA04712 (The Moon Dwellers) AOT guest addresses.
enum {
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

// ---------------------------------------------------------------------------
// W3227/W3284: engine-state "normalized" map direct touch (default ON)
// ---------------------------------------------------------------------------
//
// PS4 01.01 has no Android pointer(0) table.  The reusable pieces found by the
// static analysis are the map geometry object H and the cursor facade R:
//
//   H+0xE8 / +0xEC           width / height (PS3 .mtd tables: 24x24 .. 41x50)
//   H+0x310..+0x31C          visible-cell rectangle (inclusive x/y min/max)
//   H+0x320 / +0x324         cell-origin x/z (float)
//   R+0x60 -> _fn_0x314a60   world -> clamped grid  (_fn_0x35c430)
//   R+0x68 -> _fn_0x314ab0   grid  -> world         (_fn_0x35c500)
//   _fn_0x19de20             SetCursor(MapLogicRoot, MapPoint*, flag)
//   P=*(0x00fa4130), Rm=*(P+0x8030), C=*(Rm+0x20)
//   C+0x1d0                  real map view-projection (row-major, row-vector)
//   C+0x2b0                  same-frame PCamera snapshot of C+0x1d0
//
// W3284: the feature is ON when PS4_GNM_TOUCH_MAP_DIRECT is unset.  Only the
// exact value "0" restores the old pixel/D-pad behaviour; "1" and every other
// value stay ON, so existing diagnostic files written for r018 keep working.
// Everything below is read-only except the feature-gated SetCursor call made
// by ogmd_direct_touch_consume after it releases the VM mutex.

// Pure predicate so the gate itself is covered by host tests.  NULL (unset)
// and every value other than the exact ASCII string "0" are enabled.
bool ogmd_map_direct_enabled(const char *env_value);

// Read-only PS4 map-state snapshot.  The caller MUST hold context->vm_mutex.
// `error` is the legacy coarse stage ("p", "b", "w", "r_mismatch", ...).
// W3251 adds `reason`, a fine-grained code that separates the cases which
// used to collapse into error="b": "p_read_fail", "p_zero", "b_read_fail"
// (with the guest_range text in range_detail and failed_addr=p+0x8038) and
// "b_zero".  "ok" on success.  On failure the fields read before the failure
// stay populated; failed_addr is non-zero only when a guest_range read failed.
typedef struct OgmdMapDirectState {
    bool valid;
    const char *error;
    const char *reason;       // W3251 fine-grained reason (static literal)
    uint64_t p, b, w, q, mlr, r;
    uint32_t r_vtable;
    bool writeonly_direct_read; // W3256: a read crossed a write-only direct_mem extent
    uint64_t cell_table;   // W3260: *(u64*)(H+0x300), array of 0x1c0-byte cells
    uint64_t rm;           // W3272: *(u64*)(P+0x8030), map render object
    uint64_t camera;       // W3272: C = *(u64*)(Rm+0x20), camera state object
    uint64_t visual;       // *(u64*)(B+0x8b50)
    uint64_t geometry_obj; // H = *(u64*)(visual+0x1e0)
    uint64_t p_b_addr;     // p+0x8038 when p != 0 (where B is read)
    uint64_t failed_addr;  // address of the guest_range read that failed
    char range_detail[192]; // copy of the guest_range diagnostic for failed_addr
    OgmdMapGeometry geometry;
    float view_proj_source[16]; // W3272: C+0x1d0 source VP
    // W3272/W3271: authoritative C+0x2b0 PCamera snapshot after it has been
    // verified equal to the source in two consecutive reads.
    float view_proj[16];
    float projection[16];  // W3272: C+0x190
    float world_matrix[16]; // W3272: C+0x100
    float near_plane;      // W3272: C+0x218
    float far_plane;       // W3272: C+0x21c
    float aspect;          // optional W3271 probe: C+0x220
    float fov;             // optional W3271 probe: C+0x224
    bool aspect_fov_valid;
    float vp_max_diff;     // W3272: max |C+0x1d0 - C+0x2b0| at read time
    bool vp_snapshot_match; // W3272: both 16-float matrices matched
    float plane_y;         // B+0x385c4 (current cursor world elevation)
    float cursor_x;        // B+0x385c0 (diagnostic only)
    float cursor_z;        // B+0x385c8 (diagnostic only)
} OgmdMapDirectState;

bool ogmd_map_direct_read_state(struct GuestContext *context, OgmdMapDirectState *out);

// W3251: last observed health of the PS4 map-state chain, updated from the
// root pad shim by observe_scene()/resolve_tap().  The overlay uses this to
// decide whether MAP_DIRECT=1 may suppress the colour classifier or must fall
// back to the already-computed colour MOVE/CONFIRM (no direct queue in that
// case).  Thread-safe atomics; "unobserved" before the first root observation.
bool ogmd_direct_touch_map_engine_ready(void);
const char *ogmd_direct_touch_map_engine_reason(void);

// Pure plan step: ray cast the content-normalised tap (gx, gy) onto plane_y,
// convert world x/z through _fn_0x35c430's formula, and require the resulting
// cell to be inside H's grid and visible rectangle.  No clamping to the edge.
bool ogmd_map_direct_plan(const OgmdMapDirectState *state, float gx, float gy, OgmdMapCell *cell);

// W3260: ground-height-aware target search.  The old plan() intersects one
// world plane; plane_y is the current cursor's elevation, not the target
// cell's ground.  This variant reads each visible cell's four corner heights
// at +0x14/+0x24/+0x34/+0x44 through H+0x300 and keeps the nearest surface whose cell
// contains the tap.  It is read-only and uses the same validated VP/geometry.
// `ground_y` receives the selected cell's average corner height (0.25f sum),
// exactly the value _fn_0x4be980 returns to the engine's grid->world path.
bool ogmd_map_direct_plan_ground(struct GuestContext *context, const OgmdMapDirectState *state,
                                 float gx, float gy, OgmdMapCell *cell, float *ground_y,
                                 int *hit_count);

// ---------------------------------------------------------------------------
// W3284: one automatic Circle confirm after a map-direct move has landed
// ---------------------------------------------------------------------------
//
// A tap only stages a SetCursor move.  The confirm is a separate later step:
// after the commit, consume() waits for a later root pad read, re-reads the
// map cursor without requiring the camera VP, and pulses Circle exactly once
// only after the planned cell centre has been observed unchanged for the
// stability window.  A new tap, cancellation, suppression, scene change, an
// open command menu, a moved cursor or a map change drops the pending confirm
// without a pulse.  The timing is deterministic (all in microseconds via the
// now_us argument of consume()) and is covered by host tests.
enum {
    OGMD_MAP_CONFIRM_PULSE_MS    = 110, // same pulse as a plain map confirm
    OGMD_MAP_CONFIRM_SETTLE_MS   = 100, // SetCursor -> Circle minimum gap
    OGMD_MAP_CONFIRM_STABLE_MS   = 50,  // planned cell must stay landed this long
    OGMD_MAP_CONFIRM_DEADLINE_MS = 650, // never confirm later than this after SetCursor
};

// W3284: read-only post-SetCursor landing check.  Unlike
// ogmd_map_direct_read_state() it deliberately does NOT read or validate the
// camera/VP.  During a cursor move the camera updates and C+0x1d0/C+0x2b0 are
// momentarily inconsistent (r018 logs contain vp_snapshot_mismatch while the
// cursor is already at the planned cell); that must not cancel the arrival
// wait.  The P->B->...->H identity, geometry and cursor world are still read
// through guest_read_map_state() and must match `expected` and the planned
// cell centre.  `reason` (optional) receives a static literal.
typedef enum OgmdMapLanding {
    OGMD_MAP_LANDING_UNREADABLE = 0, // chain/geometry/cursor not readable this poll
    OGMD_MAP_LANDING_ELSEWHERE  = 1, // readable, cursor is not at the planned cell centre
    OGMD_MAP_LANDING_ARRIVED    = 2, // cursor world x/z is the planned cell centre
    OGMD_MAP_LANDING_CHANGED    = 3, // another map/geometry (P/B/MLR/H/geometry differ)
} OgmdMapLanding;

OgmdMapLanding ogmd_map_direct_landing(struct GuestContext *context,
                                       const OgmdMapDirectState *expected,
                                       const OgmdMapCell *planned, OgmdMapCell *landed_cell,
                                       float *world_x, float *world_y, float *world_z,
                                       const char **reason);

#ifdef OGMD_TOUCH_HOST_TEST
// Host builds cannot execute the lifted guest SetCursor.  Tests replace the
// commit with a deterministic callback that performs the same cursor write
// the guest path does (or returns false to model a failed call).  Production
// builds have no hook: map_direct_commit_guest() calls the real guest code.
typedef bool (*OgmdMapDirectTestCommitFn)(void *user, uint64_t mlr,
                                         const OgmdMapCell *cell);
void ogmd_map_direct_test_set_commit(OgmdMapDirectTestCommitFn fn, void *user);
#endif

#ifdef __cplusplus
}
#endif

#endif // OGMD_DIRECT_TOUCH_H
