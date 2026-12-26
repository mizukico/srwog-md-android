// SPDX-License-Identifier: GPL-2.0-or-later
#include "ogmd_virtual_pad.h"

#include <math.h>
#include <string.h>

static const int kControls[] = {
    OGMD_VPAD_PAD,   OGMD_VPAD_LS,     OGMD_VPAD_RS,      OGMD_VPAD_TRIANGLE,
    OGMD_VPAD_CIRCLE, OGMD_VPAD_CROSS, OGMD_VPAD_SQUARE,  OGMD_VPAD_L2,
    OGMD_VPAD_L1,    OGMD_VPAD_R1,     OGMD_VPAD_R2,      OGMD_VPAD_OPTIONS,
};
#define CONTROL_COUNT ((int)(sizeof(kControls) / sizeof(kControls[0])))

void ogmd_vpad_init(OgmdVirtualPad *pad) {
    memset(pad, 0, sizeof(*pad));
    pad->buttons = 0;
}

void ogmd_vpad_layout(OgmdVirtualPad *pad, float w, float h, float density) {
    ogmd_vpad_clear(pad);
    // Reserve the whole 72dp wheel strip even when its handle is retracted.
    const float a = density * 1.15f;
    const float b = (w - 144.0f * density) / 620.0f;
    const float c = h / 390.0f;
    float u = a < b ? a : b;
    if (c < u) u = c;
    pad->unit = u > .1f ? u : .1f;
    pad->width = w / pad->unit;
    pad->height = h / pad->unit;
    const float dp = density / pad->unit;
    pad->side = 136.0f > (72.0f * dp + 92.0f) ? 136.0f : (72.0f * dp + 92.0f);
    // Keep the top status badges and the optional bottom toolbar usable.
    const float bottom = pad->height - 56.0f * dp;
    pad->stick_y = fminf(pad->height - 101.0f, bottom - 64.0f);
    pad->center = fminf(pad->height * .65f, bottom - OGMD_VPAD_FACE_STEP - 36.0f);
    pad->top = fmaxf(pad->height * .19f, 52.0f * dp + 28.0f);
}

float ogmd_vpad_x(const OgmdVirtualPad *pad, int control) {
    switch (control) {
    case OGMD_VPAD_PAD: return pad->side;
    case OGMD_VPAD_LS: return pad->side + 147.0f;
    case OGMD_VPAD_RS: return pad->width - pad->side - 147.0f;
    case OGMD_VPAD_CIRCLE: return pad->width - pad->side + OGMD_VPAD_FACE_STEP;
    case OGMD_VPAD_SQUARE: return pad->width - pad->side - OGMD_VPAD_FACE_STEP;
    case OGMD_VPAD_L2: return 78.0f;
    case OGMD_VPAD_L1: return 185.0f;
    case OGMD_VPAD_R1: return pad->width - 185.0f;
    case OGMD_VPAD_R2: return pad->width - 78.0f;
    case OGMD_VPAD_OPTIONS: return pad->width * .5f;
    default: return pad->width - pad->side;
    }
}

float ogmd_vpad_y(const OgmdVirtualPad *pad, int control) {
    switch (control) {
    case OGMD_VPAD_LS:
    case OGMD_VPAD_RS: return pad->stick_y;
    case OGMD_VPAD_TRIANGLE: return pad->center - OGMD_VPAD_FACE_STEP;
    case OGMD_VPAD_CROSS: return pad->center + OGMD_VPAD_FACE_STEP;
    case OGMD_VPAD_L1:
    case OGMD_VPAD_L2:
    case OGMD_VPAD_R1:
    case OGMD_VPAD_R2:
    case OGMD_VPAD_OPTIONS: return pad->top;
    default: return pad->center;
    }
}

static bool contains(int control, float dx, float dy) {
    switch (control) {
    case OGMD_VPAD_L1:
    case OGMD_VPAD_L2:
    case OGMD_VPAD_R1:
    case OGMD_VPAD_R2:
    case OGMD_VPAD_OPTIONS: return fabsf(dx) <= 50.0f && fabsf(dy) <= 28.0f;
    case OGMD_VPAD_PAD: return dx * dx + dy * dy <= 82.0f * 82.0f;
    case OGMD_VPAD_LS:
    case OGMD_VPAD_RS: return dx * dx + dy * dy <= 64.0f * 64.0f;
    default: return dx * dx + dy * dy <= 36.0f * 36.0f;
    }
}

void ogmd_vpad_down(OgmdVirtualPad *pad, int pointer_id, float px, float py) {
    if (pointer_id < 0 || pointer_id >= OGMD_VPAD_MAX_POINTERS || pad->unit == 0.0f) return;
    const float x = px / pad->unit, y = py / pad->unit;
    for (int i = 0; i < CONTROL_COUNT; ++i) {
        const int control = kControls[i];
        if (!contains(control, x - ogmd_vpad_x(pad, control), y - ogmd_vpad_y(pad, control)))
            continue;
        if (control < 0) {
            for (int j = 0; j < OGMD_VPAD_MAX_POINTERS; ++j)
                if (pad->owners[j] == control) return; // one finger per stick/pad
        }
        pad->owners[pointer_id] = control;
        ogmd_vpad_move(pad, pointer_id, px, py);
        return;
    }
}

void ogmd_vpad_move(OgmdVirtualPad *pad, int pointer_id, float px, float py) {
    if (pointer_id < 0 || pointer_id >= OGMD_VPAD_MAX_POINTERS) return;
    const int key = pad->owners[pointer_id];
    if (key == 0) return;
    const float dx = px / pad->unit - ogmd_vpad_x(pad, key);
    const float dy = py / pad->unit - ogmd_vpad_y(pad, key);
    if (key == OGMD_VPAD_LS || key == OGMD_VPAD_RS) {
        const float distance = hypotf(dx, dy);
        const float scale = distance < 7.0f
                                ? 0.0f
                                : fminf(1.0f, (distance - 7.0f) /
                                                 (OGMD_VPAD_STICK_TRAVEL - 7.0f)) /
                                      distance;
        if (key == OGMD_VPAD_LS) {
            pad->lx = dx * scale;
            pad->ly = dy * scale;
        } else {
            pad->rx = dx * scale;
            pad->ry = dy * scale;
        }
    } else if (key == OGMD_VPAD_PAD) {
        const float ax = fabsf(dx), ay = fabsf(dy);
        int mask = 0;
        if (ax >= 10.0f && ax > ay * .45f) mask |= dx < 0 ? OGMD_VPAD_LEFT : OGMD_VPAD_RIGHT;
        if (ay >= 10.0f && ay > ax * .45f) mask |= dy < 0 ? OGMD_VPAD_UP : OGMD_VPAD_DOWN;
        pad->masks[pointer_id] = mask;
    } else {
        pad->masks[pointer_id] = contains(key, dx, dy) ? key : 0;
    }
}

void ogmd_vpad_up(OgmdVirtualPad *pad, int pointer_id) {
    if (pointer_id < 0 || pointer_id >= OGMD_VPAD_MAX_POINTERS) return;
    if (pad->owners[pointer_id] == OGMD_VPAD_LS) pad->lx = pad->ly = 0.0f;
    if (pad->owners[pointer_id] == OGMD_VPAD_RS) pad->rx = pad->ry = 0.0f;
    pad->owners[pointer_id] = 0;
    pad->masks[pointer_id] = 0;
}

void ogmd_vpad_clear(OgmdVirtualPad *pad) {
    memset(pad->owners, 0, sizeof(pad->owners));
    memset(pad->masks, 0, sizeof(pad->masks));
    pad->buttons = 0;
    pad->lx = pad->ly = pad->rx = pad->ry = 0.0f;
}

void ogmd_vpad_publish(OgmdVirtualPad *pad, OgmdVirtualPadPublish sink, void *user) {
    int buttons = 0;
    for (int i = 0; i < OGMD_VPAD_MAX_POINTERS; ++i) buttons |= pad->masks[i];
    pad->buttons = buttons;
    if (sink)
        sink(user, buttons, pad->lx, pad->ly, pad->rx, pad->ry, (buttons & OGMD_VPAD_L2) ? 1.0f : 0.0f,
             (buttons & OGMD_VPAD_R2) ? 1.0f : 0.0f);
}

bool ogmd_vpad_active(const OgmdVirtualPad *pad, int control) {
    if (control == OGMD_VPAD_PAD)
        return (pad->buttons & (OGMD_VPAD_UP | OGMD_VPAD_RIGHT | OGMD_VPAD_DOWN | OGMD_VPAD_LEFT)) != 0;
    if (control == OGMD_VPAD_LS) return pad->lx != 0.0f || pad->ly != 0.0f;
    if (control == OGMD_VPAD_RS) return pad->rx != 0.0f || pad->ry != 0.0f;
    return (pad->buttons & control) != 0;
}
