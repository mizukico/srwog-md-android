// SPDX-License-Identifier: GPL-2.0-or-later
//
// iOS port of android/app/src/main/java/dev/wie/ps4recomp/TouchTarget.java.
//
// Hit-tests the rendered game frame (never the overlay) with a 384x216 sample
// of the game surface.  Every menu layout is recognized from fixed sample
// rectangles and luminance/colour thresholds.  The arithmetic is the Java
// original: int truncation for pixel rectangles, Math.round(float) =
// floor(x + 0.5f), 32-bit ARGB with the alpha byte ignored.
#ifndef OGMD_TOUCH_TARGET_H
#define OGMD_TOUCH_TARGET_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    OGMD_TOUCH_SAMPLE_W = 384,
    OGMD_TOUCH_SAMPLE_H = 216
};

// Tap result (TouchTarget.java constants).
enum {
    OGMD_HIT_PASS = 0,
    OGMD_HIT_BLOCK = 1,
    OGMD_HIT_CONFIRM = 2,
    OGMD_HIT_MOVE = 3,
    OGMD_HIT_BACK = 4,
    OGMD_HIT_DETAILS = 5
};

typedef enum OgmdTouchMenu {
    OGMD_MENU_NONE = 0,
    OGMD_MENU_ACTION,
    OGMD_MENU_FORECAST,
    OGMD_MENU_WEAPON,
    OGMD_MENU_STATUS_WEAPON,
    OGMD_MENU_UNIT,
    OGMD_MENU_COMMAND,
    OGMD_MENU_MAP,
    OGMD_MENU_SCENARIO,
    OGMD_MENU_DIFFICULTY,
    OGMD_MENU_TITLE,
    OGMD_MENU_INTERMISSION,
    OGMD_MENU_QUESTION
} OgmdTouchMenu;

// Caller allocates.  ~420 KB: two 384x216 images plus cursor bookkeeping.
typedef struct OgmdTouchTarget {
    uint32_t pixels[OGMD_TOUCH_SAMPLE_W * OGMD_TOUCH_SAMPLE_H]; // 0x00RRGGBB
    int dx;
    int dy;
    bool on_map;
    OgmdTouchMenu menu;
    bool retry_highlight;
    // W3244: the sample tap lies inside a genuine card panel (map_tap's two
    // card-rail rows, or the probe's dark-panel + rail test).  Such a tap is
    // map UI, not a cursor miss; the W3244 map-direct priority must leave it
    // on the classifier path (retry/drop) instead of passing it through.
    bool map_tap_on_ui;
    int map_best; // W3086 diagnostic: cursor-detection score of the last map tap (0 elsewhere)
    int map_best_radius; // W3108 diagnostic: best candidate's radius even when map_best < 16
                         // (center_x/center_y also keep the best candidate in that case)

    // --- private: map cursor tracking ---
    int center_x;
    int center_y;
    int radius;
    int goal_x;
    int goal_y;
    int patch[15 * 15];
    int8_t marks[OGMD_TOUCH_SAMPLE_W * OGMD_TOUCH_SAMPLE_H];
} OgmdTouchTarget;

void ogmd_touch_target_init(OgmdTouchTarget *target);

// Bitmap.getPixels() order: 0xAARRGGBB with alpha ignored.
void ogmd_touch_target_set_argb(OgmdTouchTarget *target, const uint32_t *argb);
// RGBA8 bytes, row-major, top-left first (e.g. a Metal readback / CGImage).
void ogmd_touch_target_set_rgba(OgmdTouchTarget *target, const uint8_t *rgba);

// Classify a tap at sample pixel (x, y).  expand_cursor is true only for the
// initial touch; a re-check of a queued map move must pass false.
int ogmd_touch_target_tap(OgmdTouchTarget *target, int x, int y, bool expand_cursor);

// W3153/W3164/W3169: radar-less map probe for the attack-target overlay screen.  The
// caller invokes it only when the ordinary tap() returned PASS while the draw
// classifier reports scene 1 (>= OGMD_SCENE_MAP).  W3164 keeps the normal
// map_tap() thresholds untouched and uses a separate probe detector:
//  - pink-tinted white cursor pixels (b down to r-22, |g-r| < 18);
//  - bright saturated red enemy brackets only (r>180, g<95, b<100, r-g>100),
//    never the salmon danger ground;
//  - candidate centres at y>=56 (the top HUD legend/bar is not a map cursor);
//  - candidates must beat every qualifying (>=16) candidate at another site
//    (>6 px in x or y) by at least OGMD_PROBE_MIN_MARGIN (5 score points); a
//    weak site (<16) is not a runner-up.  Bright-red enemy brackets have a
//    14-point floor (dim pulse frames on r010 measured 14..17 with a 13-point
//    friendly-unit artefact as runner-up);
//  - genuine cards need the existing two-row rail test AND a dark panel in
//    x[38..136],y[114..189] (red ground alone no longer clears marks or BLOCKs);
//  - if no normal candidate reaches 16, an ally 3-corner base (score 12..15)
//    directly below an isolated bright warm-white diamond is accepted as the
//    own-unit start cursor (score unchanged; `start` is reported separately).
// A hit sets menu=MAP, on_map=true, centre/radius and returns MOVE/CONFIRM, or
// BLOCK for a tap inside a genuine card.  A miss restores the plain PASS state
// (menu NONE, on_map false, dx/dy/center/radius/map_best cleared) and returns
// PASS.  radar() thresholds and the normal W3108 tap gates are untouched.
// The legacy wrapper reports `.best` through `probe_best` (it may be <16 for an
// accepted own-unit start; use _ex to distinguish acceptance).
int ogmd_touch_target_map_probe(OgmdTouchTarget *target, int x, int y, bool expand_cursor,
                                int *probe_best);

// W3169: the radar-less probe is ON by default.  Only the exact value "0"
// disables it ("1" enables it; absent/other values use the default ON).
bool ogmd_touch_target_no_radar_probe_enabled(const char *env_value);

// W3169: pure probe acceptance rule for an ordinary candidate (no start/goal):
// bright-red enemy brackets may enter at 14 points; every colour needs 16.
// The runner-up only vetoes when it itself reaches 16 (then margin >= 5).
bool ogmd_touch_target_probe_accept_score(int color, int best, int second);

// W3169/W3171: radar-ring footgun guard for the NORMAL map path.  The radar's
// bright rim/ticks plus the map behind it can form white/ally corner
// candidates just below the ring (r010 log: centres (317,72,12),(328,73,13),
// (332,79,14),(334,62,13),(335,62,13)).  A candidate is rejected when its
// top-arrow anchor (x, center_y - round(.55r) -- the same k as the white
// top-arrow scan in map_tap) lies in the radar footprint x[302..362],
// y[8..72].  Real cursors left/below stay accepted.  W3171 corrects W3169's
// accidental double offset (center_y - 2*round(.55r)) that wrongly swallowed
// real cursors whose true top anchor was inside the footprint.
bool ogmd_touch_target_radar_shadow(int x, int center_y, int r);

// W3194: credible-centre guard for the NORMAL map path (map_tap only; the
// attack-target probe keeps its own rules).  Production reaches map_tap only
// when radar() is true; a direct diagnostic replay may pass radar_visible=false
// to preserve the W3162 attack-frame map_tap baseline.  With radar visible:
//   * top HUD band: centre_y < OGMD_TOUCH_HUD_TOP_MIN_Y (56), the same floor
//     the W3164 probe uses for the top legend/bar.  All reached=1 real cursor
//     candidates in the exported logs have centre_y >= 76; the r011 false
//     candidates (279,54,14) and (68,21,16) are above the band.
//   * radar HUD halo: a candidate CENTRE inside the minimal circle enclosing
//     the existing radar guard rectangle (x302..362,y8..72 -> centre
//     (332,40); its far corner is sqrt(30^2+32^2)=43.9, radius 44) is
//     rejected.  This catches the r011 candidate (336,81,13) just below the
//     old top-anchor footprint (its top anchor is 74 > 72) without touching
//     the approved right-top real cursors (310,89/92/95), which are >53 px
//     from the centre.
enum {
    OGMD_TOUCH_HUD_TOP_MIN_Y = 56,
    OGMD_TOUCH_RADAR_GUARD_CX = 332,
    OGMD_TOUCH_RADAR_GUARD_CY = 40,
    OGMD_TOUCH_RADAR_GUARD_R = 44,
};
bool ogmd_touch_target_map_candidate_plausible(int x, int center_y, bool radar_visible);

// W3164/W3169: one probe attempt's diagnostic result.  goal_match is set on a
// confirm-recheck when candidate centre is inside the expected goal box
// (|dx|<=8, |dy|<=5, score >= 13) even though the global gate refused it.
typedef struct OgmdMapProbeResult {
    int action;        // OGMD_HIT_* returned to the caller
    int best;          // best in-play candidate score (0 if none / invalid tap)
    int second;        // best score at a different site (>6 px in x or y)
    int center_x;      // best candidate's centre (also on a rejected miss)
    int center_y;
    int radius;
    int color;         // 0 none, 1 white, 2 ally, 3 enemy
    bool accepted;     // true iff the probe accepted a cursor/start candidate
    bool start_cursor; // accepted through the diamond + ally base start rule
    bool goal_match;   // accepted through the recheck near-goal rule
    int goal_best;     // best score inside the goal box (0 if none)
    bool ally_card;    // genuine-card flags used by the probe pass
    bool enemy_card;
} OgmdMapProbeResult;

OgmdMapProbeResult ogmd_touch_target_map_probe_ex(OgmdTouchTarget *target, int x, int y,
                                                  bool expand_cursor);
// W3169: confirm-recheck variant.  In addition to the normal gate it accepts a
// candidate within +/-8 px (x) and +/-5 px (y) of the goal stored by
// ogmd_touch_target_remember_cell when its score is >= 13.
OgmdMapProbeResult ogmd_touch_target_map_probe_recheck(OgmdTouchTarget *target, int x, int y,
                                                       bool expand_cursor);

// W3102: single-tap outcome policy for the overlay's sample callback, pure so
// the host tests pin it without UIKit.  After a classifier sample a BLOCK is
// terminal (DROP: forget the tap, send no Circle and never call the guest
// direct-touch resolver); only CONFIRM finishes with a confirm, every other
// result is deferred (MOVE turns into d-pad steps, PASS goes down its own
// path).  After the queued map-move recheck, CONFIRM_CIRCLE is returned only
// when the arrival test reached the destination tile; otherwise DROP.
typedef enum OgmdTapPlan {
    OGMD_TAP_PLAN_DROP = 0,
    OGMD_TAP_PLAN_DEFER,
    OGMD_TAP_PLAN_FINISH,
    OGMD_TAP_PLAN_CONFIRM_CIRCLE
} OgmdTapPlan;

OgmdTapPlan ogmd_touch_target_plan_after_sample(int action);
OgmdTapPlan ogmd_touch_target_plan_after_move_recheck(bool on_map, bool reached);

// W3244: engine-state map direct-touch priority.  With the map-direct flag
// enabled in the gameplay-map scene the classifier must not act on a pure map
// tap: map MOVE/CONFIRM, a radar-less/probe-miss PASS, and a map BLOCK caused
// only by a missing cursor are all deferred to the engine-state resolver
// (OGMD_MAP_TAP_ROUTE_DIRECT).  Non-map menus, dialogue confirm/back,
// back/details actions, and taps inside a genuine card panel (map_tap_on_ui)
// keep the classifier result (OGMD_MAP_TAP_ROUTE_CLASSIFIER) so they cannot
// leak through into map direct touch.
//
// W3245: the probe can see a genuine card (dark panel + rails) at the tap
// position even when no cursor is accepted.  It leaves map_tap_on_ui set,
// action PASS, menu NONE and on_map false; with the flag ON + map scene this
// state returns OGMD_MAP_TAP_ROUTE_DROP.  The overlay must drop that tap
// outright: no direct queue, no Circle and no finishAction(PASS) fallthrough.
// Flag OFF or scene != map always returns CLASSIFIER (old PASS path intact).
typedef enum OgmdMapTapRoute {
    OGMD_MAP_TAP_ROUTE_CLASSIFIER = 0,
    OGMD_MAP_TAP_ROUTE_DIRECT = 1,
    OGMD_MAP_TAP_ROUTE_DROP = 2
} OgmdMapTapRoute;

OgmdMapTapRoute ogmd_touch_target_map_route(const OgmdTouchTarget *target, int action,
                                            bool scene_is_map, bool map_direct_enabled);

bool ogmd_touch_target_dialogue_frame(const OgmdTouchTarget *target);
bool ogmd_touch_target_radar(const OgmdTouchTarget *target);
// W3153 diagnostic: the four cyan_rect counts used by radar(), in the same
// order as the radar thresholds >23, >22, >12, >8.
void ogmd_touch_target_radar_counts(const OgmdTouchTarget *target, int counts[4]);
bool ogmd_touch_target_under_handle(const OgmdTouchTarget *target);

// Remember the destination cell's green-channel surroundings before sending
// d-pad steps, then verify the cursor actually reached it (map may scroll).
void ogmd_touch_target_remember_cell(OgmdTouchTarget *target);
bool ogmd_touch_target_reached_cell(const OgmdTouchTarget *target);

#ifdef __cplusplus
}
#endif

#endif // OGMD_TOUCH_TARGET_H
