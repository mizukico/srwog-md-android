// SPDX-License-Identifier: GPL-2.0-or-later
//
// iOS port of FloatingStick.java + TapSequence.java (pure gesture arithmetic).
// Time is passed in explicitly so the UI's event timestamps (UITouch.timestamp
// / CACurrentMediaTime) drive the same windows as Android's MotionEvent times.
#ifndef OGMD_GESTURE_H
#define OGMD_GESTURE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// --- FloatingStick: one fixed origin per contact, screen Y grows downwards ---

typedef struct OgmdFloatingStick {
    float dead_zone; // 16 dp
    float radius;    // 48 dp
    float origin_x;
    float origin_y;
    int last_x;
    int last_y;
    bool dragged;
} OgmdFloatingStick;

enum {
    OGMD_STICK_TAP_SLOP_DP = 16,
    OGMD_STICK_TAP_MS = 500
};

void ogmd_stick_init(OgmdFloatingStick *stick, float density);

// Pre-allocated, called on the first finger down (after forget() reset it).
void ogmd_stick_begin(OgmdFloatingStick *stick, float x, float y);

// Emits the new 8-bit X/Y (both increase downwards; 128,128 = centre).  After
// this call read stick->last_x / last_y; the pair only changes once dragged.
void ogmd_stick_move(OgmdFloatingStick *stick, float x, float y);

// Returns to centre (128,128) and clears dragged.  Caller forwards last_x/last_y.
void ogmd_stick_reset(OgmdFloatingStick *stick);

bool ogmd_stick_dragged(const OgmdFloatingStick *stick);
bool ogmd_stick_is_tap(const OgmdFloatingStick *stick, float end_x, float end_y, int64_t elapsed_ms);

// --- TapSequence: pairs completed single-finger taps in screen coordinates ---

typedef enum OgmdTapAction {
    OGMD_TAP_ACTION_SINGLE = 0,
    OGMD_TAP_ACTION_CIRCLE,  // second tap within the window: immediate confirm
    OGMD_TAP_ACTION_CONSUME  // third+ tap after a confirmed double tap: swallow
} OgmdTapAction;

enum {
    OGMD_TAP_GAP_MS = 260,
    OGMD_TAP_RADIUS_DP = 28
};

typedef struct OgmdTapSequence {
    float radius; // 28 dp
    float x;
    float y;
    int64_t first_up; // -1 = none
    bool sent_circle;
    OgmdTapAction action;
} OgmdTapSequence;

void ogmd_tap_sequence_init(OgmdTapSequence *seq, float density);

// Call on ACTION_DOWN with the raw screen point and event time.  Returns true
// when this down starts a pair; on a pair the caller commits any queued single
// action first (completeTap does that).  A long second contact cannot let a
// queued single fire because pairing happens at down, not at up.
bool ogmd_tap_sequence_begin(OgmdTapSequence *seq, float down_x, float down_y, int64_t down_ms);

// Call on a valid single-finger UP.  SINGLE records the up time for pairing;
// CIRCLE / CONSUME are the immediate double-tap outcomes.
OgmdTapAction ogmd_tap_sequence_complete(OgmdTapSequence *seq, int64_t up_ms);

int64_t ogmd_tap_sequence_deadline(const OgmdTapSequence *seq); // first_up + 260 ms
void ogmd_tap_sequence_confirmed(OgmdTapSequence *seq);        // a real confirm fired
void ogmd_tap_sequence_reset(OgmdTapSequence *seq);

#ifdef __cplusplus
}
#endif

#endif // OGMD_GESTURE_H
