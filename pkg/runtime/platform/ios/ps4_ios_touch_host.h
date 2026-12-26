// SPDX-License-Identifier: GPL-2.0-or-later
//
// C entry points of the iOS touch host (pkg/runtime/platform/ios/touch).
// ps4_ios_app.m attaches the UIKit overlay; the Metal presenter and the guest
// runtime report presentation/surface state and read the provisional scene.
#ifndef PS4_IOS_TOUCH_HOST_H
#define PS4_IOS_TOUCH_HOST_H

#include <stdint.h>

#ifdef __OBJC__
@class UIView;
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __OBJC__
// Main thread, once: create OGMDTouchOverlayView on the root view.  The view
// stays above the Metal view (which is inserted at index 0) and receives all
// UIKit touches.  Also enables the interactive save-dialog picker backend.
void ps4_ios_touch_host_attach(UIView *rootView);
#endif

// External scene override: 0 = hidden/title/movie, 1 = map/menu, 2 = battle.
// Setting it disables the provisional guest-memory hint poller for the rest of
// the process (an engine classifier can take over through this function).
// Safe to call from any thread.
void ps4_ios_touch_host_set_scene_state(int state);
int ps4_ios_touch_host_scene_state(void);

// Surface freshness: YES only after a present produced a valid drawable while
// the scene is active.  The Metal presenter calls the presented/lost pair.
void ps4_ios_touch_host_set_surface_fresh(int fresh);
void ps4_ios_touch_host_presented(void);
void ps4_ios_touch_host_surface_lost(void);

#ifdef __cplusplus
}
#endif

#endif // PS4_IOS_TOUCH_HOST_H
