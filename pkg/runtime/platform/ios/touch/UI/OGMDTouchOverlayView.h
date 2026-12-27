// SPDX-License-Identifier: GPL-2.0-or-later
//
// Full-screen UIKit overlay for the CUSA04712 iOS touch experience.
//
// It is the iOS counterpart of Android's MainActivity overlay stack plus
// TacticalInput/TouchTarget/TapSequence/FloatingStick/VirtualPadView/
// RadialCommandView/SavePicker/AndroidGamepad.  Interaction logic lives here;
// all pixel/gesture arithmetic calls the host-tested C core in ../Core.
//
// Usage (main thread):
//   OGMDTouchOverlayView *touch = [[OGMDTouchOverlayView alloc] initWithFrame:hostView.bounds];
//   touch.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
//   touch.delegate = self;
//   touch.speedMultiplierHandler = ^(NSInteger mult) { ps4_vblank_set_speed((uint32_t)mult); };
//   touch.displayScaleHandler = ^(NSInteger mode) { /* Metal presenter scale, then publish viewport */ };
//   touch.frameSampler = ^(void (^done)(const uint8_t *, int, int, OgmdPresentedViewport, uint64_t)) {
//       /* 384x216 RGBA8 game-content sample + the presented rect of that frame */ };
//   [hostView addSubview:touch];
//   [touch setSceneState:scene];  // from the engine's scene classifier (0/1/2)
//   touch.surfaceFresh = YES;     // NO when the drawable is lost
//
// The view is the single touch target of the app: DO NOT add it below controls
// and do not put another interactive view above it.  It stays in the hierarchy
// (alpha 0) while a physical controller drives the game so that the first touch
// can wake the overlay, exactly like Android's Activity.dispatchTouchEvent.
#ifndef OGMD_TOUCH_OVERLAY_VIEW_H
#define OGMD_TOUCH_OVERLAY_VIEW_H

#import <UIKit/UIKit.h>
#include <stdint.h>
#include "ogmd_viewport.h"

NS_ASSUME_NONNULL_BEGIN

@class OGMDTouchOverlayView;

@protocol OGMDTouchOverlayViewDelegate <NSObject>
@optional
// "退出遊戲" confirmed on the wheel hub long press. Host decides how to quit
// (iOS forbids an app from exiting itself in normal App Store apps).
- (void)touchOverlayDidRequestExit:(OGMDTouchOverlayView *)overlay;
@end

@interface OGMDTouchOverlayView : UIView

@property (nonatomic, weak, nullable) id<OGMDTouchOverlayViewDelegate> delegate;

// 0 = hidden/logos/movies/title/mode select, 1 = gameplay map, 2 = 3D battle.
// Main thread.  Triggers the same anchor/beacon/coach/badge/auto-skip updates
// as Android's scenePollTask -> onSceneStateChanged.
- (void)setSceneState:(NSInteger)sceneState;
@property (nonatomic, assign, readonly) NSInteger sceneState;

// Host lifecycle: set NO as soon as the Metal drawable is lost, YES when a new
// presentable surface exists.  Direct touch is disabled while stale.
@property (nonatomic, assign, getter=isSurfaceFresh) BOOL surfaceFresh;

// Display scale: 0 = full-bleed stretch, 1 = smart (max 12% distortion),
// 2 = native 16:9.  Persisted in NSUserDefaults; also pushed to the handler.
@property (nonatomic, assign) NSInteger displayScaleMode;
@property (nonatomic, copy, nullable) void (^displayScaleHandler)(NSInteger mode);

// W3203: runtime guest flip-rate limit wing of the radial command wheel,
// directly below the display-scale wing: 0 = original, 60 or 30 (never 45).
// The property name is kept from W3134, but 60 now forces guest flip-rate
// override 0 (60 Hz) and 30 forces override 1 (30 Hz); original clears the
// override.  The host seeds presentLimitFPS with
// ps4_metal_screen_runtime_limit_fps() after attach, so persisted
// "moon_present_limit_fps" and a diagnostic PS4_GNM_FORCE_FLIP_RATE override
// are reflected (override 2 / 20 Hz has no wheel state and degrades to 0
// without crashing).  A wing hit cycles 0 -> 60 -> 30 -> 0 and keeps the
// wheel open; it calls presentLimitHandler with the requested value and
// expects the value the core accepted back (0/30/60), or -1 when the core
// rejected it.  The overlay persists only the accepted value to
// NSUserDefaults "moon_present_limit_fps" (the legacy key name is kept); on
// rejection it keeps the previous state and logs.  The value survives
// background/foreground.  Assigning presentLimitFPS itself only refreshes the
// wing label, never persists.
@property (nonatomic, assign) NSInteger presentLimitFPS;
@property (nonatomic, copy, nullable) NSInteger (^presentLimitHandler)(NSInteger fps);

// Applied vertical/clock multiplier for the runtime: 1 or 2.  Called at start
// and whenever speed mode or the scene classification changes it.
@property (nonatomic, copy, nullable) void (^speedMultiplierHandler)(NSInteger multiplier);

// Optional: 384x216 RGBA8 (row-major, top-left first) sample of the last
// presented GAME content, no letterbox bars, no overlay (W3102: the complete
// picture is mapped once onto the complete sample).  Call `completion` on the
// main thread.  `viewport`/`viewportRevision` are the presented rectangle and
// revision of the exact frame the sample came from (map taps with them).
// If nil, single-finger taps fall back to the guest-memory direct-touch path
// only (no pixel menu classifier, no long-press dialogue probe).
@property (nonatomic, copy, nullable) void (^frameSampler)(
    void (^completion)(const uint8_t *_Nullable rgba, int width, int height,
                       OgmdPresentedViewport viewport, uint64_t viewportRevision));

// Optional explicit background/foreground calls; the view also listens to the
// UIApplication notifications itself, so calling these is not required.
- (void)applicationDidEnterBackground;
- (void)applicationWillEnterForeground;

// Physical controller takeover / release.  Called by the internal GameController
// bridge on new controller activity and on last-controller disconnect.
- (void)setGamepadActive:(BOOL)active;
@property (nonatomic, assign, readonly, getter=isGamepadActive) BOOL gamepadActive;

@property (nonatomic, assign, readonly) BOOL isVirtualPadEnabled;

// Polls the native save dialog bridge once; normally a 200 ms timer does this
// internally.  Safe to call at any time on the main thread.
- (void)reloadSavePickerIfNeeded;

@end

NS_ASSUME_NONNULL_END

#endif // OGMD_TOUCH_OVERLAY_VIEW_H
