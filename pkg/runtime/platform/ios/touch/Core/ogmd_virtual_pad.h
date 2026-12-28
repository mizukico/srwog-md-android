// SPDX-License-Identifier: GPL-2.0-or-later
//
// iOS port of android/app/src/main/java/dev/wie/ps4recomp/VirtualPad.java.
// Pure layout + multi-touch state for the optional on-screen controller.
// Coordinates are logical design units: pixels = unit * logical.
#ifndef OGMD_VIRTUAL_PAD_H
#define OGMD_VIRTUAL_PAD_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    OGMD_VPAD_OPTIONS = 8,
    OGMD_VPAD_UP = 16,
    OGMD_VPAD_RIGHT = 32,
    OGMD_VPAD_DOWN = 64,
    OGMD_VPAD_LEFT = 128,
    OGMD_VPAD_L2 = 0x100,
    OGMD_VPAD_R2 = 0x200,
    OGMD_VPAD_L1 = 0x400,
    OGMD_VPAD_R1 = 0x800,
    OGMD_VPAD_TRIANGLE = 0x1000,
    OGMD_VPAD_CIRCLE = 0x2000,
    OGMD_VPAD_CROSS = 0x4000,
    OGMD_VPAD_SQUARE = 0x8000
};

enum {
    OGMD_VPAD_PAD = -1,
    OGMD_VPAD_LS = -2,
    OGMD_VPAD_RS = -3,
    OGMD_VPAD_MAX_POINTERS = 32
};

#define OGMD_VPAD_FACE_STEP 55.0f
#define OGMD_VPAD_STICK_TRAVEL 36.0f
#define OGMD_VPAD_CONTROL_COUNT 12
#define OGMD_VPAD_SCALE_MIN 0.6f
#define OGMD_VPAD_SCALE_MAX 1.6f

typedef void (*OgmdVirtualPadPublish)(void *user, int buttons, float lx, float ly, float rx,
                                      float ry, float l2, float r2);

typedef struct OgmdVirtualPad {
    int owners[OGMD_VPAD_MAX_POINTERS];
    int masks[OGMD_VPAD_MAX_POINTERS];
    float width, height, side, top, stick_y, center;
    float unit;
    float lx, ly, rx, ry;
    int buttons;

    // W3301: editable layout from Android 1.6 VirtualPad/PadEditor.  Defaults
    // are pos_x = pos_y = -1, sizes = 1, hidden = false, which is exactly the
    // original fixed layout.  pos_x/pos_y are normalised to the pad area.
    float dp;
    float pos_x[OGMD_VPAD_CONTROL_COUNT];
    float pos_y[OGMD_VPAD_CONTROL_COUNT];
    float sizes[OGMD_VPAD_CONTROL_COUNT];
    bool hidden[OGMD_VPAD_CONTROL_COUNT];
    unsigned revision;
} OgmdVirtualPad;

void ogmd_vpad_init(OgmdVirtualPad *pad);

// w, h: overlay size in points; density = UIKit display scale (e.g. 3.0),
// matching Android's density-independent geometry.
void ogmd_vpad_layout(OgmdVirtualPad *pad, float w, float h, float density);

float ogmd_vpad_x(const OgmdVirtualPad *pad, int control);
float ogmd_vpad_y(const OgmdVirtualPad *pad, int control);

// W3301: editable layout API (ports Android VirtualPad 1.6 PadEditor support).
// control is one of the OGMD_VPAD_* masks or PAD/LS/RS; index order matches
// Android CONTROLS: PAD, LS, RS, TRIANGLE, CIRCLE, CROSS, SQUARE, L2, L1, R1,
// R2, OPTIONS.  Unknown controls are ignored.
int ogmd_vpad_control_at(int index);
void ogmd_vpad_reset_layout(OgmdVirtualPad *pad);
float ogmd_vpad_scale(const OgmdVirtualPad *pad, int control);
bool ogmd_vpad_visible(const OgmdVirtualPad *pad, int control);
void ogmd_vpad_set_scale(OgmdVirtualPad *pad, int control, float value);
void ogmd_vpad_set_visible(OgmdVirtualPad *pad, int control, bool visible);
void ogmd_vpad_place(OgmdVirtualPad *pad, int control, float px, float py);
int ogmd_vpad_hit(const OgmdVirtualPad *pad, float px, float py);

// Layout string, identical in syntax to Android VirtualPad.encode(): "1" then
// twelve ";x,y,size,hidden" fields.  encode() returns the length (0 on a too
// small buffer); restore() returns false and resets to defaults on bad input.
size_t ogmd_vpad_encode(const OgmdVirtualPad *pad, char *out, size_t out_size);
bool ogmd_vpad_restore(OgmdVirtualPad *pad, const char *encoded);

// Capture on first contact.  A key cannot be acquired by sliding in from the
// gameplay area: down() is called only for the DOWN/POINTER_DOWN position.
void ogmd_vpad_down(OgmdVirtualPad *pad, int pointer_id, float px, float py);
void ogmd_vpad_move(OgmdVirtualPad *pad, int pointer_id, float px, float py);
void ogmd_vpad_up(OgmdVirtualPad *pad, int pointer_id);
void ogmd_vpad_clear(OgmdVirtualPad *pad);

// One coherent snapshot per event, including simultaneous chords.  Updates
// pad->buttons (so active() reflects the published state) and calls the sink
// with triggers derived from the L2/R2 button bits (1.0 or 0.0).
void ogmd_vpad_publish(OgmdVirtualPad *pad, OgmdVirtualPadPublish sink, void *user);

// True when a control is drawn as active for the current snapshot (UI drawing).
bool ogmd_vpad_active(const OgmdVirtualPad *pad, int control);

#ifdef __cplusplus
}
#endif

#endif // OGMD_VIRTUAL_PAD_H
