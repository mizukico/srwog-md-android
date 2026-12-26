// SPDX-License-Identifier: GPL-2.0-or-later
//
// Shared palette and CoreGraphics plate material for the iOS touch HUD.
// Numbers/colors are the Android HudTheme/HudPlate values; only the drawing
// backend differs (CoreGraphics instead of android.graphics.Canvas).
#ifndef OGMD_TOUCH_STYLE_H
#define OGMD_TOUCH_STYLE_H

#import <UIKit/UIKit.h>
#include <stdint.h>

NS_ASSUME_NONNULL_BEGIN

// 0xAARRGGBB, same literals as HudTheme.java.
enum {
    OGMD_ICE = 0xffa9c3d9,
    OGMD_CYAN = 0xff8bc2c9,
    OGMD_GOLD = 0xffd8be8e,
    OGMD_DANGER = 0xffc98b8b,
    OGMD_DANGER_TEXT = 0xffe0abab,
    OGMD_TEXT = 0xfff2f6fa,
    OGMD_TEXT_MUTED = 0xffc0d0dc,
    OGMD_TEXT_DIM = 0xff93a6b8,
    OGMD_BORDER = 0xff9fb9cd,
    OGMD_BORDER_SOFT = 0xb39fb9cd,
    OGMD_PLATE_TOP = 0xd81e3160,
    OGMD_PLATE_MID = 0xd016264e,
    OGMD_PLATE_BOTTOM = 0xc70f1a3a,
    OGMD_PLATE_SOFT_TOP = 0xc91c2d55,
    OGMD_PLATE_SOFT_MID = 0xc7152448,
    OGMD_PLATE_SOFT_BOTTOM = 0xc70f1a3a,
    OGMD_DANGER_TOP = 0xd03a202d,
    OGMD_DANGER_MID = 0xcc2c1824,
    OGMD_DANGER_BOTTOM = 0xc724131d,
    OGMD_PAD_INK = 0xb00e1b33,
    OGMD_PAD_WELL = 0x5c0c1930,
    OGMD_PAD_BASE = 0x8c0d1b34,
    OGMD_PAD_STICK = 0xc71d3054,
    OGMD_PAD_STICK_ACTIVE = 0xcc6e9ba3,
    OGMD_PAD_EDGE = 0x999fb9cd,
    OGMD_PAD_EDGE_ACTIVE = 0xcc8bc2c9,
    OGMD_PAD_ACTIVE = 0xcc8bc2c9,
    OGMD_PS_CIRCLE = 0xffd28f96,
    OGMD_PS_CROSS = 0xff90b2d2,
    OGMD_PS_TRIANGLE = 0xff8cc9bd,
    OGMD_PS_SQUARE = 0xffd29bc0
};

static inline UIColor *OGMDColor(uint32_t argb) {
    return [UIColor colorWithRed:((argb >> 16) & 0xff) / 255.0
                           green:((argb >> 8) & 0xff) / 255.0
                            blue:(argb & 0xff) / 255.0
                           alpha:((argb >> 24) & 0xff) / 255.0];
}
static inline UIColor *OGMDColorAlpha(uint32_t rgb, CGFloat alpha) {
    return [UIColor colorWithRed:((rgb >> 16) & 0xff) / 255.0
                           green:((rgb >> 8) & 0xff) / 255.0
                            blue:(rgb & 0xff) / 255.0
                           alpha:alpha];
}
static inline UIFont *OGMDFont(CGFloat size, BOOL bold) {
    return [UIFont systemFontOfSize:size weight:bold ? UIFontWeightSemibold : UIFontWeightMedium];
}

// Chamfered armour plate from HudPlate.Chrome.drawDirect. top/mid/bottom are the
// glass ramp, border and accent are ARGB. press adds the 0x2c accent tint.
void OGMDDrawPlate(CGContextRef ctx, CGRect rect, CGFloat chamfer, uint32_t top, uint32_t mid,
                   uint32_t bottom, uint32_t border, uint32_t accent, CGFloat press);
void OGMDDrawPlateDefault(CGContextRef ctx, CGRect rect, CGFloat chamfer, uint32_t accent,
                          CGFloat press);

// Draw one line of text centred at (cx, cy), auto-shrinking to maxWidth, with
// the Android 0xcc040814 shadow (offset +1 pt). size is in points.
void OGMDDrawCenteredText(NSString *text, CGFloat cx, CGFloat cy, CGFloat size, CGFloat maxWidth,
                          UIColor *color, BOOL bold);
void OGMDDrawLeftText(NSString *text, CGFloat x, CGFloat cy, CGFloat size, CGFloat maxWidth,
                      UIColor *color, BOOL bold);
CGFloat OGMDTextWidth(NSString *text, CGFloat size, BOOL bold);

// Haptics: Android's CLOCK_TICK / KEYBOARD_TAP / LONG_PRESS analog.
void OGMDHapticTick(void);
void OGMDHapticKey(void);
void OGMDHapticLong(void);
void OGMDHapticSuccess(void);

NS_ASSUME_NONNULL_END

#endif // OGMD_TOUCH_STYLE_H
