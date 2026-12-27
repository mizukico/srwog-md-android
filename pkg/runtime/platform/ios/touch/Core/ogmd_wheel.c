// SPDX-License-Identifier: GPL-2.0-or-later
#include "ogmd_wheel.h"

#include <float.h>
#include <math.h>

#define OGMD_PI 3.14159265358979323846f

_Static_assert(OGMD_WHEEL_WING_COUNT - OGMD_WHEEL_VISIBLE_SLOTS == (int)OGMD_WHEEL_MAX_SCROLL,
               "the last wing must be reachable with the final visible slot");

static float fmin3(float a, float b, float c) { return fminf(a, fminf(b, c)); }
static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
static float smoothstep01(float t) {
    t = clampf(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

void ogmd_wheel_layout(OgmdWheelFrame *f, float width, float height, float density) {
    f->width = width;
    f->height = height;
    f->density = density;
    // Fixed for every state: toggling the virtual pad never moves the wheel.
    f->hub_x = width - 44.0f * density;
    f->hub_y = height * .590f;
    f->radius_x = fminf(height * .44f, 188.0f * density);
    const float max_up = fmaxf(92.0f * density, f->hub_y - 92.0f * density);
    const float max_down = fmaxf(92.0f * density, height - f->hub_y - 40.0f * density);
    f->radius_y = fminf(fminf(max_up, max_down), 166.0f * density);
}

static float slot_angle(float slot) {
    // 248 deg (slot 0, upper-left) -> 180 deg (slot 2, mid-left) -> 112 deg (slot 4, lower-left).
    return (248.0f - 34.0f * slot) * (OGMD_PI / 180.0f);
}

float ogmd_wheel_slot_x(const OgmdWheelFrame *f, float slot) {
    const float ang = slot_angle(slot);
    // Smoothly matches the original +46dp inward inset near the top and bottom slots.
    const float edge_t = clampf(fabsf(slot - 2.0f) - 1.0f, 0.0f, 1.0f);
    const float extra_in = 46.0f * f->density * smoothstep01(edge_t);
    return f->hub_x + f->radius_x * cosf(ang) - extra_in;
}

float ogmd_wheel_slot_y(const OgmdWheelFrame *f, float slot) {
    return f->hub_y + f->radius_y * sinf(slot_angle(slot));
}

float ogmd_wheel_slot_visibility(float slot) {
    const float last = (float)(OGMD_WHEEL_VISIBLE_SLOTS - 1);
    if (slot >= 0.0f && slot <= last) return 1.0f;
    const float over = slot < 0.0f ? -slot : (slot - last);
    return fmaxf(0.0f, 1.0f - over / 0.82f);
}

float ogmd_wheel_wing_height(const OgmdWheelFrame *f) {
    return fminf(48.0f * f->density, f->radius_y * .325f);
}

float ogmd_wheel_wing_width(const OgmdWheelFrame *f) {
    return fmin3(164.0f * f->density, f->height * .44f, f->width * .36f);
}

int ogmd_wheel_hit_node(const OgmdWheelFrame *f, float wheel_scroll, float x, float y) {
    const float half_w = ogmd_wheel_wing_width(f) * .5f;
    const float half_h = 24.0f * f->density;
    int best = -1;
    float best_dist = FLT_MAX;
    for (int i = 0; i < OGMD_WHEEL_WING_COUNT; ++i) {
        const float slot = (float)i - wheel_scroll;
        if (ogmd_wheel_slot_visibility(slot) < 0.55f) continue;
        const float nx = ogmd_wheel_slot_x(f, slot), ny = ogmd_wheel_slot_y(f, slot);
        if (fabsf(x - nx) <= half_w && fabsf(y - ny) <= half_h) {
            const float d = fabsf(y - ny);
            if (d < best_dist) {
                best_dist = d;
                best = i;
            }
        }
    }
    return best;
}

int ogmd_wheel_hit_confirm_chip(const OgmdWheelFrame *f, float x, float y) {
    const float ey = f->hub_y;
    for (int i = 0; i < 2; ++i) {
        const float ex = f->hub_x - (i == 0 ? 136.0f : 28.0f) * f->density;
        if (fabsf(x - ex) <= 50.0f * f->density && fabsf(y - ey) <= 24.0f * f->density) return i;
    }
    return -1;
}

bool ogmd_wheel_hit_hub(const OgmdWheelFrame *f, float x, float y) {
    return hypotf(x - f->hub_x, y - f->hub_y) <= 36.0f * f->density;
}

bool ogmd_wheel_in_fan_zone(const OgmdWheelFrame *f, float down_x) {
    return down_x >= f->hub_x - f->radius_x - 100.0f * f->density;
}

float ogmd_wheel_scroll_for_drag(float down_scroll, float dy, float density) {
    const float raw = down_scroll - dy / (62.0f * density);
    // Soft rubber-band resistance beyond [0, MAX_SCROLL].
    if (raw < 0.0f) {
        const float v = raw * 0.30f;
        return v < -0.35f ? -0.35f : v;
    }
    if (raw > OGMD_WHEEL_MAX_SCROLL) {
        const float v = OGMD_WHEEL_MAX_SCROLL + (raw - OGMD_WHEEL_MAX_SCROLL) * 0.30f;
        return v > OGMD_WHEEL_MAX_SCROLL + 0.35f ? OGMD_WHEEL_MAX_SCROLL + 0.35f : v;
    }
    return raw;
}

static int round_java(float v) { return (int)floorf(v + 0.5f); }

int ogmd_wheel_detent(float wheel_scroll) {
    int d = round_java(wheel_scroll);
    if (d < 0) d = 0;
    if (d > (int)OGMD_WHEEL_MAX_SCROLL) d = (int)OGMD_WHEEL_MAX_SCROLL;
    return d;
}

float ogmd_wheel_snap_target(float wheel_scroll) { return (float)ogmd_wheel_detent(wheel_scroll); }
