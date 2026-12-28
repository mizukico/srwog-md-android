// SPDX-License-Identifier: GPL-2.0-or-later
#include "ogmd_virtual_pad.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const int kControls[] = {
    OGMD_VPAD_PAD,   OGMD_VPAD_LS,     OGMD_VPAD_RS,      OGMD_VPAD_TRIANGLE,
    OGMD_VPAD_CIRCLE, OGMD_VPAD_CROSS, OGMD_VPAD_SQUARE,  OGMD_VPAD_L2,
    OGMD_VPAD_L1,    OGMD_VPAD_R1,     OGMD_VPAD_R2,      OGMD_VPAD_OPTIONS,
};
#define CONTROL_COUNT ((int)(sizeof(kControls) / sizeof(kControls[0])))

static int vpad_index(int control) {
    for (int i = 0; i < CONTROL_COUNT; ++i)
        if (kControls[i] == control) return i;
    return -1;
}

static float vpad_clamp(float value, float lo, float hi) {
    if (value > hi) value = hi;
    if (value < lo) value = lo;
    return value;
}

static float vpad_default_x(const OgmdVirtualPad *pad, int control) {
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

static float vpad_default_y(const OgmdVirtualPad *pad, int control) {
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

// Android VirtualPad.extent(): the half-size used to keep an edited control
// completely on-screen.  PAD/LS/RS/face buttons are square; shoulders and
// OPTIONS are wide rectangles (vertical 28, horizontal 50).
static float vpad_extent(int control, bool vertical) {
    if (control == OGMD_VPAD_PAD) return 82.0f;
    if (control < 0) return 66.0f;
    if (control >= OGMD_VPAD_TRIANGLE) return 36.0f;
    return vertical ? 28.0f : 50.0f;
}

void ogmd_vpad_reset_layout(OgmdVirtualPad *pad) {
    if (!pad) return;
    for (int i = 0; i < OGMD_VPAD_CONTROL_COUNT; ++i) {
        pad->pos_x[i] = -1.0f;
        pad->pos_y[i] = -1.0f;
        pad->sizes[i] = 1.0f;
        pad->hidden[i] = false;
    }
    pad->revision++;
}

void ogmd_vpad_init(OgmdVirtualPad *pad) {
    memset(pad, 0, sizeof(*pad));
    pad->buttons = 0;
    ogmd_vpad_reset_layout(pad);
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
    pad->dp = dp;
    pad->side = 136.0f > (72.0f * dp + 92.0f) ? 136.0f : (72.0f * dp + 92.0f);
    // Keep the top status badges and the optional bottom toolbar usable.
    const float bottom = pad->height - 56.0f * dp;
    pad->stick_y = fminf(pad->height - 101.0f, bottom - 64.0f);
    pad->center = fminf(pad->height * .65f, bottom - OGMD_VPAD_FACE_STEP - 36.0f);
    pad->top = fmaxf(pad->height * .19f, 52.0f * dp + 28.0f);
}

int ogmd_vpad_control_at(int index) {
    return index >= 0 && index < CONTROL_COUNT ? kControls[index] : 0;
}

float ogmd_vpad_scale(const OgmdVirtualPad *pad, int control) {
    const int i = vpad_index(control);
    return pad && i >= 0 ? pad->sizes[i] : 1.0f;
}

bool ogmd_vpad_visible(const OgmdVirtualPad *pad, int control) {
    const int i = vpad_index(control);
    return pad && i >= 0 ? !pad->hidden[i] : false;
}

void ogmd_vpad_set_scale(OgmdVirtualPad *pad, int control, float value) {
    const int i = vpad_index(control);
    if (!pad || i < 0) return;
    pad->sizes[i] = vpad_clamp(value, OGMD_VPAD_SCALE_MIN, OGMD_VPAD_SCALE_MAX);
    pad->revision++;
}

void ogmd_vpad_set_visible(OgmdVirtualPad *pad, int control, bool visible) {
    const int i = vpad_index(control);
    if (!pad || i < 0) return;
    pad->hidden[i] = !visible;
    pad->revision++;
}

float ogmd_vpad_x(const OgmdVirtualPad *pad, int control) {
    const int i = vpad_index(control);
    if (!pad || i < 0) return 0.0f;
    const float x = pad->pos_x[i], scale = pad->sizes[i];
    const float base = x < 0.0f ? vpad_default_x(pad, control) : pad->width * x;
    // Match Android: untouched controls (pos -1, size 1) keep the exact
    // original default geometry without the edited-layout edge clamp.
    if (x < 0.0f && scale == 1.0f) return base;
    const float extent = vpad_extent(control, false) * scale;
    const float hi = pad->width - 72.0f * pad->dp - extent;
    return vpad_clamp(base, extent, hi);
}

float ogmd_vpad_y(const OgmdVirtualPad *pad, int control) {
    const int i = vpad_index(control);
    if (!pad || i < 0) return 0.0f;
    const float y = pad->pos_y[i], scale = pad->sizes[i];
    const float base = y < 0.0f ? vpad_default_y(pad, control) : pad->height * y;
    if (y < 0.0f && scale == 1.0f) return base;
    const float extent = vpad_extent(control, true) * scale;
    const float hi = pad->height - 54.0f * pad->dp - extent;
    return vpad_clamp(base, 52.0f * pad->dp + extent, hi);
}

void ogmd_vpad_place(OgmdVirtualPad *pad, int control, float px, float py) {
    const int i = vpad_index(control);
    if (!pad || i < 0 || pad->unit <= 0.0f || pad->width <= 0.0f || pad->height <= 0.0f) return;
    float x = px / pad->unit / pad->width;
    float y = py / pad->unit / pad->height;
    if (x < 0.0f) x = 0.0f;
    if (x > 1.0f) x = 1.0f;
    if (y < 0.0f) y = 0.0f;
    if (y > 1.0f) y = 1.0f;
    pad->pos_x[i] = x;
    pad->pos_y[i] = y;
    pad->revision++;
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

int ogmd_vpad_hit(const OgmdVirtualPad *pad, float px, float py) {
    if (!pad || pad->unit <= 0.0f) return 0;
    int match = 0;
    float best = FLT_MAX;
    for (int i = 0; i < CONTROL_COUNT; ++i) {
        const int control = kControls[i];
        if (pad->hidden[i]) continue;
        const float scale = pad->sizes[i];
        const float dx = (px / pad->unit - ogmd_vpad_x(pad, control)) / scale;
        const float dy = (py / pad->unit - ogmd_vpad_y(pad, control)) / scale;
        const float distance = dx * dx + dy * dy;
        if (distance < best && contains(control, dx, dy)) {
            best = distance;
            match = control;
        }
    }
    return match;
}

size_t ogmd_vpad_encode(const OgmdVirtualPad *pad, char *out, size_t out_size) {
    if (!pad || !out || out_size == 0) return 0;
    int n = snprintf(out, out_size, "1");
    if (n < 1 || (size_t)n >= out_size) {
        out[0] = 0;
        return 0;
    }
    size_t used = (size_t)n;
    for (int i = 0; i < CONTROL_COUNT; ++i) {
        n = snprintf(out + used, out_size - used, ";%.7g,%.7g,%.7g,%d", (double)pad->pos_x[i],
                     (double)pad->pos_y[i], (double)pad->sizes[i], pad->hidden[i] ? 1 : 0);
        if (n < 1 || used + (size_t)n >= out_size) {
            out[0] = 0;
            return 0;
        }
        used += (size_t)n;
    }
    return used;
}

bool ogmd_vpad_restore(OgmdVirtualPad *pad, const char *encoded) {
    if (!pad) return false;
    ogmd_vpad_reset_layout(pad);
    if (!encoded || !encoded[0]) return true;
    float px[OGMD_VPAD_CONTROL_COUNT], py[OGMD_VPAD_CONTROL_COUNT];
    float sizes[OGMD_VPAD_CONTROL_COUNT];
    bool hidden[OGMD_VPAD_CONTROL_COUNT];
    const char *p = encoded;
    if (p[0] != '1' || p[1] != ';') return false;
    p += 2;
    for (int i = 0; i < CONTROL_COUNT; ++i) {
        char *end = NULL;
        float x = strtof(p, &end);
        if (end == p || *end != ',') return false;
        p = end + 1;
        float y = strtof(p, &end);
        if (end == p || *end != ',') return false;
        p = end + 1;
        float s = strtof(p, &end);
        if (end == p || *end != ',') return false;
        p = end + 1;
        long h = strtol(p, &end, 10);
        if (end == p) return false;
        const bool last = i == CONTROL_COUNT - 1;
        if ((last && *end != '\0') || (!last && *end != ';')) return false;
        const bool xy_valid = (x == -1.0f && y == -1.0f) ||
                              (isfinite(x) && isfinite(y) && x >= 0.0f && x <= 1.0f &&
                               y >= 0.0f && y <= 1.0f);
        if (!xy_valid || !isfinite(s) || s < OGMD_VPAD_SCALE_MIN || s > OGMD_VPAD_SCALE_MAX ||
            (h != 0 && h != 1))
            return false;
        px[i] = x;
        py[i] = y;
        sizes[i] = s;
        hidden[i] = h != 0;
        p = end + (last ? 0 : 1);
    }
    for (int i = 0; i < CONTROL_COUNT; ++i) {
        pad->pos_x[i] = px[i];
        pad->pos_y[i] = py[i];
        pad->sizes[i] = sizes[i];
        pad->hidden[i] = hidden[i];
    }
    pad->revision++;
    return true;
}

void ogmd_vpad_down(OgmdVirtualPad *pad, int pointer_id, float px, float py) {
    if (!pad || pointer_id < 0 || pointer_id >= OGMD_VPAD_MAX_POINTERS || pad->unit == 0.0f) return;
    const int control = ogmd_vpad_hit(pad, px, py);
    if (control == 0) return;
    if (control < 0) {
        for (int j = 0; j < OGMD_VPAD_MAX_POINTERS; ++j)
            if (pad->owners[j] == control) return; // one finger per stick/pad
    }
    pad->owners[pointer_id] = control;
    ogmd_vpad_move(pad, pointer_id, px, py);
}

void ogmd_vpad_move(OgmdVirtualPad *pad, int pointer_id, float px, float py) {
    if (!pad || pointer_id < 0 || pointer_id >= OGMD_VPAD_MAX_POINTERS) return;
    const int key = pad->owners[pointer_id];
    if (key == 0) return;
    const float scale_key = ogmd_vpad_scale(pad, key);
    const float dx = (px / pad->unit - ogmd_vpad_x(pad, key)) / scale_key;
    const float dy = (py / pad->unit - ogmd_vpad_y(pad, key)) / scale_key;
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
    if (!pad || pointer_id < 0 || pointer_id >= OGMD_VPAD_MAX_POINTERS) return;
    if (pad->owners[pointer_id] == OGMD_VPAD_LS) pad->lx = pad->ly = 0.0f;
    if (pad->owners[pointer_id] == OGMD_VPAD_RS) pad->rx = pad->ry = 0.0f;
    pad->owners[pointer_id] = 0;
    pad->masks[pointer_id] = 0;
}

void ogmd_vpad_clear(OgmdVirtualPad *pad) {
    if (!pad) return;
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
