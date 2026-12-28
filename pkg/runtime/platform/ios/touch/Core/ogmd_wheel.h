// SPDX-License-Identifier: GPL-2.0-or-later
//
// iOS port of the RadialCommandView geometry inside MainActivity.java
// (the "Mecha Iris" radial command wheel): 12 wings, 5 visible slots, scroll
// 0..7 with rubber-band overscroll.  Drawing and animations stay in UIKit;
// this file owns the exact numbers so hit targets and tests share one source.
#ifndef OGMD_WHEEL_H
#define OGMD_WHEEL_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    OGMD_WHEEL_WING_COUNT = 12,
    OGMD_WHEEL_VISIBLE_SLOTS = 5
};
#define OGMD_WHEEL_MAX_SCROLL 7.0f

// Wing indices, in the Android fireNode() order with the iOS-only FPS cap
// wing inserted directly after the display scale wing (index 7).  The
// Android original order is otherwise preserved: speed, skip, command,
// details, cycle unit, auto-skip, display scale, workshop, virtual pad.
// W3301 appends the Android 1.9 editable-layout and offline-manual wings;
// Android's quick-load (save shortcut) and return-to-launcher have no iOS
// counterpart and are intentionally not present.
typedef enum OgmdWheelAction {
    OGMD_WHEEL_SPEED = 0,       // 3-state speed: 1x -> smart -> 2x
    OGMD_WHEEL_SKIP_SCENE = 1,  // pulse R1|OPTIONS
    OGMD_WHEEL_COMMAND_LIST = 2, // pulse SQUARE
    OGMD_WHEEL_UNIT_DETAILS = 3, // pulse TRIANGLE
    OGMD_WHEEL_CYCLE_UNIT = 4,  // L1 on left half, R1 on right half
    OGMD_WHEEL_AUTO_SKIP = 5,   // toggle, panel stays open
    OGMD_WHEEL_DISPLAY_SCALE = 6, // cycle full -> smart -> 16:9, panel stays open
    OGMD_WHEEL_PRESENT_LIMIT = 7, // iOS: cycle original -> 60 -> 30, panel stays open
    OGMD_WHEEL_WORKSHOP = 8,    // toggle bottom dock, panel stays open
    OGMD_WHEEL_VIRTUAL_PAD = 9, // toggle optional pad, panel stays open
    OGMD_WHEEL_PAD_LAYOUT = 10, // W3301: editable virtual-pad layout
    OGMD_WHEEL_MANUAL = 11       // W3301: seven-chapter offline operation manual
} OgmdWheelAction;

typedef struct OgmdWheelFrame {
    float width, height, density;
    float hub_x, hub_y;
    float radius_x, radius_y;
} OgmdWheelFrame;

void ogmd_wheel_layout(OgmdWheelFrame *frame, float width, float height, float density);

float ogmd_wheel_slot_x(const OgmdWheelFrame *f, float slot);
float ogmd_wheel_slot_y(const OgmdWheelFrame *f, float slot);
float ogmd_wheel_slot_visibility(float slot);
float ogmd_wheel_wing_height(const OgmdWheelFrame *f);
float ogmd_wheel_wing_width(const OgmdWheelFrame *f);

// Frame-wide node/confirm-chip/hub hit tests at a given wheel_scroll (0..5).
int ogmd_wheel_hit_node(const OgmdWheelFrame *f, float wheel_scroll, float x, float y);
int ogmd_wheel_hit_confirm_chip(const OgmdWheelFrame *f, float x, float y);
bool ogmd_wheel_hit_hub(const OgmdWheelFrame *f, float x, float y);
// Wheel drag gesture starts only on the right fan zone; >12 dp vertical wins.
bool ogmd_wheel_in_fan_zone(const OgmdWheelFrame *f, float down_x);
float ogmd_wheel_scroll_for_drag(float down_scroll, float dy, float density);
float ogmd_wheel_snap_target(float wheel_scroll); // round clamped to 0..5
int ogmd_wheel_detent(float wheel_scroll);        // round clamped to 0..5

#ifdef __cplusplus
}
#endif

#endif // OGMD_WHEEL_H
