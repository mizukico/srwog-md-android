// SPDX-License-Identifier: GPL-2.0-or-later
#import "OGMDGamepadBridge.h"

#import <GameController/GameController.h>
#import <QuartzCore/QuartzCore.h>

#include "ogmd_ios_input.h"

#include <math.h>
#include <string.h>

@interface OGMDGamepadBridge ()
- (void)poll;
- (void)handleControllerNotification:(NSNotification *)note;
- (void)updatePolling;
- (void)publishComposite;
@end

@implementation OGMDGamepadBridge {
    CADisplayLink *_link;
    uint32_t _lastButtons;
    uint8_t _activity;
    uint32_t _lastPickerButtons;
    BOOL _pickerActive;
    // physical snapshot (screen convention)
    uint32_t _physicalButtons;
    float _physicalLx, _physicalLy, _physicalRx, _physicalRy, _physicalL2, _physicalR2;
    // virtual snapshot
    uint32_t _virtualButtons;
    float _virtualLx, _virtualLy, _virtualRx, _virtualRy, _virtualL2, _virtualR2;
}
@synthesize pickerActive = _pickerActive;
@synthesize onTakeOver = _onTakeOver;
@synthesize onRestoreTouch = _onRestoreTouch;
@synthesize onPickerNavigation = _onPickerNavigation;

- (instancetype)init {
    self = [super init];
    if (self) {
        NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
        [center addObserver:self
                   selector:@selector(handleControllerNotification:)
                       name:GCControllerDidConnectNotification
                     object:nil];
        [center addObserver:self
                   selector:@selector(handleControllerNotification:)
                       name:GCControllerDidDisconnectNotification
                     object:nil];
    }
    return self;
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [_link invalidate];
    _link = nil;
}

- (void)start {
    [self updatePolling];
}

- (void)stop {
    [_link invalidate];
    _link = nil;
}

- (void)handleControllerNotification:(NSNotification *)note {
    if ([note.name isEqualToString:GCControllerDidDisconnectNotification]) {
        // The notification is posted after the controller is removed from
        // GCController.controllers; when none remains, touch gets the screen back.
        if ([GCController controllers].count == 0) {
            _physicalButtons = 0;
            _physicalLx = _physicalLy = _physicalRx = _physicalRy = 0;
            _physicalL2 = _physicalR2 = 0;
            _activity = 0;
            _lastButtons = 0;
            _lastPickerButtons = 0;
            if (!self.pickerActive) [self publishComposite];
            if (self.onRestoreTouch) self.onRestoreTouch();
        }
    }
    [self updatePolling];
}

- (void)updatePolling {
    const BOOL needed = [GCController controllers].count > 0;
    if (needed && _link == nil) {
        _link = [CADisplayLink displayLinkWithTarget:self selector:@selector(poll)];
        [_link addToRunLoop:[NSRunLoop mainRunLoop] forMode:NSRunLoopCommonModes];
    } else if (!needed && _link != nil) {
        [_link invalidate];
        _link = nil;
    }
}

- (BOOL)hasExtendedGamepad {
    for (GCController *controller in [GCController controllers]) {
        if (controller.extendedGamepad != nil) return YES;
    }
    return NO;
}

static uint32_t OGMDMapButtons(GCExtendedGamepad *gp) {
    uint32_t b = 0;
    if (gp.buttonA.isPressed) b |= OGMD_PAD_CROSS;    // south, Cross
    if (gp.buttonB.isPressed) b |= OGMD_PAD_CIRCLE;   // east, Circle
    if (gp.buttonX.isPressed) b |= OGMD_PAD_SQUARE;   // west, Square
    if (gp.buttonY.isPressed) b |= OGMD_PAD_TRIANGLE; // north, Triangle
    if (gp.leftShoulder.isPressed) b |= OGMD_PAD_L1;
    if (gp.rightShoulder.isPressed) b |= OGMD_PAD_R1;
    if (gp.leftTrigger.isPressed) b |= OGMD_PAD_L2;
    if (gp.rightTrigger.isPressed) b |= OGMD_PAD_R2;
    if (gp.dpad.up.isPressed) b |= OGMD_PAD_UP;
    if (gp.dpad.right.isPressed) b |= OGMD_PAD_RIGHT;
    if (gp.dpad.down.isPressed) b |= OGMD_PAD_DOWN;
    if (gp.dpad.left.isPressed) b |= OGMD_PAD_LEFT;
    if (gp.leftThumbstickButton.isPressed) b |= OGMD_PAD_L3;
    if (gp.rightThumbstickButton.isPressed) b |= OGMD_PAD_R3;
    if (gp.buttonMenu.isPressed) b |= OGMD_PAD_OPTIONS;   // Start / Menu -> Options
    if (gp.buttonOptions.isPressed) b |= OGMD_PAD_TOUCH_PAD; // Share/View -> touch-pad click
    return b;
}

- (void)setPickerActive:(BOOL)pickerActive {
    if (_pickerActive == pickerActive) return;
    _pickerActive = pickerActive;
    _lastPickerButtons = 0;
    _activity = 0;
    if (!_pickerActive) {
        // Do not treat buttons still held while the picker closed as new input.
        _lastButtons = 0;
        [self publishComposite];
    }
}

- (void)poll {
    uint32_t buttons = 0;
    float lx = 0, ly = 0, rx = 0, ry = 0, l2 = 0, r2 = 0;
    float leftMag = -1.0f, rightMag = -1.0f;
    for (GCController *controller in [GCController controllers]) {
        GCExtendedGamepad *gp = controller.extendedGamepad;
        if (gp == nil) continue;
        buttons |= OGMDMapButtons(gp);
        // GameController uses Y-up; the backend wants screen Y-down (MotionEvent).
        const float clx = gp.leftThumbstick.xAxis.value;
        const float cly = -gp.leftThumbstick.yAxis.value;
        const float crx = gp.rightThumbstick.xAxis.value;
        const float cry = -gp.rightThumbstick.yAxis.value;
        const float lm = clx * clx + cly * cly;
        const float rm = crx * crx + cry * cry;
        if (lm > leftMag) {
            leftMag = lm;
            lx = clx;
            ly = cly;
        }
        if (rm > rightMag) {
            rightMag = rm;
            rx = crx;
            ry = cry;
        }
        if (gp.leftTrigger.value > l2) l2 = gp.leftTrigger.value;
        if (gp.rightTrigger.value > r2) r2 = gp.rightTrigger.value;
    }

    if (self.pickerActive) {
        const uint32_t edges = buttons & ~_lastPickerButtons;
        _lastPickerButtons = buttons;
        _lastButtons = buttons; // so releasing in the picker does not look "new"
        OGMDPickerNavigation nav;
        BOOL have = YES;
        if (edges & OGMD_PAD_CIRCLE) nav = OGMDPickerNavigationConfirm;
        else if (edges & OGMD_PAD_CROSS) nav = OGMDPickerNavigationBack;
        else if (edges & (OGMD_PAD_UP | OGMD_PAD_LEFT)) nav = OGMDPickerNavigationUp;
        else if (edges & (OGMD_PAD_DOWN | OGMD_PAD_RIGHT)) nav = OGMDPickerNavigationDown;
        else have = NO;
        if (have && self.onPickerNavigation) self.onPickerNavigation(nav);
        return;
    }

    _physicalButtons = buttons;
    _physicalLx = lx;
    _physicalLy = ly;
    _physicalRx = rx;
    _physicalRy = ry;
    _physicalL2 = l2;
    _physicalR2 = r2;

    if (!self.pickerActive) {
        const uint32_t newButtons = buttons & ~_lastButtons;
        uint8_t activity = 0;
        if (fabsf(lx) > 0.2f || fabsf(ly) > 0.2f) activity |= 1;
        if (fabsf(rx) > 0.2f || fabsf(ry) > 0.2f) activity |= 2;
        if (l2 > 0.1f) activity |= 4;
        if (r2 > 0.1f) activity |= 8;
        if (newButtons != 0 || (activity & (uint8_t)~_activity) != 0) {
            if (self.onTakeOver) self.onTakeOver();
        }
        _activity = activity;
        _lastButtons = buttons;
    }
    [self publishComposite];
}

- (void)publishComposite {
    if (self.pickerActive) return;
    uint32_t buttons = _virtualButtons | _physicalButtons;
    float lx = _virtualLx, ly = _virtualLy, rx = _virtualRx, ry = _virtualRy;
    // Motorola-style dominance selection, like AndroidGamepad: the stronger
    // stick wins, a virtual stick at rest (zero) never masks the controller.
    const float vm = _virtualLx * _virtualLx + _virtualLy * _virtualLy;
    const float pm = _physicalLx * _physicalLx + _physicalLy * _physicalLy;
    if (pm > vm) {
        lx = _physicalLx;
        ly = _physicalLy;
    }
    const float vrm = _virtualRx * _virtualRx + _virtualRy * _virtualRy;
    const float prm = _physicalRx * _physicalRx + _physicalRy * _physicalRy;
    if (prm > vrm) {
        rx = _physicalRx;
        ry = _physicalRy;
    }
    const float l2 = _virtualL2 > _physicalL2 ? _virtualL2 : _physicalL2;
    const float r2 = _virtualR2 > _physicalR2 ? _virtualR2 : _physicalR2;
    ogmd_ios_input_set_gamepad(buttons, lx, ly, rx, ry, l2, r2);
}

- (void)setVirtualButtons:(uint32_t)buttons lx:(float)lx ly:(float)ly rx:(float)rx ry:(float)ry
                       l2:(float)l2 r2:(float)r2 {
    _virtualButtons = buttons;
    _virtualLx = lx;
    _virtualLy = ly;
    _virtualRx = rx;
    _virtualRy = ry;
    _virtualL2 = l2;
    _virtualR2 = r2;
    [self publishComposite];
}

- (void)clearVirtualInput {
    _virtualButtons = 0;
    _virtualLx = _virtualLy = _virtualRx = _virtualRy = 0;
    _virtualL2 = _virtualR2 = 0;
    [self publishComposite];
}

- (void)clearAllInputs {
    _virtualButtons = 0;
    _virtualLx = _virtualLy = _virtualRx = _virtualRy = 0;
    _virtualL2 = _virtualR2 = 0;
    _physicalButtons = 0;
    _physicalLx = _physicalLy = _physicalRx = _physicalRy = 0;
    _physicalL2 = _physicalR2 = 0;
    _lastButtons = 0;
    _activity = 0;
    _lastPickerButtons = 0;
    ogmd_ios_input_set_gamepad(0, 0, 0, 0, 0, 0, 0);
}

- (void)refreshNow {
    if (self.pickerActive) {
        [self poll];
    } else {
        [self publishComposite];
    }
}

@end
