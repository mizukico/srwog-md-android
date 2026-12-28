// SPDX-License-Identifier: GPL-2.0-or-later
//
// UIKit touch overlay for the iOS port.  Logic and drawing live in this one
// file so every piece of state is visible in one place; the arithmetic is in
// ../Core (host-tested with clang).
#import "OGMDTouchOverlayView.h"
#import "OGMDGamepadBridge.h"
#import "OGMDFundsUI.h"
#import "OGMDTouchStyle.h"
#import "OGMDTouchManualView.h"

#import <QuartzCore/QuartzCore.h>
#import <UIKit/UIKit.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ogmd_back_tab.h"
#include "ogmd_direct_touch.h"
#include "ogmd_gesture.h"
#include "ogmd_ios_input.h"
#include "ogmd_present_limit.h"
#include "ogmd_save_bridge.h"
#include "ogmd_touch_target.h"
#include "ogmd_virtual_pad.h"
#include "ogmd_viewport.h"
#include "ogmd_wheel.h"

// W3244: internal deferred-action sentinel.  It schedules the engine-state
// map direct queue after the double-tap window, like a normal deferred MOVE,
// but never calls finishAction() (so no classifier MOVE/CONFIRM can run).
enum { OGMD_PENDING_MAP_DIRECT = -3 };

static NSString *const OGMDGuideDomain = @"moon_touch_guide_v1";
static NSString *const OGMDKeyBeaconSeen = @"moon_touch_guide_v1.beacon_seen";
static NSString *const OGMDKeyLearnedMask = @"moon_touch_guide_v1.learned_mask";
static NSString *const OGMDKeyAutoSkip = @"moon_touch_guide_v1.auto_skip_battle";
static NSString *const OGMDKeyDisplayScale = @"moon_touch_guide_v1.display_scale_mode";
static NSString *const OGMDKeyPadTransparency = @"moon_touch_guide_v1.pad_transparency";
static NSString *const OGMDKeyPadLayout = @"moon_touch_guide_v1.pad_layout";
static NSString *const OGMDKeyPresentLimit = @"moon_present_limit_fps";

enum {
    OGMD_GESTURE_TAP = 1 << 0,
    OGMD_GESTURE_DRAG = 1 << 1,
    OGMD_GESTURE_BACK = 1 << 2,
    OGMD_GESTURE_RADIAL = 1 << 3,
    OGMD_GESTURE_ALL = 0x0F
};

enum {
    OGMD_SCENE_HIDDEN = 0,
    OGMD_SCENE_MAP = 1,
    OGMD_SCENE_BATTLE = 2
};

enum {
    OGMD_SPEED_1X = 0,
    OGMD_SPEED_SMART = 1,
    OGMD_SPEED_2X = 2
};

// Names for the default-on per-tap diagnostic line (W3086).
static const char *OGMDMenuName(OgmdTouchMenu m) {
    switch (m) {
    case OGMD_MENU_ACTION: return "ACTION";
    case OGMD_MENU_FORECAST: return "FORECAST";
    case OGMD_MENU_WEAPON: return "WEAPON";
    case OGMD_MENU_STATUS_WEAPON: return "STATUS_WEAPON";
    case OGMD_MENU_UNIT: return "UNIT";
    case OGMD_MENU_COMMAND: return "COMMAND";
    case OGMD_MENU_MAP: return "MAP";
    case OGMD_MENU_SCENARIO: return "SCENARIO";
    case OGMD_MENU_DIFFICULTY: return "DIFFICULTY";
    case OGMD_MENU_TITLE: return "TITLE";
    case OGMD_MENU_INTERMISSION: return "INTERMISSION";
    case OGMD_MENU_QUESTION: return "QUESTION";
    default: return "NONE";
    }
}
static const char *OGMDActionName(int action) {
    switch (action) {
    case OGMD_HIT_PASS: return "PASS";
    case OGMD_HIT_BLOCK: return "BLOCK";
    case OGMD_HIT_CONFIRM: return "CONFIRM";
    case OGMD_HIT_MOVE: return "MOVE";
    case OGMD_HIT_BACK: return "BACK";
    case OGMD_HIT_DETAILS: return "DETAILS";
    default: return "?";
    }
}

static inline CGFloat OGMDClamp(CGFloat v, CGFloat lo, CGFloat hi) { return v < lo ? lo : (v > hi ? hi : v); }
static inline CFTimeInterval OGMDNowMs(void) { return CACurrentMediaTime() * 1000.0; }
static inline uint32_t OGMDSCREEN_UI32(uint32_t v) { return (uint32_t)v; }

@class OGMDTouchOverlayView;

// One touch point of the legacy multi-touch group (Android window_android.cpp
// TouchPoint + SDL2-style two-finger gesture engine).  Owned by the overlay.
typedef struct OGMDFwdTouch {
    __unsafe_unretained UITouch *touch;
    CGFloat last_x, last_y;
    CGFloat start_x, start_y;
    CGFloat acc_x, acc_y;
    CFTimeInterval down_ms;
    BOOL active;
    BOOL dragged;
} OGMDFwdTouch;

typedef NS_ENUM(NSInteger, OGMDRoute) {
    OGMDRouteTactical = 0,
    OGMDRouteWheel,
    OGMDRoutePad,
    OGMDRouteHandle,
    OGMDRouteGauge,
    OGMDRouteWorkshop,
    OGMDRouteSpeedBadge,
    OGMDRouteSkipBadge,
    OGMDRoutePicker,
    OGMDRoutePadEditor,
    OGMDRouteIgnore
};

enum { kOGMDMaxTouches = 8, kOGMDWingCount = OGMD_WHEEL_WING_COUNT };

@interface OGMDTouchOverlayView () {
@public
    // --- C core models ---
    OgmdTouchTarget *_target;
    OgmdVirtualPad _vpad;
    OgmdFloatingStick _stick;
    OgmdTapSequence _taps;
    OgmdWheelFrame _wheelFrame;
    OgmdSavePickerModel _picker;

    // --- modes / state ---
    NSInteger _sceneState;
    BOOL _surfaceFresh;
    BOOL _gamepadAttached;
    BOOL _virtualPadEnabled;
    BOOL _background;
    BOOL _active;
    NSInteger _speedMode;
    NSInteger _appliedSpeedMult;
    BOOL _autoSkipBattle;
    NSInteger _displayScaleMode;
    NSInteger _presentLimitFPS;
    NSInteger _padTransparency;
    BOOL _gaugeVisible;
    BOOL _padWheelOpen;
    BOOL _coachRadialOpen;
    BOOL _workshopVisible;
    int _workshopPressed;

    // --- guide / anchor / beacons ---
    BOOL _beaconSeen;
    BOOL _beaconActive;
    NSInteger _learnedMask;
    NSInteger _recentLearnedBit;
    BOOL _anchorRecessed;
    CGFloat _anchorInset;
    CGFloat _anchorAlpha;
    CGFloat _beaconPhase;
    BOOL _coachVisible;
    BOOL _coachSummary;

    // --- wheel interaction ---
    UITouch *_wheelTouch;
    CGFloat _wheelOpenProgress;
    BOOL _wheelOpening;
    BOOL _wheelVisible;
    BOOL _wheelDragging;
    CGFloat _wheelScroll;
    CGFloat _wheelDownX, _wheelDownY, _wheelDownScroll;
    int _wheelLastDetent;
    int _wheelHot;
    BOOL _wheelConfirmExit;
    BOOL _wheelConfirmingAtDown;
    BOOL _wheelHoldingHub;
    CGFloat _wheelHoldProgress;
    CGFloat _wheelLastTouchX;
    BOOL _wheelSnapActive;
    CGFloat _wheelSnapFrom, _wheelSnapTarget;
    CFTimeInterval _wheelSnapStart;

    // --- handle swipe zone ---
    UITouch *_handleTouch;
    CGFloat _handleDownX, _handleDownY;
    BOOL _handleInMargin;
    BOOL _handleDragging;
    BOOL _handleMoved;
    CFTimeInterval _handleDownMs;

    // --- small interactive strips ---
    UITouch *_gaugeTouch;
    UITouch *_workshopTouch;
    UITouch *_speedBadgeTouch;
    UITouch *_skipBadgeTouch;

    // --- save picker UI ---
    BOOL _pickerVisible;
    uint64_t _pickerGeneration;
    CGFloat _pickerScrollOffset;
    UITouch *_pickerTouch;
    CGPoint _pickerDownPoint;
    CGFloat _pickerDownOffset;
    BOOL _pickerDragging;
    CFTimeInterval _pickerDownMs;

    // --- W3301: editable virtual pad / offline manual ---
    BOOL _padEditorVisible;
    BOOL _padWasEnabled;
    OgmdVirtualPad _padEditorBackup;
    int _padEditorKey;
    int _padEditorButton;
    UITouch *_padEditorTouch;
    BOOL _padEditorDragging;
    float _padEditorOffsetX, _padEditorOffsetY;
    BOOL _manualVisible;
    OGMDTouchManualView *_manualPanel;

    // --- touch routing ---
    NSMapTable<UITouch *, NSNumber *> *_routes;
    NSMapTable<UITouch *, NSNumber *> *_padIds;
    int _nextPadId;

    // --- tactical input state (TacticalInput.java) ---
    NSInteger _inputEpoch;
    NSInteger _holdEpoch;
    NSInteger _pressEpoch;
    NSInteger _queueGen;
    NSInteger _singleGen;
    BOOL _forwarding;
    BOOL _suppressContact;
    BOOL _checkingHold;
    BOOL _fastForward;
    BOOL _confirmTile;
    int _heldMask;
    int _horizontal, _vertical;
    int _tileX, _tileY;
    int _attempts;
    int _retryMenu;
    int _pendingAction;
    BOOL _downPresent, _upPresent;
    CGPoint _downPoint, _upPoint, _fingerPoint;
    CFTimeInterval _downTimeMs, _upTimeMs;
    BOOL _marginContact;
    BOOL _wheelFallback;
    BOOL _tacticalLive;
    __unsafe_unretained UITouch *_gameTouch;
    BOOL _captureInFlight;
    // W3102: the frame sampler returns the content-only game picture mapped
    // once onto the classifier's complete 384x216 layout; this is a direct
    // copy of that sample for the duration of one tap.
    uint8_t _sampleRGBA[OGMD_TOUCH_SAMPLE_W * OGMD_TOUCH_SAMPLE_H * 4];

    // legacy multi-touch forwarding engine (window_android.cpp Touch*)
    OGMDFwdTouch _fwd[kOGMDMaxTouches];
    int _fwdCount;
    int _fwdTaps;
    BOOL _fwdGroupDragged;
    BOOL _fwdTwoFinger;
    float _fwdPinchPrevDist;
    float _fwdPinchAcc;
    float _fwdSwipeAccX;
    float _fwdSwipePrevCx;
    float _fwdGestureMult; // ps4rt_gesture_step_mult at calibrated medium = 1.0

    // gameplay gesture tracking for the self-graduating guide + ripple
    BOOL _trackGameplayTouch;
    CGPoint _trackDown;
    CFTimeInterval _trackDownMs;
    BOOL _trackMoved;
    BOOL _trackMulti;
    NSInteger _gameplayTouchCount;
    NSInteger _tacticalTouchCount; // fingers currently routed to game area
    CGFloat _rippleX, _rippleY, _rippleProgress;
    BOOL _rippleActive;
    CGFloat _backProgress;
    BOOL _backActive;
    NSString *_backLabel;

    // left-edge back gesture
    __unsafe_unretained UITouch *_backCandidate;
    CGPoint _backStart;
    BOOL _backTriggered;

    // timers / animation
    NSInteger _autoSkipToken;
    NSInteger _beaconToken;
    NSInteger _anchorRecessToken;
    NSInteger _recentLearnToken;
    CADisplayLink *_displayLink;
    CFTimeInterval _lastLinkTime;
    BOOL _displayLinkRunning;
    NSTimer *_pickerTimer;
    CGSize _cachedBounds;
    BOOL _didSetup;
}
@property (nonatomic, strong) OGMDGamepadBridge *gamepad;
- (void)redraw;
- (void)displayTick;
- (void)applicationWillResignActive;
- (void)applicationDidBecomeActive;
- (void)pickerPollTick;
@end

// ---------------------------------------------------------------------------
// Direct-touch host callbacks (C)
// ---------------------------------------------------------------------------
static int ogmd_h_scene(void *user) {
    OGMDTouchOverlayView *v = (__bridge OGMDTouchOverlayView *)user;
    return (int)v->_sceneState;
}
static int ogmd_h_background(void *user) {
    OGMDTouchOverlayView *v = (__bridge OGMDTouchOverlayView *)user;
    return v->_background ? 1 : 0;
}
static int ogmd_h_fresh(void *user) {
    OGMDTouchOverlayView *v = (__bridge OGMDTouchOverlayView *)user;
    return v->_surfaceFresh ? 1 : 0;
}
static void ogmd_h_diag(void *user, const char *line) {
    (void)user;
    // Default-on tap diagnostics (W3086): stderr is what the device's runtime.log
    // captures, so no env variable is needed on iOS.
    fprintf(stderr, "[ios-touch] %s\n", line);
}

@implementation OGMDTouchOverlayView

@synthesize delegate = _delegate;
@synthesize displayScaleHandler = _displayScaleHandler;
@synthesize speedMultiplierHandler = _speedMultiplierHandler;
@synthesize frameSampler = _frameSampler;
@synthesize presentLimitHandler = _presentLimitHandler;

// ---------------------------------------------------------------------------
// Init / lifecycle
// ---------------------------------------------------------------------------
- (instancetype)initWithFrame:(CGRect)frame {
    self = [super initWithFrame:frame];
    if (self) [self commonInit];
    return self;
}

- (instancetype)initWithCoder:(NSCoder *)coder {
    self = [super initWithCoder:coder];
    if (self) [self commonInit];
    return self;
}

- (void)commonInit {
    self.backgroundColor = UIColor.clearColor;
    self.opaque = NO;
    self.multipleTouchEnabled = YES;
    self.exclusiveTouch = NO;
    self.userInteractionEnabled = YES;
    self.contentMode = UIViewContentModeRedraw;
    self.clearsContextBeforeDrawing = YES;
    self.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;

    _target = (OgmdTouchTarget *)calloc(1, sizeof(OgmdTouchTarget));
    if (_target) ogmd_touch_target_init(_target);
    ogmd_vpad_init(&_vpad);
    // W3301: restore the saved editable layout (same syntax as Android
    // VirtualPad.encode/restore: "1;x,y,size,hidden;...").  Geometry is
    // applied later by ogmd_vpad_layout; defaults are untouched when absent.
    {
        NSString *saved = [NSUserDefaults.standardUserDefaults stringForKey:OGMDKeyPadLayout];
        if (saved.length > 0) (void)ogmd_vpad_restore(&_vpad, saved.UTF8String);
    }
    ogmd_stick_init(&_stick, 1.0f);
    ogmd_tap_sequence_init(&_taps, 1.0f);
    ogmd_wheel_layout(&_wheelFrame, (float)MAX(self.bounds.size.width, 1.0),
                      (float)MAX(self.bounds.size.height, 1.0), 1.0f);

    _routes = [NSMapTable mapTableWithKeyOptions:NSPointerFunctionsStrongMemory
                                    valueOptions:NSPointerFunctionsStrongMemory];
    _padIds = [NSMapTable mapTableWithKeyOptions:NSPointerFunctionsStrongMemory
                                   valueOptions:NSPointerFunctionsStrongMemory];
    _backLabel = @"◄ 返回";
    _fwdGestureMult = 1.0f; // ps4_android_set_gesture_sensitivity(1) in MainActivity.onCreate
    _surfaceFresh = YES;
    _active = YES;
    _nextPadId = 1;
    _pendingAction = -1; // NO_ACTION

    NSUserDefaults *d = NSUserDefaults.standardUserDefaults;
    _beaconSeen = [d boolForKey:OGMDKeyBeaconSeen];
    _learnedMask = [d integerForKey:OGMDKeyLearnedMask] & OGMD_GESTURE_ALL;
    // Speed belongs to this session.  Only auto-skip (a toggle) is persisted.
    _autoSkipBattle = [d boolForKey:OGMDKeyAutoSkip];
    NSInteger scale = [d integerForKey:OGMDKeyDisplayScale];
    _displayScaleMode = scale < 0 ? 0 : (scale > OGMD_SCALE_FIT_16X9 ? OGMD_SCALE_FIT_16X9 : scale);
    if ([d objectForKey:OGMDKeyPadTransparency] != nil)
        _padTransparency = MAX(0, MIN(85, [d integerForKey:OGMDKeyPadTransparency]));
    else
        _padTransparency = 35;
    // W3203: fallback for standalone use; the host overwrites this with the
    // wheel value from ps4_metal_screen_runtime_limit_fps() after attach (the
    // core may have a diagnostic env override; override 2 reads back as 0).
    // This only reads defaults, never writes.
    _presentLimitFPS = ogmd_present_limit_normalize((int)[d integerForKey:OGMDKeyPresentLimit]);

    OgmdTouchHost host;
    memset(&host, 0, sizeof(host));
    host.user = (__bridge void *)self;
    host.scene_state = ogmd_h_scene;
    host.is_background = ogmd_h_background;
    host.surface_fresh = ogmd_h_fresh;
    host.read_presented = NULL; // use ogmd_viewport_publish / ogmd_viewport_invalidate store
    host.now_us = NULL;         // ogmd_now_us()
    // Concise, default-on per-tap diagnostics (W3086).  One or two lines per tap
    // (tap result + direct_on_tap reason); nothing is logged without a tap.
    host.diag = ogmd_h_diag;
    ogmd_direct_touch_configure(&host);

    _gamepad = [[OGMDGamepadBridge alloc] init];
    __weak typeof(self) weakSelf = self;
    _gamepad.onTakeOver = ^{ [weakSelf setGamepadActive:YES]; };
    _gamepad.onRestoreTouch = ^{ [weakSelf setGamepadActive:NO]; };
    _gamepad.onPickerNavigation = ^(OGMDPickerNavigation nav) { [weakSelf pickerNavigate:nav]; };
    [_gamepad start];

    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc addObserver:self selector:@selector(applicationDidEnterBackground)
               name:UIApplicationDidEnterBackgroundNotification object:nil];
    [nc addObserver:self selector:@selector(applicationWillEnterForeground)
               name:UIApplicationWillEnterForegroundNotification object:nil];
    [nc addObserver:self selector:@selector(applicationWillResignActive)
               name:UIApplicationWillResignActiveNotification object:nil];
    [nc addObserver:self selector:@selector(applicationDidBecomeActive)
               name:UIApplicationDidBecomeActiveNotification object:nil];

    _pickerTimer = [NSTimer timerWithTimeInterval:0.2 target:self selector:@selector(pickerPollTick)
                                        userInfo:nil repeats:YES];
    [[NSRunLoop mainRunLoop] addTimer:_pickerTimer forMode:NSRunLoopCommonModes];

    _cachedBounds = self.bounds.size;
    [self applyAnchorAppearance];
    [self updateCoachBar:NO];
    [self applyEffectiveSpeedAndBadges];
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [_pickerTimer invalidate];
    [_displayLink invalidate];
    [_gamepad stop];
    if (_target) free(_target);
    _target = NULL;
}

- (void)layoutSubviews {
    [super layoutSubviews];
    const CGSize size = self.bounds.size;
    if (size.width > 0 && size.height > 0 && !CGSizeEqualToSize(size, _cachedBounds)) {
        _cachedBounds = size;
        ogmd_wheel_layout(&_wheelFrame, (float)size.width, (float)size.height, 1.0f);
        if (_virtualPadEnabled) {
            ogmd_vpad_layout(&_vpad, (float)size.width, (float)size.height, 1.0f);
            [self publishVirtualPad];
        }
        [self clampPickerScroll];
        [self redraw];
    }
}

- (void)didMoveToWindow {
    [super didMoveToWindow];
    if (self.window && !_didSetup) {
        _didSetup = YES;
        // Push the initial values once the host had a chance to install handlers.
        if (self.displayScaleHandler) self.displayScaleHandler(_displayScaleMode);
        [self applyEffectiveSpeedAndBadges];
        [self updateDirectTouchSuppression];
    }
}

- (void)setSurfaceFresh:(BOOL)fresh {
    if (_surfaceFresh == fresh) return;
    _surfaceFresh = fresh;
    [self updateDirectTouchSuppression];
}
- (BOOL)isSurfaceFresh { return _surfaceFresh; }
- (NSInteger)sceneState { return _sceneState; }
- (BOOL)isGamepadActive { return _gamepadAttached; }
- (BOOL)isVirtualPadEnabled { return _virtualPadEnabled; }

- (void)setDisplayScaleMode:(NSInteger)mode {
    if (mode < 0) mode = 0;
    if (mode > OGMD_SCALE_FIT_16X9) mode = OGMD_SCALE_FIT_16X9;
    if (_displayScaleMode == mode) return;
    _displayScaleMode = mode;
    [NSUserDefaults.standardUserDefaults setInteger:mode forKey:OGMDKeyDisplayScale];
    if (self.displayScaleHandler) self.displayScaleHandler(mode);
    [self redraw];
}
- (NSInteger)displayScaleMode { return _displayScaleMode; }

// W3203: runtime guest flip-rate limit wing state (legacy property name kept
// for a small diff).  The host assigns the initial effective wheel value
// (ps4_metal_screen_runtime_limit_fps) through this setter; it updates the
// visible wing only and never writes defaults or calls the core.
- (void)setPresentLimitFPS:(NSInteger)fps {
    const NSInteger value = (NSInteger)ogmd_present_limit_normalize((int)fps);
    if (_presentLimitFPS == value) return;
    _presentLimitFPS = value;
    [self redraw];
}
- (NSInteger)presentLimitFPS { return _presentLimitFPS; }

// Wheel wing hit: original(0) -> 60 -> 30 -> original; the caller keeps the
// wheel open.  The handler applies the requested runtime guest flip-rate
// limit through ps4_metal_screen_set_runtime_limit_fps and returns the value
// the core accepted (0/30/60), or -1 if it rejected it.  Only an accepted
// value is shown and persisted to NSUserDefaults "moon_present_limit_fps".
- (void)cyclePresentLimitFPS {
    const NSInteger requested = (NSInteger)ogmd_present_limit_next((int)_presentLimitFPS);
    if (self.presentLimitHandler == nil) {
        fprintf(stderr, "[ios-touch] runtime limit: no host handler, keep %ld\n", (long)_presentLimitFPS);
        return;
    }
    const NSInteger accepted = self.presentLimitHandler(requested);
    if (accepted != requested || !ogmd_present_limit_supported((int)accepted)) {
        fprintf(stderr, "[ios-touch] runtime limit: core rejected request=%ld accepted=%ld -> keep %ld\n",
                (long)requested, (long)accepted, (long)_presentLimitFPS);
        return;
    }
    const NSInteger previous = _presentLimitFPS;
    _presentLimitFPS = accepted;
    [NSUserDefaults.standardUserDefaults setInteger:accepted forKey:OGMDKeyPresentLimit];
    fprintf(stderr, "[ios-touch] runtime limit: user %ld -> %ld (persisted)\n", (long)previous,
            (long)accepted);
    [self redraw];
}

- (void)redraw { [self setNeedsDisplay]; }

- (void)updateDirectTouchSuppression {
    const BOOL wheelActive = _wheelVisible && (_wheelOpening || _wheelOpenProgress > 0.05f);
    const BOOL suppress = _pickerVisible || _padEditorVisible || _manualVisible ||
                          _gamepadAttached || _virtualPadEnabled || wheelActive ||
                          _handleTouch != nil || _background || _wheelFallback || _wheelConfirmExit;
    ogmd_direct_touch_set_suppressed(suppress);
}

// ---------------------------------------------------------------------------
// Small timing helpers.  Generation counters replace Android's removeCallbacks.
// ---------------------------------------------------------------------------
- (void)afterMs:(double)ms block:(dispatch_block_t)block {
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(ms * 1.0e6)), dispatch_get_main_queue(), block);
}

- (void)ensureDisplayLink {
    // _wheelOpening is "target state open" (Android's opening stays true while
    // the wheel is settled open); the link only needs to run while a value is
    // actually moving.
    const BOOL wheelMoving = _wheelVisible && (_wheelOpening ? _wheelOpenProgress < 1.0 : _wheelOpenProgress > 0.0);
    const BOOL need = wheelMoving || _wheelHoldingHub || _wheelSnapActive || _beaconActive || _rippleActive || _backActive;
    if (need && _displayLink == nil) {
        _lastLinkTime = CACurrentMediaTime();
        _displayLink = [CADisplayLink displayLinkWithTarget:self selector:@selector(displayTick)];
        _displayLink.preferredFrameRateRange = CAFrameRateRangeMake(30, 60, 60);
        [_displayLink addToRunLoop:[NSRunLoop mainRunLoop] forMode:NSRunLoopCommonModes];
    } else if (!need && _displayLink != nil) {
        [_displayLink invalidate];
        _displayLink = nil;
    }
    _displayLinkRunning = (_displayLink != nil);
}

- (void)displayTick {
    const CFTimeInterval now = CACurrentMediaTime();
    const double dt = MIN(0.1, MAX(0.0, now - _lastLinkTime));
    _lastLinkTime = now;
    BOOL changed = NO;

    if (_wheelVisible) {
        if (_wheelOpening) {
            _wheelOpenProgress = MIN(1.0, _wheelOpenProgress + dt / 0.240);
        } else {
            _wheelOpenProgress = MAX(0.0, _wheelOpenProgress - dt / 0.160);
            if (_wheelOpenProgress <= 0.01) {
                _wheelOpenProgress = 0.0;
                _wheelVisible = NO;
                _wheelHot = -1;
            }
        }
        changed = YES;
        if (_wheelSnapActive) {
            const double t = MIN(1.0, (now - _wheelSnapStart) / 0.180);
            // DecelerateInterpolator(1.6): 1 - (1-t)^3.2 approximated with quadratic/cubic ease-out.
            const double e = 1.0 - pow(1.0 - t, 3.0);
            _wheelScroll = _wheelSnapFrom + (_wheelSnapTarget - _wheelSnapFrom) * (CGFloat)e;
            if (t >= 1.0) {
                _wheelScroll = _wheelSnapTarget;
                _wheelSnapActive = NO;
            }
        }
    }
    if (_wheelHoldingHub && _wheelVisible) {
        _wheelHoldProgress += dt / 1.2;
        if (_wheelHoldProgress >= 1.0) {
            _wheelHoldProgress = 1.0;
            _wheelHoldingHub = NO;
            _wheelConfirmExit = YES;
            [self updateCoachBar:YES];
            OGMDHapticLong();
        }
        changed = YES;
    }
    if (_beaconActive) {
        _beaconPhase = fmod(_beaconPhase + dt / 1.5, 1.0);
        changed = YES;
    }
    if (_rippleActive) {
        _rippleProgress += dt / 0.165;
        if (_rippleProgress >= 1.0) { _rippleProgress = 1.0; _rippleActive = NO; }
        changed = YES;
    }
    if (_backActive) {
        _backProgress += dt / 0.46;
        if (_backProgress >= 1.0) { _backProgress = 1.0; _backActive = NO; }
        changed = YES;
    }
    if (changed) [self redraw];
    if (!_wheelVisible) { _wheelSnapActive = NO; _wheelHoldingHub = NO; _wheelHoldProgress = 0; }
    [self updateDirectTouchSuppression];
    [self ensureDisplayLink];
}

// ---------------------------------------------------------------------------
// Virtual pad publishing
// ---------------------------------------------------------------------------
static void ogmd_vpad_sink(void *user, int buttons, float lx, float ly, float rx, float ry, float l2,
                           float r2) {
    OGMDGamepadBridge *bridge = (__bridge OGMDGamepadBridge *)user;
    [bridge setVirtualButtons:(uint32_t)buttons lx:lx ly:ly rx:rx ry:ry l2:l2 r2:r2];
}

- (void)publishVirtualPad {
    ogmd_vpad_publish(&_vpad, ogmd_vpad_sink, (__bridge void *)self.gamepad);
}

- (void)releasePadForWheel {
    // Fingers that were on the pad are forgotten once the wheel opens; their
    // remaining move/up events are ignored.  The pad snapshot goes to zero.
    for (UITouch *touch in _routes.keyEnumerator.allObjects) {
        if ([_routes objectForKey:touch].integerValue == OGMDRoutePad)
            [_routes setObject:@(OGMDRouteIgnore) forKey:touch];
    }
    _padIds = [NSMapTable mapTableWithKeyOptions:NSPointerFunctionsStrongMemory
                                   valueOptions:NSPointerFunctionsStrongMemory];
    ogmd_vpad_clear(&_vpad);
    [self publishVirtualPad];
    [self redraw];
}

// ---------------------------------------------------------------------------
// Scene state, guide graduation, anchor, beacons
// ---------------------------------------------------------------------------
- (BOOL)wheelShowingOrOpening {
    return _wheelVisible && (_wheelOpening || _wheelOpenProgress > 0.05f);
}

- (BOOL)wheelIsOpening { return _wheelVisible && _wheelOpening; }

- (void)applyEffectiveSpeedAndBadges {
    const NSInteger target = (_speedMode == OGMD_SPEED_2X)
                                 ? 2
                                 : ((_speedMode == OGMD_SPEED_SMART && _sceneState == OGMD_SCENE_BATTLE) ? 2 : 1);
    if (target != _appliedSpeedMult) {
        _appliedSpeedMult = target;
        if (self.speedMultiplierHandler) self.speedMultiplierHandler(target);
    }
    [self redraw];
}

- (void)applyAnchorAppearance {
    CGFloat inset, alpha;
    if ([self wheelIsOpening]) {
        inset = 26.0;
        alpha = 0.0;
    } else if (_sceneState == OGMD_SCENE_HIDDEN) {
        inset = 26.0;
        alpha = 0.0;
    } else if (_sceneState == OGMD_SCENE_BATTLE) {
        inset = 13.5;
        alpha = 0.38;
    } else if (_anchorRecessed) {
        inset = 10.5;
        alpha = 0.56;
    } else {
        inset = 0.0;
        alpha = 0.88;
    }
    _anchorInset = inset;
    _anchorAlpha = alpha;
}

- (void)scheduleAnchorRecessAfterMs:(double)ms {
    _anchorRecessToken++;
    if (_sceneState != OGMD_SCENE_MAP) return;
    const NSInteger token = _anchorRecessToken;
    __weak typeof(self) weakSelf = self;
    [self afterMs:ms block:^{
        OGMDTouchOverlayView *s = weakSelf;
        if (!s || s->_anchorRecessToken != token) return;
        if (s->_sceneState != OGMD_SCENE_MAP || [s wheelShowingOrOpening]) return;
        s->_anchorRecessed = YES;
        [s applyAnchorAppearance];
        [s redraw];
    }];
}

- (void)triggerGameplayBeacon {
    if (_sceneState != OGMD_SCENE_MAP) return;
    _beaconActive = YES;
    _beaconPhase = 0.0;
    _beaconToken++;
    const NSInteger token = _beaconToken;
    __weak typeof(self) weakSelf = self;
    [self afterMs:6500.0 block:^{
        OGMDTouchOverlayView *s = weakSelf;
        if (!s || s->_beaconToken != token || !s->_beaconActive) return;
        [s dismissBeacon];
    }];
    [self ensureDisplayLink];
    [self redraw];
}

- (void)dismissBeacon {
    _beaconToken++;
    _beaconActive = NO;
    if (!_beaconSeen) {
        _beaconSeen = YES;
        [NSUserDefaults.standardUserDefaults setBool:YES forKey:OGMDKeyBeaconSeen];
    }
    [self scheduleAnchorRecessAfterMs:3500.0];
    [self ensureDisplayLink];
    [self redraw];
}

- (void)markGestureLearned:(NSInteger)bit {
    if ((_learnedMask & bit) != 0) return;
    _learnedMask = (_learnedMask | bit) & OGMD_GESTURE_ALL;
    _recentLearnedBit = bit;
    [NSUserDefaults.standardUserDefaults setInteger:_learnedMask forKey:OGMDKeyLearnedMask];
    [self updateCoachBar:[self wheelShowingOrOpening]];
    _recentLearnToken++;
    const NSInteger token = _recentLearnToken;
    __weak typeof(self) weakSelf = self;
    [self afterMs:800.0 block:^{
        OGMDTouchOverlayView *s = weakSelf;
        if (!s || s->_recentLearnToken != token) return;
        s->_recentLearnedBit = 0;
        [s updateCoachBar:[s wheelShowingOrOpening]];
    }];
}

- (void)updateCoachBar:(BOOL)radialOpen {
    _coachRadialOpen = radialOpen;
    const BOOL wantPadWheelOpen = radialOpen && _virtualPadEnabled;
    const BOOL padChanged = (_padWheelOpen != wantPadWheelOpen);
    _padWheelOpen = wantPadWheelOpen;
    if (padChanged && wantPadWheelOpen) [self releasePadForWheel];

    const BOOL showGauge = radialOpen && _virtualPadEnabled && !_gamepadAttached && !_wheelConfirmExit;
    if (showGauge != _gaugeVisible) {
        _gaugeVisible = showGauge;
        if (!showGauge) _gaugeTouch = nil;
        [self applyEffectiveSpeedAndBadges];
    }

    BOOL coach = NO;
    if (_virtualPadEnabled || _gamepadAttached || _workshopVisible) {
        coach = NO;
    } else if (radialOpen) {
        _coachSummary = YES;
        coach = YES;
    } else if (_sceneState != OGMD_SCENE_MAP) {
        coach = NO;
    } else {
        const BOOL anyVisible = (_learnedMask != OGMD_GESTURE_ALL) || (_recentLearnedBit != 0);
        _coachSummary = NO;
        coach = anyVisible;
    }
    _coachVisible = coach;
    [self redraw];
}

- (void)onSceneStateChangedFrom:(NSInteger)previous to:(NSInteger)next {
    (void)previous;
    if ((next == OGMD_SCENE_HIDDEN || next == OGMD_SCENE_BATTLE) && _workshopVisible) {
        _workshopVisible = NO;
        _workshopTouch = nil;
        _workshopPressed = -1;
    }
    _anchorRecessToken++;
    if (next == OGMD_SCENE_MAP) {
        _anchorRecessed = NO;
        [self applyAnchorAppearance];
        if (!_beaconSeen && !_beaconActive && !_gamepadAttached) {
            [self triggerGameplayBeacon];
        } else {
            [self scheduleAnchorRecessAfterMs:3500.0];
        }
    } else if (next == OGMD_SCENE_BATTLE) {
        _anchorRecessed = YES;
        if (_beaconActive) [self dismissBeacon];
        [self applyAnchorAppearance];
    } else {
        _anchorRecessed = NO;
        if (_beaconActive) {
            // Pause the first-run beacon without marking it seen.
            _beaconActive = NO;
            _beaconToken++;
        }
        [self applyAnchorAppearance];
    }
    if (next == OGMD_SCENE_BATTLE && _autoSkipBattle && !_background && !_pickerVisible) {
        [self scheduleAutoSkipAfterMs:450.0];
    } else {
        _autoSkipToken++;
    }
    [self applyEffectiveSpeedAndBadges];
    [self updateCoachBar:[self wheelShowingOrOpening]];
    [self ensureDisplayLink];
    [self redraw];
}

- (void)setSceneState:(NSInteger)sceneState {
    if (!NSThread.isMainThread) {
        dispatch_async(dispatch_get_main_queue(), ^{ [self setSceneState:sceneState]; });
        return;
    }
    sceneState = MAX(0, MIN(2, sceneState));
    if (_sceneState == sceneState) return;
    const NSInteger previous = _sceneState;
    _sceneState = sceneState;
    [self onSceneStateChangedFrom:previous to:sceneState];
}

- (void)scheduleAutoSkipAfterMs:(double)ms {
    _autoSkipToken++;
    const NSInteger token = _autoSkipToken;
    __weak typeof(self) weakSelf = self;
    [self afterMs:ms block:^{
        OGMDTouchOverlayView *s = weakSelf;
        if (!s || s->_autoSkipToken != token) return;
        if (!s->_autoSkipBattle || s->_pickerVisible || s->_sceneState != OGMD_SCENE_BATTLE) return;
        ogmd_ios_input_pulse_buttons(OGMD_PAD_CROSS, 120);
        [s scheduleAutoSkipAfterMs:1000.0];
    }];
}

- (void)setAutoSkipBattle:(BOOL)enable {
    _autoSkipBattle = enable;
    [NSUserDefaults.standardUserDefaults setBool:enable forKey:OGMDKeyAutoSkip];
    _autoSkipToken++;
    if (_autoSkipBattle && _sceneState == OGMD_SCENE_BATTLE && !_background && !_pickerVisible)
        [self scheduleAutoSkipAfterMs:450.0];
    [self applyEffectiveSpeedAndBadges];
    [self redraw];
}

- (void)cycleSpeedMode {
    _speedMode = (_speedMode + 1) % 3;
    [self applyEffectiveSpeedAndBadges];
    [self redraw];
}

- (void)setSpeedMode:(NSInteger)mode {
    _speedMode = MAX(OGMD_SPEED_1X, MIN(OGMD_SPEED_2X, mode));
    [self applyEffectiveSpeedAndBadges];
    [self redraw];
}

- (void)cycleDisplayScale {
    self.displayScaleMode = (_displayScaleMode + 1) % OGMD_SCALE_COUNT;
}

// ---------------------------------------------------------------------------
// Right-edge handle swipe zone, workshop, badges, gauge, left-edge back
// ---------------------------------------------------------------------------
- (CGRect)handleZoneRect {
    const CGFloat w = (_sceneState != OGMD_SCENE_HIDDEN) ? 72.0 : 52.0;
    const CGFloat h = (_sceneState != OGMD_SCENE_HIDDEN) ? 128.0 : 76.0;
    return CGRectMake(self.bounds.size.width - w, (self.bounds.size.height - h) * 0.5 + 24.0, w, h);
}

- (CGRect)gaugeRect {
    const CGFloat w = 303.0, h = 48.0;
    return CGRectMake((self.bounds.size.width - w) * 0.5 + 48.0, 6.0, w, h);
}

static CGFloat OGMDWorkshopLayout(CGFloat width, CGFloat lefts[7], CGFloat rights[7], CGFloat divs[2]) {
    static NSString *labels[7] = {@"上一機", @"−", @"＋", @"下一機", @"返回", @"確定", @"收起"};
    CGFloat cell[7];
    for (int i = 0; i < 7; ++i) {
        const CGFloat tw = OGMDTextWidth(labels[i], 14.0, YES);
        if (i == 1 || i == 2) cell[i] = 32.0;
        else if (i == 6) cell[i] = 9.0 + 4.0 + tw + 20.0;
        else cell[i] = MAX(46.0, tw + 22.0);
        if (i == 5) cell[i] = MAX(cell[i], 50.0);
    }
    CGFloat total = 22.0;
    for (int i = 0; i < 7; ++i) total += cell[i];
    total += 22.0;
    CGFloat x = (width - total) * 0.5;
    for (int i = 0; i < 4; ++i) {
        lefts[i] = x;
        rights[i] = x + cell[i];
        x += cell[i];
    }
    divs[0] = x + 5.5;
    x += 11.0;
    for (int i = 4; i < 6; ++i) {
        lefts[i] = x;
        rights[i] = x + cell[i];
        x += cell[i];
    }
    divs[1] = x + 5.5;
    x += 11.0;
    lefts[6] = x;
    rights[6] = x + cell[6];
    return total;
}

- (CGRect)workshopRect {
    CGFloat lefts[7], rights[7], divs[2];
    const CGFloat total = OGMDWorkshopLayout(self.bounds.size.width, lefts, rights, divs);
    return CGRectMake((self.bounds.size.width - total) * 0.5, self.bounds.size.height - 4.0 - 48.0,
                      total, 48.0);
}

- (CGRect)fundsChipRect {
    const CGRect dock = [self workshopRect];
    const CGFloat w = 136.0, h = 36.0;
    return CGRectMake(CGRectGetMidX(dock) - w * 0.5, dock.origin.y - 8.0 - h, w, h);
}

- (int)workshopHitAtPoint:(CGPoint)p {
    if (!_workshopVisible) return -1;
    if (CGRectContainsPoint([self fundsChipRect], p)) return 7;
    const CGRect r = [self workshopRect];
    if (!CGRectContainsPoint(r, p)) return -1;
    CGFloat lefts[7], rights[7], divs[2];
    OGMDWorkshopLayout(self.bounds.size.width, lefts, rights, divs);
    if (p.y < r.origin.y || p.y > r.origin.y + r.size.height) return -1;
    for (int i = 0; i < 7; ++i)
        if (p.x >= lefts[i] && p.x <= rights[i]) return i;
    return -1;
}

- (void)toggleWorkshop {
    _workshopVisible = !_workshopVisible;
    _workshopPressed = -1;
    _workshopTouch = nil;
    [self updateCoachBar:[self wheelShowingOrOpening]];
    [self redraw];
}

- (CGRect)badgeRectForTranslation:(CGFloat)tx {
    const CGFloat w = 112.0, h = 48.0;
    return CGRectMake((self.bounds.size.width - w) * 0.5 + tx, 2.0, w, h);
}

- (BOOL)speedBadgeShown {
    return _speedMode != OGMD_SPEED_1X && !_gaugeVisible && !_gamepadAttached && !_pickerVisible;
}
- (BOOL)skipBadgeShown {
    return _autoSkipBattle && _sceneState != OGMD_SCENE_HIDDEN && !_gaugeVisible && !_gamepadAttached &&
           !_pickerVisible;
}
- (CGRect)speedBadgeRect {
    return [self badgeRectForTranslation:[self skipBadgeShown] ? -58.0 : 0.0];
}
- (CGRect)skipBadgeRect {
    return [self badgeRectForTranslation:[self speedBadgeShown] ? 58.0 : 0.0];
}
- (NSString *)speedBadgeText {
    if (_speedMode == OGMD_SPEED_SMART)
        return _sceneState == OGMD_SCENE_BATTLE ? @"智能 2×" : @"智能 1×";
    return @"2× 加速";
}
- (uint32_t)speedBadgeColor {
    return _speedMode == OGMD_SPEED_SMART ? OGMD_CYAN : OGMD_GOLD;
}

// 0..85 from a point inside the gauge track (HudGaugeBar.updateFromX).
- (int)gaugeValueAtPoint:(CGPoint)p {
    const CGRect r = [self gaugeRect];
    const CGFloat maxLabel = OGMDTextWidth(@"透明度 85%", 13.0, YES);
    const CGFloat trackLeft = r.origin.x + 16.0 + maxLabel + 8.0;
    const CGFloat trackRight = r.origin.x + r.size.width - 16.0;
    const CGFloat cursorLeft = trackLeft + 4.0, cursorRight = trackRight - 4.0;
    const CGFloat x0 = MAX(trackLeft, cursorLeft), x1 = MAX(x0 + 1.0, cursorRight);
    const CGFloat frac = MAX(0.0, MIN(1.0, (p.x - x0) / (x1 - x0)));
    return (int)lround(fmax(0.0, fmin(1.0, (double)frac)) * 85.0);
}

- (void)setPadTransparencyValue:(int)value {
    value = MAX(0, MIN(85, value));
    if (value == _padTransparency) return;
    _padTransparency = value;
    [self redraw];
}

// ---------------------------------------------------------------------------
// Back (Cancel) and the slide-from-left-edge gesture
// ---------------------------------------------------------------------------
- (void)triggerBackTabFeedback:(NSString *)label {
    _backLabel = label ?: @"◄ 返回";
    _backProgress = 0.0;
    _backActive = YES;
    [self ensureDisplayLink];
    [self redraw];
}

- (void)handleSystemBack {
    if (_pickerVisible) {
        [self pickerBack];
        return;
    }
    [self cancelTacticalInput];
    if ([self wheelShowingOrOpening]) {
        if (_wheelConfirmExit) {
            _wheelConfirmExit = NO;
            [self updateCoachBar:[self wheelShowingOrOpening]];
        } else {
            [self closeRadial];
        }
        [self redraw];
        return;
    }
    [self markGestureLearned:OGMD_GESTURE_BACK];
    if (!_gamepadAttached) [self triggerBackTabFeedback:@"◄ 返回"];
    ogmd_ios_input_pulse_buttons(OGMD_PAD_CROSS, 120);
}

// Returns YES when the event was consumed as a back swipe.
- (BOOL)tryBackSwipeWithTouch:(UITouch *)touch phase:(NSInteger)phase {
    // phase 0 = moved, 1 = ended/cancelled
    if (touch != _backCandidate) return NO;
    if (_backTriggered) return YES;
    const CGPoint p = [touch locationInView:self];
    const CGFloat dx = p.x - _backStart.x, dy = p.y - _backStart.y;
    if (dx > 28.0 && fabs(dx) > fabs(dy)) {
        _backTriggered = YES;
        [self cancelTacticalInput];
        [self handleSystemBack];
        return YES;
    }
    if (phase == 1) {
        _backCandidate = nil;
        return NO;
    }
    return NO;
}

// ---------------------------------------------------------------------------
// Radial wheel open/close, hold, drag, selection (MainActivity.RadialCommandView)
// ---------------------------------------------------------------------------
- (void)cancelWheelHold {
    _wheelHoldingHub = NO;
    _wheelHoldProgress = 0.0;
    [self ensureDisplayLink];
}

- (void)startWheelHold {
    [self cancelWheelHold];
    _wheelHoldingHub = YES;
    _wheelHoldProgress = 0.0;
    [self ensureDisplayLink];
    [self redraw];
}

- (void)cancelWheelGesture {
    _wheelTouch = nil;
    _wheelConfirmingAtDown = NO;
    if (_wheelDragging) _wheelScroll = _wheelDownScroll;
    _wheelDragging = NO;
    _wheelHot = -1;
    if (_wheelConfirmExit) {
        _wheelConfirmExit = NO;
        [self updateCoachBar:[self wheelShowingOrOpening]];
    }
    [self cancelWheelHold];
    [self redraw];
}

- (void)animateWheelOpen {
    [self cancelWheelGesture];
    _wheelConfirmExit = NO;
    _wheelHot = -1;
    _wheelVisible = YES;
    _wheelOpening = YES;
    _wheelSnapActive = NO;
    [self ensureDisplayLink];
    [self redraw];
}

- (void)animateWheelClose {
    [self cancelWheelGesture];
    _wheelConfirmExit = NO;
    _wheelHot = -1;
    _wheelOpening = NO;
    if (!_wheelVisible) return;
    if (_wheelOpenProgress <= 0.01) {
        _wheelOpenProgress = 0.0;
        _wheelVisible = NO;
    }
    [self ensureDisplayLink];
    [self redraw];
}

- (void)hideWheelImmediate {
    _wheelTouch = nil;
    _wheelConfirmingAtDown = NO;
    _wheelDragging = NO;
    _wheelHot = -1;
    _wheelConfirmExit = NO;
    [self cancelWheelHold];
    _wheelSnapActive = NO;
    _wheelOpening = NO;
    _wheelVisible = NO;
    _wheelOpenProgress = 0.0;
    [self ensureDisplayLink];
}

- (void)openRadial {
    [self cancelTacticalInput];
    _anchorRecessToken++;
    if (_beaconActive) [self dismissBeacon];
    [self markGestureLearned:OGMD_GESTURE_RADIAL];
    [self animateWheelOpen];
    [self updateCoachBar:YES];
    [self updateDirectTouchSuppression];
    [self applyAnchorAppearance];
    [self redraw];
}

- (void)closeRadial {
    [self animateWheelClose];
    [self updateCoachBar:NO];
    if (_sceneState == OGMD_SCENE_MAP) {
        _anchorRecessed = NO;
        [self applyAnchorAppearance];
        [self scheduleAnchorRecessAfterMs:3500.0];
    } else {
        [self applyAnchorAppearance];
    }
    [self updateDirectTouchSuppression];
    [self redraw];
}

- (void)toggleRadial {
    if ([self wheelShowingOrOpening]) [self closeRadial];
    else [self openRadial];
}

- (void)closeAllPanelsImmediate {
    [self hideWheelImmediate];
    [self updateCoachBar:NO];
    [self updateDirectTouchSuppression];
    [self redraw];
}

- (void)snapWheelToNearest {
    const CGFloat target = ogmd_wheel_snap_target((float)_wheelScroll);
    if (fabs(target - _wheelScroll) < 0.005) {
        _wheelScroll = target;
        _wheelSnapActive = NO;
        [self redraw];
        return;
    }
    _wheelSnapFrom = _wheelScroll;
    _wheelSnapTarget = target;
    _wheelSnapStart = CACurrentMediaTime();
    _wheelSnapActive = YES;
    [self ensureDisplayLink];
    [self redraw];
}

- (void)wheelTouchBegan:(UITouch *)touch {
    if (_wheelTouch != nil) return; // extra fingers are ignored
    const CGPoint p = [touch locationInView:self];
    _wheelTouch = touch;
    _wheelLastTouchX = p.x;
    _wheelSnapActive = NO;
    _wheelDownX = p.x;
    _wheelDownY = p.y;
    _wheelDownScroll = _wheelScroll;
    _wheelDragging = NO;
    _wheelLastDetent = ogmd_wheel_detent((float)_wheelScroll);
    _wheelConfirmingAtDown = _wheelConfirmExit;
    if (_wheelConfirmExit) {
        _wheelHot = -1;
        [self redraw];
        return;
    }
    _wheelHot = ogmd_wheel_hit_node(&_wheelFrame, (float)_wheelScroll, (float)p.x, (float)p.y);
    if (_wheelHot >= 0) {
        OGMDHapticTick();
    } else if (ogmd_wheel_hit_hub(&_wheelFrame, (float)p.x, (float)p.y)) {
        [self startWheelHold];
    }
    [self redraw];
}

- (void)wheelTouchMoved:(UITouch *)touch {
    if (touch != _wheelTouch) return;
    const CGPoint p = [touch locationInView:self];
    _wheelLastTouchX = p.x;
    if (_wheelHoldingHub &&
        hypot(p.x - _wheelFrame.hub_x, p.y - _wheelFrame.hub_y) > 42.0) {
        [self cancelWheelHold];
    }
    if (!_wheelConfirmExit && !_wheelHoldingHub) {
        const CGFloat dy = p.y - _wheelDownY;
        const BOOL inFanZone = ogmd_wheel_in_fan_zone(&_wheelFrame, (float)_wheelDownX);
        if (!_wheelDragging && inFanZone && fabs(dy) > 12.0) {
            _wheelDragging = YES;
            _wheelHot = -1;
        }
        if (_wheelDragging) {
            _wheelScroll = ogmd_wheel_scroll_for_drag((float)_wheelDownScroll, (float)dy, 1.0f);
            const int det = ogmd_wheel_detent((float)_wheelScroll);
            if (det != _wheelLastDetent) {
                _wheelLastDetent = det;
                OGMDHapticTick();
            }
            [self redraw];
            return;
        }
        const int h = ogmd_wheel_hit_node(&_wheelFrame, (float)_wheelScroll, (float)p.x, (float)p.y);
        if (h != _wheelHot) {
            _wheelHot = h;
            if (h >= 0) OGMDHapticTick();
            [self redraw];
        } else if (h == 4) {
            [self redraw]; // update the left/right split hint
        }
    }
}

- (void)wheelTouchEnded:(UITouch *)touch cancelled:(BOOL)cancelled {
    if (touch != _wheelTouch) return;
    const CGPoint p = [touch locationInView:self];
    _wheelTouch = nil;
    if (cancelled) {
        [self cancelWheelGesture];
        [self ensureDisplayLink];
        [self redraw];
        return;
    }
    [self cancelWheelHold];
    if (_wheelConfirmExit) {
        if (!_wheelConfirmingAtDown) {
            _wheelConfirmingAtDown = NO;
            [self redraw];
            return;
        }
        _wheelConfirmingAtDown = NO;
        const int c = ogmd_wheel_hit_confirm_chip(&_wheelFrame, (float)p.x, (float)p.y);
        if (c == 0) {
            _wheelConfirmExit = NO;
            [self closeAllPanelsImmediate];
            id<OGMDTouchOverlayViewDelegate> d = self.delegate;
            if ([d respondsToSelector:@selector(touchOverlayDidRequestExit:)])
                [d touchOverlayDidRequestExit:self];
            return;
        }
        _wheelConfirmExit = NO;
        [self updateCoachBar:[self wheelShowingOrOpening]];
        [self redraw];
        return;
    }
    if (_wheelDragging) {
        _wheelDragging = NO;
        _wheelHot = -1;
        [self snapWheelToNearest];
        return;
    }
    if (ogmd_wheel_hit_hub(&_wheelFrame, (float)p.x, (float)p.y)) {
        OGMDHapticTick();
        [self closeRadial];
        return;
    }
    const int sel = _wheelHot >= 0
                        ? _wheelHot
                        : ogmd_wheel_hit_node(&_wheelFrame, (float)_wheelScroll, (float)p.x, (float)p.y);
    if (sel >= 0) [self fireWheelWing:sel atX:p.x];
    else [self closeRadial];
    _wheelHot = -1;
    [self redraw];
}

- (void)fireWheelWing:(int)index atX:(CGFloat)x {
    BOOL closeAfter = YES;
    switch (index) {
    case 0: // three-state speed: stays open
        OGMDHapticKey();
        [self cycleSpeedMode];
        return;
    case 1: // skip scene / event
        OGMDHapticKey();
        ogmd_ios_input_pulse_buttons(OGMD_PAD_R1 | OGMD_PAD_OPTIONS, 120);
        break;
    case 2: // global command list
        OGMDHapticKey();
        ogmd_ios_input_pulse_buttons(OGMD_PAD_SQUARE, 120);
        break;
    case 3: // unit/pilot details
        OGMDHapticKey();
        ogmd_ios_input_pulse_buttons(OGMD_PAD_TRIANGLE, 120);
        break;
    case 4: { // previous / next unit: left half L1, right half R1
        OGMDHapticKey();
        const float nx = ogmd_wheel_slot_x(&_wheelFrame, 4.0f - (float)_wheelScroll);
        ogmd_ios_input_pulse_buttons(x < nx ? OGMD_PAD_L1 : OGMD_PAD_R1, 120);
        break;
    }
    case 5: // auto-skip battle toggle: stays open
        OGMDHapticKey();
        [self setAutoSkipBattle:!_autoSkipBattle];
        return;
    case 6: // display scale cycle: stays open
        OGMDHapticKey();
        [self cycleDisplayScale];
        return;
    case 7: // W3134: FPS cap cycle (original -> 60 -> 30): stays open
        OGMDHapticKey();
        [self cyclePresentLimitFPS];
        return;
    case 8: // workshop dock toggle, then close
        OGMDHapticKey();
        [self toggleWorkshop];
        break;
    case 9: // optional virtual pad toggle: stays open
        OGMDHapticKey();
        [self toggleVirtualPad];
        return;
    case 10: // W3301: edit the virtual-pad layout
        OGMDHapticKey();
        [self closeAllPanelsImmediate];
        [self openPadEditor];
        return;
    case 11: // W3301: offline seven-chapter operation manual
        OGMDHapticKey();
        [self closeAllPanelsImmediate];
        [self openManual];
        return;
    default:
        return;
    }
    if (closeAfter) [self closeRadial];
}

// ---------------------------------------------------------------------------
// Optional virtual pad (default off, never persisted)
// ---------------------------------------------------------------------------
- (void)toggleVirtualPad {
    [self cancelTacticalInput];
    _trackGameplayTouch = NO;
    _virtualPadEnabled = !_virtualPadEnabled;
    ogmd_vpad_clear(&_vpad);
    _padIds = [NSMapTable mapTableWithKeyOptions:NSPointerFunctionsStrongMemory
                                   valueOptions:NSPointerFunctionsStrongMemory];
    for (UITouch *touch in _routes.keyEnumerator.allObjects) {
        if ([_routes objectForKey:touch].integerValue == OGMDRoutePad)
            [_routes setObject:@(OGMDRouteIgnore) forKey:touch];
    }
    if (_virtualPadEnabled) {
        const CGSize size = self.bounds.size;
        ogmd_vpad_layout(&_vpad, (float)MAX(size.width, 1.0), (float)MAX(size.height, 1.0), 1.0f);
    }
    [self publishVirtualPad];
    [self updateCoachBar:[self wheelShowingOrOpening]];
    [self updateDirectTouchSuppression];
    [self ensureDisplayLink];
    [self redraw];
}

// ---------------------------------------------------------------------------
// W3301: editable virtual-pad layout (Android 1.6 PadEditor) and the offline
// seven-chapter operation manual (Android 1.8 ControlsHelp, iOS rewrite).
// ---------------------------------------------------------------------------
- (int)padEditorKeyIndex {
    for (int i = 0; i < OGMD_VPAD_CONTROL_COUNT; ++i)
        if (ogmd_vpad_control_at(i) == _padEditorKey) return i;
    return 0;
}

- (NSString *)padEditorKeyName {
    static NSString *const names[OGMD_VPAD_CONTROL_COUNT] = {
        @"方向键", @"左摇杆", @"右摇杆", @"△", @"○", @"×",
        @"□", @"L2", @"L1", @"R1", @"R2", @"OPTIONS",
    };
    const int i = [self padEditorKeyIndex];
    return names[i >= 0 && i < OGMD_VPAD_CONTROL_COUNT ? i : 0];
}

- (CGRect)padEditorTopRect {
    const CGSize size = self.bounds.size;
    return CGRectMake(12.0, 8.0, MAX(1.0, size.width - 24.0), 46.0);
}

- (CGRect)padEditorBottomRect {
    const CGSize size = self.bounds.size;
    return CGRectMake(12.0, MAX(8.0, size.height - 8.0 - 46.0), MAX(1.0, size.width - 24.0), 46.0);
}

- (CGRect)padEditorTopCell:(int)i {
    const CGRect r = [self padEditorTopRect];
    const CGFloat gap = 4.0;
    const CGFloat w = (r.size.width - gap * 4.0) / 5.0;
    return CGRectMake(r.origin.x + (CGFloat)i * (w + gap), r.origin.y, w, r.size.height);
}

- (CGRect)padEditorBottomCell:(int)i {
    const CGRect r = [self padEditorBottomRect];
    const CGFloat gap = 4.0;
    const CGFloat w = (r.size.width - gap * 2.0) / 3.0;
    return CGRectMake(r.origin.x + (CGFloat)i * (w + gap), r.origin.y, w, r.size.height);
}

- (int)padEditorButtonAtPoint:(CGPoint)p {
    for (int i = 0; i < 5; ++i)
        if (CGRectContainsPoint([self padEditorTopCell:i], p)) return i;
    for (int i = 0; i < 3; ++i)
        if (CGRectContainsPoint([self padEditorBottomCell:i], p)) return 5 + i;
    return -1;
}

- (void)openPadEditor {
    if (_pickerVisible || _padEditorVisible) return;
    [self cancelTacticalInput];
    if ([self wheelShowingOrOpening]) [self closeAllPanelsImmediate];
    _padEditorBackup = _vpad;
    _padWasEnabled = _virtualPadEnabled;
    _virtualPadEnabled = YES;
    ogmd_vpad_clear(&_vpad);
    ogmd_vpad_layout(&_vpad, (float)MAX(self.bounds.size.width, 1.0),
                     (float)MAX(self.bounds.size.height, 1.0), 1.0f);
    _padEditorVisible = YES;
    _padEditorKey = OGMD_VPAD_CIRCLE;
    _padEditorButton = -1;
    _padEditorTouch = nil;
    _padEditorDragging = NO;
    self.gamepad.pickerActive = YES;
    [self.gamepad clearAllInputs];
    [self updateDirectTouchSuppression];
    [self redraw];
}

- (void)closePadEditor:(BOOL)save {
    if (!_padEditorVisible) return;
    if (save) {
        char encoded[1024];
        if (ogmd_vpad_encode(&_vpad, encoded, sizeof(encoded)) == 0) return;
        [NSUserDefaults.standardUserDefaults setObject:[NSString stringWithUTF8String:encoded]
                                                 forKey:OGMDKeyPadLayout];
    } else {
        _vpad = _padEditorBackup;
    }
    _padEditorVisible = NO;
    _padEditorButton = -1;
    _padEditorTouch = nil;
    _padEditorDragging = NO;
    _virtualPadEnabled = _padWasEnabled;
    ogmd_vpad_clear(&_vpad);
    ogmd_vpad_layout(&_vpad, (float)MAX(self.bounds.size.width, 1.0),
                     (float)MAX(self.bounds.size.height, 1.0), 1.0f);
    self.gamepad.pickerActive = _pickerVisible;
    [self publishVirtualPad];
    [self updateDirectTouchSuppression];
    [self redraw];
}

- (void)padEditorActivate:(int)button {
    const float scale = ogmd_vpad_scale(&_vpad, _padEditorKey);
    switch (button) {
    case 0: { // cycle through all controls, including hidden ones
        const int next = ([self padEditorKeyIndex] + 1) % OGMD_VPAD_CONTROL_COUNT;
        _padEditorKey = ogmd_vpad_control_at(next);
        break;
    }
    case 1:
        ogmd_vpad_set_scale(&_vpad, _padEditorKey,
                            (float)((int)lroundf(scale * 100.0f) - 10) / 100.0f);
        break;
    case 2:
        ogmd_vpad_set_scale(&_vpad, _padEditorKey, 1.0f);
        break;
    case 3:
        ogmd_vpad_set_scale(&_vpad, _padEditorKey,
                            (float)((int)lroundf(scale * 100.0f) + 10) / 100.0f);
        break;
    case 4:
        ogmd_vpad_set_visible(&_vpad, _padEditorKey,
                              !ogmd_vpad_visible(&_vpad, _padEditorKey));
        break;
    case 5:
        [self closePadEditor:NO];
        return;
    case 6:
        ogmd_vpad_clear(&_vpad);
        ogmd_vpad_reset_layout(&_vpad);
        break;
    case 7:
        [self closePadEditor:YES];
        return;
    default:
        return;
    }
    [self redraw];
}

- (void)padEditorTouchBegan:(UITouch *)touch {
    if (!_padEditorVisible) return;
    const CGPoint p = [touch locationInView:self];
    _padEditorButton = [self padEditorButtonAtPoint:p];
    _padEditorTouch = nil;
    _padEditorDragging = NO;
    if (_padEditorButton >= 0) {
        [self redraw];
        return;
    }
    const int key = ogmd_vpad_hit(&_vpad, (float)p.x, (float)p.y);
    if (key != 0) {
        _padEditorKey = key;
        _padEditorTouch = touch;
        _padEditorDragging = YES;
        _padEditorOffsetX = ogmd_vpad_x(&_vpad, key) * _vpad.unit - (float)p.x;
        _padEditorOffsetY = ogmd_vpad_y(&_vpad, key) * _vpad.unit - (float)p.y;
    }
    [self redraw];
}

- (void)padEditorTouchMoved:(UITouch *)touch {
    if (!_padEditorVisible || !_padEditorDragging || touch != _padEditorTouch) return;
    const CGPoint p = [touch locationInView:self];
    ogmd_vpad_place(&_vpad, _padEditorKey, (float)p.x + _padEditorOffsetX,
                    (float)p.y + _padEditorOffsetY);
    [self redraw];
}

- (void)padEditorTouchEnded:(UITouch *)touch cancelled:(BOOL)cancelled {
    if (!_padEditorVisible) return;
    const CGPoint p = [touch locationInView:self];
    const int pressed = _padEditorButton;
    _padEditorButton = -1;
    _padEditorTouch = nil;
    _padEditorDragging = NO;
    if (!cancelled && pressed >= 0 && [self padEditorButtonAtPoint:p] == pressed)
        [self padEditorActivate:pressed];
    else
        [self redraw];
}

- (void)drawPadEditorInContext:(CGContextRef)ctx {
    CGContextSetFillColorWithColor(ctx, OGMDColor(0xf2091226).CGColor);
    CGContextFillRect(ctx, self.bounds);
    [self drawVirtualPadLayer:ctx];

    NSString *topText[5] = {
        [NSString stringWithFormat:@"%@ ▾", [self padEditorKeyName]], @"−",
        [NSString stringWithFormat:@"%ld%%", (long)lroundf(ogmd_vpad_scale(&_vpad, _padEditorKey) * 100.0f)],
        @"＋", ogmd_vpad_visible(&_vpad, _padEditorKey) ? @"隐藏" : @"显示",
    };
    NSString *bottomText[3] = {@"取消", @"恢复默认", @"保存布局"};
    for (int i = 0; i < 5; ++i) {
        const CGRect r = [self padEditorTopCell:i];
        const BOOL pressed = _padEditorButton == i;
        OGMDDrawPlate(ctx, r, 8.0, OGMD_PLATE_TOP, OGMD_PLATE_MID, OGMD_PLATE_BOTTOM,
                      pressed ? OGMD_CYAN : OGMD_BORDER, OGMD_ICE, 0.0);
        OGMDDrawCenteredText(topText[i], CGRectGetMidX(r), CGRectGetMidY(r), 15.0,
                             r.size.width - 14.0, OGMDColor(OGMD_TEXT), YES);
    }
    for (int i = 0; i < 3; ++i) {
        const CGRect r = [self padEditorBottomCell:i];
        const BOOL pressed = _padEditorButton == 5 + i;
        const BOOL save = i == 2;
        OGMDDrawPlate(ctx, r, 8.0, OGMD_PLATE_TOP, OGMD_PLATE_MID, OGMD_PLATE_BOTTOM,
                      save ? OGMD_CYAN : (pressed ? OGMD_GOLD : OGMD_BORDER),
                      save ? OGMD_CYAN : OGMD_ICE, 0.0);
        OGMDDrawCenteredText(bottomText[i], CGRectGetMidX(r), CGRectGetMidY(r), 15.0,
                             r.size.width - 14.0, OGMDColor(save ? OGMD_CYAN : OGMD_TEXT), YES);
    }
    if (ogmd_vpad_visible(&_vpad, _padEditorKey)) {
        const float ux = ogmd_vpad_x(&_vpad, _padEditorKey) * _vpad.unit;
        const float uy = ogmd_vpad_y(&_vpad, _padEditorKey) * _vpad.unit;
        float extent = 54.0f;
        if (_padEditorKey == OGMD_VPAD_PAD) extent = 83.0f;
        else if (_padEditorKey < 0) extent = 68.0f;
        else if (_padEditorKey >= OGMD_VPAD_TRIANGLE) extent = 36.0f;
        const CGFloat radius = (CGFloat)(extent * _vpad.unit *
                                         ogmd_vpad_scale(&_vpad, _padEditorKey));
        CGContextSaveGState(ctx);
        CGContextSetStrokeColorWithColor(ctx, OGMDColor(0xffffcc63).CGColor);
        CGContextSetLineWidth(ctx, 2.0);
        CGContextStrokeEllipseInRect(ctx, CGRectMake(ux - radius, uy - radius, radius * 2.0,
                                                     radius * 2.0));
        CGContextRestoreGState(ctx);
    }
}

- (void)openManual {
    if (_manualVisible || _pickerVisible) return;
    [self cancelTacticalInput];
    if ([self wheelShowingOrOpening]) [self closeAllPanelsImmediate];
    OGMDTouchManualView *panel = [[OGMDTouchManualView alloc] initWithFrame:self.bounds];
    panel.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    __weak typeof(self) weakSelf = self;
    panel.onClose = ^{ [weakSelf closeManual]; };
    [self addSubview:panel];
    _manualPanel = panel;
    _manualVisible = YES;
    self.gamepad.pickerActive = YES;
    [self updateDirectTouchSuppression];
    [self redraw];
}

- (void)closeManual {
    if (!_manualVisible) return;
    [_manualPanel removeFromSuperview];
    _manualPanel = nil;
    _manualVisible = NO;
    self.gamepad.pickerActive = _pickerVisible;
    [self updateDirectTouchSuppression];
    [self redraw];
}

// ---------------------------------------------------------------------------
// Save / load picker panel (SavePicker.java)
// ---------------------------------------------------------------------------
- (void)pickerPollTick {
    [self reloadSavePickerIfNeeded];
}

- (CGRect)pickerPanelRect {
    const CGSize size = self.bounds.size;
    const CGFloat w = MIN(744.0, MAX(200.0, size.width - 32.0));
    const NSInteger count = _picker.snapshot.count;
    const CGFloat wanted = (_picker.confirming || count == 0) ? 326.0 : 146.0 + MIN(5, count) * 80.0;
    const CGFloat h = MIN(wanted, MAX(160.0, size.height - 24.0));
    return CGRectMake((size.width - w) * 0.5, (size.height - h) * 0.5, w, h);
}

- (CGRect)pickerListRect {
    const CGRect panel = [self pickerPanelRect];
    return CGRectMake(panel.origin.x + 20.0, panel.origin.y + 12.0 + 46.0, panel.size.width - 40.0,
                      MAX(1.0, panel.size.height - 12.0 - 46.0 - 58.0 - 16.0));
}

- (CGRect)pickerCancelRect {
    const CGRect panel = [self pickerPanelRect];
    const CGFloat y = panel.origin.y + panel.size.height - 16.0 - 52.0;
    const CGFloat acceptX = panel.origin.x + panel.size.width - 20.0 - 140.0;
    return CGRectMake(acceptX - 12.0 - 116.0, y, 116.0, 46.0);
}

- (CGRect)pickerAcceptRect {
    const CGRect panel = [self pickerPanelRect];
    return CGRectMake(panel.origin.x + panel.size.width - 20.0 - 140.0,
                      panel.origin.y + panel.size.height - 16.0 - 52.0, 140.0, 46.0);
}

- (CGFloat)pickerMaxScrollOffset {
    if (!_pickerVisible) return 0.0;
    const CGRect list = [self pickerListRect];
    const CGFloat content = _picker.snapshot.count * 79.0;
    return MAX(0.0, content - list.size.height);
}

- (void)clampPickerScroll {
    _pickerScrollOffset = MAX(0.0, MIN(_pickerScrollOffset, [self pickerMaxScrollOffset]));
}

- (void)revealPickerSelection {
    if (!_pickerVisible || _picker.confirming || _picker.snapshot.count == 0) return;
    const CGRect list = [self pickerListRect];
    const CGFloat top = _picker.selected * 79.0;
    const CGFloat bottom = top + 73.0;
    if (top < _pickerScrollOffset) _pickerScrollOffset = top;
    else if (bottom > _pickerScrollOffset + list.size.height)
        _pickerScrollOffset = bottom - list.size.height;
    [self clampPickerScroll];
}

- (void)reloadSavePickerIfNeeded {
    if (!NSThread.isMainThread) {
        dispatch_async(dispatch_get_main_queue(), ^{ [self reloadSavePickerIfNeeded]; });
        return;
    }
    if (_background) return;
    const uint64_t id = ogmd_save_dialog_pending();
    if (id == _pickerGeneration) return;
    if (_pickerVisible) [self pickerHide];
    if (id == 0) return;
    OgmdSaveSnapshot snapshot;
    memset(&snapshot, 0, sizeof(snapshot));
    if (!ogmd_save_dialog_snapshot(id, &snapshot)) return;
    [self pickerEnterWithSnapshot:&snapshot generation:id];
}

- (void)pickerEnterWithSnapshot:(const OgmdSaveSnapshot *)snapshot generation:(uint64_t)generation {
    if (_manualVisible) [self closeManual];
    if (_padEditorVisible) [self closePadEditor:NO];
    [self cancelTacticalInput];
    [self.gamepad clearAllInputs];
    [self closeAllPanelsImmediate];
    ogmd_direct_touch_set_suppressed(true);
    self.gamepad.pickerActive = YES;
    ogmd_save_model_begin(&_picker, snapshot);
    _pickerGeneration = generation;
    _pickerVisible = YES;
    _pickerScrollOffset = 0.0;
    _pickerTouch = nil;
    _pickerDragging = NO;
    [self revealPickerSelection];
    [self updateDirectTouchSuppression];
    [self redraw];
}

- (void)pickerHide {
    ogmd_save_model_close(&_picker);
    _pickerVisible = NO;
    _pickerGeneration = 0;
    _pickerScrollOffset = 0.0;
    _pickerTouch = nil;
    _pickerDragging = NO;
    self.gamepad.pickerActive = NO;
    [self updateDirectTouchSuppression];
    [self redraw];
}

- (void)pickerHandleAction:(int)action {
    const int kNone = OGMD_SAVE_ACTION_NONE, kSelected = OGMD_SAVE_ACTION_SELECTED;
    const int kRefresh = OGMD_SAVE_ACTION_REFRESH, kChoose = OGMD_SAVE_ACTION_CHOOSE;
    const int kCancel = OGMD_SAVE_ACTION_CANCEL;
    if (action == kNone) return;
    if (action == kSelected || action == kRefresh) {
        [self revealPickerSelection];
        [self redraw];
        return;
    }
    if (action == kChoose) {
        const int index = _picker.snapshot.slots[_picker.selected].index;
        const int confirmed = _picker.confirming ? 1 : 0;
        if (ogmd_save_dialog_choose(_pickerGeneration, index, confirmed)) [self pickerHide];
        else [self redraw]; // backend rejected (stale generation etc.); keep panel
        return;
    }
    if (action == kCancel) {
        if (ogmd_save_dialog_choose(_pickerGeneration, -1, 0)) [self pickerHide];
    }
}

- (void)pickerTapSlot:(int)row {
    [self pickerHandleAction:ogmd_save_model_tap_slot(&_picker, row)];
}

- (void)pickerActivateTapped:(BOOL)tapped {
    [self pickerHandleAction:ogmd_save_model_activate(&_picker, tapped)];
}

- (void)pickerBack {
    [self pickerHandleAction:ogmd_save_model_back(&_picker)];
}

- (void)pickerNavigate:(OGMDPickerNavigation)nav {
    if (!_pickerVisible) return;
    switch (nav) {
    case OGMDPickerNavigationUp:
        ogmd_save_model_move(&_picker, -1);
        [self revealPickerSelection];
        [self redraw];
        break;
    case OGMDPickerNavigationDown:
        ogmd_save_model_move(&_picker, +1);
        [self revealPickerSelection];
        [self redraw];
        break;
    case OGMDPickerNavigationConfirm:
        // Gamepad confirm is the non-"tapped" path: in the overwrite step it
        // accepts only when the highlighted choice is confirm (overwrite).
        [self pickerActivateTapped:NO];
        break;
    case OGMDPickerNavigationBack:
        [self pickerBack];
        break;
    }
}

- (void)pickerTouchBegan:(UITouch *)touch {
    const CGPoint p = [touch locationInView:self];
    _pickerTouch = touch;
    _pickerDownPoint = p;
    _pickerDownOffset = _pickerScrollOffset;
    _pickerDragging = NO;
    _pickerDownMs = OGMDNowMs();
}

- (void)pickerTouchMoved:(UITouch *)touch {
    if (touch != _pickerTouch) return;
    const CGPoint p = [touch locationInView:self];
    const CGFloat dy = p.y - _pickerDownPoint.y;
    if (!_pickerDragging && fabs(dy) > 8.0) _pickerDragging = YES;
    if (_pickerDragging) {
        _pickerScrollOffset = _pickerDownOffset - dy;
        [self clampPickerScroll];
        [self redraw];
    }
}

- (void)pickerTouchEnded:(UITouch *)touch cancelled:(BOOL)cancelled {
    if (touch != _pickerTouch) return;
    const CGPoint p = [touch locationInView:self];
    const BOOL wasDragging = _pickerDragging;
    _pickerTouch = nil;
    _pickerDragging = NO;
    if (cancelled || wasDragging) return;
    if (OGMDNowMs() - _pickerDownMs > 1500.0) return; // a long stationary press is not a tap
    if (!CGRectContainsPoint([self pickerPanelRect], p)) return;
    if (CGRectContainsPoint([self pickerCancelRect], p)) {
        [self pickerBack];
        return;
    }
    if (_picker.snapshot.count > 0 && CGRectContainsPoint([self pickerAcceptRect], p)) {
        [self pickerActivateTapped:YES];
        return;
    }
    if (!_picker.confirming && _picker.snapshot.count > 0) {
        const CGRect list = [self pickerListRect];
        if (CGRectContainsPoint(list, p)) {
            const int row = (int)floor((p.y - list.origin.y + _pickerScrollOffset) / 79.0);
            if (row >= 0 && row < _picker.snapshot.count) [self pickerTapSlot:row];
        }
    }
}

// ---------------------------------------------------------------------------
// Gamepad takeover / restore, app lifecycle
// ---------------------------------------------------------------------------
- (void)setGamepadActive:(BOOL)active {
    if (!NSThread.isMainThread) {
        dispatch_async(dispatch_get_main_queue(), ^{ [self setGamepadActive:active]; });
        return;
    }
    if (_gamepadAttached == active) return;
    _gamepadAttached = active;
    _trackGameplayTouch = NO;
    if (active) {
        if (_manualVisible) [self closeManual];
        if (_padEditorVisible) [self closePadEditor:NO];
        [self cancelTacticalInput];
        [self closeAllPanelsImmediate];
        for (UITouch *touch in _routes.keyEnumerator.allObjects) {
            if ([_routes objectForKey:touch].integerValue == OGMDRoutePad)
                [_routes setObject:@(OGMDRouteIgnore) forKey:touch];
        }
        ogmd_vpad_clear(&_vpad);
        [self publishVirtualPad];
        _handleTouch = nil;
        _gaugeTouch = nil;
        _workshopTouch = nil;
        _speedBadgeTouch = nil;
        _skipBadgeTouch = nil;
        _wheelTouch = nil;
    }
    [self updateCoachBar:_gamepadAttached ? NO : [self wheelShowingOrOpening]];
    [self updateDirectTouchSuppression];
    [self redraw];
}

- (void)applicationDidEnterBackground {
    if (!NSThread.isMainThread) {
        dispatch_async(dispatch_get_main_queue(), ^{ [self applicationDidEnterBackground]; });
        return;
    }
    _background = YES;
    _autoSkipToken++;
    _anchorRecessToken++;
    _trackGameplayTouch = NO;
    [self cancelTacticalInput];
    [self.gamepad clearAllInputs];
    [self updateDirectTouchSuppression];
}

- (void)applicationWillEnterForeground {
    if (!NSThread.isMainThread) {
        dispatch_async(dispatch_get_main_queue(), ^{ [self applicationWillEnterForeground]; });
        return;
    }
    _background = NO;
    _autoSkipToken++;
    if (_autoSkipBattle && _sceneState == OGMD_SCENE_BATTLE && !_pickerVisible)
        [self scheduleAutoSkipAfterMs:450.0];
    [self updateDirectTouchSuppression];
    [self reloadSavePickerIfNeeded];
    [self redraw];
}

- (void)applicationWillResignActive {
    if (!NSThread.isMainThread) {
        dispatch_async(dispatch_get_main_queue(), ^{ [self applicationWillResignActive]; });
        return;
    }
    [self.gamepad clearAllInputs];
    [self cancelTacticalInput];
    _trackGameplayTouch = NO;
    if (_wheelVisible) [self cancelWheelGesture];
    _handleTouch = nil;
    _gaugeTouch = nil;
    [self updateDirectTouchSuppression];
    [self redraw];
}

- (void)applicationDidBecomeActive {
    if (!NSThread.isMainThread) {
        dispatch_async(dispatch_get_main_queue(), ^{ [self applicationDidBecomeActive]; });
        return;
    }
    [self reloadSavePickerIfNeeded];
    [self redraw];
}

// ===========================================================================
// Tactical single-finger engine (TacticalInput.java / TouchTarget.java)
// ===========================================================================
- (void)pushStick {
    ogmd_ios_input_set_left_stick((uint8_t)_stick.last_x, (uint8_t)_stick.last_y);
}

- (void)endHold {
    _holdEpoch++;
    _checkingHold = NO;
    if (_fastForward) ogmd_ios_input_set_touch_buttons(OGMD_PAD_FAST_FORWARD, 0);
    _fastForward = NO;
}

- (void)renewHold {
    _fastForward = YES;
    ogmd_ios_input_set_touch_buttons(OGMD_PAD_FAST_FORWARD, 1);
    const NSInteger epoch = ++_holdEpoch;
    __weak typeof(self) weakSelf = self;
    [self afterMs:100.0 block:^{
        OGMDTouchOverlayView *s = weakSelf;
        if (!s || s->_holdEpoch != epoch || !s->_fastForward) return;
        [s renewHold];
    }];
}

- (void)checkHold {
    if (!_downPresent || _forwarding || ogmd_stick_dragged(&_stick)) return;
    if (_sceneState == OGMD_SCENE_BATTLE) {
        [self renewHold];
    } else if (self.frameSampler != nil && _target != NULL) {
        // Story conversations can appear over a 2D map.  Probe once, only
        // after the tap window, without polling the surface every frame.
        _checkingHold = YES;
        [self sampleFrameWithRetries:20 ticket:_inputEpoch];
    }
}

- (void)releaseKey {
    if (_heldMask != 0) {
        ogmd_ios_input_set_touch_buttons((uint32_t)_heldMask, 0);
        _heldMask = 0;
    }
    if (_horizontal != 0 || _vertical != 0) {
        const NSInteger token = _queueGen;
        __weak typeof(self) weakSelf = self;
        [self afterMs:48.0 block:^{
            OGMDTouchOverlayView *s = weakSelf;
            if (!s || s->_queueGen != token) return;
            [s stepQueue];
        }];
    } else if (_confirmTile) {
        [self scheduleResampleAfterMs:95.0 epoch:_inputEpoch queueGen:_queueGen];
    }
}

- (void)pressTacticalMask:(int)mask {
    _pressEpoch++;
    if (_heldMask != 0) {
        ogmd_ios_input_set_touch_buttons((uint32_t)_heldMask, 0);
        _heldMask = 0;
    }
    _heldMask = mask;
    ogmd_ios_input_set_touch_buttons((uint32_t)mask, 1);
    const NSInteger token = _pressEpoch;
    __weak typeof(self) weakSelf = self;
    [self afterMs:68.0 block:^{
        OGMDTouchOverlayView *s = weakSelf;
        if (!s || s->_pressEpoch != token) return;
        [s releaseKey];
    }];
}

- (void)stepQueue {
    if (abs(_horizontal) >= abs(_vertical) && _horizontal != 0) {
        const int mask = _horizontal > 0 ? OGMD_PAD_RIGHT : OGMD_PAD_LEFT;
        _horizontal -= (_horizontal > 0 ? 1 : -1);
        [self pressTacticalMask:mask];
    } else if (_vertical != 0) {
        const int mask = _vertical > 0 ? OGMD_PAD_DOWN : OGMD_PAD_UP;
        _vertical -= (_vertical > 0 ? 1 : -1);
        [self pressTacticalMask:mask];
    }
}

- (void)stopQueue {
    _queueGen++;
    _confirmTile = NO;
    _horizontal = 0;
    _vertical = 0;
}

- (void)stopKeys {
    [self stopQueue];
    _pressEpoch++;
    [self releaseKey];
}

- (void)resetForwardGroup {
    for (int i = 0; i < kOGMDMaxTouches; ++i) _fwd[i].active = NO;
    _fwdCount = 0;
    _fwdTaps = 0;
    _fwdGroupDragged = NO;
    _fwdTwoFinger = NO;
    _fwdPinchPrevDist = -1.0f;
    _fwdPinchAcc = 0.0f;
    _fwdSwipeAccX = 0.0f;
    _fwdSwipePrevCx = 0.0f;
}

- (void)forgetTactical {
    [self endHold];
    _suppressContact = NO;
    _inputEpoch++;
    _singleGen++;
    _pendingAction = -1;
    // _confirmTile is kept for the queued map-move confirmation
    _downPresent = NO;
    _upPresent = NO;
    _gameTouch = nil;
    _tacticalLive = NO;
    _wheelFallback = NO;
    _marginContact = NO;
    _forwarding = NO;
    [self resetForwardGroup];
    ogmd_stick_reset(&_stick);
    [self pushStick];
}

- (void)cancelTacticalInput {
    ogmd_tap_sequence_reset(&_taps);
    [self stopKeys];
    if (_forwarding) {
        ogmd_direct_touch_cancel_pending();
        [self resetForwardGroup];
        _forwarding = NO;
    }
    if (_virtualPadEnabled) {
        ogmd_vpad_clear(&_vpad);
        [self publishVirtualPad];
    }
    [self forgetTactical];
}

// --- deferred single tap actions / sampling ------------------------------
- (void)deferAction:(int)result {
    _inputEpoch++; // ignore a late sample result
    _singleGen++;
    _pendingAction = result;
    const NSInteger token = _singleGen;
    const double nowMs = OGMDNowMs();
    const double deadline = (double)ogmd_tap_sequence_deadline(&_taps);
    const double delay = MAX(0.0, deadline - nowMs);
    __weak typeof(self) weakSelf = self;
    [self afterMs:delay block:^{
        OGMDTouchOverlayView *s = weakSelf;
        if (!s || s->_singleGen != token) return;
        [s commitSingle];
    }];
}

- (void)commitSingle {
    const int action = _pendingAction;
    _singleGen++;
    _pendingAction = -1;
    if (action == -2) {
        [self cancelTacticalInput];
        [self openRadial];
    } else if (action == OGMD_PENDING_MAP_DIRECT) {
        // W3244: the only action for an engine-state map tap.  Queue it after
        // the double-tap window; never call finishAction() for this tap.
        const BOOL queued = [self callDirectTouchOnTapAtPoint:_upPoint];
        fprintf(stderr, "[ios-touch] tap map-direct commit queued=%d (W3244 classifier action suppressed)\n",
                queued ? 1 : 0);
        if (!queued)
            fprintf(stderr,
                    "[ios-touch] tap map-direct queue rejected -> drop (no Circle, no classifier MOVE/CONFIRM)\n");
        [self forgetTactical];
    } else if (action >= 0) {
        [self finishAction:action];
    }
}

- (void)timeoutSingle {
    if (_wheelFallback) {
        [self deferAction:-2];
    } else if (_upPresent) {
        [self forgetTactical];
    }
}

- (void)forwardSinglePassTap {
    if ([self callDirectTouchOnTapAtPoint:_upPoint]) {
        // queued for the root guest pad read
    } else if (_sceneState == OGMD_SCENE_MAP) {
        // W3102: a rejected direct resolver on the map must not become an
        // immediate Circle (the 2604 flag).  The classifier BLOCK path never
        // reaches here; a map PASS with no direct queue is dropped.
        fprintf(stderr, "[ios-touch] tap PASS direct rejected on map -> drop (no Circle)\n");
    } else {
        fprintf(stderr, "[ios-touch] tap PASS -> CIRCLE fallback (direct_on_tap rejected)\n");
        [self pressTacticalMask:OGMD_PAD_CIRCLE];
    }
}

- (void)finishAction:(int)result {
    // W3194: a deferred map-shaped action must not spend keys/Circle after the
    // scene has left the gameplay map (e.g. a loading/title frame that briefly
    // looked like menu=MAP).  Non-map menus and the title screen are unaffected.
    if (_target != NULL && _target->on_map && _sceneState != OGMD_SCENE_MAP &&
        result != OGMD_HIT_PASS) {
        fprintf(stderr, "[ios-touch] deferred map action=%s dropped in scene=%ld (W3194)\n",
                OGMDActionName(result), (long)_sceneState);
        [self forgetTactical];
        return;
    }
    switch (result) {
    case OGMD_HIT_MOVE:
        _horizontal = _target->dx;
        _vertical = _target->dy;
        _attempts = 0;
        _confirmTile = _target->on_map;
        if (_confirmTile) ogmd_touch_target_remember_cell(_target);
        [self stepQueue];
        break;
    case OGMD_HIT_CONFIRM:
        [self pressTacticalMask:OGMD_PAD_CIRCLE];
        break;
    case OGMD_HIT_BACK:
        [self pressTacticalMask:OGMD_PAD_CROSS];
        break;
    case OGMD_HIT_DETAILS:
        [self pressTacticalMask:OGMD_PAD_TRIANGLE];
        break;
    case OGMD_HIT_PASS:
        [self forwardSinglePassTap];
        break;
    default:
        break;
    }
    [self forgetTactical];
}

- (BOOL)callDirectTouchOnTapAtPoint:(CGPoint)p {
    const CGSize size = self.bounds.size;
    if (size.width <= 0.0 || size.height <= 0.0) return NO;
    const OgmdPresentedTouch presented = ogmd_viewport_read();
    int pw = presented.viewport.width;
    int ph = presented.viewport.height;
    if (pw <= 0 || ph <= 0) {
        // The host has not published a presented viewport yet.  on_tap will
        // reject the tap (window size mismatch), which degrades to Circle.
        pw = (int)lround(size.width * self.contentScaleFactor);
        ph = (int)lround(size.height * self.contentScaleFactor);
    }
    const BOOL queued = ogmd_direct_touch_on_tap((float)(p.x / size.width), (float)(p.y / size.height), pw, ph);
    fprintf(stderr, "[ios-touch] direct_on_tap ret=%d norm=(%.3f,%.3f) bounds=%.0fx%.0f win=%dx%d rev=%llu\n",
            queued ? 1 : 0, (double)(p.x / size.width), (double)(p.y / size.height), (double)size.width,
            (double)size.height, pw, ph, (unsigned long long)presented.revision);
    return queued;
}

- (void)scheduleResampleAfterMs:(double)ms epoch:(NSInteger)epoch queueGen:(NSInteger)queueGen {
    __weak typeof(self) weakSelf = self;
    [self afterMs:ms block:^{
        OGMDTouchOverlayView *s = weakSelf;
        if (!s || s->_inputEpoch != epoch || s->_queueGen != queueGen) return;
        if (!(s->_confirmTile || s->_wheelFallback || s->_upPresent)) return;
        [s sampleFrameWithRetries:20 ticket:s->_inputEpoch];
    }];
}

- (void)sampleFrameWithRetries:(int)retries ticket:(NSInteger)ticket {
    if (ticket != _inputEpoch) return;
    if (self.frameSampler == nil || _target == NULL) {
        // Degraded mode without a frame sampler: guest-memory direct touch is
        // the only classifier.  A handle-margin tap (wheel fallback) has no
        // pixels to check, so it opens the wheel after the double-tap window.
        if (_checkingHold) { _checkingHold = NO; return; }
        if (_confirmTile) { _confirmTile = NO; return; }
        if (_wheelFallback) {
            [self deferAction:-2];
            return;
        }
        if (!_upPresent) return;
        [self forwardSinglePassTap];
        _upPresent = NO;
        return;
    }
    if (_captureInFlight) {
        if (retries > 0) {
            __weak typeof(self) weakSelf = self;
            [self afterMs:4.0 + (double)(retries % 5) block:^{
                OGMDTouchOverlayView *s = weakSelf;
                if (!s || s->_inputEpoch != ticket || s->_forwarding) return;
                [s sampleFrameWithRetries:retries - 1 ticket:ticket];
            }];
        }
        return;
    }
    _captureInFlight = YES;
    __weak typeof(self) weakSelf = self;
    self.frameSampler(^(const uint8_t *rgba, int width, int height, OgmdPresentedViewport viewport,
                        uint64_t viewportRevision) {
        OGMDTouchOverlayView *s = weakSelf;
        if (!s) return;
        [s sampleDidCompleteWithRGBA:rgba
                               width:width
                              height:height
                            viewport:viewport
                    viewportRevision:viewportRevision
                              ticket:ticket
                             retries:retries];
    });
}

- (void)retrySampleTicket:(NSInteger)ticket retries:(int)retries {
    if (retries <= 0) return;
    __weak typeof(self) weakSelf = self;
    [self afterMs:4.0 + (double)(retries % 5) block:^{
        OGMDTouchOverlayView *s = weakSelf;
        if (!s || s->_inputEpoch != ticket || s->_forwarding) return;
        [s sampleFrameWithRetries:retries - 1 ticket:ticket];
    }];
}

// ---------------------------------------------------------------------------
// W3093: map classifier sample diagnostics / opt-in PNG capture
//
// Default off: set PS4_GNM_TOUCH_SAMPLE_CAPTURE=1 in Documents/PS4Recomp/diag.env
// (the app's existing PS4_GNM_* diag switch mechanism) and relaunch.  Only a
// tap the classifier flags MAP + BLOCK is saved, at most 16 PNGs per run, to
// Documents/PS4Recomp/captures/tap_<epoch_ms>.png.  The 384x216 image is the
// content-only sample the classifier consumed (W3102: the complete game
// picture mapped once onto the complete sample), RGBA8 -> PNG, top-left first.
// ---------------------------------------------------------------------------
static int OGMDTapSampleCaptureOn(void) {
    const char *v = getenv("PS4_GNM_TOUCH_SAMPLE_CAPTURE");
    return v != NULL && strcmp(v, "1") == 0;
}

// W3194: minimal opt-in capture of real normal-map MOVE/CONFIRM initial
// samples (the W3093 capture only saw PASS/BLOCK).  Exact "1", default off;
// shares the same 16-per-run cap and tap_<epoch_ms>.png directory as W3093.
static int OGMDMapMoveSampleCaptureOn(void) {
    const char *v = getenv("PS4_GNM_TOUCH_MAP_CAPTURE_MOVES");
    return v != NULL && strcmp(v, "1") == 0;
}

// W3244/W3284: the same gate as ogmd_direct_touch.c's map-direct resolver.
// Default ON (unset = on); only the exact value "0" keeps the old
// classifier-first behaviour.  "1" (the r018 diagnostic file) stays ON.
static int OGMDMapDirectOn(void) {
    return ogmd_map_direct_enabled(getenv("PS4_GNM_TOUCH_MAP_DIRECT")) ? 1 : 0;
}

// W3153/W3164/W3169: attack-target screens can hide the top-right radar, so
// the ordinary radar() gate says PASS while the map cursor is still drawn.
// W3164 briefly made the probe opt-in after the W3153 false accepts; W3169
// makes it ON by default again with the corrected detector: only the exact
// value "0" in diag.env (PS4_GNM_TOUCH_NO_RADAR_MAP=0) disables it, "1" and
// unset both enable it.
static int OGMDNoRadarMapFallbackOn(void) {
    return ogmd_touch_target_no_radar_probe_enabled(getenv("PS4_GNM_TOUCH_NO_RADAR_MAP")) ? 1 : 0;
}

- (void)logMapSampleStats {
    const size_t n = (size_t)OGMD_TOUCH_SAMPLE_W * (size_t)OGMD_TOUCH_SAMPLE_H;
    uint64_t sr = 0, sg = 0, sb = 0;
    int lumMin = 255, lumMax = 0;
    for (size_t i = 0; i < n; ++i) {
        const uint8_t *p = _sampleRGBA + i * 4;
        sr += p[0];
        sg += p[1];
        sb += p[2];
        const int lum = (77 * (int)p[0] + 150 * (int)p[1] + 29 * (int)p[2]) >> 8;
        if (lum < lumMin) lumMin = lum;
        if (lum > lumMax) lumMax = lum;
    }
    fprintf(stderr, "[ios-touch] tap sample stats: %dx%d mean=(%.1f,%.1f,%.1f) lum=(%d..%d) scene=%ld\n",
            OGMD_TOUCH_SAMPLE_W, OGMD_TOUCH_SAMPLE_H, (double)sr / (double)n, (double)sg / (double)n,
            (double)sb / (double)n, lumMin, lumMax, (long)_sceneState);
}

- (void)captureTapSampleIfAllowed:(BOOL)allowed {
    if (!allowed || _sceneState != OGMD_SCENE_MAP) return;
    static int s_saved = 0;
    if (s_saved >= 16) return;
    @autoreleasepool {
        NSArray<NSString *> *docsDirs =
            NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
        NSString *docs = docsDirs.firstObject;
        if (docs.length == 0) return;
        NSString *dir =
            [[docs stringByAppendingPathComponent:@"PS4Recomp"] stringByAppendingPathComponent:@"captures"];
        NSError *err = nil;
        if (![[NSFileManager defaultManager] createDirectoryAtPath:dir
                                         withIntermediateDirectories:YES
                                                          attributes:nil
                                                               error:&err]) {
            fprintf(stderr, "[ios-touch] tap sample save FAILED dir=%s err=%s\n", dir.UTF8String,
                    err.localizedDescription.UTF8String ?: "?");
            return;
        }
        const long long epochMs = (long long)([[NSDate date] timeIntervalSince1970] * 1000.0);
        NSString *path = [dir stringByAppendingPathComponent:[NSString stringWithFormat:@"tap_%lld.png", epochMs]];
        // W3153: PASS samples use the same tap_<epoch_ms>.png rule; never
        // overwrite an existing frame when the millisecond collides.
        for (int suffix = 1; suffix < 1000 && [[NSFileManager defaultManager] fileExistsAtPath:path]; ++suffix) {
            path = [dir stringByAppendingPathComponent:
                [NSString stringWithFormat:@"tap_%lld_%d.png", epochMs, suffix]];
        }
        const size_t w = OGMD_TOUCH_SAMPLE_W, h = OGMD_TOUCH_SAMPLE_H;
        CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
        CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, _sampleRGBA, w * h * 4, NULL);
        CGImageRef image = NULL;
        if (cs && provider)
            image = CGImageCreate(w, h, 8, 32, w * 4, cs,
                                  kCGImageAlphaPremultipliedLast | kCGBitmapByteOrderDefault, provider, NULL,
                                  false, kCGRenderingIntentDefault);
        NSData *png = nil;
        if (image) {
            UIImage *ui = [UIImage imageWithCGImage:image];
            png = UIImagePNGRepresentation(ui);
        }
        if (image) CGImageRelease(image);
        if (provider) CGDataProviderRelease(provider);
        if (cs) CGColorSpaceRelease(cs);
        if (png.length > 0 && [png writeToFile:path atomically:YES]) {
            s_saved++;
            fprintf(stderr, "[ios-touch] tap sample saved=%s n=%d/16 bytes=%lu\n", path.UTF8String, s_saved,
                    (unsigned long)png.length);
        } else {
            fprintf(stderr, "[ios-touch] tap sample save FAILED path=%s png=%lu\n", path.UTF8String,
                    (unsigned long)png.length);
        }
    }
}

- (void)sampleDidCompleteWithRGBA:(const uint8_t *)rgba width:(int)width height:(int)height
                         viewport:(OgmdPresentedViewport)viewport
                 viewportRevision:(uint64_t)viewportRevision
                           ticket:(NSInteger)ticket retries:(int)retries {
    _captureInFlight = NO;
    if (ticket != _inputEpoch || _forwarding) return;
    if (!_upPresent && !_wheelFallback && !_confirmTile && !_checkingHold) return;
    if (rgba == NULL || width != OGMD_TOUCH_SAMPLE_W || height != OGMD_TOUCH_SAMPLE_H ||
        _target == NULL) {
        [self retrySampleTicket:ticket retries:retries];
        return;
    }
    // W3102: the sampler returns the content-only game picture: the complete
    // source frame mapped once onto the complete 384x216 sample.  It is
    // already the Android classifier layout; copy it without a second
    // resample.  The viewport delivered with it is the presented rectangle of
    // that exact frame.  Refuse a sample whose geometry was superseded while
    // the GPU work completed and ask for a fresh one.
    const OgmdPresentedTouch presented = ogmd_viewport_read();
    if (!ogmd_viewport_valid(&viewport) || !ogmd_viewport_equal(&presented.viewport, &viewport) ||
        viewportRevision != presented.revision) {
        fprintf(stderr, "[ios-touch] tap sample stale viewport sample_rev=%llu now_rev=%llu\n",
                (unsigned long long)viewportRevision, (unsigned long long)presented.revision);
        [self retrySampleTicket:ticket retries:retries];
        return;
    }
    memcpy(_sampleRGBA, rgba, (size_t)OGMD_TOUCH_SAMPLE_W * OGMD_TOUCH_SAMPLE_H * 4);
    ogmd_touch_target_set_rgba(_target, _sampleRGBA);

    if (_checkingHold) {
        _checkingHold = NO;
        if (ogmd_touch_target_dialogue_frame(_target)) [self renewHold];
        return;
    }
    if (_confirmTile) {
        // The map may have scrolled, an event may have started or the cursor
        // may be blocked.  Never confirm an unrelated selection.
        // W3102: recompute the tile with the viewport of this sampled frame so
        // a display-scale change during the move cannot confirm a stale tile.
        const CGSize size = self.bounds.size;
        if (size.width > 0.0 && size.height > 0.0) {
            _tileX = -1;
            _tileY = -1;
            ogmd_touch_sample_tile(&viewport, (float)(_fingerPoint.x / size.width),
                                   (float)(_fingerPoint.y / size.height), OGMD_TOUCH_SAMPLE_W,
                                   OGMD_TOUCH_SAMPLE_H, &_tileX, &_tileY);
        }
        int tileAction = ogmd_touch_target_tap(_target, _tileX, _tileY, false);
        int probeBest = -1;
        OgmdMapProbeResult probe;
        memset(&probe, 0, sizeof probe);
        probe.best = -1;
        if (tileAction == OGMD_HIT_PASS && _sceneState == OGMD_SCENE_MAP &&
            OGMDNoRadarMapFallbackOn()) {
            probe = ogmd_touch_target_map_probe_recheck(_target, _tileX, _tileY, false);
            tileAction = probe.action;
            probeBest = probe.best;
        }
        const BOOL reached = _sceneState == OGMD_SCENE_MAP && _target->on_map &&
                             (tileAction == OGMD_HIT_CONFIRM || ogmd_touch_target_reached_cell(_target));
        int radarCounts[4];
        ogmd_touch_target_radar_counts(_target, radarCounts);
        const int probeMargin = probe.best - probe.second;
        const int probeCard = (probe.ally_card || probe.enemy_card) ? 1 : 0;
        fprintf(stderr,
                "[ios-touch] tap confirm-recheck tile=(%d,%d) menu=%s on_map=%d action=%s reached=%d "
                "scene=%ld attempts=%d best=%d cand=(%d,%d,%d) radar=%d probe=%d probeBest=%d "
                "probeSecond=%d probeMargin=%d probeStart=%d probeGoal=%d probeGoalBest=%d "
                "probeCard=%d allyCard=%d enemyCard=%d "
                "probeCand=(%d,%d,%d) radarCounts=(%d,%d,%d,%d)\n",
                _tileX, _tileY, OGMDMenuName(_target->menu), _target->on_map ? 1 : 0,
                OGMDActionName(tileAction), reached ? 1 : 0, (long)_sceneState, _attempts,
                _target->map_best, _target->on_map ? _target->center_x : -1,
                _target->on_map ? _target->center_y : -1,
                _target->on_map ? _target->map_best_radius : 0,
                ogmd_touch_target_radar(_target) ? 1 : 0, probe.accepted ? 1 : 0, probeBest,
                probe.second, probeMargin, probe.start_cursor ? 1 : 0, probe.goal_match ? 1 : 0,
                probe.goal_best, probeCard,
                probe.ally_card ? 1 : 0, probe.enemy_card ? 1 : 0, probe.center_x, probe.center_y,
                probe.radius,
                radarCounts[0], radarCounts[1], radarCounts[2], radarCounts[3]);
        // W3153: a radar-less probe miss (PASS with the radar hidden) must
        // retry like a normal map recheck; otherwise one dim pulse frame at
        // the destination would drop the pending MOVE immediately.  Reaching
        // still requires on_map && (CONFIRM || reached_cell) <= the same gate.
        const BOOL probeAttempted = probeBest >= 0;
        if ((_target->on_map || probeAttempted) && !reached && _attempts++ < 2) {
            [self scheduleResampleAfterMs:64.0 epoch:ticket queueGen:_queueGen];
            return;
        }
        _confirmTile = NO;
        // W3102 policy: a queued map move confirms only when its arrival
        // recheck reached the destination tile.
        if (ogmd_touch_target_plan_after_move_recheck(_target->on_map, reached) ==
            OGMD_TAP_PLAN_CONFIRM_CIRCLE)
            [self pressTacticalMask:OGMD_PAD_CIRCLE];
        return;
    }
    if (!_upPresent && !_wheelFallback) return;

    // Tile coordinates use the DOWN location and the presented viewport: a
    // point normalized to the whole surface maps linearly into the content
    // sample (bars are rejected -> tile -1, which the classifier treats as
    // BLOCK, exactly like a tap in Android's letterbox area).
    const CGSize size = self.bounds.size;
    if (size.width <= 0.0 || size.height <= 0.0) return;
    _tileX = -1;
    _tileY = -1;
    ogmd_touch_sample_tile(&viewport, (float)(_fingerPoint.x / size.width),
                           (float)(_fingerPoint.y / size.height), OGMD_TOUCH_SAMPLE_W,
                           OGMD_TOUCH_SAMPLE_H, &_tileX, &_tileY);
    const int rawAction = ogmd_touch_target_tap(_target, _tileX, _tileY, true);
    int action = rawAction;
    int probeBest = -1;
    OgmdMapProbeResult probe;
    memset(&probe, 0, sizeof probe);
    probe.best = -1;
    // W3153/W3164/W3169: attack-target screens can hide the radar (radar()==false,
    // PASS).  Only in the gameplay-map scene, only after the ordinary tap()
    // already returned PASS, and only while the probe switch is on (default
    // ON; only an exact "0" in diag.env disables it).
    if (action == OGMD_HIT_PASS && _sceneState == OGMD_SCENE_MAP && OGMDNoRadarMapFallbackOn()) {
        probe = ogmd_touch_target_map_probe_ex(_target, _tileX, _tileY, true);
        action = probe.action;
        probeBest = probe.best;
    }
    // W3194: the map-shaped classifier can fire on a hidden/title/movie/
    // loading frame (r011 (68,21,16) at scene=0).  Map actions are only valid
    // in the gameplay-map scene; drop without any d-pad step or Circle.
    // Title rows are menu=TITLE with on_map=0 and keep their old behaviour.
    if (_target->on_map && _sceneState != OGMD_SCENE_MAP) {
        fprintf(stderr,
                "[ios-touch] tap map-shaped candidate in scene=%ld menu=%s cand=(%d,%d,%d) "
                "radar=%d best=%d -> drop (W3194 no Move/no Circle)\n",
                (long)_sceneState, OGMDMenuName(_target->menu), _target->center_x,
                _target->center_y, _target->map_best_radius,
                ogmd_touch_target_radar(_target) ? 1 : 0, _target->map_best);
        [self forgetTactical];
        return;
    }
    // W3153: opt-in diagnostic sample for an initial map PASS such as the
    // attack-target screen.  Only the first sample of this tap, only when
    // PS4_GNM_TOUCH_SAMPLE_CAPTURE=1, and the existing 16-per-run cap is shared.
    BOOL passSampleCaptured = NO;
    if (rawAction == OGMD_HIT_PASS && _sceneState == OGMD_SCENE_MAP && _attempts == 0 &&
        OGMDTapSampleCaptureOn()) {
        [self logMapSampleStats];
        [self captureTapSampleIfAllowed:YES];
        passSampleCaptured = YES;
    }
    // W3194: opt-in normal-map MOVE/CONFIRM frame capture for future
    // false-candidate diagnostics (default off; exact "1").  It never changes
    // the classifier result or the tap action.
    if (rawAction != OGMD_HIT_PASS && _target->on_map && _sceneState == OGMD_SCENE_MAP &&
        _attempts == 0 && (rawAction == OGMD_HIT_MOVE || rawAction == OGMD_HIT_CONFIRM) &&
        OGMDMapMoveSampleCaptureOn()) {
        [self logMapSampleStats];
        [self captureTapSampleIfAllowed:YES];
    }
    int radarCounts[4];
    ogmd_touch_target_radar_counts(_target, radarCounts);
    const int probeMargin = probe.best - probe.second;
    const int probeCard = (probe.ally_card || probe.enemy_card) ? 1 : 0;
    fprintf(stderr,
            "[ios-touch] tap tile=(%d,%d) menu=%s on_map=%d action=%s scene=%ld dx=%d dy=%d radar=%d "
            "best=%d finger=(%.1f,%.1f) bounds=%.0fx%.0f vp=(%d,%d,%d,%d %dx%d) cand=(%d,%d,%d) "
            "probe=%d probeBest=%d probeSecond=%d probeMargin=%d probeStart=%d probeGoal=%d "
            "probeGoalBest=%d probeCard=%d "
            "allyCard=%d enemyCard=%d probeCand=(%d,%d,%d) radarCounts=(%d,%d,%d,%d)\n",
            _tileX, _tileY, OGMDMenuName(_target->menu), _target->on_map ? 1 : 0,
            OGMDActionName(action), (long)_sceneState, _target->dx, _target->dy,
            ogmd_touch_target_radar(_target) ? 1 : 0, _target->map_best, (double)_fingerPoint.x,
            (double)_fingerPoint.y, (double)size.width, (double)size.height, viewport.left,
            viewport.top, viewport.right, viewport.bottom, viewport.width, viewport.height,
            _target->on_map ? _target->center_x : -1, _target->on_map ? _target->center_y : -1,
            _target->on_map ? _target->map_best_radius : 0, probe.accepted ? 1 : 0, probeBest,
            probe.second, probeMargin, probe.start_cursor ? 1 : 0, probe.goal_match ? 1 : 0,
            probe.goal_best, probeCard,
            probe.ally_card ? 1 : 0, probe.enemy_card ? 1 : 0, probe.center_x, probe.center_y,
            probe.radius,
            radarCounts[0], radarCounts[1], radarCounts[2], radarCounts[3]);
    // A weak pulse can hide the cursor for a frame.  A retry must never
    // confirm a different menu or fall through to direct touch.
    if (_retryMenu != OGMD_MENU_NONE && _target->menu != (OgmdTouchMenu)_retryMenu) {
        [self forgetTactical];
        return;
    }
    if (_wheelFallback && (!ogmd_touch_target_under_handle(_target) ||
                           (action == OGMD_HIT_BLOCK && !_target->retry_highlight))) {
        [self deferAction:-2];
        return;
    }
    // W3244/W3245/W3284: sample-result routing priority.  With map direct on
    // (default; only PS4_GNM_TOUCH_MAP_DIRECT=0 disables it) a pure map tap in
    // the map scene (map_tap MOVE/CONFIRM, radar-less or probe-miss PASS, or a
    // cursor-miss BLOCK) is deferred straight to the engine-state resolver; the
    // classifier action is suppressed, so one tap has exactly one path.
    // Non-map menus/dialogue/
    // back/details and genuine card-panel taps (map_tap_on_ui) stay on the old
    // code below.  W3245: an unaccepted probe (no cursor) on a genuine card
    // keeps map_tap_on_ui, returns DROP here and is forgotten: no direct
    // queue, no Circle and no finishAction(PASS) fallthrough.
    if (!_wheelFallback) {
        const OgmdMapTapRoute route =
            ogmd_touch_target_map_route(_target, action, _sceneState == OGMD_SCENE_MAP, OGMDMapDirectOn() != 0);
        if (route == OGMD_MAP_TAP_ROUTE_DROP) {
            fprintf(stderr,
                    "[ios-touch] tap map-direct UI-blocked PASS -> drop "
                    "(W3245: no direct, no Circle, no finishAction)\n");
            [self forgetTactical];
            return;
        }
        if (route == OGMD_MAP_TAP_ROUTE_DIRECT) {
            // W3251: do not suppress the classifier when the engine-state
            // chain is known to be unavailable (r015: read_state failed at
            // b).  Falling through lets the already-computed colour
            // MOVE/CONFIRM run exactly as before; no direct tap is queued,
            // so one tap still has one action.  When ready, direct stays the
            // sole path as in W3244.
            if (!ogmd_direct_touch_map_engine_ready()) {
                fprintf(stderr,
                        "[ios-touch] tap map-direct unavailable reason=%s -> keep classifier "
                        "action=%s menu=%s on_map=%d (W3251 color fallback; no direct queue)\n",
                        ogmd_direct_touch_map_engine_reason(), OGMDActionName(action),
                        OGMDMenuName(_target->menu), _target->on_map ? 1 : 0);
            } else {
                fprintf(stderr,
                        "[ios-touch] tap map-direct route action=%s menu=%s on_map=%d ui=%d uv=(%d,%d) "
                        "-> defer engine-state direct (W3244 classifier action suppressed)\n",
                        OGMDActionName(action), OGMDMenuName(_target->menu), _target->on_map ? 1 : 0,
                        _target->map_tap_on_ui ? 1 : 0, _target->dx, _target->dy);
                [self deferAction:OGMD_PENDING_MAP_DIRECT];
                return;
            }
        }
    }
    if (action == OGMD_HIT_BLOCK && (_target->on_map || _target->retry_highlight) &&
        _attempts++ < 2) {
        _retryMenu = (int)_target->menu;
        [self scheduleResampleAfterMs:35.0 epoch:ticket queueGen:_queueGen];
        return;
    }
    // W3102 policy: a BLOCK is dropped (no Circle, no guest direct touch).
    const OgmdTapPlan plan = ogmd_touch_target_plan_after_sample(action);
    if (plan == OGMD_TAP_PLAN_FINISH) {
        // A second tap should never accept the next dialog as well.
        ogmd_tap_sequence_confirmed(&_taps);
        [self finishAction:action];
    } else if (plan == OGMD_TAP_PLAN_DROP) {
        // W3102: Android just forgets a BLOCK.  No guest-memory direct touch and
        // no Circle pulse: a map tap the picture classifier could not resolve
        // must never turn into an immediate confirm.
        if (_target->on_map) {
            // W3093: default-on pixel statistics of the content sample; the PNG
            // dump is opt-in via PS4_GNM_TOUCH_SAMPLE_CAPTURE=1 (diag.env).
            // W3153: a probe-hit BLOCK after an original PASS may already have
            // been captured above; do not save the same sample twice.
            if (!passSampleCaptured) {
                [self logMapSampleStats];
                [self captureTapSampleIfAllowed:OGMDTapSampleCaptureOn()];
            }
        }
        if (_target->on_map && _upPresent) {
            fprintf(stderr, "[ios-touch] tap BLOCK(on_map) -> forget (no Circle, no direct)\n");
        }
        [self forgetTactical];
    } else {
        // A move, a different button or an implicit Circle cannot be undone.
        [self deferAction:action];
    }
}

// --- single-finger down / up ---------------------------------------------
- (void)tacticalBeginAtPoint:(CGPoint)p timeMs:(double)tms handleTap:(BOOL)handleTap {
    const int64_t downMs = (int64_t)llround(tms);
    const BOOL pair = ogmd_tap_sequence_begin(&_taps, (float)p.x, (float)p.y, downMs);
    if (!pair && _pendingAction != -2) [self commitSingle];
    [self stopQueue];
    [self forgetTactical];
    // W3284: a new contact supersedes any map-direct tap or auto-confirm that
    // is still pending.  Without this a single already at its 260 ms deadline
    // could move and confirm while the new tap is still inside its own defer
    // window, producing two actions from two quick taps.  The tap sequence's
    // double-tap pair path above cancels the pending single action itself.
    ogmd_direct_touch_cancel_pending();
    _fingerPoint = p;
    _retryMenu = OGMD_MENU_NONE;
    _attempts = 0;
    if (handleTap) {
        _marginContact = YES;
        return;
    }
    _marginContact = NO;
    _downPresent = YES;
    _downPoint = p;
    _downTimeMs = tms;
    _tacticalLive = YES;
    ogmd_stick_begin(&_stick, (float)p.x, (float)p.y);
    [self pushStick];
    // Hold check 500 ms after DOWN (FloatingStick.TAP_MS).
    const NSInteger token = ++_holdEpoch;
    __weak typeof(self) weakSelf = self;
    [self afterMs:500.0 block:^{
        OGMDTouchOverlayView *s = weakSelf;
        if (!s || s->_holdEpoch != token) return;
        [s checkHold];
    }];
}

- (void)tacticalUpAtPoint:(CGPoint)p timeMs:(double)tms {
    const double heldMs = tms - _downTimeMs;
    const BOOL tap = !_fastForward &&
                     ogmd_stick_is_tap(&_stick, (float)p.x, (float)p.y, (int64_t)llround(heldMs));
    [self endHold];
    ogmd_stick_reset(&_stick);
    [self pushStick];
    _tacticalLive = NO;
    _gameTouch = nil;
    if (!tap) {
        ogmd_tap_sequence_reset(&_taps);
        [self forgetTactical];
    } else {
        [self completeTapAtPoint:p timeMs:tms];
    }
}

- (void)completeTapAtPoint:(CGPoint)p timeMs:(double)tms {
    _marginContact = NO;
    const OgmdTapAction action = ogmd_tap_sequence_complete(&_taps, (int64_t)llround(tms));
    if (action != OGMD_TAP_ACTION_SINGLE) {
        if (action == OGMD_TAP_ACTION_CIRCLE) [self pressTacticalMask:OGMD_PAD_CIRCLE];
        [self forgetTactical];
        return;
    }
    _upPresent = YES;
    _upPoint = p;
    _upTimeMs = tms;
    _singleGen++;
    const NSInteger token = _singleGen;
    __weak typeof(self) weakSelf = self;
    [self afterMs:190.0 block:^{
        OGMDTouchOverlayView *s = weakSelf;
        if (!s || s->_singleGen != token) return;
        [s timeoutSingle];
    }];
    [self sampleFrameWithRetries:20 ticket:_inputEpoch];
}

- (void)secondFingerBegan {
    ogmd_tap_sequence_reset(&_taps);
    const BOOL wasHolding = _fastForward;
    [self endHold];
    if (wasHolding) {
        // A second finger releases fast-forward; never start a late tap.
        _suppressContact = YES;
        return;
    }
    ogmd_stick_reset(&_stick);
    [self pushStick];
    [self beginForwarding];
}

// ===========================================================================
// Forwarded multi-touch group (window_android.cpp Touch*: pinch/swipe/tap)
// ===========================================================================
- (OGMDFwdTouch *)forwardRecordForTouch:(UITouch *)touch {
    for (int i = 0; i < kOGMDMaxTouches; ++i)
        if (_fwd[i].active && _fwd[i].touch == touch) return &_fwd[i];
    return NULL;
}

- (void)addForwardTouch:(UITouch *)touch atPoint:(CGPoint)p timeMs:(double)tms {
    for (int i = 0; i < kOGMDMaxTouches; ++i) {
        if (_fwd[i].active) continue;
        _fwd[i].touch = touch;
        _fwd[i].last_x = _fwd[i].start_x = p.x;
        _fwd[i].last_y = _fwd[i].start_y = p.y;
        _fwd[i].acc_x = _fwd[i].acc_y = 0.0;
        _fwd[i].down_ms = tms;
        _fwd[i].active = YES;
        _fwd[i].dragged = NO;
        _fwdCount++;
        return;
    }
}

- (void)twoFingerReset {
    _fwdPinchPrevDist = -1.0f;
    _fwdPinchAcc = 0.0f;
    _fwdSwipeAccX = 0.0f;
    _fwdTwoFinger = NO;
}

- (void)beginForwarding {
    [self stopKeys];
    // W3284: a second finger (two-finger tap cancel, pinch or swipe) turns the
    // contact into the forwarded multi-touch group; a queued map tap or an
    // armed auto-confirm must not fire from the middle of that gesture.
    ogmd_direct_touch_cancel_pending();
    _forwarding = YES;
    [self resetForwardGroup];
    const double nowMs = OGMDNowMs();
    // Every touch currently owned by the tactical route joins the group, with
    // forward-time timestamps (Android dispatches them to SDL at this moment).
    for (UITouch *touch in _routes.keyEnumerator.allObjects) {
        if ([_routes objectForKey:touch].integerValue != OGMDRouteTactical) continue;
        if (touch.phase == UITouchPhaseEnded || touch.phase == UITouchPhaseCancelled) continue;
        [self addForwardTouch:touch atPoint:[touch locationInView:self] timeMs:nowMs];
    }
    if (_fwdCount == 0 && _gameTouch != nil)
        [self addForwardTouch:_gameTouch atPoint:[_gameTouch locationInView:self] timeMs:nowMs];
}

- (void)forwardTouchMoved:(UITouch *)touch {
    OGMDFwdTouch *rec = [self forwardRecordForTouch:touch];
    if (rec == NULL) return;
    const CGPoint p = [touch locationInView:self];
    const CGFloat dx = p.x - rec->last_x, dy = p.y - rec->last_y;
    rec->last_x = p.x;
    rec->last_y = p.y;

    OGMDFwdTouch *act[2] = {NULL, NULL};
    int n = 0;
    for (int i = 0; i < kOGMDMaxTouches; ++i) {
        if (!_fwd[i].active) continue;
        if (n < 2) act[n] = &_fwd[i];
        n++;
    }
    if (n == 2) {
        _fwdTwoFinger = YES;
        rec->dragged = YES; // two fingers participating is no longer a tap
        _fwdGroupDragged = YES;
        const CGFloat dist = hypot(act[0]->last_x - act[1]->last_x, act[0]->last_y - act[1]->last_y);
        const CGFloat cx = (act[0]->last_x + act[1]->last_x) * 0.5;
        if (_fwdPinchPrevDist < 0.0f) {
            _fwdPinchPrevDist = (float)dist;
            _fwdSwipePrevCx = (float)cx;
            return;
        }
        _fwdPinchAcc += (float)(dist - _fwdPinchPrevDist);
        _fwdPinchPrevDist = (float)dist;
        const float pstep = 46.0f * _fwdGestureMult;
        while (fabsf(_fwdPinchAcc) >= pstep) {
            const BOOL zoomIn = _fwdPinchAcc > 0.0f;
            _fwdPinchAcc += zoomIn ? -pstep : pstep;
            ogmd_ios_input_pulse_buttons(zoomIn ? OGMD_PAD_R2 : OGMD_PAD_L2, 110);
        }
        _fwdSwipeAccX += (float)(cx - _fwdSwipePrevCx);
        _fwdSwipePrevCx = (float)cx;
        const float sstep = 60.0f * _fwdGestureMult;
        while (fabsf(_fwdSwipeAccX) >= sstep) {
            const BOOL next = _fwdSwipeAccX > 0.0f;
            _fwdSwipeAccX += next ? -sstep : sstep;
            ogmd_ios_input_pulse_buttons(next ? OGMD_PAD_R1 : OGMD_PAD_L1, 110);
        }
        return;
    }
    if (n > 2) {
        [self twoFingerReset];
        return;
    }
    // One remaining finger: after a drag starts, its dominant axis steps the cursor.
    const CGFloat moved = hypot(p.x - rec->start_x, p.y - rec->start_y);
    if (moved > 40.0) {
        rec->dragged = YES;
        _fwdGroupDragged = YES;
    }
    if (!rec->dragged) return;
    const float step = 48.0f * _fwdGestureMult;
    rec->acc_x += dx;
    rec->acc_y += dy;
    while (fabs(rec->acc_x) >= step || fabs(rec->acc_y) >= step) {
        if (fabs(rec->acc_x) >= fabs(rec->acc_y)) {
            const BOOL right = rec->acc_x > 0.0;
            rec->acc_x += right ? -step : step;
            ogmd_ios_input_pulse_buttons(right ? OGMD_PAD_RIGHT : OGMD_PAD_LEFT, 110);
        } else {
            const BOOL down = rec->acc_y > 0.0;
            rec->acc_y += down ? -step : step;
            ogmd_ios_input_pulse_buttons(down ? OGMD_PAD_DOWN : OGMD_PAD_UP, 110);
        }
    }
}

- (void)forwardTouchEnded:(UITouch *)touch cancelled:(BOOL)cancelled atPoint:(CGPoint)p {
    OGMDFwdTouch *rec = [self forwardRecordForTouch:touch];
    if (rec == NULL) return;
    if (cancelled) {
        // FINGER_CANCELED: drop the whole group (SDL TouchCancelAll).
        ogmd_direct_touch_cancel_pending();
        [self forgetTactical];
        return;
    }
    rec->last_x = p.x;
    rec->last_y = p.y;
    rec->active = NO;
    _fwdCount--;
    const double heldMs = OGMDNowMs() - rec->down_ms;
    const BOOL isTap = !rec->dragged && heldMs <= 250.0;
    if (isTap) _fwdTaps++;
    if (_fwdCount > 0) return;
    if (!_fwdGroupDragged) {
        if (_fwdTaps >= 2) {
            ogmd_ios_input_pulse_buttons(OGMD_PAD_CROSS, 110); // two-finger tap = Cancel
        } else if (_fwdTaps == 1) {
            if (![self callDirectTouchOnTapAtPoint:p]) {
                if (_sceneState == OGMD_SCENE_MAP)
                    fprintf(stderr, "[ios-touch] forwarded tap direct rejected on map -> drop (no Circle)\n");
                else
                    ogmd_ios_input_pulse_buttons(OGMD_PAD_CIRCLE, 110);
            }
        }
    }
    _fwdTaps = 0;
    _fwdGroupDragged = NO;
    [self twoFingerReset];
    [self forgetTactical];
}

// ===========================================================================
// Hit routing: one touch target, Android MainActivity.dispatchTouchEvent order
// ===========================================================================
- (BOOL)hasActiveRoute:(OGMDRoute)route {
    for (id key in _routes.keyEnumerator) {
        if ([_routes objectForKey:key].integerValue == route) return YES;
    }
    return NO;
}

- (OGMDRoute)routeForNewTouchAtPoint:(CGPoint)p {
    if (_pickerVisible) return OGMDRoutePicker;
    if (_manualVisible) return OGMDRouteIgnore;
    if (_padEditorVisible) return OGMDRoutePadEditor;
    if (_handleTouch != nil) return OGMDRouteHandle; // same gesture's extra fingers
    if (_gaugeTouch != nil) return OGMDRouteGauge;
    if (_gaugeVisible && CGRectContainsPoint([self gaugeRect], p)) return OGMDRouteGauge;
    if ([self wheelShowingOrOpening]) {
        if (_wheelTouch == nil && ![self hasActiveRoute:OGMDRouteWheel]) return OGMDRouteWheel;
        return OGMDRouteIgnore;
    }
    if (_workshopTouch != nil) return OGMDRouteWorkshop;
    if (_workshopVisible && [self workshopHitAtPoint:p] >= 0) return OGMDRouteWorkshop;
    if (_skipBadgeTouch != nil) return OGMDRouteSkipBadge;
    if ([self skipBadgeShown] && CGRectContainsPoint([self skipBadgeRect], p)) return OGMDRouteSkipBadge;
    if (_speedBadgeTouch != nil) return OGMDRouteSpeedBadge;
    if ([self speedBadgeShown] && CGRectContainsPoint([self speedBadgeRect], p))
        return OGMDRouteSpeedBadge;
    if (CGRectContainsPoint([self handleZoneRect], p)) return OGMDRouteHandle;
    if (_virtualPadEnabled) return OGMDRoutePad;
    return OGMDRouteTactical;
}

- (void)workshopFireCell:(int)index {
    static const int keys[7] = {OGMD_PAD_L1, OGMD_PAD_LEFT, OGMD_PAD_RIGHT, OGMD_PAD_R1,
                                OGMD_PAD_CROSS, OGMD_PAD_CIRCLE, 0};
    if (index < 0 || index > 7) return;
    if (index == 7) {
        _workshopVisible = NO;
        _workshopTouch = nil;
        _workshopPressed = -1;
        [self updateCoachBar:NO];
        [self redraw];
        [OGMDFundsUI presentFromView:self];
        return;
    }
    if (index == 6) {
        _workshopVisible = NO;
        _workshopTouch = nil;
        _workshopPressed = -1;
        [self updateCoachBar:NO];
    } else if (keys[index] != 0) {
        ogmd_ios_input_pulse_buttons((uint32_t)keys[index], 120);
    }
    [self redraw];
}

// --- UIResponder touch stream --------------------------------------------
- (void)touchesBegan:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
    (void)event;
    if (_gamepadAttached && !_pickerVisible) {
        // Real touchscreen input wakes the touch overlay after a gamepad hid
        // it; the waking touch is still processed normally below.
        [self setGamepadActive:NO];
    }
    for (UITouch *touch in touches) {
        const CGPoint p = [touch locationInView:self];
        const double tms = OGMDNowMs();
        const OGMDRoute route = [self routeForNewTouchAtPoint:p];
        [_routes setObject:@(route) forKey:touch];
        switch (route) {
        case OGMDRoutePicker:
            [self pickerTouchBegan:touch];
            break;
        case OGMDRoutePadEditor:
            [self padEditorTouchBegan:touch];
            break;
        case OGMDRouteGauge:
            if (_gaugeTouch == nil) {
                _gaugeTouch = touch;
                [self setPadTransparencyValue:[self gaugeValueAtPoint:p]];
            }
            break;
        case OGMDRouteWheel:
            [self wheelTouchBegan:touch];
            break;
        case OGMDRoutePad: {
            int pid = _nextPadId;
            _nextPadId = (_nextPadId % 30) + 1;
            [_padIds setObject:@(pid) forKey:touch];
            ogmd_vpad_down(&_vpad, pid, (float)p.x, (float)p.y);
            [self publishVirtualPad];
            [self redraw];
            break;
        }
        case OGMDRouteHandle:
            if (_handleTouch == nil) {
                [self tacticalBeginAtPoint:p timeMs:tms handleTap:YES]; // handle taps join double-tap
                _handleTouch = touch;
                _handleDownX = p.x;
                _handleDownY = p.y;
                _handleDownMs = tms;
                const CGRect hz = [self handleZoneRect];
                _handleInMargin = (p.x - hz.origin.x) < (hz.size.width - 24.0);
                _handleDragging = NO;
                _handleMoved = NO;
                if (_sceneState != OGMD_SCENE_HIDDEN) {
                    _anchorRecessed = NO;
                    [self applyAnchorAppearance];
                }
            } else {
                _handleMoved = YES;
                [self cancelTacticalInput];
            }
            [self updateDirectTouchSuppression];
            [self redraw];
            break;
        case OGMDRouteWorkshop:
            _workshopTouch = touch;
            _workshopPressed = [self workshopHitAtPoint:p];
            [self redraw];
            break;
        case OGMDRouteSpeedBadge:
            _speedBadgeTouch = touch;
            break;
        case OGMDRouteSkipBadge:
            _skipBadgeTouch = touch;
            break;
        case OGMDRouteTactical: {
            // Guide tracking (MainActivity.dispatchTouchEvent): first gameplay
            // touch starts the record; another finger marks it multi-touch.
            if (_tacticalTouchCount == 0) {
                _trackGameplayTouch = YES;
                _trackDown = p;
                _trackDownMs = tms;
                _trackMoved = NO;
                _trackMulti = NO;
            } else if (_trackGameplayTouch) {
                _trackMulti = YES;
            }
            _tacticalTouchCount++;

            if (_backCandidate == nil && p.x <= 28.0) {
                _backCandidate = touch;
                _backStart = p;
                _backTriggered = NO;
            }
            if (_forwarding) {
                [self addForwardTouch:touch atPoint:p timeMs:tms];
            } else if (_suppressContact) {
                // swallow until every finger is lifted
            } else if (_tacticalLive) {
                [self secondFingerBegan];
            } else {
                [self tacticalBeginAtPoint:p timeMs:tms handleTap:NO];
                // forgetTactical (inside tacticalBegin) clears _gameTouch, so
                // the new owning contact is recorded after it.
                _gameTouch = touch;
            }
            break;
        }
        case OGMDRouteIgnore:
        default:
            break;
        }
    }
    [self redraw];
}

- (void)touchesMoved:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
    (void)event;
    for (UITouch *touch in touches) {
        const NSNumber *routeNumber = [_routes objectForKey:touch];
        if (routeNumber == nil) continue;
        const OGMDRoute route = (OGMDRoute)routeNumber.integerValue;
        const CGPoint p = [touch locationInView:self];
        switch (route) {
        case OGMDRoutePicker:
            [self pickerTouchMoved:touch];
            break;
        case OGMDRoutePadEditor:
            [self padEditorTouchMoved:touch];
            break;
        case OGMDRouteGauge:
            if (touch == _gaugeTouch) [self setPadTransparencyValue:[self gaugeValueAtPoint:p]];
            break;
        case OGMDRouteWheel:
            [self wheelTouchMoved:touch];
            break;
        case OGMDRoutePad: {
            NSNumber *pid = [_padIds objectForKey:touch];
            if (pid == nil) break;
            ogmd_vpad_move(&_vpad, pid.intValue, (float)p.x, (float)p.y);
            [self publishVirtualPad];
            [self redraw];
            break;
        }
        case OGMDRouteHandle:
            if (touch == _handleTouch) {
                if (hypot(p.x - _handleDownX, p.y - _handleDownY) > 16.0) _handleMoved = YES;
                const CGFloat pull = (_sceneState == OGMD_SCENE_HIDDEN)
                                         ? 18.0
                                         : (_handleInMargin ? 16.0 : 12.0);
                if (!_handleDragging && (_handleDownX - p.x) > pull) {
                    _handleDragging = YES;
                    OGMDHapticTick();
                    if (![self wheelShowingOrOpening]) [self openRadial];
                }
            }
            break;
        case OGMDRouteWorkshop:
            if (touch == _workshopTouch) {
                const int idx = [self workshopHitAtPoint:p];
                if (idx != _workshopPressed) {
                    _workshopPressed = idx;
                    [self redraw];
                }
            }
            break;
        case OGMDRouteTactical: {
            if (_trackGameplayTouch && !_trackMoved &&
                hypot(p.x - _trackDown.x, p.y - _trackDown.y) > 16.0) {
                _trackMoved = YES;
                [self markGestureLearned:OGMD_GESTURE_DRAG];
            }
            if ([self tryBackSwipeWithTouch:touch phase:0]) break;
            if (_forwarding) {
                [self forwardTouchMoved:touch];
            } else if (touch == _gameTouch && _tacticalLive) {
                ogmd_stick_move(&_stick, (float)p.x, (float)p.y);
                [self pushStick];
                if (ogmd_stick_dragged(&_stick)) [self endHold];
            }
            break;
        }
        default:
            break;
        }
    }
}

- (void)touchesEnded:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
    (void)event;
    for (UITouch *touch in touches) {
        const NSNumber *routeNumber = [_routes objectForKey:touch];
        const OGMDRoute route = routeNumber != nil ? (OGMDRoute)routeNumber.integerValue : OGMDRouteIgnore;
        const CGPoint p = [touch locationInView:self];
        const double tms = OGMDNowMs();
        const NSNumber *pidNumber = [_padIds objectForKey:touch];
        [_routes removeObjectForKey:touch];
        [_padIds removeObjectForKey:touch];
        switch (route) {
        case OGMDRoutePicker:
            [self pickerTouchEnded:touch cancelled:NO];
            break;
        case OGMDRoutePadEditor:
            [self padEditorTouchEnded:touch cancelled:NO];
            break;
        case OGMDRouteGauge:
            if (touch == _gaugeTouch) {
                [self setPadTransparencyValue:[self gaugeValueAtPoint:p]];
                _gaugeTouch = nil;
                [NSUserDefaults.standardUserDefaults setInteger:_padTransparency
                                                         forKey:OGMDKeyPadTransparency];
            }
            break;
        case OGMDRouteWheel:
            [self wheelTouchEnded:touch cancelled:NO];
            break;
        case OGMDRoutePad:
            if (pidNumber != nil) {
                ogmd_vpad_up(&_vpad, pidNumber.intValue);
                [self publishVirtualPad];
                [self redraw];
            }
            break;
        case OGMDRouteHandle:
            if (touch == _handleTouch) {
                const CFTimeInterval heldMs = tms - _handleDownMs;
                const BOOL dragged = _handleDragging;
                const BOOL inMargin = _handleInMargin;
                _handleTouch = nil;
                _handleDragging = NO;
                [self updateDirectTouchSuppression];
                if (!dragged && _sceneState != OGMD_SCENE_HIDDEN) {
                    if (!_virtualPadEnabled && inMargin && !_handleMoved &&
                        heldMs < OGMD_STICK_TAP_MS &&
                        hypot(p.x - _handleDownX, p.y - _handleDownY) <= 16.0) {
                        _wheelFallback = YES;
                        [self completeTapAtPoint:p timeMs:tms];
                    } else {
                        OGMDHapticTick();
                        [self toggleRadial];
                    }
                }
            }
            break;
        case OGMDRouteWorkshop:
            if (touch == _workshopTouch) {
                const int pressed = _workshopPressed;
                _workshopTouch = nil;
                _workshopPressed = -1;
                if (pressed >= 0 && [self workshopHitAtPoint:p] == pressed) {
                    OGMDHapticTick();
                    [self workshopFireCell:pressed];
                }
                [self redraw];
            }
            break;
        case OGMDRouteSpeedBadge:
            if (touch == _speedBadgeTouch) {
                _speedBadgeTouch = nil;
                if ([self speedBadgeShown] && CGRectContainsPoint([self speedBadgeRect], p)) {
                    OGMDHapticKey();
                    [self setSpeedMode:OGMD_SPEED_1X];
                }
            }
            break;
        case OGMDRouteSkipBadge:
            if (touch == _skipBadgeTouch) {
                _skipBadgeTouch = nil;
                if ([self skipBadgeShown] && CGRectContainsPoint([self skipBadgeRect], p)) {
                    OGMDHapticKey();
                    [self setAutoSkipBattle:NO];
                }
            }
            break;
        case OGMDRouteTactical: {
            if (_tacticalTouchCount > 0) _tacticalTouchCount--;
            if (_trackGameplayTouch && _tacticalTouchCount == 0) {
                const double dt = tms - _trackDownMs;
                if (!_trackMoved && dt < OGMD_STICK_TAP_MS) {
                    if (_trackMulti) {
                        [self markGestureLearned:OGMD_GESTURE_BACK];
                    } else {
                        [self markGestureLearned:OGMD_GESTURE_TAP];
                        _rippleX = _trackDown.x;
                        _rippleY = _trackDown.y;
                        _rippleProgress = 0.0;
                        _rippleActive = YES;
                        [self ensureDisplayLink];
                    }
                }
                _trackGameplayTouch = NO;
            }
            if (touch == _backCandidate) {
                const BOOL triggered = _backTriggered;
                _backCandidate = nil;
                _backTriggered = NO;
                if (triggered) break;
            }
            if (_forwarding) {
                [self forwardTouchEnded:touch cancelled:NO atPoint:p];
            } else if (_suppressContact) {
                if (_tacticalTouchCount == 0) [self forgetTactical];
            } else if (touch == _gameTouch && _tacticalLive) {
                [self tacticalUpAtPoint:p timeMs:tms];
            }
            break;
        }
        default:
            break;
        }
    }
    [self redraw];
}

- (void)touchesCancelled:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
    (void)event;
    if (_pickerVisible) {
        for (UITouch *touch in touches) {
            [self pickerTouchEnded:touch cancelled:YES];
            [_routes removeObjectForKey:touch];
        }
        [self redraw];
        return;
    }
    for (UITouch *touch in touches) {
        const NSNumber *routeNumber = [_routes objectForKey:touch];
        const OGMDRoute route = routeNumber != nil ? (OGMDRoute)routeNumber.integerValue : OGMDRouteIgnore;
        const NSNumber *pidNumber = [_padIds objectForKey:touch];
        [_routes removeObjectForKey:touch];
        [_padIds removeObjectForKey:touch];
        switch (route) {
        case OGMDRoutePad:
            if (pidNumber != nil) ogmd_vpad_up(&_vpad, pidNumber.intValue);
            [self publishVirtualPad];
            break;
        case OGMDRoutePadEditor:
            [self padEditorTouchEnded:touch cancelled:YES];
            break;
        case OGMDRouteGauge:
            if (touch == _gaugeTouch) _gaugeTouch = nil;
            break;
        case OGMDRouteWheel:
            [self wheelTouchEnded:touch cancelled:YES];
            break;
        case OGMDRouteHandle:
            if (touch == _handleTouch) {
                _handleTouch = nil;
                _handleDragging = NO;
                [self cancelTacticalInput];
                if (_sceneState != OGMD_SCENE_HIDDEN) [self scheduleAnchorRecessAfterMs:3500.0];
            }
            break;
        case OGMDRouteWorkshop:
            if (touch == _workshopTouch) {
                _workshopTouch = nil;
                _workshopPressed = -1;
                [self redraw];
            }
            break;
        case OGMDRouteSpeedBadge:
            if (touch == _speedBadgeTouch) _speedBadgeTouch = nil;
            break;
        case OGMDRouteSkipBadge:
            if (touch == _skipBadgeTouch) _skipBadgeTouch = nil;
            break;
        case OGMDRouteTactical: {
            if (_tacticalTouchCount > 0) _tacticalTouchCount--;
            if (touch == _backCandidate) {
                _backCandidate = nil;
                _backTriggered = NO;
            }
            [self cancelTacticalInput];
            if (_tacticalTouchCount == 0) _trackGameplayTouch = NO;
            break;
        }
        default:
            break;
        }
    }
    [self updateDirectTouchSuppression];
    [self redraw];
}

// ===========================================================================
// Drawing (UIKit drawRect -> CoreGraphics, same layout numbers as Android)
// ===========================================================================
static const CGFloat kOGMDPi = 3.14159265358979323846;
static const uint32_t kOGMDShadowRGB = 0x040a16;
static const uint32_t kOGMDShadowEdge = 0x66040a16;

static CGFloat og_easeOutCubic(CGFloat t) {
    const CGFloat u = 1.0 - OGMDClamp(t, 0.0, 1.0);
    return 1.0 - u * u * u;
}
static CGFloat og_overshoot(CGFloat t, CGFloat tension) {
    const CGFloat x = OGMDClamp(t, 0.0, 1.0) - 1.0;
    return x * x * ((tension + 1.0) * x + tension) + 1.0;
}
static void og_setStroke(CGContextRef c, uint32_t argb, CGFloat width) {
    CGContextSetStrokeColorWithColor(c, OGMDColor(argb).CGColor);
    CGContextSetLineWidth(c, width);
    CGContextSetLineCap(c, kCGLineCapRound);
    CGContextSetLineJoin(c, kCGLineJoinRound);
}
static void og_setFill(CGContextRef c, uint32_t argb) {
    CGContextSetFillColorWithColor(c, OGMDColor(argb).CGColor);
}
static void og_line(CGContextRef c, CGFloat x1, CGFloat y1, CGFloat x2, CGFloat y2) {
    CGContextMoveToPoint(c, x1, y1);
    CGContextAddLineToPoint(c, x2, y2);
    CGContextStrokePath(c);
}
static void og_circleStroke(CGContextRef c, CGFloat cx, CGFloat cy, CGFloat r) {
    CGContextStrokeEllipseInRect(c, CGRectMake(cx - r, cy - r, r * 2, r * 2));
}
static void og_circleFill(CGContextRef c, CGFloat cx, CGFloat cy, CGFloat r) {
    CGContextFillEllipseInRect(c, CGRectMake(cx - r, cy - r, r * 2, r * 2));
}
static void og_round_rect_fill(CGContextRef c, CGRect r, CGFloat radius, uint32_t argb) {
    CGPathRef path = CGPathCreateWithRoundedRect(r, radius, radius, NULL);
    CGContextAddPath(c, path);
    og_setFill(c, argb);
    CGContextFillPath(c);
    CGPathRelease(path);
}
static void og_round_rect_stroke(CGContextRef c, CGRect r, CGFloat radius, uint32_t argb, CGFloat width) {
    CGPathRef path = CGPathCreateWithRoundedRect(r, radius, radius, NULL);
    CGContextAddPath(c, path);
    og_setStroke(c, argb, width);
    CGContextStrokePath(c);
    CGPathRelease(path);
}

static NSMutableParagraphStyle *og_paragraph(NSTextAlignment alignment, NSLineBreakMode mode) {
    NSMutableParagraphStyle *ps = [[NSMutableParagraphStyle alloc] init];
    ps.alignment = alignment;
    ps.lineBreakMode = mode;
    return ps;
}
static NSShadow *og_text_shadow(void) {
    NSShadow *shadow = [[NSShadow alloc] init];
    shadow.shadowColor = [UIColor colorWithRed:0x04 / 255.0 green:0x08 / 255.0 blue:0x14 / 255.0 alpha:0.80];
    shadow.shadowOffset = CGSizeMake(0, 1);
    shadow.shadowBlurRadius = 1.5;
    return shadow;
}
static void og_text_in_rect(NSString *text, CGRect rect, UIFont *font, UIColor *color,
                            NSTextAlignment alignment, NSLineBreakMode mode, NSInteger maxLines) {
    if (text.length == 0) return;
    NSMutableParagraphStyle *ps = og_paragraph(alignment, mode);
    [text drawWithRect:rect
               options:NSStringDrawingUsesLineFragmentOrigin | NSStringDrawingTruncatesLastVisibleLine
            attributes:@{
                NSFontAttributeName : font,
                NSForegroundColorAttributeName : color,
                NSParagraphStyleAttributeName : ps,
                NSShadowAttributeName : og_text_shadow()
            }
               context:nil];
    (void)maxLines;
}

// ---------------------------------------------------------------------------
// Optional virtual pad: translucent deep-indigo keys, same shapes as VirtualPadView.
// ---------------------------------------------------------------------------
- (void)drawVpadControl:(int)key inContext:(CGContextRef)ctx {
    const CGFloat x = ogmd_vpad_x(&_vpad, key), y = ogmd_vpad_y(&_vpad, key);
    const BOOL active = ogmd_vpad_active(&_vpad, key);
    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, x, y);
    const float vscale = ogmd_vpad_scale(&_vpad, key);
    if (vscale != 1.0f) CGContextScaleCTM(ctx, (CGFloat)vscale, (CGFloat)vscale);
    if (key == OGMD_VPAD_PAD) {
        og_setFill(ctx, OGMD_PAD_WELL);
        og_circleFill(ctx, 0, 0, 75);
        for (int i = 0; i < 4; ++i) {
            const int bit = OGMD_VPAD_UP << i;
            const BOOL on = (_vpad.buttons & bit) != 0;
            CGMutablePathRef petal = CGPathCreateMutable();
            CGPathMoveToPoint(petal, NULL, -21, -66);
            CGPathAddLineToPoint(petal, NULL, 21, -66);
            CGPathAddLineToPoint(petal, NULL, 21, -30);
            CGPathAddLineToPoint(petal, NULL, 0, -11);
            CGPathAddLineToPoint(petal, NULL, -21, -30);
            CGPathCloseSubpath(petal);
            CGContextAddPath(ctx, petal);
            og_setStroke(ctx, kOGMDShadowEdge, 4.2);
            CGContextStrokePath(ctx);
            CGContextAddPath(ctx, petal);
            og_setFill(ctx, on ? OGMD_PAD_ACTIVE : OGMD_PAD_INK);
            CGContextFillPath(ctx);
            CGContextAddPath(ctx, petal);
            og_setStroke(ctx, on ? OGMD_PAD_EDGE_ACTIVE : OGMD_PAD_EDGE, on ? 2.2 : 2.0);
            CGContextStrokePath(ctx);
            CGPathRelease(petal);
            og_setStroke(ctx, on ? OGMD_PAD_INK : OGMD_PAD_EDGE, 3.8);
            CGContextMoveToPoint(ctx, -8, -44);
            CGContextAddLineToPoint(ctx, 0, -52);
            CGContextAddLineToPoint(ctx, 8, -44);
            CGContextStrokePath(ctx);
            CGContextRotateCTM(ctx, kOGMDPi * 0.5);
        }
    } else if (key == OGMD_VPAD_LS || key == OGMD_VPAD_RS) {
        const float sx = key == OGMD_VPAD_LS ? _vpad.lx : _vpad.rx;
        const float sy = key == OGMD_VPAD_LS ? _vpad.ly : _vpad.ry;
        const BOOL moving = sx != 0.0f || sy != 0.0f;
        og_setStroke(ctx, kOGMDShadowEdge, 4.4);
        og_circleStroke(ctx, 0, 0, 57);
        og_setFill(ctx, OGMD_PAD_BASE);
        og_circleFill(ctx, 0, 0, 57);
        og_setStroke(ctx, OGMD_PAD_EDGE, 2.0);
        og_circleStroke(ctx, 0, 0, 57);
        for (int i = 0; i < 4; ++i) {
            og_setStroke(ctx, OGMD_PAD_EDGE, 2.2);
            og_line(ctx, 0, -46, 0, -52);
            CGContextRotateCTM(ctx, kOGMDPi * 0.5);
        }
        CGContextTranslateCTM(ctx, sx * OGMD_VPAD_STICK_TRAVEL, sy * OGMD_VPAD_STICK_TRAVEL);
        og_setStroke(ctx, kOGMDShadowEdge, 4.2);
        og_circleStroke(ctx, 0, 0, 31);
        og_setFill(ctx, moving ? OGMD_PAD_STICK_ACTIVE : OGMD_PAD_STICK);
        og_circleFill(ctx, 0, 0, 31);
        og_setStroke(ctx, moving ? OGMD_PAD_EDGE_ACTIVE : OGMD_PAD_EDGE, 2.0);
        og_circleStroke(ctx, 0, 0, 31);
        og_setStroke(ctx, 0x55a9c3d9, 1.4);
        og_circleStroke(ctx, 0, 0, 24);
    } else if (key == OGMD_VPAD_L1 || key == OGMD_VPAD_L2 || key == OGMD_VPAD_R1 ||
               key == OGMD_VPAD_R2 || key == OGMD_VPAD_OPTIONS) {
        const uint32_t ink = active ? OGMD_PAD_ACTIVE : OGMD_PAD_INK;
        og_setStroke(ctx, kOGMDShadowEdge, 4.2);
        og_round_rect_stroke(ctx, CGRectMake(-47, -22, 94, 44), 15, kOGMDShadowEdge, 4.2);
        og_round_rect_fill(ctx, CGRectMake(-47, -22, 94, 44), 15, ink);
        og_round_rect_stroke(ctx, CGRectMake(-47, -22, 94, 44), 15,
                             active ? OGMD_PAD_EDGE_ACTIVE : OGMD_PAD_EDGE, active ? 2.2 : 2.0);
        NSString *name = key == OGMD_VPAD_L1 ? @"L1" : key == OGMD_VPAD_L2 ? @"L2" :
                         key == OGMD_VPAD_R1 ? @"R1" : key == OGMD_VPAD_R2 ? @"R2" : @"OPTIONS";
        OGMDDrawCenteredText(name, 0, 0, name.length == 2 ? 21.0 : 15.0, 86.0,
                             active ? OGMDColor(OGMD_PAD_INK) : OGMDColor(OGMD_TEXT_MUTED), YES);
    } else {
        uint32_t accent = OGMD_PS_CIRCLE;
        if (key == OGMD_VPAD_CROSS) accent = OGMD_PS_CROSS;
        else if (key == OGMD_VPAD_TRIANGLE) accent = OGMD_PS_TRIANGLE;
        else if (key == OGMD_VPAD_SQUARE) accent = OGMD_PS_SQUARE;
        og_setStroke(ctx, kOGMDShadowEdge, 4.2);
        og_circleStroke(ctx, 0, 0, 29);
        og_setFill(ctx, active ? OGMD_PAD_ACTIVE : OGMD_PAD_INK);
        og_circleFill(ctx, 0, 0, 29);
        og_setStroke(ctx, active ? OGMD_PAD_EDGE_ACTIVE : OGMD_PAD_EDGE, active ? 2.2 : 2.0);
        og_circleStroke(ctx, 0, 0, 29);
        og_setStroke(ctx, active ? OGMD_PAD_INK : accent, 3.8);
        if (key == OGMD_VPAD_CIRCLE) {
            og_circleStroke(ctx, 0, 0, 14);
        } else if (key == OGMD_VPAD_SQUARE) {
            CGContextStrokeRect(ctx, CGRectMake(-12, -12, 24, 24));
        } else if (key == OGMD_VPAD_CROSS) {
            og_line(ctx, -11, -11, 11, 11);
            og_line(ctx, -11, 11, 11, -11);
        } else {
            CGContextMoveToPoint(ctx, 0, -15);
            CGContextAddLineToPoint(ctx, 16, 12);
            CGContextAddLineToPoint(ctx, -16, 12);
            CGContextClosePath(ctx);
            CGContextStrokePath(ctx);
        }
    }
    CGContextRestoreGState(ctx);
}

- (void)drawVirtualPadLayer:(CGContextRef)ctx {
    if (!_virtualPadEnabled || _vpad.unit <= 0.0f) return;
    static const int order[12] = {OGMD_VPAD_PAD,       OGMD_VPAD_LS,     OGMD_VPAD_RS,
                                  OGMD_VPAD_TRIANGLE,  OGMD_VPAD_CIRCLE, OGMD_VPAD_CROSS,
                                  OGMD_VPAD_SQUARE,    OGMD_VPAD_L2,     OGMD_VPAD_L1,
                                  OGMD_VPAD_R1,        OGMD_VPAD_R2,     OGMD_VPAD_OPTIONS};
    const BOOL wheelOpen = _padWheelOpen;
    const float optionsX = ogmd_vpad_x(&_vpad, OGMD_VPAD_OPTIONS);
    CGContextSaveGState(ctx);
    CGContextSetAlpha(ctx, _padEditorVisible ? 1.0 : 1.0 - (CGFloat)_padTransparency / 100.0);
    CGContextScaleCTM(ctx, (CGFloat)_vpad.unit, (CGFloat)_vpad.unit);
    for (int i = 0; i < 12; ++i) {
        const int key = order[i];
        if (!ogmd_vpad_visible(&_vpad, key)) continue;
        if (wheelOpen && ogmd_vpad_x(&_vpad, key) > optionsX) continue;
        [self drawVpadControl:key inContext:ctx];
    }
    CGContextRestoreGState(ctx);
}

// ---------------------------------------------------------------------------
// Tactile feedback: tap ripple + left-edge back pull-tab + right-edge handle
// ---------------------------------------------------------------------------
- (void)drawFeedbackLayer:(CGContextRef)ctx {
    if (_rippleActive && _rippleProgress < 0.999) {
        const CGFloat p = _rippleProgress;
        const CGFloat a = (1.0 - p) * 190.0 / 255.0;
        const CGFloat r = 8.0 + p * 18.0;
        CGContextSetStrokeColorWithColor(ctx, OGMDColorAlpha(OGMD_ICE, a).CGColor);
        CGContextSetLineWidth(ctx, 1.4);
        og_circleStroke(ctx, _rippleX, _rippleY, r);
        CGContextSetStrokeColorWithColor(ctx, OGMDColorAlpha(OGMD_CYAN, (1.0 - p) * 210.0 / 255.0).CGColor);
        CGContextSetLineWidth(ctx, 1.3);
        const CGFloat armIn = r * 0.48, armOut = r + 4.0;
        og_line(ctx, _rippleX - armOut, _rippleY, _rippleX - armIn, _rippleY);
        og_line(ctx, _rippleX + armIn, _rippleY, _rippleX + armOut, _rippleY);
        og_line(ctx, _rippleX, _rippleY - armOut, _rippleX, _rippleY - armIn);
        og_line(ctx, _rippleX, _rippleY + armIn, _rippleX, _rippleY + armOut);
    }
    if (_backActive && _backProgress > 0.01) {
        // Android ValueAnimator.ofFloat(0,1,1,0) over 460 ms.
        const CGFloat raw = _backProgress;
        const CGFloat p = raw < 0.45 ? raw / 0.45 : (raw < 0.62 ? 1.0 : MAX(0.0, 1.0 - (raw - 0.62) / 0.38));
        if (p > 0.01) {
            const CGFloat textW = OGMDTextWidth(_backLabel, 14.0, YES);
            const CGFloat tabW = MAX(72.0, textW + 26.0), tabH = 34.0;
            // W3159: sit just below the top-left corner curve instead of at
            // 0.30 H.  Core helper: 0.17 H (= 68.34 pt at 402 H), clamped on
            // short older screens to keep 3 pt clear of the ~210 pt side notch.
            const CGFloat cy = (CGFloat)ogmd_back_tab_center_y((double)self.bounds.size.height);
            const CGFloat tx = -tabW * (1.0 - p), top = cy - tabH * 0.5, bot = cy + tabH * 0.5;
            const CGFloat notch = 9.0;
            CGMutablePathRef path = CGPathCreateMutable();
            CGPathMoveToPoint(path, NULL, tx, top);
            CGPathAddLineToPoint(path, NULL, tx + tabW - notch, top);
            CGPathAddLineToPoint(path, NULL, tx + tabW, top + notch);
            CGPathAddLineToPoint(path, NULL, tx + tabW, bot - notch);
            CGPathAddLineToPoint(path, NULL, tx + tabW - notch, bot);
            CGPathAddLineToPoint(path, NULL, tx, bot);
            CGPathCloseSubpath(path);
            CGContextAddPath(ctx, path);
            CGContextSetFillColorWithColor(ctx, OGMDColorAlpha(OGMD_PLATE_SOFT_BOTTOM & 0xffffff, p * 0.80).CGColor);
            CGContextFillPath(ctx);
            CGContextAddPath(ctx, path);
            CGContextSetStrokeColorWithColor(ctx, OGMDColorAlpha(OGMD_BORDER, p * 185.0 / 255.0).CGColor);
            CGContextSetLineWidth(ctx, 1.1);
            CGContextStrokePath(ctx);
            CGPathRelease(path);
            const CGFloat textH = [_backLabel sizeWithAttributes:@{NSFontAttributeName : OGMDFont(14.0, YES)}].height;
            [_backLabel drawInRect:CGRectMake(tx + 12.0, cy - textH * 0.5, textW + 4.0, textH)
                   withAttributes:@{
                       NSFontAttributeName : OGMDFont(14.0, YES),
                       NSForegroundColorAttributeName : OGMDColorAlpha(OGMD_TEXT, p * 238.0 / 255.0),
                       NSParagraphStyleAttributeName : og_paragraph(NSTextAlignmentLeft, NSLineBreakByClipping),
                       NSShadowAttributeName : og_text_shadow()
                   }];
        }
    }
}

- (void)drawBeaconPulse:(CGContextRef)ctx {
    if (!_beaconActive) return;
    const CGFloat cx = self.bounds.size.width - 10.0;
    const CGFloat cy = self.bounds.size.height * 0.5 + 24.0;
    for (int k = 0; k < 2; ++k) {
        const CGFloat p = fmod((double)_beaconPhase + k * 0.5, 1.0);
        const CGFloat r = 10.0 + p * 36.0;
        CGContextSetStrokeColorWithColor(ctx, OGMDColorAlpha(OGMD_ICE & 0xffffff, (1.0 - p) * 165.0 / 255.0).CGColor);
        CGContextSetLineWidth(ctx, 1.8);
        og_circleStroke(ctx, cx, cy, r);
    }
}

- (void)drawHandleLayer:(CGContextRef)ctx {
    if (_sceneState == OGMD_SCENE_HIDDEN && _anchorAlpha <= 0.001) return;
    const CGFloat centerY = self.bounds.size.height * 0.5 + 24.0;
    const CGFloat x = self.bounds.size.width - 24.0 + _anchorInset;
    const CGRect art = CGRectMake(x, centerY - 28.0, 24.0, 56.0);
    CGContextSaveGState(ctx);
    CGContextSetAlpha(ctx, _anchorAlpha);
    UIImage *edge = [UIImage imageNamed:@"mecha_edge_anchor"];
    if (edge != nil) {
        [edge drawInRect:art blendMode:kCGBlendModeNormal alpha:1.0];
    } else {
        og_round_rect_fill(ctx, art, 4.0, OGMD_PLATE_MID);
        og_round_rect_stroke(ctx, art, 4.0, OGMD_BORDER, 1.0);
        CGContextSetStrokeColorWithColor(ctx, OGMDColor(OGMD_ICE).CGColor);
        og_line(ctx, x + 12.0, centerY - 16.0, x + 4.0, centerY);
        og_line(ctx, x + 4.0, centerY, x + 12.0, centerY + 16.0);
    }
    CGContextRestoreGState(ctx);
}

- (void)drawBeaconBanner:(CGContextRef)ctx {
    if (!_beaconActive) return;
    NSString *text = @"◄ 點此展開戰術指令盤（含 2× 加速）";
    const CGFloat tw = OGMDTextWidth(text, 14.0, NO);
    const CGFloat w = tw + 24.0, h = 32.0;
    const CGRect r = CGRectMake(self.bounds.size.width - 32.0 - w, self.bounds.size.height * 0.5 + 24.0 - h * 0.5, w, h);
    OGMDDrawPlate(ctx, r, 8.0, OGMD_PLATE_SOFT_TOP, OGMD_PLATE_SOFT_MID, OGMD_PLATE_SOFT_BOTTOM,
                  OGMD_BORDER_SOFT, OGMD_ICE, 0.0);
    OGMDDrawCenteredText(text, CGRectGetMidX(r), CGRectGetMidY(r), 14.0, w - 20.0, OGMDColor(OGMD_TEXT), NO);
}

- (void)drawBadges:(CGContextRef)ctx {
    if ([self speedBadgeShown]) {
        const CGFloat alpha = _sceneState == OGMD_SCENE_HIDDEN ? 0.82 : 1.0;
        const CGRect r = [self speedBadgeRect];
        CGContextSaveGState(ctx);
        CGContextSetAlpha(ctx, alpha);
        OGMDDrawPlate(ctx, r, 8.0, OGMD_PLATE_TOP, OGMD_PLATE_MID, OGMD_PLATE_BOTTOM, OGMD_BORDER,
                      [self speedBadgeColor], 0.0);
        OGMDDrawCenteredText([self speedBadgeText], CGRectGetMidX(r), CGRectGetMidY(r), 15.0,
                             r.size.width - 24.0, OGMDColor([self speedBadgeColor]), YES);
        CGContextRestoreGState(ctx);
    }
    if ([self skipBadgeShown]) {
        const CGRect r = [self skipBadgeRect];
        CGContextSaveGState(ctx);
        CGContextSetAlpha(ctx, 0.92);
        OGMDDrawPlate(ctx, r, 8.0, OGMD_PLATE_TOP, OGMD_PLATE_MID, OGMD_PLATE_BOTTOM, OGMD_BORDER,
                      OGMD_GOLD, 0.0);
        OGMDDrawCenteredText(@"自動跳過", CGRectGetMidX(r), CGRectGetMidY(r), 15.0, r.size.width - 24.0,
                             OGMDColor(OGMD_GOLD), YES);
        CGContextRestoreGState(ctx);
    }
}

- (void)drawWorkshopDock:(CGContextRef)ctx {
    if (!_workshopVisible) return;
    static NSString *labels[7] = {@"上一機", @"−", @"＋", @"下一機", @"返回", @"確定", @"收起"};
    CGFloat lefts[7], rights[7], divs[2];
    OGMDWorkshopLayout(self.bounds.size.width, lefts, rights, divs);
    const CGRect r = [self workshopRect];
    OGMDDrawPlate(ctx, r, 8.0, OGMD_PLATE_TOP, OGMD_PLATE_MID, OGMD_PLATE_BOTTOM, OGMD_BORDER,
                  OGMD_ICE, 0.0);
    if (_workshopPressed >= 0 && _workshopPressed < 7) {
        const int i = _workshopPressed;
        const uint32_t tint = i == 5 ? 0xd8be8e : (i == 6 ? 0xc0d0dc : 0xa9c3d9);
        const CGRect band = CGRectMake(lefts[i] + 2.0, r.origin.y + 9.0, MAX(0.0, rights[i] - lefts[i] - 4.0),
                                       r.size.height - 18.0);
        og_round_rect_fill(ctx, band, 3.0, (uint32_t)(tint | 0x30000000));
    }
    og_setStroke(ctx, 0x339fb9cd, 0.8);
    og_line(ctx, divs[0], r.origin.y + 9.5, divs[0], r.origin.y + r.size.height - 9.5);
    og_line(ctx, divs[1], r.origin.y + 9.5, divs[1], r.origin.y + r.size.height - 9.5);
    for (int i = 0; i < 7; ++i) {
        const uint32_t color = i == 5 ? OGMD_GOLD : (i == 6 ? OGMD_TEXT_DIM : OGMD_TEXT);
        const CGFloat cx = (lefts[i] + rights[i]) * 0.5;
        CGFloat tx = cx;
        if (i == 6) {
            // Chevron icon + label, grouped and centred like WorkshopDock.drawCard.
            const CGFloat iconW = 9.0, gap = 4.0;
            const CGFloat tw = OGMDTextWidth(labels[i], 14.0, YES);
            const CGFloat start = cx - (iconW + gap + tw) * 0.5;
            const CGFloat icx = start + iconW * 0.5, cy = r.origin.y + r.size.height * 0.5;
            CGContextSaveGState(ctx);
            og_setStroke(ctx, color, 1.7);
            og_line(ctx, icx - 3.6, cy - 3.2, icx, cy + 0.3);
            og_line(ctx, icx, cy + 0.3, icx + 3.6, cy - 3.2);
            og_line(ctx, icx - 4.0, cy + 3.8, icx + 4.0, cy + 3.8);
            CGContextRestoreGState(ctx);
            tx = start + iconW + gap + tw * 0.5;
        }
        OGMDDrawCenteredText(labels[i], tx, r.origin.y + r.size.height * 0.5, 14.0, rights[i] - lefts[i] - 4.0,
                             OGMDColor(color), YES);
        if (i == 5) {
            const CGFloat barW = MIN(rights[i] - lefts[i] - 14.0, 26.0);
            CGContextSaveGState(ctx);
            og_setStroke(ctx, OGMD_GOLD, 1.5);
            og_line(ctx, cx - barW * 0.5, r.origin.y + 10.5, cx + barW * 0.5, r.origin.y + 10.5);
            CGContextRestoreGState(ctx);
        }
    }
    const CGRect chip = [self fundsChipRect];
    OGMDDrawPlate(ctx, chip, 8.0, OGMD_PLATE_TOP, OGMD_PLATE_MID, OGMD_PLATE_BOTTOM, OGMD_CYAN, OGMD_ICE,
                  _workshopPressed == 7 ? 0.65 : 0.0);
    OGMDDrawCenteredText(@"资金修改器", CGRectGetMidX(chip), CGRectGetMidY(chip), 14.0,
                         chip.size.width - 12.0, OGMDColor(OGMD_GOLD), YES);
}

- (void)drawPadTransparencyGauge:(CGContextRef)ctx {
    if (!_gaugeVisible) return;
    const CGRect r = [self gaugeRect];
    OGMDDrawPlate(ctx, r, 8.0, OGMD_PLATE_TOP, OGMD_PLATE_MID, OGMD_PLATE_BOTTOM, OGMD_BORDER, OGMD_CYAN,
                  _gaugeTouch != nil ? 0.65 : 0.0);
    NSString *label = [NSString stringWithFormat:@"透明度 %d%%", (int)_padTransparency];
    OGMDDrawLeftText(label, r.origin.x + 16.0, r.origin.y + 24.0, 13.0, 160.0, OGMDColor(OGMD_TEXT), NO);
    const CGFloat maxLabel = OGMDTextWidth(@"透明度 85%", 13.0, NO);
    const CGFloat trackLeft = r.origin.x + 16.0 + maxLabel + 8.0;
    const CGFloat trackRight = r.origin.x + r.size.width - 16.0;
    const CGFloat cy = r.origin.y + r.size.height * 0.5, half = 2.2;
    const CGFloat top = cy - half, bottom = cy + half;
    CGMutablePathRef track = CGPathCreateMutable();
    CGPathMoveToPoint(track, NULL, trackLeft + half, top);
    CGPathAddLineToPoint(track, NULL, trackRight, top);
    CGPathAddLineToPoint(track, NULL, trackRight - half, bottom);
    CGPathAddLineToPoint(track, NULL, trackLeft, bottom);
    CGPathCloseSubpath(track);
    CGContextAddPath(ctx, track);
    og_setFill(ctx, 0xcc101f3c);
    CGContextFillPath(ctx);
    const CGFloat frac = (CGFloat)_padTransparency / 85.0;
    const CGFloat cursorLeft = trackLeft + 4.0, cursorRight = trackRight - 4.0;
    const CGFloat cursorX = cursorLeft + (cursorRight - cursorLeft) * frac;
    CGContextSaveGState(ctx);
    CGContextClipToRect(ctx, CGRectMake(trackLeft - 1.0, top - 1.0, MAX(0.0, cursorX - trackLeft + 1.0), bottom - top + 2.0));
    CGContextAddPath(ctx, track);
    {
        const CGFloat comps[3][4] = {{0x4e / 255.0, 0x74 / 255.0, 0x80 / 255.0, 1.0},
                                     {0x7f / 255.0, 0xad / 255.0, 0xb4 / 255.0, 1.0},
                                     {0x9b / 255.0, 0xc3 / 255.0, 0xc8 / 255.0, 1.0}};
        const CGFloat locs[3] = {0.0, 0.58, 1.0};
        CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
        CGGradientRef g = CGGradientCreateWithColorComponents(space, &comps[0][0], locs, 3);
        CGColorSpaceRelease(space);
        CGContextDrawLinearGradient(ctx, g, CGPointMake(trackLeft, 0), CGPointMake(trackRight, 0), 0);
        CGGradientRelease(g);
    }
    CGContextRestoreGState(ctx);
    CGContextAddPath(ctx, track);
    og_setStroke(ctx, 0xb39fb9cd, 0.8);
    CGContextStrokePath(ctx);
    CGPathRelease(track);
    // Slanted 6 x 14 cursor.
    CGMutablePathRef cursor = CGPathCreateMutable();
    CGPathMoveToPoint(cursor, NULL, cursorX - 3.0 + 1.7, cy - 7.0);
    CGPathAddLineToPoint(cursor, NULL, cursorX + 3.0, cy - 7.0);
    CGPathAddLineToPoint(cursor, NULL, cursorX + 3.0 - 1.7, cy + 7.0);
    CGPathAddLineToPoint(cursor, NULL, cursorX - 3.0, cy + 7.0);
    CGPathCloseSubpath(cursor);
    CGContextAddPath(ctx, cursor);
    og_setStroke(ctx, kOGMDShadowEdge, 1.6);
    CGContextStrokePath(ctx);
    CGContextAddPath(ctx, cursor);
    og_setFill(ctx, 0xffe3ebf2);
    CGContextFillPath(ctx);
    CGPathRelease(cursor);
    og_setStroke(ctx, OGMD_CYAN, 0.9);
    og_line(ctx, cursorX - 0.3, cy - 4.2, cursorX + 0.3, cy + 4.2);
}

- (void)drawCoachBar:(CGContextRef)ctx {
    if (!_coachVisible) return;
    static NSString *items[4] = {@"單指點選確認", @"按住拖曳搖桿", @"左緣滑動返回", @"右緣指令盤"};
    const CGFloat W = self.bounds.size.width, H = self.bounds.size.height;
    const CGFloat h = 24.0;
    const CGFloat top = H - 8.0 - h;
    // Feathered deep-indigo strip.
    {
        const CGFloat comps[5][4] = {{0x0b / 255.0, 0x14 / 255.0, 0x28 / 255.0, 0.0},
                                     {0x16 / 255.0, 0x24 / 255.0, 0x4a / 255.0, 0x8a / 255.0},
                                     {0x1c / 255.0, 0x2d / 255.0, 0x55 / 255.0, 0x9e / 255.0},
                                     {0x16 / 255.0, 0x24 / 255.0, 0x4a / 255.0, 0x8a / 255.0},
                                     {0x0b / 255.0, 0x14 / 255.0, 0x28 / 255.0, 0.0}};
        const CGFloat locs[5] = {0.08, 0.24, 0.50, 0.76, 0.92};
        CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
        CGGradientRef g = CGGradientCreateWithColorComponents(space, &comps[0][0], locs, 5);
        CGColorSpaceRelease(space);
        CGContextSaveGState(ctx);
        CGContextClipToRect(ctx, CGRectMake(0, top, W, h));
        CGContextDrawLinearGradient(ctx, g, CGPointMake(0, 0), CGPointMake(W, 0), 0);
        CGContextRestoreGState(ctx);
        CGGradientRelease(g);
    }
    NSMutableArray<NSString *> *texts = [NSMutableArray array];
    NSMutableArray<NSNumber *> *learnedFlags = [NSMutableArray array];
    for (int i = 0; i < 4; ++i) {
        const NSInteger bit = 1 << i;
        const BOOL isLearned = (_learnedMask & bit) != 0;
        const BOOL isRecent = _recentLearnedBit == bit;
        if (_coachSummary) {
            [texts addObject:items[i]];
            [learnedFlags addObject:@NO];
        } else if (!isLearned) {
            [texts addObject:items[i]];
            [learnedFlags addObject:@NO];
        } else if (isRecent) {
            [texts addObject:[@"✓ " stringByAppendingString:items[i]]];
            [learnedFlags addObject:@YES];
        }
    }
    if (texts.count == 0) return;
    NSString *sep = @"  ·  ";
    const CGFloat sepW = OGMDTextWidth(sep, 13.0, NO);
    CGFloat widths[4];
    CGFloat total = 0.0;
    for (NSUInteger i = 0; i < texts.count; ++i) {
        widths[i] = OGMDTextWidth(texts[i], 13.0, learnedFlags[i].boolValue);
        total += widths[i];
        if (i > 0) total += sepW;
    }
    const CGFloat fit = MIN(1.0, (W - 16.0) / MAX(1.0, total));
    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, W * 0.5, top + h * 0.5);
    CGContextScaleCTM(ctx, fit, fit);
    CGContextTranslateCTM(ctx, -W * 0.5, -(top + h * 0.5));
    CGFloat x = (W - total) * 0.5;
    for (NSUInteger i = 0; i < texts.count; ++i) {
        if (i > 0) {
            OGMDDrawLeftText(sep, x, top + h * 0.5, 13.0, sepW + 2.0,
                             [UIColor colorWithRed:0x9f / 255.0 green:0xb9 / 255.0 blue:0xcd / 255.0 alpha:0.45], NO);
            x += sepW;
        }
        const BOOL just = learnedFlags[i].boolValue;
        OGMDDrawLeftText(texts[i], x, top + h * 0.5, 13.0, widths[i] + 2.0,
                         OGMDColor(just ? OGMD_GOLD : OGMD_TEXT_MUTED), just);
        x += widths[i];
    }
    CGContextRestoreGState(ctx);
}

// ---------------------------------------------------------------------------
// Save / load picker panel drawing
// ---------------------------------------------------------------------------
static void og_text_centered_block(NSString *text, CGRect rect, UIFont *font, UIColor *color) {
    if (text.length == 0) return;
    NSMutableParagraphStyle *ps = og_paragraph(NSTextAlignmentCenter, NSLineBreakByWordWrapping);
    NSDictionary *attrs = @{
        NSFontAttributeName : font,
        NSForegroundColorAttributeName : color,
        NSParagraphStyleAttributeName : ps,
        NSShadowAttributeName : og_text_shadow()
    };
    const CGRect bound = [text boundingRectWithSize:CGSizeMake(rect.size.width, 2000.0)
                                            options:NSStringDrawingUsesLineFragmentOrigin
                                         attributes:attrs
                                            context:nil];
    const CGFloat y = rect.origin.y + MAX(0.0, (rect.size.height - bound.size.height) * 0.5);
    [text drawWithRect:CGRectMake(rect.origin.x, y, rect.size.width, bound.size.height + 6.0)
               options:NSStringDrawingUsesLineFragmentOrigin
            attributes:attrs
               context:nil];
}

- (void)drawPickerInContext:(CGContextRef)ctx {
    const CGSize size = self.bounds.size;
    CGContextSetFillColorWithColor(ctx, OGMDColor(0xb3091226).CGColor);
    CGContextFillRect(ctx, self.bounds);
    const CGRect panel = [self pickerPanelRect];
    OGMDDrawPlate(ctx, panel, 8.0, OGMD_PLATE_TOP, OGMD_PLATE_MID, OGMD_PLATE_BOTTOM, OGMD_BORDER, OGMD_ICE, 0.0);
    const CGRect list = [self pickerListRect];
    const NSInteger count = _picker.snapshot.count;

    NSString *heading = [NSString stringWithUTF8String:ogmd_save_model_heading(&_picker)] ?: @"";
    OGMDDrawLeftText(heading, panel.origin.x + 20.0, panel.origin.y + 12.0 + 23.0, 22.0,
                     panel.size.width - 40.0 - 110.0, OGMDColor(OGMD_TEXT), YES);
    char buffer[128];
    ogmd_save_model_counter(&_picker, buffer, sizeof(buffer));
    if (buffer[0]) {
        NSString *counter = [NSString stringWithUTF8String:buffer] ?: @"";
        const CGFloat cw = OGMDTextWidth(counter, 14.0, NO) + 4.0;
        og_text_in_rect(counter, CGRectMake(panel.origin.x + panel.size.width - 20.0 - cw,
                                            panel.origin.y + 12.0 + 23.0 - 10.0, cw, 20.0),
                        OGMDFont(14.0, NO), OGMDColor(OGMD_TEXT_MUTED), NSTextAlignmentRight,
                        NSLineBreakByClipping, 1);
    }

    const BOOL showList = !_picker.confirming && count > 0;
    if (showList) {
        CGContextSaveGState(ctx);
        CGContextClipToRect(ctx, list);
        for (NSInteger i = 0; i < count; ++i) {
            const CGFloat rowY = list.origin.y + (CGFloat)i * 79.0 - _pickerScrollOffset;
            const CGRect row = CGRectMake(list.origin.x, rowY, list.size.width, 73.0);
            if (CGRectGetMaxY(row) < list.origin.y || CGRectGetMinY(row) > CGRectGetMaxY(list)) continue;
            const OgmdSaveSlot *slot = &_picker.snapshot.slots[i];
            const BOOL selected = i == _picker.selected;
            if (selected) {
                OGMDDrawPlate(ctx, row, 8.0, OGMD_PLATE_TOP, OGMD_PLATE_MID, OGMD_PLATE_BOTTOM, OGMD_CYAN,
                              OGMD_CYAN, 0.0);
            } else {
                OGMDDrawPlate(ctx, row, 8.0, OGMD_PLATE_SOFT_TOP, OGMD_PLATE_SOFT_MID, OGMD_PLATE_SOFT_BOTTOM,
                              OGMD_BORDER_SOFT, OGMD_ICE, 0.0);
            }
            NSString *title = [NSString stringWithUTF8String:slot->title] ?: @"";
            og_text_in_rect(title, CGRectMake(row.origin.x + 18.0, row.origin.y + 7.0, row.size.width - 36.0 - 150.0, 24.0),
                            OGMDFont(17.0, YES), OGMDColor(slot->fresh ? OGMD_GOLD : OGMD_TEXT),
                            NSTextAlignmentLeft, NSLineBreakByTruncatingTail, 1);
            NSString *right;
            if (slot->fresh) {
                right = @"＋";
            } else {
                char stamp[48];
                ogmd_save_format_time(slot->time, stamp, sizeof(stamp));
                right = [NSString stringWithUTF8String:stamp] ?: @"";
            }
            og_text_in_rect(right, CGRectMake(row.origin.x + row.size.width - 18.0 - 150.0, row.origin.y + 10.0, 150.0, 20.0),
                            OGMDFont(14.0, NO), OGMDColor(slot->fresh ? OGMD_GOLD : OGMD_TEXT_MUTED),
                            NSTextAlignmentRight, NSLineBreakByClipping, 1);
            NSString *details = [NSString stringWithUTF8String:slot->details] ?: @"";
            og_text_in_rect(details, CGRectMake(row.origin.x + 18.0, row.origin.y + 34.0, row.size.width - 36.0, 34.0),
                            OGMDFont(13.0, NO), OGMDColor(OGMD_TEXT_MUTED), NSTextAlignmentLeft,
                            NSLineBreakByTruncatingTail, 2);
        }
        CGContextRestoreGState(ctx);
    } else if (_picker.confirming || count == 0) {
        // Warning includes the full save title and timestamp: needs its own
        // larger buffer than the short counter / accept labels above.
        char warningBuffer[OGMD_SAVE_TITLE_MAX + 256];
        ogmd_save_model_warning(&_picker, warningBuffer, sizeof(warningBuffer));
        NSString *warning = [NSString stringWithUTF8String:warningBuffer] ?: @"";
        og_text_centered_block(warning, CGRectInset(list, 6.0, 2.0), OGMDFont(18.0, NO), OGMDColor(OGMD_TEXT));
    }

    // Footer: cancel / accept (accept hidden when there is no slot).
    const CGRect cancelR = [self pickerCancelRect];
    const BOOL cancelAccent = _picker.confirming && !_picker.overwrite;
    if (cancelAccent) {
        OGMDDrawPlate(ctx, cancelR, 8.0, OGMD_PLATE_TOP, OGMD_PLATE_MID, OGMD_PLATE_BOTTOM, OGMD_CYAN,
                      OGMD_CYAN, 0.0);
    } else {
        OGMDDrawPlate(ctx, cancelR, 8.0, OGMD_PLATE_SOFT_TOP, OGMD_PLATE_SOFT_MID, OGMD_PLATE_SOFT_BOTTOM,
                      OGMD_BORDER_SOFT, OGMD_ICE, 0.0);
    }
    OGMDDrawCenteredText([NSString stringWithUTF8String:ogmd_save_model_cancel_label(&_picker)] ?: @"",
                         CGRectGetMidX(cancelR), CGRectGetMidY(cancelR), 16.0, cancelR.size.width - 16.0,
                         OGMDColor(OGMD_TEXT), YES);
    if (count > 0) {
        const CGRect acceptR = [self pickerAcceptRect];
        if (!_picker.confirming) {
            OGMDDrawPlate(ctx, acceptR, 8.0, OGMD_PLATE_TOP, OGMD_PLATE_MID, OGMD_PLATE_BOTTOM, OGMD_CYAN,
                          OGMD_ICE, 0.0);
        } else {
            OGMDDrawPlate(ctx, acceptR, 8.0, OGMD_DANGER_TOP, OGMD_DANGER_MID, OGMD_DANGER_BOTTOM,
                          _picker.overwrite ? OGMD_GOLD : OGMD_DANGER,
                          _picker.overwrite ? OGMD_GOLD : OGMD_DANGER, 0.0);
        }
        char acceptBuffer[96];
        ogmd_save_model_accept_label(&_picker, acceptBuffer, sizeof(acceptBuffer));
        OGMDDrawCenteredText([NSString stringWithUTF8String:acceptBuffer] ?: @"", CGRectGetMidX(acceptR),
                             CGRectGetMidY(acceptR), 16.0, acceptR.size.width - 16.0, OGMDColor(OGMD_TEXT), YES);
    }
    (void)size;
}

// ---------------------------------------------------------------------------
// Radial command wheel drawing (CommandPainter + RadialCommandView)
// ---------------------------------------------------------------------------
- (NSString *)wingLabelAtIndex:(int)i {
    switch (i) {
    case 0:
        if (_speedMode == OGMD_SPEED_2X) return @"2× 加速中";
        return _speedMode == OGMD_SPEED_SMART ? @"智能變速" : @"1× 常速";
    case 1: return @"跳過演出";
    case 2: return @"全局指令";
    case 3: return @"機體詳情";
    case 4:
        if (_wheelHot != 4) return @"切換機體";
        return _wheelLastTouchX < ogmd_wheel_slot_x(&_wheelFrame, 4.0f - (float)_wheelScroll) ? @"上一機體" : @"下一機體";
    case 5: return _autoSkipBattle ? @"自動跳過 開" : @"自動跳過 關";
    case 6:
        if (_displayScaleMode == OGMD_SCALE_FIT_16X9) return @"原生 16:9";
        return _displayScaleMode == OGMD_SCALE_SMART ? @"畫面智能" : @"畫面全屏";
    case 7: return [NSString stringWithUTF8String:ogmd_present_limit_label((int)_presentLimitFPS)];
    case 8: return _workshopVisible ? @"收起整備" : @"整備操作";
    case 9: return _virtualPadEnabled ? @"虛擬按鍵 開" : @"虛擬按鍵 關";
    case 10: return @"按鍵佈局";
    case 11: return @"操作指南";
    default: return @"";
    }
}

- (uint32_t)wingAccentAtIndex:(int)i {
    if (i == 9 && _virtualPadEnabled) return OGMD_CYAN;
    if (i == 8 && _workshopVisible) return OGMD_CYAN;
    if (i == 7 && _presentLimitFPS == OGMD_PRESENT_LIMIT_60) return OGMD_CYAN;
    if (i == 7 && _presentLimitFPS == OGMD_PRESENT_LIMIT_30) return OGMD_GOLD;
    if ((i == 0 && _speedMode == OGMD_SPEED_2X) || (i == 5 && _autoSkipBattle) ||
        (i == 6 && _displayScaleMode == OGMD_SCALE_FIT_16X9))
        return OGMD_GOLD;
    if ((i == 0 && _speedMode == OGMD_SPEED_SMART) || (i == 6 && _displayScaleMode == OGMD_SCALE_SMART))
        return OGMD_CYAN;
    return OGMD_ICE;
}

- (void)drawWingSymbol:(int)index inContext:(CGContextRef)ctx {
    // Coordinates are the CommandPainter.drawSymbol base units (-10..10),
    // with the stroke colour / width already selected and the CTM at (-57,0).
    switch (index) {
    case 0:
    case 1:
    case 5: {
        CGContextMoveToPoint(ctx, -8, -6);
        CGContextAddLineToPoint(ctx, -2, 0);
        CGContextAddLineToPoint(ctx, -8, 6);
        CGContextMoveToPoint(ctx, 0, -6);
        CGContextAddLineToPoint(ctx, 6, 0);
        CGContextAddLineToPoint(ctx, 0, 6);
        CGContextStrokePath(ctx);
        if (index != 0) {
            og_line(ctx, 10, -7, 10, 7);
        }
        if (index == 5) og_line(ctx, -8, 10, 8, 10);
        break;
    }
    case 2:
        for (int y = -6; y <= 6; y += 6) {
            og_circleFill(ctx, -8, y, 1.2);
            og_line(ctx, -3, y, 8, y);
        }
        break;
    case 3:
        og_circleStroke(ctx, 0, 0, 9);
        og_circleFill(ctx, 0, -4, 1.1);
        og_line(ctx, 0, 0, 0, 5);
        break;
    case 4:
        CGContextMoveToPoint(ctx, -4, -5);
        CGContextAddLineToPoint(ctx, -9, 0);
        CGContextAddLineToPoint(ctx, -4, 5);
        CGContextMoveToPoint(ctx, 4, -5);
        CGContextAddLineToPoint(ctx, 9, 0);
        CGContextAddLineToPoint(ctx, 4, 5);
        CGContextStrokePath(ctx);
        break;
    case 6: {
        CGPathRef outer = CGPathCreateWithRoundedRect(CGRectMake(-10, -7, 20, 14), 1, 1, NULL);
        CGContextAddPath(ctx, outer);
        CGContextStrokePath(ctx);
        CGPathRelease(outer);
        CGContextStrokeRect(ctx, CGRectMake(-5, -3, 10, 6));
        break;
    }
    case 7:
        // W3134: FPS cap wing — a small clock/gauge (time budget), directly
        // after display scale.  Four hour ticks keep it distinct from the
        // circular unit-details glyph (case 3) which has no outer ticks.
        og_circleStroke(ctx, 0, 0, 8.8);
        og_line(ctx, 0, -7.0, 0, -5.3);
        og_line(ctx, 7.0, 0, 5.3, 0);
        og_line(ctx, 0, 7.0, 0, 5.3);
        og_line(ctx, -7.0, 0, -5.3, 0);
        og_line(ctx, 0, 0, 0, -5.0);
        og_line(ctx, 0, 0, 4.0, 2.6);
        break;
    case 8:
        for (int y = -6; y <= 6; y += 6) {
            og_line(ctx, -9, y, 9, y);
            og_circleStroke(ctx, y == 0 ? 4 : -4, y, 2);
        }
        break;
    case 9: {
        CGPathRef outer = CGPathCreateWithRoundedRect(CGRectMake(-10, -6, 20, 12), 4, 4, NULL);
        CGContextAddPath(ctx, outer);
        CGContextStrokePath(ctx);
        CGPathRelease(outer);
        og_line(ctx, -7, 0, -2, 0);
        og_line(ctx, -4.5, -2.5, -4.5, 2.5);
        og_circleFill(ctx, 3, 1.5, 1.1);
        og_circleFill(ctx, 6, -1.5, 1.1);
        break;
    }
    case 10: // W3301: editable layout - four moveable key frames
        CGContextStrokeRect(ctx, CGRectMake(-9, -8, 7, 7));
        CGContextStrokeRect(ctx, CGRectMake(2, -8, 7, 7));
        CGContextStrokeRect(ctx, CGRectMake(-9, 1, 7, 7));
        CGContextStrokeRect(ctx, CGRectMake(2, 1, 7, 7));
        og_circleFill(ctx, 5.5, -4.5, 1.1);
        break;
    case 11: // W3301: operation manual - open book
        CGContextMoveToPoint(ctx, 0, -7);
        CGContextAddLineToPoint(ctx, 0, 8);
        CGContextMoveToPoint(ctx, 0, -7);
        CGContextAddQuadCurveToPoint(ctx, -5, -9, -9, -6);
        CGContextAddLineToPoint(ctx, -9, 6);
        CGContextAddQuadCurveToPoint(ctx, -5, 4, 0, 8);
        CGContextMoveToPoint(ctx, 0, -7);
        CGContextAddQuadCurveToPoint(ctx, 5, -9, 9, -6);
        CGContextAddLineToPoint(ctx, 9, 6);
        CGContextAddQuadCurveToPoint(ctx, 5, 4, 0, 8);
        CGContextStrokePath(ctx);
        og_line(ctx, -6, -3, -3, -3);
        og_line(ctx, 3, -3, 6, -3);
        og_line(ctx, -6, 1, -3, 1);
        og_line(ctx, 3, 1, 6, 1);
        break;
    default:
        break;
    }
}

- (void)drawWingAtIndex:(int)index centerX:(CGFloat)cx centerY:(CGFloat)cy width:(CGFloat)w
                  height:(CGFloat)h accent:(uint32_t)accent hot:(BOOL)hot {
    CGContextRef ctx = UIGraphicsGetCurrentContext();
    if (!ctx) return;
    const CGRect card = CGRectMake(cx - w * 0.5, cy - h * 0.5, w, h);
    OGMDDrawPlate(ctx, card, MIN(10.0, MAX(3.0, h * 0.22)), OGMD_PLATE_TOP, OGMD_PLATE_MID, OGMD_PLATE_BOTTOM,
                  OGMD_BORDER, accent, hot ? 1.0 : 0.0);
    const CGFloat sx = w / 160.0, sy = h / 46.0;
    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, cx, cy);
    CGContextScaleCTM(ctx, sx, sy);
    CGContextTranslateCTM(ctx, -57.0, 0.0);
    og_setStroke(ctx, hot ? OGMD_TEXT : accent, hot ? 2.3 : 1.9);
    [self drawWingSymbol:index inContext:ctx];
    CGContextRestoreGState(ctx);
    const CGFloat size = MIN(18.0 * sx, h * 0.42);
    OGMDDrawCenteredText([self wingLabelAtIndex:index], cx + 12.0 * sx, cy, size, 94.0 * sx,
                         OGMDColor(OGMD_TEXT), YES);
}

- (void)drawHubInContext:(CGContextRef)ctx {
    // Base units: hub centre at (0,0); the caller applies scale/rotation/alpha.
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    // Diffuse dark halo.
    {
        const CGFloat comps[6][4] = {{0x04 / 255.0, 0x0a / 255.0, 0x16 / 255.0, 0.0},
                                     {0x04 / 255.0, 0x0a / 255.0, 0x16 / 255.0, 0.0},
                                     {0x04 / 255.0, 0x0a / 255.0, 0x16 / 255.0, 0x2e / 255.0},
                                     {0x04 / 255.0, 0x0a / 255.0, 0x16 / 255.0, 0x48 / 255.0},
                                     {0x04 / 255.0, 0x0a / 255.0, 0x16 / 255.0, 0x22 / 255.0},
                                     {0x04 / 255.0, 0x0a / 255.0, 0x16 / 255.0, 0.0}};
        const CGFloat locs[6] = {0.0, 0.70, 0.78, 0.84, 0.92, 1.0};
        CGGradientRef g = CGGradientCreateWithColorComponents(space, &comps[0][0], locs, 6);
        CGContextDrawRadialGradient(ctx, g, CGPointZero, 0, CGPointZero, 42.0, 0);
        CGGradientRelease(g);
    }
    // Blue-steel outer ring, radius 31.
    {
        const CGFloat comps[5][4] = {{0xcf / 255.0, 0xe4 / 255.0, 0xf4 / 255.0, 1.0},
                                     {0xa8 / 255.0, 0xd0 / 255.0, 0xee / 255.0, 1.0},
                                     {0x62 / 255.0, 0x96 / 255.0, 0xc6 / 255.0, 1.0},
                                     {0x36 / 255.0, 0x60 / 255.0, 0x90 / 255.0, 1.0},
                                     {0x24 / 255.0, 0x41 / 255.0, 0x5f / 255.0, 1.0}};
        const CGFloat locs[5] = {0.0, 0.18, 0.45, 0.74, 1.0};
        CGGradientRef g = CGGradientCreateWithColorComponents(space, &comps[0][0], locs, 5);
        CGContextSaveGState(ctx);
        CGContextAddEllipseInRect(ctx, CGRectMake(-31, -31, 62, 62));
        CGContextClip(ctx);
        CGContextDrawLinearGradient(ctx, g, CGPointMake(-31, -31), CGPointMake(31, 31), 0);
        CGContextRestoreGState(ctx);
        CGGradientRelease(g);
    }
    // Deep indigo glass core, radius 26.1.
    {
        const uint32_t c[3] = {OGMD_PLATE_TOP, OGMD_PLATE_MID, OGMD_PLATE_BOTTOM};
        CGFloat comps[3][4];
        for (int i = 0; i < 3; ++i) {
            comps[i][0] = ((c[i] >> 16) & 0xff) / 255.0;
            comps[i][1] = ((c[i] >> 8) & 0xff) / 255.0;
            comps[i][2] = (c[i] & 0xff) / 255.0;
            comps[i][3] = ((c[i] >> 24) & 0xff) / 255.0;
        }
        const CGFloat locs[3] = {0.0, 0.42, 1.0};
        CGGradientRef g = CGGradientCreateWithColorComponents(space, &comps[0][0], locs, 3);
        CGContextSaveGState(ctx);
        CGContextAddEllipseInRect(ctx, CGRectMake(-26.1, -26.1, 52.2, 52.2));
        CGContextClip(ctx);
        CGContextDrawLinearGradient(ctx, g, CGPointMake(0, -26), CGPointMake(0, 26), 0);
        CGContextRestoreGState(ctx);
        CGGradientRelease(g);
    }
    CGColorSpaceRelease(space);
    og_setStroke(ctx, 0x88040a16, 1.5);
    og_circleStroke(ctx, 0, 0, 26.1);
    og_setStroke(ctx, 0x99a9c3d9, 1.35);
    for (int angle = 0; angle < 360; angle += 90) {
        const CGFloat a0 = (angle + 14) * kOGMDPi / 180.0, a1 = (angle + 76) * kOGMDPi / 180.0;
        CGContextAddArc(ctx, 0, 0, 23.0, a0, a1, 0);
        CGContextStrokePath(ctx);
    }
    og_setStroke(ctx, 0x40a9c3d9, 0.8);
    og_circleStroke(ctx, 0, 0, 20.4);
    for (int angle = 0; angle < 360; angle += 90) {
        const CGFloat rad = (angle - 90) * kOGMDPi / 180.0;
        const CGFloat rx = cos(rad) * 28.55, ry = sin(rad) * 28.55;
        og_setFill(ctx, 0x99040a16);
        og_circleFill(ctx, rx, ry, 1.65);
        og_setFill(ctx, 0xffe8f2fb);
        og_circleFill(ctx, rx, ry, 1.0);
    }
    OGMDDrawCenteredText(@"收起", 0, 0, 16.0, 41.0, OGMDColor(OGMD_TEXT), YES);
}

- (void)drawExitConfirmInContext:(CGContextRef)ctx {
    for (int i = 0; i < 2; ++i) {
        const CGFloat ex = _wheelFrame.hub_x - (i == 0 ? 136.0 : 28.0);
        const CGFloat ey = _wheelFrame.hub_y;
        const CGRect r = CGRectMake(ex - 50.0, ey - 22.0, 100.0, 44.0);
        if (i == 0) {
            OGMDDrawPlate(ctx, r, 8.0, OGMD_DANGER_TOP, OGMD_DANGER_MID, OGMD_DANGER_BOTTOM, OGMD_DANGER,
                          OGMD_GOLD, 0.0);
        } else {
            OGMDDrawPlate(ctx, r, 8.0, OGMD_PLATE_SOFT_TOP, OGMD_PLATE_SOFT_MID, OGMD_PLATE_SOFT_BOTTOM,
                          OGMD_BORDER_SOFT, OGMD_ICE, 0.0);
        }
        OGMDDrawCenteredText(i == 0 ? @"退出遊戲" : @"取消", ex, ey, 14.0, 86.0,
                             OGMDColor(i == 0 ? OGMD_DANGER_TEXT : OGMD_TEXT), YES);
    }
}

- (void)drawWheelInContext:(CGContextRef)ctx {
    if (!_wheelVisible || _wheelOpenProgress <= 0.001) return;
    const CGFloat t = _wheelOpenProgress;
    const OgmdWheelFrame *f = &_wheelFrame;
    const CGFloat cx = f->hub_x, cy = f->hub_y;
    // 1) Soft translucent dark-indigo tactical scrim.
    const CGFloat bgAlpha = og_easeOutCubic(MIN(1.0, t / 0.65));
    CGContextSetFillColorWithColor(ctx, OGMDColorAlpha(0x060916, bgAlpha * 0x5c / 255.0).CGColor);
    CGContextFillRect(ctx, self.bounds);
    if (_wheelConfirmExit) {
        [self drawExitConfirmInContext:ctx];
        return;
    }
    const CGFloat pCore = og_easeOutCubic(MIN(1.0, t / 0.72));
    // 2) Aged radar arc, scaling 0.56 -> 1 and rotating with wheel scroll.
    UIImage *arc = [UIImage imageNamed:@"mecha_radar_arc"];
    if (arc != nil) {
        const CGFloat arcH = f->radius_y * 2.18, arcW = arcH * arc.size.width / arc.size.height;
        const CGFloat arcScale = 0.56 + 0.44 * pCore;
        const CGFloat arcRot = (-46.0 * (1.0 - pCore) - (CGFloat)_wheelScroll * 14.0) * kOGMDPi / 180.0;
        CGContextSaveGState(ctx);
        CGContextTranslateCTM(ctx, cx, cy);
        CGContextRotateCTM(ctx, arcRot);
        CGContextScaleCTM(ctx, arcScale, arcScale);
        [arc drawInRect:CGRectMake(-arcW * 0.94, -arcH * 0.5, arcW * 1.02, arcH)
               blendMode:kCGBlendModeNormal
                   alpha:230.0 * pCore / 255.0];
        CGContextRestoreGState(ctx);
    }
    // 3) Rotary Mecha Wheel: five visible slots on a curved arc, 10 wings total
    // (W3134: wing 7 = FPS cap, inserted right below display scale).
    const CGFloat baseH = ogmd_wheel_wing_height(f), baseW = ogmd_wheel_wing_width(f);
    for (int i = 0; i < kOGMDWingCount; ++i) {
        const CGFloat slot = (CGFloat)i - _wheelScroll;
        const CGFloat edgeVis = ogmd_wheel_slot_visibility((float)slot);
        if (edgeVis <= 0.01f) continue;
        const CGFloat visIdx = OGMDClamp(slot, 0.0, 4.0);
        const CGFloat t0 = 0.06 + visIdx * 0.075;
        const CGFloat local = _wheelOpening ? OGMDClamp((t - t0) / 0.54, 0.0, 1.0) : OGMDClamp(t, 0.0, 1.0);
        if (local <= 0.001) continue;
        const CGFloat railK = _wheelOpening ? og_overshoot(local, 1.1) : og_easeOutCubic(local);
        const CGFloat alphaK = MIN(1.0, local * 1.45) * edgeVis;
        const CGFloat tx = ogmd_wheel_slot_x(f, (float)slot), ty = ogmd_wheel_slot_y(f, (float)slot);
        const CGFloat curX = cx + (tx - cx) * railK, curY = cy + (ty - cy) * railK;
        const uint32_t accent = [self wingAccentAtIndex:i];
        const CGFloat railAlpha = alphaK * (i == _wheelHot ? 145.0 : 44.0) / 255.0;
        CGContextSaveGState(ctx);
        CGContextSetStrokeColorWithColor(ctx, OGMDColorAlpha(accent, railAlpha).CGColor);
        CGContextSetLineWidth(ctx, 1.0);
        og_line(ctx, cx, cy, curX + 24.0, curY);
        CGContextRestoreGState(ctx);
        const CGFloat scale = (0.64 + 0.36 * MIN(1.06, railK)) * (0.80 + 0.20 * edgeVis) *
                              (i == _wheelHot ? 1.045 : 1.0);
        const CGFloat w = baseW * scale, h = baseH * scale;
        CGContextSaveGState(ctx);
        CGContextSetAlpha(ctx, alphaK);
        [self drawWingAtIndex:i centerX:curX centerY:curY width:w height:h accent:accent hot:i == _wheelHot];
        CGContextRestoreGState(ctx);
        // Metallic glint sweep during final lock-on.
        if (_wheelOpening && local > 0.62 && local < 0.98) {
            const CGFloat g = (local - 0.62) / 0.36;
            const CGFloat hw = w * 0.5, hh = h * 0.5;
            const CGFloat insetX = hw * 0.86, insetY = hh * 0.58;
            const CGFloat gx = (curX - insetX) + insetX * 2.0 * g, bandW = 16.0;
            const CGFloat ga = (CGFloat)sin((double)g * kOGMDPi) * 84.0 * edgeVis / 255.0;
            CGContextSaveGState(ctx);
            CGContextClipToRect(ctx, CGRectMake(curX - insetX, curY - insetY, insetX * 2.0, insetY * 2.0));
            CGMutablePathRef glint = CGPathCreateMutable();
            CGPathMoveToPoint(glint, NULL, gx - bandW, curY + insetY);
            CGPathAddLineToPoint(glint, NULL, gx - bandW * 0.2, curY - insetY);
            CGPathAddLineToPoint(glint, NULL, gx + bandW * 0.8, curY - insetY);
            CGPathAddLineToPoint(glint, NULL, gx, curY + insetY);
            CGPathCloseSubpath(glint);
            CGContextAddPath(ctx, glint);
            CGContextSetFillColorWithColor(ctx, OGMDColorAlpha(0xdce7f0, ga).CGColor);
            CGContextFillPath(ctx);
            CGPathRelease(glint);
            CGContextRestoreGState(ctx);
        }
    }
    // 3b) Scroll chevrons when more wings can rotate in.
    if (pCore > 0.85) {
        const CGFloat cueA = 168.0 * pCore / 255.0;
        const CGFloat cw = 6.0, ch = 3.5;
        if (_wheelScroll > 0.08) {
            const CGFloat ux = ogmd_wheel_slot_x(f, -0.15f), uy = ogmd_wheel_slot_y(f, -0.15f) - 24.0;
            CGContextSaveGState(ctx);
            CGContextSetStrokeColorWithColor(ctx, OGMDColorAlpha(OGMD_ICE, cueA).CGColor);
            CGContextSetLineWidth(ctx, 1.8);
            CGContextMoveToPoint(ctx, ux - cw, uy + ch);
            CGContextAddLineToPoint(ctx, ux, uy - ch);
            CGContextAddLineToPoint(ctx, ux + cw, uy + ch);
            CGContextStrokePath(ctx);
            CGContextRestoreGState(ctx);
        }
        if (_wheelScroll < OGMD_WHEEL_MAX_SCROLL - 0.08f) {
            const CGFloat dx = ogmd_wheel_slot_x(f, 4.15f), dy = ogmd_wheel_slot_y(f, 4.15f) + 24.0;
            CGContextSaveGState(ctx);
            CGContextSetStrokeColorWithColor(ctx, OGMDColorAlpha(OGMD_GOLD, cueA).CGColor);
            CGContextSetLineWidth(ctx, 1.8);
            CGContextMoveToPoint(ctx, dx - cw, dy - ch);
            CGContextAddLineToPoint(ctx, dx, dy + ch);
            CGContextAddLineToPoint(ctx, dx + cw, dy - ch);
            CGContextStrokePath(ctx);
            CGContextRestoreGState(ctx);
        }
    }
    // 4) Hub.
    const CGFloat coreScale = 0.50 + 0.50 * (_wheelOpening ? og_overshoot(MIN(1.0, t / 0.72), 0.7) : pCore);
    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, cx, cy);
    CGContextRotateCTM(ctx, (-28.0 * (1.0 - pCore)) * kOGMDPi / 180.0);
    CGContextScaleCTM(ctx, coreScale, coreScale);
    CGContextSetAlpha(ctx, pCore);
    [self drawHubInContext:ctx];
    CGContextRestoreGState(ctx);
    // Long-press red-steel confirmation ring around the iris core.
    if (_wheelHoldingHub && _wheelHoldProgress > 0.02) {
        CGContextSaveGState(ctx);
        og_setStroke(ctx, 0xe6c98b8b, 2.6);
        CGContextAddArc(ctx, cx, cy, 33.0, -kOGMDPi * 0.5, -kOGMDPi * 0.5 + kOGMDPi * 2.0 * _wheelHoldProgress, 0);
        CGContextStrokePath(ctx);
        CGContextRestoreGState(ctx);
    }
}

// ---------------------------------------------------------------------------
// Top-level draw
// ---------------------------------------------------------------------------
- (void)drawRect:(CGRect)rect {
    (void)rect;
    CGContextRef ctx = UIGraphicsGetCurrentContext();
    if (ctx == NULL) return;
    if (_pickerVisible) {
        [self drawPickerInContext:ctx];
        return;
    }
    if (_manualVisible) return; // OGMDTouchManualView is an opaque subview above us
    if (_padEditorVisible) {
        [self drawPadEditorInContext:ctx];
        return;
    }
    if (_gamepadAttached) return; // overlayRoot is GONE while the pad drives
    [self drawVirtualPadLayer:ctx];
    [self drawFeedbackLayer:ctx];
    [self drawBeaconPulse:ctx];
    [self drawHandleLayer:ctx];
    [self drawBeaconBanner:ctx];
    [self drawBadges:ctx];
    [self drawWorkshopDock:ctx];
    [self drawWheelInContext:ctx];
    [self drawPadTransparencyGauge:ctx];
    [self drawCoachBar:ctx];
}

@end
