// SPDX-License-Identifier: GPL-2.0-or-later
//
// GameController (physical) + optional virtual pad -> ogmd_ios_input_set_gamepad.
// Ports android/.../AndroidGamepad.java's observable behaviour to iOS:
//   * positional face buttons (south = Cross, east = Circle, west = Square,
//     north = Triangle), shoulder/trigger/dpad/thumb clicks, Options and the
//     touch-pad click bit;
//   * sticks are passed in screen convention (Y grows downwards);
//   * any new button/stick/trigger activity lets the pad take over (callback
//     onTakeOver); disconnecting the last controller restores touch (callback
//     onRestoreTouch);
//   * while the save picker is modal, controller input navigates the picker
//     instead of reaching the game (SavePicker.key/motion behaviour).
//
// GCController state is polled once per display-link tick while at least one
// controller is connected (no busy timers when none is attached).
#ifndef OGMD_GAMEPAD_BRIDGE_H
#define OGMD_GAMEPAD_BRIDGE_H

#import <Foundation/Foundation.h>
#include <stdint.h>

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, OGMDPickerNavigation) {
    OGMDPickerNavigationUp = 0,
    OGMDPickerNavigationDown,
    OGMDPickerNavigationConfirm, // Circle / east button
    OGMDPickerNavigationBack     // Cross / south button
};

@interface OGMDGamepadBridge : NSObject

@property (nonatomic, copy, nullable) void (^onTakeOver)(void);
@property (nonatomic, copy, nullable) void (^onRestoreTouch)(void);
@property (nonatomic, copy, nullable) void (^onPickerNavigation)(OGMDPickerNavigation navigation);
@property (nonatomic, assign) BOOL pickerActive;
@property (nonatomic, readonly) BOOL hasExtendedGamepad;

// Call once at start-up; starts/stops the 60 Hz poll automatically with
// controller connect/disconnect notifications.
- (void)start;
- (void)stop;

// Virtual pad snapshot (already in screen convention, triggers 0..1).
- (void)setVirtualButtons:(uint32_t)buttons lx:(float)lx ly:(float)ly rx:(float)rx ry:(float)ry
                       l2:(float)l2 r2:(float)r2;
- (void)clearVirtualInput;
// Drops physical + virtual snapshots and pushes an all-zero pad frame.  Also
// clears the edge-detection memory so a held button cannot retrigger.
- (void)clearAllInputs;

- (void)refreshNow; // for tests / immediate re-publish

@end

NS_ASSUME_NONNULL_END

#endif // OGMD_GAMEPAD_BRIDGE_H
