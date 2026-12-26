// SPDX-License-Identifier: GPL-2.0-or-later
//
// iOS ScePad backend and touch-input commands.
//
// This is the iOS counterpart of android/native/ps4_null_input.c.  The iOS
// target must compile THIS file instead of the macOS pkg/runtime/libScePad/
// ps4_pad.m (Cocoa/IOKit/CoreHaptics) and keep ps4_pad_map.c.  It defines the
// guest-facing scePad*/shim_scePad* symbols the AOT code links to, so the
// direct-touch hook sits on the same root pad-read path without linking tricks.
//
// Everything is plain C11 + pthreads; the GameController layer (UI/
// OGMDGamepad.m) translates GCController state into ogmd_ios_input_set_gamepad.
#ifndef OGMD_IOS_INPUT_H
#define OGMD_IOS_INPUT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ScePadButton bits (identical to ORBIS_PAD_BUTTON_* in ps4_pad.h).
#define OGMD_PAD_L3        0x0002u
#define OGMD_PAD_R3        0x0004u
#define OGMD_PAD_OPTIONS   0x0008u
#define OGMD_PAD_UP        0x0010u
#define OGMD_PAD_RIGHT     0x0020u
#define OGMD_PAD_DOWN      0x0040u
#define OGMD_PAD_LEFT      0x0080u
#define OGMD_PAD_L2        0x0100u
#define OGMD_PAD_R2        0x0200u
#define OGMD_PAD_L1        0x0400u
#define OGMD_PAD_R1        0x0800u
#define OGMD_PAD_TRIANGLE  0x1000u
#define OGMD_PAD_CIRCLE    0x2000u
#define OGMD_PAD_CROSS     0x4000u
#define OGMD_PAD_SQUARE    0x8000u
#define OGMD_PAD_TOUCH_PAD 0x100000u

// The one chord that means fast-forward (R1 + Circle).  Only a real touch hold
// or a physical controller may produce it; independently timed button pulses
// must never combine into it (ps4_null_input.c:197-200).
#define OGMD_PAD_FAST_FORWARD (OGMD_PAD_R1 | OGMD_PAD_CIRCLE)

// --- Commands from the UIKit overlay -------------------------------------

// Implicit left stick, 8-bit bytes: 128,128 = centre.  A value other than the
// centre sentinel replaces the physical controller's left stick.
void ogmd_ios_input_set_left_stick(uint8_t x, uint8_t y);

// Complete physical/virtual controller snapshot for one poll: raw ScePad button
// bits, stick Y in screen convention (down = positive, as Android's MotionEvent
// axes), triggers 0..1.  The backend maps it with ps4_pad_map (position layout)
// and flips Y for the shared mapper.  Call with the all-zero snapshot to clear.
void ogmd_ios_input_set_gamepad(uint32_t buttons, float lx, float ly, float rx, float ry,
                                float l2, float r2);

// One shot button pulse (each bit gets its own deadline; longer wins).
void ogmd_ios_input_pulse_buttons(uint32_t mask, uint32_t duration_ms);

// Non-blocking multi-step pulse queue used by the unit-command row jump
// (max 8 steps, 32 ms on / 32 ms gap).
void ogmd_ios_input_pulse_repeat(uint32_t mask, int count, uint32_t on_ms, uint32_t gap_ms);

// Held touch key (TacticalInput.press / long-press fast-forward renewal).
// Fast-forward holds last 350 ms from the last renewal; other keys 68 ms.
void ogmd_ios_input_set_touch_buttons(uint32_t mask, int down);

// Drop every transient command when input ownership changes (background,
// picker opening, gamepad attach): live touch keys, pulses, repeat queue and
// the virtual-controller snapshot.  Does not close guest pad handles.
void ogmd_ios_input_reset_transient(void);

// Optional backend trace sink (one printf-style line per state change would be
// too chatty on device; NULL disables it).
void ogmd_ios_input_set_trace(void (*sink)(const char *line));

#ifdef OGMD_TOUCH_HOST_TEST
// Deterministic clock for host tests only.  NULL restores ogmd_now_us().
void ogmd_ios_pad_test_set_clock(uint64_t (*clock_us)(void));
#endif

#ifdef __cplusplus
}
#endif

#endif // OGMD_IOS_INPUT_H
