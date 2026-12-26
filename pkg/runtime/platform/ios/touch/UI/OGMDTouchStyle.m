// SPDX-License-Identifier: GPL-2.0-or-later
#import "OGMDTouchStyle.h"

#include <math.h>
#include <stdbool.h>
#include <string.h>

static CGFloat og_clampf(CGFloat v, CGFloat lo, CGFloat hi) { return v < lo ? lo : (v > hi ? hi : v); }

static CGMutablePathRef og_create_outline(CGFloat left, CGFloat top, CGFloat right, CGFloat bottom,
                                          CGFloat chamfer) {
    CGMutablePathRef path = CGPathCreateMutable();
    const CGFloat w = right - left, h = bottom - top;
    if (w <= 1.0 || h <= 1.0) return path;
    const CGFloat c = og_clampf(chamfer, 0.0, fmin(w * 0.22, h * 0.38));
    const CGFloat bottom_cut = c * 0.82, slant = c * 0.55;
    CGPathMoveToPoint(path, NULL, left, bottom);
    CGPathAddLineToPoint(path, NULL, left, top + c);
    CGPathAddLineToPoint(path, NULL, left + c, top);
    CGPathAddLineToPoint(path, NULL, right, top);
    CGPathAddLineToPoint(path, NULL, right - slant, bottom - bottom_cut);
    CGPathAddLineToPoint(path, NULL, right - slant - bottom_cut, bottom);
    CGPathCloseSubpath(path);
    return path;
}

static CGGradientRef og_gradient(const CGFloat comps[][4], const CGFloat *locations, size_t count) {
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGGradientRef gradient = CGGradientCreateWithColorComponents(space, &comps[0][0], locations, count);
    CGColorSpaceRelease(space);
    return gradient;
}

static void og_argb_to_rgba(uint32_t argb, CGFloat out[4]) {
    out[0] = ((argb >> 16) & 0xff) / 255.0;
    out[1] = ((argb >> 8) & 0xff) / 255.0;
    out[2] = (argb & 0xff) / 255.0;
    out[3] = ((argb >> 24) & 0xff) / 255.0;
}

void OGMDDrawPlate(CGContextRef ctx, CGRect rect, CGFloat chamfer, uint32_t top_color, uint32_t mid_color,
                   uint32_t bottom_color, uint32_t border_color, uint32_t accent_color, CGFloat press) {
    if (!ctx) return;
    const CGFloat borderW = fmax(2.5, fmax(2.0, 3.2));
    const CGFloat spread = borderW * 1.15;
    const CGFloat inset = borderW * 0.5 + spread;
    const CGFloat l = CGRectGetMinX(rect) + inset, t = CGRectGetMinY(rect) + inset;
    const CGFloat r = CGRectGetMaxX(rect) - inset, b = CGRectGetMaxY(rect) - inset;
    if (r - l <= 4.0 || b - t <= 4.0) return;
    const CGFloat c = og_clampf(chamfer, 0.0, fmin((r - l) * 0.22, (b - t) * 0.38));
    CGMutablePathRef outer = og_create_outline(l, t, r, b, chamfer);

    // Multi-layer dark drop shadow, clipped outside the plate.
    CGContextSaveGState(ctx);
    CGContextAddRect(ctx, CGRectInset(rect, -borderW * 8.0, -borderW * 8.0));
    CGContextAddPath(ctx, outer);
    CGContextEOClip(ctx);
    {
        const CGFloat widths[4] = {borderW + spread * 2.0, borderW + spread * 1.44,
                                   borderW + spread * 0.92, borderW + spread * 0.44};
        const CGFloat alphas[4] = {0x12 / 255.0, 0x18 / 255.0, 0x20 / 255.0, 0x28 / 255.0};
        CGContextSetRGBStrokeColor(ctx, 0x04 / 255.0, 0x0a / 255.0, 0x16 / 255.0, 1.0);
        for (int i = 0; i < 4; ++i) {
            CGContextSetAlpha(ctx, alphas[i]);
            CGContextSetLineWidth(ctx, widths[i]);
            CGContextAddPath(ctx, outer);
            CGContextStrokePath(ctx);
        }
    }
    CGContextRestoreGState(ctx);

    // Warm accent (>15 red over blue) selects the warm frame ramp.
    const int acr = (int)((accent_color >> 16) & 0xff), acb = (int)(accent_color & 0xff);
    const bool warm = acr > acb + 15;
    static const CGFloat kColdFrame[5][4] = {{0xcf / 255.0, 0xe4 / 255.0, 0xf4 / 255.0, 1.0},
                                             {0xa8 / 255.0, 0xd0 / 255.0, 0xee / 255.0, 1.0},
                                             {0x62 / 255.0, 0x96 / 255.0, 0xc6 / 255.0, 1.0},
                                             {0x36 / 255.0, 0x60 / 255.0, 0x90 / 255.0, 1.0},
                                             {0x24 / 255.0, 0x41 / 255.0, 0x5f / 255.0, 1.0}};
    static const CGFloat kWarmFrame[5][4] = {{0xea / 255.0, 0xd4 / 255.0, 0xa6 / 255.0, 1.0},
                                             {0xd9 / 255.0, 0xbd / 255.0, 0x89 / 255.0, 1.0},
                                             {0xa9 / 255.0, 0x88 / 255.0, 0x54 / 255.0, 1.0},
                                             {0x73 / 255.0, 0x5a / 255.0, 0x34 / 255.0, 1.0},
                                             {0x40 / 255.0, 0x31 / 255.0, 0x1b / 255.0, 1.0}};
    const CGFloat(*frameComps)[4] = warm ? kWarmFrame : kColdFrame;
    const CGFloat frameStops[5] = {0.0, 0.18, 0.45, 0.74, 1.0};
    CGGradientRef frameGradient = og_gradient(frameComps, frameStops, 5);
    CGContextSaveGState(ctx);
    CGContextAddPath(ctx, outer);
    CGContextClip(ctx);
    CGContextDrawLinearGradient(ctx, frameGradient, CGPointMake(l, t), CGPointMake(l + (r - l) * 0.35, b),
                                kCGGradientDrawsBeforeStartLocation | kCGGradientDrawsAfterEndLocation);
    CGContextRestoreGState(ctx);
    CGGradientRelease(frameGradient);

    // Inner glass plate.
    const CGFloat innerChamfer = fmax(1.0, c - borderW * 0.6);
    CGMutablePathRef inner = og_create_outline(l + borderW, t + borderW, r - borderW, b - borderW,
                                               innerChamfer);
    CGFloat glassMutable[3][4];
    og_argb_to_rgba(top_color, glassMutable[0]);
    og_argb_to_rgba(mid_color, glassMutable[1]);
    og_argb_to_rgba(bottom_color, glassMutable[2]);
    const CGFloat glassStops[3] = {0.0, 0.42, 1.0};
    CGGradientRef glassGradient = og_gradient((const CGFloat(*)[4])glassMutable, glassStops, 3);
    CGContextSaveGState(ctx);
    CGContextAddPath(ctx, inner);
    CGContextClip(ctx);
    CGContextDrawLinearGradient(ctx, glassGradient, CGPointMake(0, t), CGPointMake(0, b),
                                kCGGradientDrawsBeforeStartLocation | kCGGradientDrawsAfterEndLocation);
    // Horizontal scanlines.
    CGContextSetRGBStrokeColor(ctx, 0x04 / 255.0, 0x0a / 255.0, 0x16 / 255.0, 0x10 / 255.0);
    CGContextSetLineWidth(ctx, fmax(1.2, borderW * 0.16));
    const CGFloat scanStep = fmax(2.0, borderW * 0.92);
    for (CGFloat y = t + borderW; y < b - borderW; y += scanStep) {
        CGContextMoveToPoint(ctx, l + borderW, y);
        CGContextAddLineToPoint(ctx, r - borderW, y);
        CGContextStrokePath(ctx);
    }
    // Mecha diamond lattice.
    CGContextSetRGBStrokeColor(ctx, 0x9f / 255.0, 0xb9 / 255.0, 0xcd / 255.0, 0x15 / 255.0);
    CGContextSetLineWidth(ctx, fmax(1.3, borderW * 0.18));
    const CGFloat gridStep = fmax(4.0, borderW * 2.9);
    const CGFloat innerH = b - t - borderW * 2.0;
    for (CGFloat x = l - innerH; x < r + innerH; x += gridStep) {
        CGContextMoveToPoint(ctx, x, t + borderW);
        CGContextAddLineToPoint(ctx, x + innerH, b - borderW);
        CGContextMoveToPoint(ctx, x, b - borderW);
        CGContextAddLineToPoint(ctx, x + innerH, t + borderW);
        CGContextStrokePath(ctx);
    }
    CGContextRestoreGState(ctx);
    CGGradientRelease(glassGradient);

    // Inner shadow lip.
    CGContextSetRGBStrokeColor(ctx, 0x04 / 255.0, 0x0a / 255.0, 0x16 / 255.0, 0x88 / 255.0);
    CGContextSetLineWidth(ctx, fmax(1.0, borderW * 0.42));
    CGContextAddPath(ctx, inner);
    CGContextStrokePath(ctx);

    // Diagonal glint on the bevel band only.
    CGContextSaveGState(ctx);
    CGContextAddPath(ctx, outer);
    CGContextAddPath(ctx, inner);
    CGContextEOClip(ctx);
    {
        const CGFloat outerMidX = l + c * 0.5, outerMidY = t + c * 0.5;
        const CGFloat innerMidX = l + borderW + innerChamfer * 0.5;
        const CGFloat innerMidY = t + borderW + innerChamfer * 0.5;
        const CGFloat mx = (outerMidX + innerMidX) * 0.5, my = (outerMidY + innerMidY) * 0.5;
        const CGFloat half = fmax(2.0, fmin(c, innerChamfer) * 0.42);
        if (warm) CGContextSetRGBStrokeColor(ctx, 1.0, 0xe9 / 255.0, 0xbd / 255.0, 1.0);
        else CGContextSetRGBStrokeColor(ctx, 0xf2 / 255.0, 0xf8 / 255.0, 1.0, 1.0);
        CGContextSetAlpha(ctx, 0x55 / 255.0);
        CGContextSetLineWidth(ctx, fmax(2.0, borderW * 0.95));
        CGContextMoveToPoint(ctx, mx - half, my + half);
        CGContextAddLineToPoint(ctx, mx + half, my - half);
        CGContextStrokePath(ctx);
        CGContextSetAlpha(ctx, 0xf0 / 255.0);
        CGContextSetLineWidth(ctx, fmax(1.2, borderW * 0.30));
        CGContextMoveToPoint(ctx, mx - half, my + half);
        CGContextAddLineToPoint(ctx, mx + half, my - half);
        CGContextStrokePath(ctx);
    }
    CGContextRestoreGState(ctx);

    // Restrained top-left / bottom-right accent ticks.
    {
        const CGFloat rr = ((accent_color >> 16) & 0xff) / 255.0;
        const CGFloat gg = ((accent_color >> 8) & 0xff) / 255.0;
        const CGFloat bb = (accent_color & 0xff) / 255.0;
        const CGFloat aa = ((accent_color >> 24) & 0xff) / 255.0 * 0.70;
        CGContextSetRGBStrokeColor(ctx, rr, gg, bb, aa);
        CGContextSetLineWidth(ctx, fmax(1.2, borderW * 0.42));
        const CGFloat topY = t + borderW * 0.52;
        const CGFloat x0 = l + c + borderW * 0.9;
        const CGFloat x1 = fmin(r - c * 0.55 - c, x0 + fmax(c * 1.9, (r - l) * 0.16));
        if (x1 > x0) {
            CGContextMoveToPoint(ctx, x0, topY);
            CGContextAddLineToPoint(ctx, x1, topY);
            CGContextStrokePath(ctx);
        }
        const CGFloat bottomY = b - borderW * 0.52;
        const CGFloat bx1 = r - c * 0.55 - c * 0.82 - borderW * 0.9;
        const CGFloat bx0 = fmax(l + c * 1.2, bx1 - fmax(c * 1.6, (r - l) * 0.13));
        if (bx1 > bx0) {
            CGContextMoveToPoint(ctx, bx0, bottomY);
            CGContextAddLineToPoint(ctx, bx1, bottomY);
            CGContextStrokePath(ctx);
        }
    }

    if (press > 0.01) {
        CGContextSaveGState(ctx);
        CGContextAddPath(ctx, inner);
        CGContextClip(ctx);
        CGContextSetRGBFillColor(ctx, (accent_color >> 16 & 0xff) / 255.0,
                                 (accent_color >> 8 & 0xff) / 255.0, (accent_color & 0xff) / 255.0,
                                 (0x2c / 255.0) * fmin(1.0, press));
        CGContextAddPath(ctx, inner);
        CGContextFillPath(ctx);
        CGContextRestoreGState(ctx);
    }
    CGPathRelease(outer);
    CGPathRelease(inner);
}

void OGMDDrawPlateDefault(CGContextRef ctx, CGRect rect, CGFloat chamfer, uint32_t accent, CGFloat press) {
    OGMDDrawPlate(ctx, rect, chamfer, OGMD_PLATE_TOP, OGMD_PLATE_MID, OGMD_PLATE_BOTTOM, OGMD_BORDER,
                  accent, press);
}

static NSDictionary<NSAttributedStringKey, id> *og_text_attributes(UIFont *font, UIColor *color,
                                                                   BOOL centered) {
    NSMutableParagraphStyle *style = [[NSMutableParagraphStyle alloc] init];
    style.alignment = centered ? NSTextAlignmentCenter : NSTextAlignmentLeft;
    style.lineBreakMode = NSLineBreakByClipping;
    NSShadow *shadow = [[NSShadow alloc] init];
    shadow.shadowColor = [UIColor colorWithRed:0x04 / 255.0 green:0x08 / 255.0 blue:0x14 / 255.0 alpha:0.80];
    shadow.shadowOffset = CGSizeMake(0, 1);
    shadow.shadowBlurRadius = 1.5;
    return @{NSFontAttributeName : font, NSForegroundColorAttributeName : color,
             NSParagraphStyleAttributeName : style, NSShadowAttributeName : shadow};
}

void OGMDDrawCenteredText(NSString *text, CGFloat cx, CGFloat cy, CGFloat size, CGFloat maxWidth,
                          UIColor *color, BOOL bold) {
    if (text.length == 0) return;
    UIFont *font = OGMDFont(size, bold);
    CGFloat measured = [text sizeWithAttributes:@{NSFontAttributeName : font}].width;
    if (measured > maxWidth && measured > 0.0 && maxWidth > 0.0) {
        font = OGMDFont(size * maxWidth / measured, bold);
        measured = maxWidth;
    }
    const CGSize box = [text sizeWithAttributes:@{NSFontAttributeName : font}];
    [text drawInRect:CGRectMake(cx - measured * 0.5, cy - box.height * 0.5, measured, box.height)
      withAttributes:og_text_attributes(font, color, YES)];
}

void OGMDDrawLeftText(NSString *text, CGFloat x, CGFloat cy, CGFloat size, CGFloat maxWidth,
                      UIColor *color, BOOL bold) {
    if (text.length == 0) return;
    UIFont *font = OGMDFont(size, bold);
    CGFloat measured = [text sizeWithAttributes:@{NSFontAttributeName : font}].width;
    if (measured > maxWidth && measured > 0.0 && maxWidth > 0.0) {
        font = OGMDFont(size * maxWidth / measured, bold);
        measured = maxWidth;
    }
    const CGSize box = [text sizeWithAttributes:@{NSFontAttributeName : font}];
    [text drawInRect:CGRectMake(x, cy - box.height * 0.5, measured, box.height)
      withAttributes:og_text_attributes(font, color, NO)];
}

CGFloat OGMDTextWidth(NSString *text, CGFloat size, BOOL bold) {
    return [text sizeWithAttributes:@{NSFontAttributeName : OGMDFont(size, bold)}].width;
}

void OGMDHapticTick(void) {
    UIImpactFeedbackGenerator *gen = [[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleLight];
    [gen impactOccurred];
}
void OGMDHapticKey(void) {
    UIImpactFeedbackGenerator *gen = [[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleLight];
    [gen impactOccurred];
}
void OGMDHapticLong(void) {
    UIImpactFeedbackGenerator *gen = [[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleMedium];
    [gen impactOccurred];
}
void OGMDHapticSuccess(void) {
    UINotificationFeedbackGenerator *gen = [[UINotificationFeedbackGenerator alloc] init];
    [gen notificationOccurred:UINotificationFeedbackTypeSuccess];
}
