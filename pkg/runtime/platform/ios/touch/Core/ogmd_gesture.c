// SPDX-License-Identifier: GPL-2.0-or-later
#include "ogmd_gesture.h"

#include <math.h>
#include <string.h>

// Java Math.round(float) = floor(x + 0.5f).
static int round_java(float v) { return (int)floorf(v + 0.5f); }

// ---------------------------------------------------------------------------
// FloatingStick
// ---------------------------------------------------------------------------

static int stick_axis(float value) {
    return round_java(128.0f + value * (value < 0.0f ? 128.0f : 127.0f));
}

static void stick_emit(OgmdFloatingStick *stick, int x, int y) {
    if (x == stick->last_x && y == stick->last_y) return;
    stick->last_x = x;
    stick->last_y = y;
}

void ogmd_stick_init(OgmdFloatingStick *stick, float density) {
    memset(stick, 0, sizeof(*stick));
    stick->dead_zone = (float)OGMD_STICK_TAP_SLOP_DP * density;
    stick->radius = 48.0f * density;
    stick->last_x = 128;
    stick->last_y = 128;
}

void ogmd_stick_reset(OgmdFloatingStick *stick) {
    stick_emit(stick, 128, 128);
    stick->dragged = false;
}

void ogmd_stick_begin(OgmdFloatingStick *stick, float x, float y) {
    ogmd_stick_reset(stick);
    stick->origin_x = x;
    stick->origin_y = y;
}

void ogmd_stick_move(OgmdFloatingStick *stick, float x, float y) {
    const float dx = x - stick->origin_x, dy = y - stick->origin_y;
    const float distance = hypotf(dx, dy);
    if (distance <= stick->dead_zone) {
        stick_emit(stick, 128, 128);
        return;
    }
    stick->dragged = true;
    const float factor =
        fminf(1.0f, (distance - stick->dead_zone) / (stick->radius - stick->dead_zone)) / distance;
    stick_emit(stick, stick_axis(dx * factor), stick_axis(dy * factor));
}

bool ogmd_stick_dragged(const OgmdFloatingStick *stick) { return stick->dragged; }

bool ogmd_stick_is_tap(const OgmdFloatingStick *stick, float end_x, float end_y,
                       int64_t elapsed_ms) {
    return !stick->dragged && elapsed_ms >= 0 && elapsed_ms < OGMD_STICK_TAP_MS &&
           hypotf(end_x - stick->origin_x, end_y - stick->origin_y) <= stick->dead_zone;
}

// ---------------------------------------------------------------------------
// TapSequence
// ---------------------------------------------------------------------------

void ogmd_tap_sequence_init(OgmdTapSequence *seq, float density) {
    memset(seq, 0, sizeof(*seq));
    seq->radius = (float)OGMD_TAP_RADIUS_DP * density;
    seq->first_up = -1;
    seq->action = OGMD_TAP_ACTION_SINGLE;
}

void ogmd_tap_sequence_reset(OgmdTapSequence *seq) {
    seq->first_up = -1;
    seq->sent_circle = false;
    seq->action = OGMD_TAP_ACTION_SINGLE;
}

bool ogmd_tap_sequence_begin(OgmdTapSequence *seq, float down_x, float down_y, int64_t down_ms) {
    const int64_t gap = down_ms - seq->first_up;
    const bool pair = seq->first_up >= 0 && gap >= 0 && gap < OGMD_TAP_GAP_MS &&
                      hypotf(down_x - seq->x, down_y - seq->y) <= seq->radius;
    seq->action = pair ? (seq->sent_circle ? OGMD_TAP_ACTION_CONSUME : OGMD_TAP_ACTION_CIRCLE)
                       : OGMD_TAP_ACTION_SINGLE;
    seq->first_up = -1;
    seq->sent_circle = false;
    seq->x = down_x;
    seq->y = down_y;
    return pair;
}

OgmdTapAction ogmd_tap_sequence_complete(OgmdTapSequence *seq, int64_t up_ms) {
    const OgmdTapAction result = seq->action;
    seq->action = OGMD_TAP_ACTION_SINGLE;
    if (result == OGMD_TAP_ACTION_SINGLE) seq->first_up = up_ms;
    return result;
}

int64_t ogmd_tap_sequence_deadline(const OgmdTapSequence *seq) {
    return seq->first_up + OGMD_TAP_GAP_MS;
}

void ogmd_tap_sequence_confirmed(OgmdTapSequence *seq) { seq->sent_circle = true; }
