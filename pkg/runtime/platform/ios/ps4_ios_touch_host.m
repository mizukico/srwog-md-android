// SPDX-License-Identifier: GPL-2.0-or-later
//
// UIKit host for the iOS touch overlay (pkg/runtime/platform/ios/touch/UI).
//
// ps4_ios_app.m calls ps4_ios_touch_host_attach() after the root view exists
// and before the guest thread starts.  The Metal presenter calls the
// presented/lost functions with the drawable lifecycle; the overlay's own
// root read hook (ogmd_ios_input.c) keeps the direct-touch viewport revision
// and a provisional scene hint up to date.  Until the engine grows a real
// scene classifier, the hint (guest-memory state that the resolver itself can
// act on: intermission root menu, open command/unit menu, or a neutral map
// with a readable half-tile cursor and invertible view-projection) is polled
// at 5 Hz with 3-sample hysteresis and published to -[setSceneState:].
//
// Known I2 limits (see docs/触屏模块设计.md §13 and the I2 report):
//   * no Metal frame sampler yet: pixel-classified menus are not available,
//     single taps use the guest-memory direct-touch path or fall back to CIRCLE;
//   * the presenter only fits the frame (16:9 letterbox), so the overlay starts
//     in that display-scale mode; the scale wheel logs a mode change but the
//     presenter does not stretch/smart-crop yet;
//   * scene hint is conservative and provisional, not the Android draw-metric
//     classifier: battle/video scenes can only be marked 0 by external
//     ps4_ios_touch_host_set_scene_state() until that classifier lands.
#import <UIKit/UIKit.h>

#import "ps4_ios_touch_host.h"
#import "OGMDTouchOverlayView.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#include "ogmd_direct_touch.h"
#include "ogmd_viewport.h"
#include "ps4_ios_probe.h"
#include "ps4_vblank_clock.h"

extern void ps4_ios_enable_save_picker(void);

@interface PS4IOSTouchHost : NSObject <OGMDTouchOverlayViewDelegate>
- (void)attachToRootView:(UIView *)rootView;
- (void)sceneTick;
- (void)applyScene:(int)state;
- (void)setSurfaceFreshOnMain:(BOOL)fresh;
@end

static PS4IOSTouchHost *g_touch_host = nil;
static OGMDTouchOverlayView *g_touch_overlay = nil;
static NSTimer *g_touch_scene_timer = nil;
static int g_touch_scene_published = 0;
static int g_touch_scene_candidate = 0;
static int g_touch_scene_candidate_count = 0;
static BOOL g_touch_scene_manual = NO;
static _Atomic int g_touch_scene_atomic = 0;
static _Atomic int g_touch_surface_fresh = 0;

@implementation PS4IOSTouchHost

- (void)attachToRootView:(UIView *)rootView {
    if (g_touch_overlay != nil || rootView == nil) return;
    ps4_ios_probe_stage("touch_host_attach");

    OGMDTouchOverlayView *overlay = [[OGMDTouchOverlayView alloc] initWithFrame:rootView.bounds];
    overlay.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    overlay.delegate = self;
    __weak PS4IOSTouchHost *weakSelf = self;
    overlay.speedMultiplierHandler = ^(NSInteger multiplier) {
        (void)weakSelf;
        ps4_vblank_set_speed((uint32_t)(multiplier >= 2 ? 2 : 1));
        ps4_ios_probe_log("touch speed multiplier=%ld", (long)multiplier);
    };
    overlay.displayScaleHandler = ^(NSInteger mode) {
        (void)weakSelf;
        // The I2 presenter presents an aspect-preserving fitted frame only.
        ps4_ios_probe_log("touch display_scale_mode=%ld (presenter Fit in I2)", (long)mode);
    };
    // I2: no Metal 384x216 readback sampler yet; taps use guest direct touch.
    overlay.frameSampler = nil;
    overlay.surfaceFresh = NO;
    // The presenter draws the frame centred at its native aspect (Fit 16:9).
    // Keep the overlay's sampling/label geometry on the same mode.
    overlay.displayScaleMode = OGMD_SCALE_FIT_16X9;
    [rootView addSubview:overlay];
    [overlay setSceneState:0];

    g_touch_overlay = overlay;
    ps4_ios_enable_save_picker();
    g_touch_scene_timer = [NSTimer timerWithTimeInterval:0.2
                                                  target:self
                                                selector:@selector(sceneTick)
                                                userInfo:nil
                                                 repeats:YES];
    [[NSRunLoop mainRunLoop] addTimer:g_touch_scene_timer forMode:NSRunLoopCommonModes];

    ps4_ios_probe_log("touch_host attached bounds=%.1fx%.1f scale=%.2f fit=16:9 sampler=0",
                      rootView.bounds.size.width, rootView.bounds.size.height,
                      UIScreen.mainScreen.scale);
}

- (void)applyScene:(int)state {
    if (g_touch_overlay == nil) return;
    if (g_touch_scene_published == state) return;
    g_touch_scene_published = state;
    atomic_store_explicit(&g_touch_scene_atomic, state, memory_order_relaxed);
    [g_touch_overlay setSceneState:(NSInteger)state];
    ps4_ios_probe_log("touch scene=%d", state);
}

- (void)sceneTick {
    if (g_touch_overlay == nil || g_touch_scene_manual) return;
    const int hint = ogmd_direct_touch_scene_hint();
    if (hint == g_touch_scene_published) {
        g_touch_scene_candidate = hint;
        g_touch_scene_candidate_count = 0;
        return;
    }
    if (hint != g_touch_scene_candidate) {
        g_touch_scene_candidate = hint;
        g_touch_scene_candidate_count = 1;
        return;
    }
    g_touch_scene_candidate_count++;
    if (g_touch_scene_candidate_count >= 3) {
        [self applyScene:hint];
        g_touch_scene_candidate_count = 0;
    }
}

- (void)setSurfaceFreshOnMain:(BOOL)fresh {
    if (g_touch_overlay == nil) return;
    if (g_touch_overlay.isSurfaceFresh == fresh) return;
    g_touch_overlay.surfaceFresh = fresh;
    ps4_ios_probe_log("touch surface_fresh=%d", fresh ? 1 : 0);
}

- (void)touchOverlayDidRequestExit:(OGMDTouchOverlayView *)overlay {
    (void)overlay;
    ps4_ios_probe_stage("touch_exit_confirmed");
    fprintf(stderr, "[ios-touch] exit confirmed on the wheel hub\n");
    exit(0);
}

- (void)touchOverlayDidRequestBackground:(OGMDTouchOverlayView *)overlay {
    (void)overlay;
    // iOS gives no public "background this app now" call; leave it to the user.
    ps4_ios_probe_stage("touch_background_requested");
    fprintf(stderr, "[ios-touch] background request (host does not suspend the app)\n");
}

@end

static void ps4_ios_touch_on_main(dispatch_block_t block) {
    if ([NSThread isMainThread]) block();
    else dispatch_async(dispatch_get_main_queue(), block);
}

void ps4_ios_touch_host_attach(UIView *rootView) {
    ps4_ios_touch_on_main(^{
        if (g_touch_host == nil) g_touch_host = [[PS4IOSTouchHost alloc] init];
        [g_touch_host attachToRootView:rootView];
    });
}

void ps4_ios_touch_host_set_scene_state(int state) {
    if (state < 0) state = 0;
    if (state > 2) state = 2;
    ps4_ios_touch_on_main(^{
        g_touch_scene_manual = YES;
        g_touch_scene_candidate = state;
        g_touch_scene_candidate_count = 0;
        if (g_touch_overlay != nil) {
            g_touch_scene_published = state;
            atomic_store_explicit(&g_touch_scene_atomic, state, memory_order_relaxed);
            [g_touch_overlay setSceneState:(NSInteger)state];
            ps4_ios_probe_log("touch scene=%d (external)", state);
        }
    });
}

int ps4_ios_touch_host_scene_state(void) {
    return atomic_load_explicit(&g_touch_scene_atomic, memory_order_relaxed);
}

void ps4_ios_touch_host_set_surface_fresh(int fresh) {
    const int value = fresh ? 1 : 0;
    if (atomic_exchange_explicit(&g_touch_surface_fresh, value, memory_order_acq_rel) == value)
        return;
    ps4_ios_touch_on_main(^{
        if (g_touch_host != nil) [g_touch_host setSurfaceFreshOnMain:value != 0];
    });
}

void ps4_ios_touch_host_presented(void) {
    ps4_ios_touch_host_set_surface_fresh(1);
}

void ps4_ios_touch_host_surface_lost(void) {
    ps4_ios_touch_host_set_surface_fresh(0);
}
