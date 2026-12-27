// SPDX-License-Identifier: GPL-2.0-or-later
//
// UIKit host for the iOS touch overlay (pkg/runtime/platform/ios/touch/UI).
//
// ps4_ios_app.m calls ps4_ios_touch_host_attach() after the root view exists
// and before the guest thread starts.  The Metal presenter calls the
// presented/lost functions with the drawable lifecycle; the overlay's own
// root read hook (ogmd_ios_input.c) keeps the direct-touch viewport revision up
// to date.
//
// W3076 wiring:
//   * the GNM/Metal draw-metric scene classifier (ogmd_scene.c, Android
//     m1c_host.cpp thresholds) pushes 0/1/2 through set_scene_state; the first
//     flip announces it as the owner and the provisional guest-memory hint
//     poller (5 Hz, 3-sample hysteresis) stops.  The hint stays as a fallback
//     only until that first flip;
//   * frameSampler is ps4_metal_screen_sample_frame: an on-demand 384x216 RGBA8
//     sample of the game picture alone (W3102: the complete picture mapped once
//     onto the complete sample, no bars), called back on the main thread with
//     the sampled frame's presented viewport/revision after the GPU finished;
//   * displayScaleHandler sets the presenter's Stretch/Smart/Fit16x9 mode (the
//     overlay's persisted value, Android default Stretch) so the next frame is
//     blitted and published in that rectangle.
#import <UIKit/UIKit.h>

#import "ps4_ios_touch_host.h"
#import "OGMDTouchOverlayView.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#include "ogmd_direct_touch.h"
#include "ogmd_viewport.h"
#include "ps4_ios_probe.h"
#include "ps4_metal_screen.h"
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
        // Hot display scale in the Metal presenter: the next frame is blitted
        // into the new rectangle (Stretch / Smart / Fit16x9) and publishes it.
        ps4_metal_screen_set_display_scale((int)mode);
        ps4_ios_probe_log("touch display_scale_mode=%ld", (long)mode);
    };
    // W3203: wing 7 (directly below display scale) is the runtime guest
    // flip-rate limit, not a presentation-only cap.  The core setter maps
    // 60 -> flip-rate override 0, 30 -> override 1, 0 -> no override and
    // returns 0/-1; report the accepted effective wheel value (0/30/60)
    // back so only an accepted value is shown and persisted.  Seed it with
    // the core's startup value: persisted moon_present_limit_fps or a valid
    // PS4_GNM_FORCE_FLIP_RATE diagnostic override (override 2 / 20 Hz has no
    // wheel state and reads back as 0 without crashing).
    overlay.presentLimitHandler = ^NSInteger(NSInteger fps) {
        (void)weakSelf;
        const int rc = ps4_metal_screen_set_runtime_limit_fps((int)fps);
        const int accepted = rc == 0 ? ps4_metal_screen_runtime_limit_fps() : -1;
        ps4_ios_probe_log("touch runtime_limit request=%ld rc=%d accepted=%d", (long)fps, rc, accepted);
        return (NSInteger)accepted;
    };
    overlay.presentLimitFPS = (NSInteger)ps4_metal_screen_runtime_limit_fps();
    ps4_ios_probe_log("touch runtime_limit effective=%ld", (long)overlay.presentLimitFPS);
    // On-demand 384x216 RGBA8 sample of the game picture the game just
    // presented (content only, W3102: full picture mapped once onto the full
    // sample, no bars, no overlay).  Only a tap that needs pixel classification
    // asks for it; completion is on the main thread with that frame's viewport.
    overlay.frameSampler = ^(void (^completion)(const uint8_t *rgba, int width, int height,
                                                OgmdPresentedViewport viewport,
                                                uint64_t viewportRevision)) {
        ps4_metal_screen_sample_frame(completion);
    };
    overlay.surfaceFresh = NO;
    // The overlay loaded the persisted mode (Android default Stretch = 0 when
    // no value was ever stored).  Its handler pushes it to the presenter when
    // the view joins the window; push once more here because attach runs
    // before the first didMoveToWindow.
    ps4_metal_screen_set_display_scale((int)overlay.displayScaleMode);
    [rootView addSubview:overlay];
    {
        // The GNM/Metal scene classifier may already have published a state
        // before the root view existed (first flip happens during boot).
        const int initial = atomic_load_explicit(&g_touch_scene_atomic, memory_order_relaxed);
        g_touch_scene_published = initial;
        [overlay setSceneState:(NSInteger)initial];
    }

    g_touch_overlay = overlay;
    ps4_ios_enable_save_picker();
    g_touch_scene_timer = [NSTimer timerWithTimeInterval:0.2
                                                  target:self
                                                selector:@selector(sceneTick)
                                                userInfo:nil
                                                 repeats:YES];
    [[NSRunLoop mainRunLoop] addTimer:g_touch_scene_timer forMode:NSRunLoopCommonModes];

    ps4_ios_probe_log("touch_host attached bounds=%.1fx%.1f scale=%.2f display_scale=%ld sampler=1",
                      rootView.bounds.size.width, rootView.bounds.size.height,
                      UIScreen.mainScreen.scale, (long)overlay.displayScaleMode);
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
