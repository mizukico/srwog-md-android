// SPDX-License-Identifier: GPL-2.0-or-later
//
// iOS port of TouchTarget.java.  See ogmd_touch_target.h.
#include "ogmd_touch_target.h"

#include <math.h>
#include <string.h>

#define W OGMD_TOUCH_SAMPLE_W
#define H OGMD_TOUCH_SAMPLE_H

enum { SIDE_PAD = 6, END_PAD = 2 };
#define CONFIRM_SCALE 1.15f
#define STEP_X 16.5f
#define STEP_Y 9.2f
#define DEPTH 500.0f

// Java Math.round(float): floor(x + 0.5f).
static int jround(float v) { return (int)floorf(v + 0.5f); }

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }
static int iabs(int v) { return v < 0 ? -v : v; }
static int isign(int v) { return (v > 0) - (v < 0); }

void ogmd_touch_target_init(OgmdTouchTarget *t) {
    memset(t, 0, sizeof(*t));
    t->menu = OGMD_MENU_NONE;
}

void ogmd_touch_target_set_argb(OgmdTouchTarget *t, const uint32_t *argb) {
    for (int i = 0; i < W * H; ++i) t->pixels[i] = argb ? (argb[i] & 0x00ffffffu) : 0u;
}

void ogmd_touch_target_set_rgba(OgmdTouchTarget *t, const uint8_t *rgba) {
    if (!rgba) {
        memset(t->pixels, 0, sizeof(t->pixels));
        return;
    }
    for (int i = 0; i < W * H; ++i) {
        const uint8_t r = rgba[i * 4 + 0], g = rgba[i * 4 + 1], b = rgba[i * 4 + 2];
        t->pixels[i] = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
    }
}

static int red(uint32_t p) { return (int)((p >> 16) & 255u); }
static int green_of(uint32_t p) { return (int)((p >> 8) & 255u); }
static int blue_of(uint32_t p) { return (int)(p & 255u); }

// Mean blue channel of a sample rectangle (Java int division truncates).
static int blue(const OgmdTouchTarget *t, int left, int top, int w, int h) {
    int sum = 0;
    for (int y = top; y < top + h; ++y)
        for (int i = y * W + left; i < y * W + left + w; ++i) sum += (int)(t->pixels[i] & 255u);
    return sum / (w * h);
}

static int cyan_rect(const OgmdTouchTarget *t, int left, int top, int w, int h) {
    int count = 0;
    for (int y = top; y < top + h; ++y) {
        for (int i = y * W + left; i < y * W + left + w; ++i) {
            const uint32_t c = t->pixels[i];
            const int r = red(c), g = green_of(c), b = blue_of(c);
            if (b > 120 && g > 88 && b > r + 26) count++;
        }
    }
    return count;
}

static int gold_rect(const OgmdTouchTarget *t, int left, int top, int w, int h) {
    int count = 0;
    for (int y = top; y < top + h; ++y) {
        for (int x = left; x < left + w; ++x) {
            const uint32_t p = t->pixels[y * W + x];
            const int r = red(p);
            if (r > 115 && green_of(p) > 72 && r - blue_of(p) > 65) count++;
        }
    }
    return count;
}

// --- pseudo-methods of TouchTarget ---------------------------------------

static int unclear(OgmdTouchTarget *t) {
    t->retry_highlight = true;
    return OGMD_HIT_BLOCK;
}

static bool title_logo(const OgmdTouchTarget *t) {
    int warm = 0;
    for (int y = 35; y < 86; ++y)
        for (int x = 92; x < 219; ++x) {
            const uint32_t p = t->pixels[y * W + x];
            if (red(p) > 207 && green_of(p) > 90 && blue_of(p) < 110) warm++;
        }
    return warm > 800;
}

static bool rule(const OgmdTouchTarget *t, int x, int y, int width) {
    for (int i = -1; i <= 1; ++i)
        if (cyan_rect(t, x, y + i, width, 1) >= (int)((float)width * .76f)) return true;
    return false;
}

static int select_target(OgmdTouchTarget *t, int current, int target, bool horizontal) {
    if (target == current) return OGMD_HIT_CONFIRM;
    if (horizontal) t->dx = target - current;
    else t->dy = target - current;
    return OGMD_HIT_MOVE;
}

static int row_at(int y, int top, int pitch, int count) {
    const int bottom = top + pitch * count;
    if (y < top - END_PAD || y >= bottom + END_PAD) return -1;
    return (imax(top, imin(y, bottom - 1)) - top) / pitch;
}

// Brightness of the selected row varies with the original game's pulse animation.
static int rows(OgmdTouchTarget *t, int x, int y, int left, int right, int first, int pitch,
                int count) {
    const int top = first - pitch / 2;
    const int row = row_at(y, top, pitch, count);
    if (x < left - SIDE_PAD || x > right + SIDE_PAD || row < 0) return OGMD_HIT_BLOCK;
    int best = -1, second = -1, active = -1;
    for (int i = 0; i < count; ++i) {
        const int value = blue(t, left + 10, first + pitch * i - 4, right - left - 20, 9);
        if (value > best) {
            second = best;
            best = value;
            active = i;
        } else if (value > second) {
            second = value;
        }
    }
    if (best < 85 || best - second < 10) return unclear(t);
    const int action = select_target(t, active, row, false);
    // The seven-item map command list wraps in both directions.
    if (t->menu == OGMD_MENU_COMMAND && iabs(t->dy) > 3) t->dy -= isign(t->dy) * count;
    return action;
}

static bool weapon_table(const OgmdTouchTarget *t) {
    return gold_rect(t, 43, 51, 40, 10) > 16 && gold_rect(t, 126, 51, 220, 10) > 70 &&
           gold_rect(t, 32, 138, 50, 49) > 55 && cyan_rect(t, 28, 129, 320, 6) > 145;
}

static bool weapon_name(const OgmdTouchTarget *t, int center) {
    int letters = 0;
    for (int y = center - 3; y <= center + 3; ++y) {
        for (int x = 48; x < 120; ++x) {
            const uint32_t p = t->pixels[y * W + x];
            const int r = red(p);
            // Disabled entries still have dim grey text and can be inspected.
            if (r > 48 && iabs(blue_of(p) - r) < 34 && ++letters >= 10) return true;
        }
    }
    return false;
}

static int border_value(const OgmdTouchTarget *t, int left, int y, int width) {
    int peak = 0;
    for (int offset = -1; offset <= 1; ++offset) {
        const int v = blue(t, left, y + offset, width, 1);
        if (v > peak) peak = v;
    }
    return peak;
}

static int weapon_rows(OgmdTouchTarget *t, int y) {
    const int first = 65, count = 6, left = 32, width = 320;
    const int row = row_at(y, first - 5, 11, count);
    if (row < 0 || !weapon_name(t, first + row * 11)) return OGMD_HIT_BLOCK;
    int active = -1, best = 0, second = 0;
    for (int i = 0; i < count; ++i) {
        const int center = first + i * 11;
        if (!weapon_name(t, center)) continue;
        // Both edges: the adjacent row cannot borrow the selected border.
        const int value = imin(border_value(t, left, center - 5, width),
                               border_value(t, left, center + 5, width));
        if (value > best) {
            second = best;
            best = value;
            active = i;
        } else if (value > second) {
            second = value;
        }
    }
    if (best < 81 || best - second < 13) return unclear(t);
    return select_target(t, active, row, false);
}

// SELECT-ACTION centres its options in the same panel for both layouts.  Even
// indices are the four-row counterattack; odd indices the three-row support menu.
static const int ACTION_CENTERS[7] = {67, 72, 78, 84, 89, 96, 100};

static int action_label(const OgmdTouchTarget *t, int center) {
    int count = 0;
    for (int y = center - 2; y <= center + 2; ++y) {
        for (int x = 62; x <= 120; ++x) {
            const uint32_t p = t->pixels[y * W + x];
            const int r = red(p), g = green_of(p), b = blue_of(p);
            // Exclude blue horizontal rules and the white inactive labels.
            if (g > 75 && g - r > 50 && b - r > 50 && g + 28 > b) count++;
        }
    }
    return count;
}

static int action_popup(OgmdTouchTarget *t, int x, int y) {
    if (x < 41 - SIDE_PAD || x > 135 + SIDE_PAD || y < 62 - END_PAD || y >= 106 + END_PAD)
        return OGMD_HIT_BLOCK;
    int active = -1, best = 0, second = 0;
    for (int pass = 0; pass < 2; ++pass) {
        best = second = 0;
        for (int i = 0; i < 7; ++i) {
            const int center = ACTION_CENTERS[i];
            const int score = pass == 0
                                  ? action_label(t, center)
                                  : imin(border_value(t, 44, center - 5, 88),
                                         border_value(t, 44, center + 5, 88));
            if (score > best) {
                second = best;
                best = score;
                active = i;
            } else if (score > second) {
                second = score;
            }
        }
        if (pass == 0 && best < 12) continue;
        if (pass == 0 ? second * 2 >= best : best < 81 || best - second < 13) return unclear(t);
        break;
    }
    const bool support = (active & 1) != 0;
    const int top = support ? 66 : 62, pitch = support ? 12 : 11;
    const int row = row_at(y, top, pitch, support ? 3 : 4);
    return row < 0 ? OGMD_HIT_BLOCK : select_target(t, active / 2, row, false);
}

// Button legends span both the icon and its text.  The status page has no
// active Circle legend; never forward a blank legend.
static int footer(OgmdTouchTarget *t, int x, int y, bool confirm, bool triangle) {
    (void)t;
    if (y < 193 || y > 204 || x < 26) return OGMD_HIT_BLOCK;
    if (x < 54) return confirm ? OGMD_HIT_CONFIRM : OGMD_HIT_BLOCK;
    if (x < 84) return OGMD_HIT_BACK;
    if (x < 113 && triangle) return OGMD_HIT_DETAILS;
    return OGMD_HIT_BLOCK;
}

// Four commands below the battle forecast wrap; the outer path between Action
// and Animation keeps a disabled Support from eating a step.
static int forecast(OgmdTouchTarget *t, int x, int y) {
    if (x < 95 - SIDE_PAD || x >= 351 + SIDE_PAD || y < 175 - END_PAD || y >= 193)
        return OGMD_HIT_BLOCK;
    int active = -1, best = 0, next = 0;
    for (int i = 0; i < 4; ++i) {
        const int glow = cyan_rect(t, 96 + i * 64, 176, 60, 15);
        if (glow > best) {
            next = best;
            best = glow;
            active = i;
        } else if (glow > next) {
            next = glow;
        }
    }
    if (best < 245 || best - next < 42) return unclear(t);
    const int row = (imax(95, imin(x, 350)) - 95) / 64;
    const int action = select_target(t, active, row, true);
    if (iabs(t->dx) == 3) t->dx = -isign(t->dx);
    if (iabs(t->dx) == 2 && (active == 0 || row == 0)) t->dx = -t->dx;
    return action;
}

static bool unit_row(const OgmdTouchTarget *t, int y) {
    return cyan_rect(t, 296, y - 4, 10, 9) > 9 && cyan_rect(t, 345, y - 4, 10, 9) > 9;
}

bool ogmd_touch_target_dialogue_frame(const OgmdTouchTarget *t) {
    return cyan_rect(t, 100, 151, 172, 13) > 95 && blue(t, 110, 173, 146, 17) < 110 &&
           cyan_rect(t, 256, 197, 100, 16) > 235 && cyan_rect(t, 346, 161, 36, 40) > 260;
}

void ogmd_touch_target_radar_counts(const OgmdTouchTarget *t, int counts[4]) {
    int c[4] = {0, 0, 0, 0};
    if (t) {
        c[0] = cyan_rect(t, 324, 13, 9, 9);
        c[1] = cyan_rect(t, 307, 32, 9, 9);
        c[2] = cyan_rect(t, 346, 33, 9, 9);
        c[3] = cyan_rect(t, 325, 54, 9, 9);
    }
    if (counts) memcpy(counts, c, sizeof(c));
}

bool ogmd_touch_target_radar(const OgmdTouchTarget *t) {
    int c[4];
    ogmd_touch_target_radar_counts(t, c);
    return c[0] > 23 && c[1] > 22 && c[2] > 12 && c[3] > 8;
}

bool ogmd_touch_target_under_handle(const OgmdTouchTarget *t) {
    return t->menu == OGMD_MENU_COMMAND || t->menu == OGMD_MENU_UNIT ||
           t->menu == OGMD_MENU_WEAPON || t->menu == OGMD_MENU_STATUS_WEAPON;
}

// --- map cursor detection / projection ------------------------------------

static bool card_rail(const OgmdTouchTarget *t, int y, bool ally) {
    int count = 0;
    for (int x = 50; x < 128; ++x) {
        const uint32_t p = t->pixels[y * W + x];
        const int delta = blue_of(p) - red(p);
        if (ally ? delta > 95 : delta < -40) count++;
    }
    return count >= 68;
}

static bool inside_card(int x, int y) { return x >= 38 && x <= 136 && y >= 114 && y <= 189; }

static int mark_at(const OgmdTouchTarget *t, int index) {
    if (index < 0 || index >= W * H) return 0; // Java would throw; never observed in range.
    return t->marks[index];
}

static int corner(const OgmdTouchTarget *t, int index, int color, int inward_x, int inward_y) {
    int score = 0;
    for (int n = -3; n <= 3; ++n) {
        const int line = index + (iabs(n) * 3 / 2) * inward_x + (iabs(n) / 2) * inward_y * W +
                         n * (inward_y == 0 ? W : 1);
        const int step = inward_x + inward_y * W;
        if (mark_at(t, line) == color || mark_at(t, line + step) == color ||
            mark_at(t, line - step) == color)
            score++;
        if (mark_at(t, line - step * 3) == color) score--;
    }
    return score;
}

static int project(OgmdTouchTarget *t, int tx, int ty, float scale) {
    if (t->radius == 0 || tx < 0 || tx >= W || ty < 0 || ty >= H) return OGMD_HIT_BLOCK;
    // Undo perspective before resolving the two diagonal grid axes.
    const float start = 1.0f + ((float)t->center_y - H / 2.0f) / DEPTH;
    const float end = 1.0f + ((float)ty - H / 2.0f) / DEPTH;
    const float horizontal =
        (((float)tx - W / 2.0f) / end - ((float)t->center_x - W / 2.0f) / start) / STEP_X;
    const float vertical =
        (((float)ty - H / 2.0f) / end - ((float)t->center_y - H / 2.0f) / start) / STEP_Y;
    const float u = (horizontal + vertical) * .5f;
    const float v = (vertical - horizontal) * .5f;
    // Expand only the selected diamond.  Scaling the grid would move distant targets.
    if (jround(u / scale) == 0 && jround(v / scale) == 0) {
        t->dx = t->dy = 0;
        return OGMD_HIT_CONFIRM;
    }
    t->dx = jround(u);
    t->dy = jround(v);
    return OGMD_HIT_MOVE;
}

// W3169: the radar ring occupies x~309..353, y~16..59 of the 384x216 sample.
// Its bright rim/ticks plus the map behind it form white/ally 3-corner
// candidates just below the ring in the r010 normal-map log: centres
// (317,72,12), (328,73,13), (332,79,14), (334,62,13), (335,62,13).  Reject a
// candidate when its top-arrow anchor lands on the radar footprint; real
// cursors left/below (e.g. (282,125,15), (287,119,16), (310,95,19)) stay.
bool ogmd_touch_target_radar_shadow(int x, int center_y, int r) {
    if (x < 302 || x > 362 || r <= 0) return false;
    // Same top-arrow anchor as the white-cursor extra in map_tap():
    // middle row (center_y) minus round(0.55r), not twice that offset.
    const int top = center_y - jround(r * .55f);
    return top >= 8 && top <= 72;
}

// W3194: centre-credibility guard for normal map candidates.  The top HUD
// band (centre_y < 56) is the same floor the W3164 attack probe uses; the
// circular radar guard is the minimal circle enclosing the existing
// radar-shadow rectangle (x302..362, y8..72 -> centre 332,40; far corner
// sqrt(30^2+32^2)=43.9 -> radius 44) and is applied only while the radar cyan
// markers are visible.  It rejects the r011 radar-bottom candidate centre
// (336,81,13) (41.2 px from the guard centre) while approved right-top real
// cursors (310,89/92/95) are 53.7/56.4/59.1 px away, and leaves every
// reached=1 candidate observed in the exported logs (centre y >= 76).
bool ogmd_touch_target_map_candidate_plausible(int x, int center_y, bool radar_visible) {
    // Production reaches map_tap() only with radar visible.  The false branch
    // keeps the W3162 attack-frame map_tap() replay (which calls the private
    // helper directly) byte-identical when the radar is hidden.
    if (!radar_visible) return true;
    if (center_y < OGMD_TOUCH_HUD_TOP_MIN_Y) return false;
    const int dx = x - OGMD_TOUCH_RADAR_GUARD_CX;
    const int dy = center_y - OGMD_TOUCH_RADAR_GUARD_CY;
    if (dx * dx + dy * dy <= OGMD_TOUCH_RADAR_GUARD_R * OGMD_TOUCH_RADAR_GUARD_R) return false;
    return true;
}

static int map_tap(OgmdTouchTarget *t, int tx, int ty, bool expand_cursor) {
    const bool ally_card = card_rail(t, 122, true) && card_rail(t, 181, true);
    const bool enemy_card = card_rail(t, 122, false) && card_rail(t, 181, false);
    const bool card = ally_card || enemy_card;
    // ogmd_touch_target_tap() calls map_tap() only when radar() is true; keep
    // the radar-visible state explicit for the W3194 circular HUD guard.
    const bool radar_visible = ogmd_touch_target_radar(t);
    // W3244: keep the tap-position UI test even for the best<16 BLOCK below.
    // map_tap_on_ui means "this sample tap lands on a genuine card panel", not
    // "a cursor was found"; W3244 routing never sends such a tap to map direct.
    t->map_tap_on_ui = card && inside_card(tx, ty);
    for (int i = 0; i < W * H; ++i) {
        if (card && inside_card(i % W, i / W)) {
            t->marks[i] = 0;
            continue;
        }
        const uint32_t p = t->pixels[i];
        const int r = red(p), g = green_of(p), b = blue_of(p);
        // W3108: the 2605 content-only captures showed the cursor carries the
        // brightness of the game's pulse.  The white four-arrow cursor peaks at
        // r~201 but its dim arrows are neutral grey r=116..145 (pulse phase);
        // the old r>150 gate cut the arrow heads in half (clear cursor, best=0).
        // r>80 still sits far above the dark-blue map background (r<=30) and
        // was checked over all 16 real 2604/2605 captures: no candidate cluster
        // appears anywhere except at a visible cursor (one water-tinted old
        // cursor stays below threshold).  The neutral cast constraints stay.
        const bool white = r > 80 && r < 253 && b >= r - 12 && b <= r + 34 && iabs(g - r) < 18;
        // The cyan arrows peak at (0,90,137) and dim to (0,72,114).  The old
        // b>135 gate kept only the brightest line, so the corner score stalled
        // at 7/12.  b>96 / b-r>74 / g-r>41 include the measured arrow body but
        // still reject the blue map fill (b<=56, g<=23); the bottom help-bar
        // cyan only starts matching below about b=80 in the scan.
        bool ally = b > 96 && b - r > 74 && g - r > 41 && r < 62 && g < 163;
        if (ally_card && b > 175 && b - r > 110 && g - r > 50 && b - g > 24 && r < 89) ally = true;
        const bool enemy = r > 118 && r - g > 65 && r - b > 60;
        t->marks[i] = (int8_t)(white ? 1 : ally ? 2 : enemy ? 3 : 0);
    }
    int best = 0, best_radius = 0;
    t->center_x = t->center_y = t->radius = 0;
    t->map_best_radius = 0;
    for (int y = 28; y < H - 7; ++y) {
        for (int x = 28; x < W - 28; ++x) {
            const int bottom = y * W + x;
            const int color = t->marks[bottom];
            if (color == 0 || t->marks[bottom + W * 3] == color) continue;
            if (x >= 300 && y < 68) continue; // radar, not a map cursor
            for (int r = 11; r <= 21; ++r) {
                const int middle = bottom - jround(r * .55f) * W;
                if (ogmd_touch_target_radar_shadow(x, middle / W, r)) continue;
                if (!ogmd_touch_target_map_candidate_plausible(x, middle / W, radar_visible)) continue;
                for (int tilt = -4; tilt <= 4; ++tilt) {
                    const int left = middle - r + tilt * W, right = middle + r - tilt * W;
                    if (mark_at(t, right) != color) continue;
                    int score;
                    if (mark_at(t, left) == color) {
                        score = corner(t, left, color, 1, 0) + corner(t, right, color, -1, 0) +
                                corner(t, bottom, color, 0, -1);
                    } else if (((ally_card && color == 2) || (enemy_card && color == 3)) &&
                               x > 136 && r >= 13 && r <= 18 && iabs(tilt) <= 2 &&
                               inside_card(x - r, left / W)) {
                        // One arrow occluded: both exposed arrows must match
                        // independently, normalised to the three-corner score.
                        const int side = corner(t, right, color, -1, 0);
                        const int base = corner(t, bottom, color, 0, -1);
                        if (side < 4 || base < 4) continue;
                        score = (side + base) * 3 / 2;
                    } else {
                        continue;
                    }
                    // An empty cursor has a fourth visible arrow.
                    if (color == 1 && score >= 11) {
                        const int top = middle - (bottom - middle);
                        int peak = 0;
                        for (int row = 0; row <= 3; ++row) {
                            const int v = corner(t, top + row * W, color, 0, 1);
                            if (v > peak) peak = v;
                        }
                        score += peak;
                    }
                    if (score > best) {
                        best = score;
                        t->center_x = x;
                        t->center_y = middle / W;
                        t->radius = r;
                        best_radius = r;
                    }
                }
            }
        }
    }
    // A missing cursor must never turn a distant tap into a blind confirm.
    t->map_best = best;
    // W3108 diagnostic: keep the best candidate's radius even when it is
    // rejected, so the overlay can log cand=(x,y,r) next to best.
    t->map_best_radius = best_radius;
    if (best < 16) {
        t->radius = 0;
        return OGMD_HIT_BLOCK;
    }
    const int action = project(t, tx, ty, expand_cursor ? CONFIRM_SCALE : 1.0f);
    // The overlay may cover part of the current cell: never navigate to a
    // distant tile behind a tap on the thumbnail.
    if (card && inside_card(tx, ty) && action != OGMD_HIT_CONFIRM) {
        t->dx = t->dy = 0;
        return OGMD_HIT_BLOCK;
    }
    return action;
}

// --- W3164/W3169: radar-less probe (see header) ----------------------------
//
// The normal tap()/map_tap() path above is deliberately left untouched.  The
// attack-target screen has a salmon-red danger ground and a white HUD legend
// that break map_tap's assumptions: the real white cursor is tinted pink, the
// old enemy gate marks the whole red ground, and the HUD legend forms white
// corner patterns.  The probe therefore has its own marks and gates.
enum {
    OGMD_PROBE_MIN_SCORE = 16,      // same cursor threshold as map_tap
    OGMD_PROBE_MIN_MARGIN = 5,      // win over the best candidate at another site
    OGMD_PROBE_MIN_CENTER_Y = OGMD_TOUCH_HUD_TOP_MIN_Y, // top HUD legend/bar is not a cursor
    OGMD_PROBE_SAME_SITE = 6,       // candidate centres within this box are one site
    OGMD_PROBE_START_SCORE = 12,    // ally base floor for the own-unit start rule
    OGMD_PROBE_ENEMY_MIN_SCORE = 14, // dim bright-red bracket pulses measured 14..17
    OGMD_PROBE_GOAL_MIN_SCORE = 13,  // recheck near-goal candidate floor
    OGMD_PROBE_GOAL_DX = 8,          // same tolerance as reached_cell's near check
    OGMD_PROBE_GOAL_DY = 5,
    OGMD_PROBE_CARD_DARK_MAX = 96,  // genuine cards are dark panels; red ground is bright
    OGMD_PROBE_DIAMOND_MIN_PIXELS = 16
};

bool ogmd_touch_target_no_radar_probe_enabled(const char *env_value) {
    // W3169: default ON; only the exact value "0" disables.  "1" also enables;
    // absent/other values use the default.  The W3164 default-OFF safety stop
    // is lifted after the r010 real-sample replay (16/16 captured cursors and
    // the 56 logged attempts keep their false candidates rejected).
    return !(env_value != NULL && strcmp(env_value, "0") == 0);
}

bool ogmd_touch_target_probe_accept_score(int color, int best, int second) {
    if (best < 0 || second < 0) return false;
    // A weak runner-up (<16) could not be accepted as a cursor on its own and
    // must not veto a real cursor.  The r010 friendly-unit white artefact
    // scored 13..15 while a red target cursor on the same frames scored 14..17.
    if (second >= OGMD_PROBE_MIN_SCORE && best - second < OGMD_PROBE_MIN_MARGIN) return false;
    if (color == 3 && best >= OGMD_PROBE_ENEMY_MIN_SCORE) return true;
    return best >= OGMD_PROBE_MIN_SCORE;
}

// A genuine card is a dark panel spanning the card box.  Measured darkness
// (max(R,G,B) < 96) in x[38..136],y[114..189]: ally card 0.670, enemy card
// 0.837, phantom red-ground "card" 0.080.  The existing card_rail rows alone
// cannot tell the red ground from a real card.
static bool card_has_dark_panel(const OgmdTouchTarget *t) {
    int dark = 0, total = 0;
    for (int y = 114; y <= 189; ++y) {
        for (int x = 38; x <= 136; ++x) {
            const uint32_t p = t->pixels[y * W + x];
            const int r = red(p), g = green_of(p), b = blue_of(p);
            const int hi = imax(r, imax(g, b));
            if (hi < OGMD_PROBE_CARD_DARK_MAX) dark++;
            total++;
        }
    }
    return dark * 3 >= total; // >= 1/3 of the card box is dark panel
}

static void probe_card_flags(const OgmdTouchTarget *t, bool *ally_card, bool *enemy_card) {
    const bool panel = card_has_dark_panel(t);
    if (ally_card)
        *ally_card = panel && card_rail(t, 122, true) && card_rail(t, 181, true);
    if (enemy_card)
        *enemy_card = panel && card_rail(t, 122, false) && card_rail(t, 181, false);
}

static void probe_fill_marks(OgmdTouchTarget *t, bool ally_card, bool enemy_card) {
    const bool card = ally_card || enemy_card;
    for (int i = 0; i < W * H; ++i) {
        if (card && inside_card(i % W, i / W)) {
            t->marks[i] = 0;
            continue;
        }
        const uint32_t p = t->pixels[i];
        const int r = red(p), g = green_of(p), b = blue_of(p);
        // W3164: pink-tinted white cursor under the red danger overlay.  The
        // B lower bound is r-22 (was r-12) so (251,235,232) / (204,188,184)
        // mark, while the neutral/salmon conditions still reject red ground.
        const bool white =
            r > 80 && r < 253 && b >= r - 22 && b <= r + 34 && iabs(g - r) < 18;
        // W3108 cyan/blue cursor gate is unchanged.
        bool ally = b > 96 && b - r > 74 && g - r > 41 && r < 62 && g < 163;
        if (ally_card && b > 175 && b - r > 110 && g - r > 50 && b - g > 24 && r < 89) ally = true;
        // W3164: only bright saturated red brackets (235,69,66) are enemy
        // cursor marks.  The salmon ground (207,125,98) has g~110-135 and is
        // not marked; the old r>118/r-g>65/r-b>60 rule marked 15-20k ground px.
        const bool enemy = r > 180 && g < 95 && b < 100 && r - g > 100;
        t->marks[i] = (int8_t)(white ? 1 : ally ? 2 : enemy ? 3 : 0);
    }
}

typedef struct OgmdProbeCandidate {
    int score, x, y, r, color, kind;
} OgmdProbeCandidate;
typedef void (*OgmdProbeVisit)(void *ctx, const OgmdProbeCandidate *c);

// Same corner scoring as map_tap, with probe marks and the play-field gate.
// No normal tap() path calls this.
static void probe_scan(const OgmdTouchTarget *t, bool ally_card, bool enemy_card,
                       OgmdProbeVisit visit, void *ctx) {
    for (int y = 28; y < H - 7; ++y) {
        for (int x = 28; x < W - 28; ++x) {
            const int bottom = y * W + x;
            const int color = t->marks[bottom];
            if (color == 0 || t->marks[bottom + W * 3] == color) continue;
            if (x >= 300 && y < 68) continue; // radar, not a map cursor
            for (int r = 11; r <= 21; ++r) {
                const int middle = bottom - jround(r * .55f) * W;
                const int cy = middle / W;
                if (cy < OGMD_PROBE_MIN_CENTER_Y) continue; // top HUD/legend is never a cursor
                for (int tilt = -4; tilt <= 4; ++tilt) {
                    const int left = middle - r + tilt * W, right = middle + r - tilt * W;
                    if (mark_at(t, right) != color) continue;
                    int score;
                    const int kind = mark_at(t, left) == color ? 1 : 2;
                    if (kind == 1) {
                        score = corner(t, left, color, 1, 0) + corner(t, right, color, -1, 0) +
                                corner(t, bottom, color, 0, -1);
                    } else if (((ally_card && color == 2) || (enemy_card && color == 3)) &&
                               x > 136 && r >= 13 && r <= 18 && iabs(tilt) <= 2 &&
                               inside_card(x - r, left / W)) {
                        // One arrow occluded by a genuine card: both exposed
                        // arrows must match, normalised to the 3-corner score.
                        const int side = corner(t, right, color, -1, 0);
                        const int base = corner(t, bottom, color, 0, -1);
                        if (side < 4 || base < 4) continue;
                        score = (side + base) * 3 / 2;
                    } else {
                        continue;
                    }
                    if (color == 1 && score >= 11) {
                        // White four-arrow cursor: add its top arrow score.
                        const int top = middle - (bottom - middle);
                        int peak = 0;
                        for (int row = 0; row <= 3; ++row) {
                            const int v = corner(t, top + row * W, color, 0, 1);
                            if (v > peak) peak = v;
                        }
                        score += peak;
                    }
                    if (score <= 0) continue;
                    const OgmdProbeCandidate c = {score, x, cy, r, color, kind};
                    visit(ctx, &c);
                }
            }
        }
    }
}

typedef struct ProbeBestCtx {
    OgmdProbeCandidate best;
    bool have;
} ProbeBestCtx;

static void probe_visit_best(void *ctx, const OgmdProbeCandidate *c) {
    ProbeBestCtx *b = (ProbeBestCtx *)ctx;
    if (!b->have || c->score > b->best.score) {
        b->best = *c;
        b->have = true;
    }
}

typedef struct ProbeSecondCtx {
    OgmdProbeCandidate best;
    int cx, cy;
    bool have;
} ProbeSecondCtx;

static void probe_visit_second(void *ctx, const OgmdProbeCandidate *c) {
    ProbeSecondCtx *b = (ProbeSecondCtx *)ctx;
    // A cursor yields many candidates at almost the same centre (radius/tilt
    // variants).  Only a candidate at a different site (beyond +/-6 px in x or
    // y) is the confidence runner-up.
    if (iabs(c->x - b->cx) <= OGMD_PROBE_SAME_SITE &&
        iabs(c->y - b->cy) <= OGMD_PROBE_SAME_SITE)
        return;
    if (!b->have || c->score > b->best.score) {
        b->best = *c;
        b->have = true;
    }
}

// W3164 own-unit start rule: the 52972 state draws only a bright pink-white
// diamond above the player's blue base (the ally base scores 12..15 as a
// 3-corner shape, below the normal 16 gate).  Require a compact, isolated
// warm-white diamond directly above the ally candidate.  Measured diamond
// pixels: 52972 x209..215,y117..122 (26 px, 7x6), centroid offset 21.6 px.
static bool probe_diamond_above(const OgmdTouchTarget *t, int cx, int cy) {
    int x0 = cx - 8, x1 = cx + 8, y0 = cy - 28, y1 = cy - 14;
    if (x0 < 0) x0 = 0;
    if (x1 >= W) x1 = W - 1;
    if (y0 < 0) y0 = 0;
    if (y1 >= H) y1 = H - 1;
    int count = 0, minx = W, maxx = -1, miny = H, maxy = -1;
    long sumx = 0, sumy = 0;
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const uint32_t p = t->pixels[y * W + x];
            const int r = red(p), g = green_of(p), b = blue_of(p);
            // Bright warm white, slightly pink from the red-ground blend.
            if (r < 180 || r >= 253 || g < 155 || b < 145 || g > r || b > r ||
                r - g > 30 || r - b > 32 || g - b > 20)
                continue;
            count++;
            sumx += x;
            sumy += y;
            if (x < minx) minx = x;
            if (x > maxx) maxx = x;
            if (y < miny) miny = y;
            if (y > maxy) maxy = y;
        }
    }
    if (count < OGMD_PROBE_DIAMOND_MIN_PIXELS || count > 64) return false;
    if (maxx - minx > 12 || maxy - miny > 11) return false; // must be one compact marker
    const int centx = (int)((sumx + count / 2) / count);
    const int centy = (int)((sumy + count / 2) / count);
    if (iabs(centx - cx) > 4) return false;
    const int above = cy - centy;
    return above >= 14 && above <= 28;
}

static void probe_clear_pass_state(OgmdTouchTarget *t) {
    t->retry_highlight = false;
    t->on_map = false;
    t->menu = OGMD_MENU_NONE;
    t->map_tap_on_ui = false;
    t->dx = t->dy = 0;
    t->center_x = t->center_y = t->radius = 0;
    t->map_best = 0;
    t->map_best_radius = 0;
}

typedef struct ProbeGoalCtx {
    int gx, gy;
    OgmdProbeCandidate best;
    bool have;
} ProbeGoalCtx;

static void probe_visit_goal(void *ctx, const OgmdProbeCandidate *c) {
    ProbeGoalCtx *g = (ProbeGoalCtx *)ctx;
    if (iabs(c->x - g->gx) > OGMD_PROBE_GOAL_DX || iabs(c->y - g->gy) > OGMD_PROBE_GOAL_DY) return;
    if (!g->have || c->score > g->best.score) {
        g->best = *c;
        g->have = true;
    }
}

static OgmdMapProbeResult map_probe_impl(OgmdTouchTarget *t, int x, int y, bool expand_cursor,
                                          bool recheck) {
    OgmdMapProbeResult out;
    memset(&out, 0, sizeof out);
    out.action = OGMD_HIT_PASS;
    if (!t) return out;
    probe_clear_pass_state(t);
    if (x < 0 || y < 0 || x >= W || y >= H) return out;

    bool ally_card = false, enemy_card = false;
    probe_card_flags(t, &ally_card, &enemy_card);
    out.ally_card = ally_card;
    out.enemy_card = enemy_card;
    probe_fill_marks(t, ally_card, enemy_card);
    // W3245: remember a genuine-card tap position even when no cursor is
    // accepted (!bc.have or rejected below).  Otherwise the cleared
    // map_tap_on_ui would let PASS fall through to map direct at a card tap.
    t->map_tap_on_ui = (ally_card || enemy_card) && inside_card(x, y);

    ProbeBestCtx bc;
    memset(&bc, 0, sizeof bc);
    probe_scan(t, ally_card, enemy_card, probe_visit_best, &bc);
    if (!bc.have) return out;
    const OgmdProbeCandidate best = bc.best;

    ProbeSecondCtx sc;
    memset(&sc, 0, sizeof sc);
    sc.cx = best.x;
    sc.cy = best.y;
    probe_scan(t, ally_card, enemy_card, probe_visit_second, &sc);
    const int second = sc.have ? sc.best.score : 0;
    const int margin = best.score - second;

    out.best = best.score;
    out.second = second;
    out.center_x = best.x;
    out.center_y = best.y;
    out.radius = best.r;
    out.color = best.color;

    bool start = false;
    OgmdProbeCandidate chosen = best;
    bool accepted = ogmd_touch_target_probe_accept_score(best.color, best.score, second);
    if (!accepted && best.score < OGMD_PROBE_MIN_SCORE) {
        // Own-unit start cursor: only an ally 3-corner shape scoring 12..15,
        // the unique best site with a clean margin, and a compact white
        // diamond directly above it.  Nothing else may pass this branch.
        start = best.color == 2 && best.kind == 1 && best.score >= OGMD_PROBE_START_SCORE &&
                margin >= OGMD_PROBE_MIN_MARGIN && probe_diamond_above(t, best.x, best.y);
        if (start) accepted = true;
    }
    bool goal_match = false;
    // W3169 confirm-recheck: after a queued MOVE the previous cursor centre is
    // known (remember_cell()).  If the global gate refused, a 3-corner
    // candidate sitting at the expected goal (same +/-8 x / +/-5 y box as the
    // reached-cell near check) with a real shape score (>=13) may finish the
    // confirm.  A candidate far from the goal (the r010 12..15-point friendly
    // unit/terrain artefacts at 21..26 px distance) is never accepted.
    if (!accepted && recheck && t->goal_x >= 0 && t->goal_x < W && t->goal_y >= 0 &&
        t->goal_y < H) {
        ProbeGoalCtx gc;
        memset(&gc, 0, sizeof gc);
        gc.gx = t->goal_x;
        gc.gy = t->goal_y;
        probe_scan(t, ally_card, enemy_card, probe_visit_goal, &gc);
        if (gc.have) {
            out.goal_best = gc.best.score;
            if (gc.best.score >= OGMD_PROBE_GOAL_MIN_SCORE) {
                accepted = true;
                goal_match = true;
                chosen = gc.best;
                out.center_x = chosen.x;
                out.center_y = chosen.y;
                out.radius = chosen.r;
                out.color = chosen.color;
            }
        }
    }
    if (!accepted) {
        // No confident cursor: keep the exact plain PASS state.  out still
        // carries best/second/site so the overlay can log why it refused.
        return out;
    }

    out.accepted = true;
    out.start_cursor = start;
    out.goal_match = goal_match;
    t->menu = OGMD_MENU_MAP;
    t->on_map = true;
    // map_tap_on_ui was already set right after probe_card_flags (W3245), so
    // it also survives the unaccepted returns above.  Only the probe's
    // dark-panel + rail card counts as map UI; a phantom rail over red ground
    // stays eligible for the engine-state direct path.
    t->center_x = chosen.x;
    t->center_y = chosen.y;
    t->radius = chosen.r;
    t->map_best = chosen.score;
    t->map_best_radius = chosen.r;
    int action = project(t, x, y, expand_cursor);
    // Only genuine cards (dark panel + rails) may block a map tap behind them.
    if ((ally_card || enemy_card) && inside_card(x, y) && action != OGMD_HIT_CONFIRM) {
        t->dx = t->dy = 0;
        action = OGMD_HIT_BLOCK;
    }
    out.action = action;
    return out;
}

OgmdMapProbeResult ogmd_touch_target_map_probe_ex(OgmdTouchTarget *t, int x, int y,
                                                  bool expand_cursor) {
    return map_probe_impl(t, x, y, expand_cursor, false);
}

OgmdMapProbeResult ogmd_touch_target_map_probe_recheck(OgmdTouchTarget *t, int x, int y,
                                                       bool expand_cursor) {
    return map_probe_impl(t, x, y, expand_cursor, true);
}

int ogmd_touch_target_map_probe(OgmdTouchTarget *t, int x, int y, bool expand_cursor,
                                int *probe_best) {
    const OgmdMapProbeResult r = ogmd_touch_target_map_probe_ex(t, x, y, expand_cursor);
    if (probe_best) *probe_best = r.best;
    return r.action;
}

int ogmd_touch_target_tap(OgmdTouchTarget *t, int x, int y, bool expand_cursor) {
    t->dx = t->dy = 0;
    t->on_map = false;
    t->menu = OGMD_MENU_NONE;
    t->retry_highlight = false;
    t->map_tap_on_ui = false;
    t->radius = 0;
    t->map_best = 0;
    t->map_best_radius = 0;
    if (x < 0 || y < 0 || x >= W || y >= H) return OGMD_HIT_BLOCK;

    // Modal yes/no: changing the highlighted answer is never a confirmation.
    if (cyan_rect(t, 68, 69, 60, 23) > 210 && blue(t, 105, 100, 174, 9) < 99) {
        int yes = cyan_rect(t, 127, 110, 58, 20), no = cyan_rect(t, 199, 110, 58, 20);
        // The outline fades almost completely during the pulse.  With both
        // side rails present, the cyan answer label alone is sufficient.
        const bool framed =
            cyan_rect(t, 68, 84, 4, 44) > 60 && cyan_rect(t, 312, 84, 4, 44) > 60;
        const bool strong = imax(yes, no) > 65 && imin(yes, no) < 35;
        if (framed || strong) {
            t->menu = OGMD_MENU_QUESTION;
            if (y < 108 || y > 131 || x < 122 || x > 261 || iabs(x - 192) < 5)
                return OGMD_HIT_BLOCK;
            if (!strong) {
                yes = cyan_rect(t, 143, 115, 25, 9);
                no = cyan_rect(t, 211, 115, 25, 9);
                if (imax(yes, no) < 12 || imin(yes, no) * 2 >= imax(yes, no)) return unclear(t);
            }
            return select_target(t, yes > no ? 0 : 1, x < 192 ? 0 : 1, true);
        }
    }
    // Modal hit testing precedes every control on the dimmed forecast.
    if (cyan_rect(t, 45, 48, 83, 10) > 100 && cyan_rect(t, 38, 155, 99, 5) > 50 &&
        gold_rect(t, 47, 108, 83, 35) > 82) {
        t->menu = OGMD_MENU_ACTION;
        if (y >= 193) return footer(t, x, y, true, false);
        return action_popup(t, x, y);
    }
    if (weapon_table(t)) {
        const bool status = cyan_rect(t, 200, 10, 70, 18) >= 100;
        t->menu = status ? OGMD_MENU_STATUS_WEAPON : OGMD_MENU_WEAPON;
        // Leave the top tab strip to the normal status page handler.
        if (y >= 32) {
            if (y >= 193) return footer(t, x, y, !status, true);
            if (x < 27 - SIDE_PAD || x > 356 + SIDE_PAD) return OGMD_HIT_BLOCK;
            return weapon_rows(t, y);
        }
        if (!status) return OGMD_HIT_BLOCK;
    }
    if (y >= 175 - END_PAD && y <= 204 && cyan_rect(t, 197, 5, 166, 19) > 500 &&
        cyan_rect(t, 96, 176, 254, 15) > 595 && gold_rect(t, 294, 179, 52, 12) > 12) {
        t->menu = OGMD_MENU_FORECAST;
        if (y >= 193) return footer(t, x, y, true, true);
        return forecast(t, x, y);
    }
    // A dialogue window at the bottom takes priority over the radar behind it.
    // With the radar visible, require the lower frame too.
    if (y > 153 && cyan_rect(t, 100, 151, 172, 13) > 220 && blue(t, 110, 173, 146, 17) < 110 &&
        (!ogmd_touch_target_radar(t) || cyan_rect(t, 256, 197, 100, 16) > 60))
        return OGMD_HIT_CONFIRM;
    // COMMAND has different origins for an empty square and a unit.
    if (rule(t, 293, 31, 61) && rule(t, 293, 74, 61) && rule(t, 293, 116, 61)) {
        t->menu = OGMD_MENU_COMMAND;
        return rows(t, x, y, 282, 366, 37, 14, 7);
    }
    if ((rule(t, 302, 26, 43) || rule(t, 302, 40, 43)) && unit_row(t, 33) && unit_row(t, 47)) {
        t->menu = OGMD_MENU_UNIT;
        int n = 2;
        while (n < 6 && unit_row(t, 33 + n * 14)) n++;
        return rows(t, x, y, 294, 356, 33, 14, n);
    }
    // Four horizontal unit/pilot/machine/weapon tabs and footer.
    if (cyan_rect(t, 30, 11, 243, 17) > 1750 && blue(t, 85, 188, 200, 12) < 95) {
        if (y >= 193 && y <= 204 && x >= 26 && x < 113) return footer(t, x, y, false, true);
        if (y < 32 && x >= 28 - SIDE_PAD && x < 276 + SIDE_PAD) {
            int best = 0, current = 0;
            for (int i = 0; i < 4; ++i) {
                const int value = blue(t, 38 + 62 * i, 13, 44, 9);
                if (value > best) {
                    best = value;
                    current = i;
                }
            }
            if (best > 103)
                return select_target(t, current, (imax(28, imin(x, 275)) - 28) / 62, true);
            return OGMD_HIT_BLOCK;
        }
    }
    // INTERMISSION's seven rows have a different origin and pitch from COMMAND.
    if (rule(t, 24, 27, 64) && rule(t, 24, 55, 64) && rule(t, 24, 85, 64) &&
        rule(t, 24, 115, 64) && rule(t, 24, 141, 64)) {
        t->menu = OGMD_MENU_INTERMISSION;
        return rows(t, x, y, 14, 95, 45, 15, 7);
    }
    // Stacked scenario and difficulty cards, including their footer buttons.
    if (cyan_rect(t, 102, 30, 74, 15) > 170 && cyan_rect(t, 106, 59, 5, 93) > 28 &&
        blue(t, 135, 165, 100, 10) < 65) {
        if (y >= 151 && y < 168 && x >= 113 && x < 171)
            return x < 143 ? OGMD_HIT_CONFIRM : OGMD_HIT_BACK;
        t->menu = OGMD_MENU_SCENARIO;
        return rows(t, x, y, 108, 275, 74, 31, 3);
    }
    if (cyan_rect(t, 60, 50, 64, 17) > 108 && cyan_rect(t, 65, 74, 4, 67) > 38 &&
        blue(t, 102, 154, 170, 9) < 65) {
        if (y >= 139 && y < 155 && x >= 75 && x < 133)
            return x < 104 ? OGMD_HIT_CONFIRM : OGMD_HIT_BACK;
        t->menu = OGMD_MENU_DIFFICULTY;
        return rows(t, x, y, 66, 318, 90, 32, 2);
    }
    if (title_logo(t) && cyan_rect(t, 140, 154, 104, 36) > 480 && cyan_rect(t, 145, 135, 92, 10) > 140 &&
        blue(t, 166, 136, 50, 8) > 75 && blue(t, 166, 178, 50, 8) > 68) {
        t->menu = OGMD_MENU_TITLE;
        return rows(t, x, y, 148, 236, 140, 14, 4);
    }
    if (ogmd_touch_target_radar(t)) {
        t->menu = OGMD_MENU_MAP;
        t->on_map = true;
        return map_tap(t, x, y, expand_cursor);
    }
    return OGMD_HIT_PASS;
}

// W3102: overlay policy after a classifier sample.  A BLOCK on the map (or
// anywhere else) is terminal: no Circle pulse and no guest direct-touch call.
OgmdTapPlan ogmd_touch_target_plan_after_sample(int action) {
    if (action == OGMD_HIT_BLOCK) return OGMD_TAP_PLAN_DROP;
    if (action == OGMD_HIT_CONFIRM) return OGMD_TAP_PLAN_FINISH;
    return OGMD_TAP_PLAN_DEFER;
}

OgmdTapPlan ogmd_touch_target_plan_after_move_recheck(bool on_map, bool reached) {
    return (on_map && reached) ? OGMD_TAP_PLAN_CONFIRM_CIRCLE : OGMD_TAP_PLAN_DROP;
}

// W3244: pure routing policy between the colour classifier and the
// engine-state map-direct resolver.  Exactly one route is returned.
OgmdMapTapRoute ogmd_touch_target_map_route(const OgmdTouchTarget *t, int action,
                                            bool scene_is_map, bool map_direct_enabled) {
    if (t == NULL || !scene_is_map || !map_direct_enabled) return OGMD_MAP_TAP_ROUTE_CLASSIFIER;
    if (t->map_tap_on_ui) {
        // W3245: the probe found a genuine card at the tap position but did
        // not accept a cursor (PASS, menu NONE, on_map false).  Drop it: do
        // not queue map direct and do not let the overlay run finishAction.
        if (t->menu == OGMD_MENU_NONE && !t->on_map && action == OGMD_HIT_PASS)
            return OGMD_MAP_TAP_ROUTE_DROP;
        // Other card/UI-covered actions keep the old classifier path.
        return OGMD_MAP_TAP_ROUTE_CLASSIFIER;
    }
    // A map-shaped classifier result: ordinary map_tap or the radar-less
    // probe accepted a cursor.  W3244 suppresses the classifier action for
    // MOVE/CONFIRM, a background PASS, and a pure cursor-miss BLOCK.
    if (t->menu == OGMD_MENU_MAP && t->on_map) {
        if (action == OGMD_HIT_MOVE || action == OGMD_HIT_CONFIRM || action == OGMD_HIT_PASS ||
            action == OGMD_HIT_BLOCK)
            return OGMD_MAP_TAP_ROUTE_DIRECT;
        return OGMD_MAP_TAP_ROUTE_CLASSIFIER;
    }
    // No menu and no map cursor was recognized: the radar-less / probe-miss
    // PASS case.  It was already intended for guest direct touch; route it
    // through the engine-state resolver directly.
    if (t->menu == OGMD_MENU_NONE && !t->on_map && action == OGMD_HIT_PASS)
        return OGMD_MAP_TAP_ROUTE_DIRECT;
    // Every other menu, dialogue confirm, BACK/DETAILS, or a stale/inconsistent
    // target state keeps the old classifier path.
    return OGMD_MAP_TAP_ROUTE_CLASSIFIER;
}

// --- cursor arrival verification ------------------------------------------

static int green_at(const OgmdTouchTarget *t, int x, int y) {
    if (x < 0 || x >= W || y < 0 || y >= H) return -1;
    return (int)((t->pixels[y * W + x] >> 8) & 255u);
}

void ogmd_touch_target_remember_cell(OgmdTouchTarget *t) {
    const float start = 1.0f + ((float)t->center_y - H / 2.0f) / DEPTH;
    const float x = ((float)t->center_x - W / 2.0f) / start + (float)(t->dx - t->dy) * STEP_X;
    const float y = ((float)t->center_y - H / 2.0f) / start + (float)(t->dx + t->dy) * STEP_Y;
    const float scale = DEPTH / (DEPTH - y);
    t->goal_x = jround(W / 2.0f + x * scale);
    t->goal_y = jround(H / 2.0f + y * scale);
    int index = 0;
    for (int j = -21; j <= 21; j += 3)
        for (int i = -21; i <= 21; i += 3)
            t->patch[index++] = green_at(t, t->goal_x + i, t->goal_y + j);
}

static int difference(const OgmdTouchTarget *t, int x, int y) {
    int index = 0, sum = 0, count = 0;
    for (int j = -21; j <= 21; j += 3) {
        for (int i = -21; i <= 21; i += 3) {
            const int original = t->patch[index++];
            const int current = green_at(t, x + i, y + j);
            if (original < 0 || current < 0 || (iabs(i) < 17 && iabs(j) < 11)) continue;
            const int delta = iabs(original - current);
            sum += delta < 64 ? delta : 64;
            count++;
        }
    }
    return count >= 65 ? sum / count : 255;
}

bool ogmd_touch_target_reached_cell(const OgmdTouchTarget *t) {
    if (!t->on_map || t->radius == 0) return false;
    // Resolve near-boundary taps against the snapped cell centre.
    if (iabs(t->center_x - t->goal_x) <= 8 && iabs(t->center_y - t->goal_y) <= 5) return true;
    const int stationary = difference(t, t->goal_x, t->goal_y);
    if (stationary < 8 || stationary == 255) return false;
    // Accept a panned target only when its surroundings moved with it.
    for (int j = -4; j <= 4; ++j) {
        for (int i = -6; i <= 6; ++i) {
            const int shifted = difference(t, t->center_x + i, t->center_y + j);
            if (shifted < 22 && shifted * 4 < stationary * 3) return true;
        }
    }
    return false;
}
