// SPDX-License-Identifier: GPL-2.0-or-later
//
// W3301: offline seven-chapter manual reader.  A UIKit subview of the touch
// overlay; it covers only the overlay rectangle, reads its text from the
// compiled-in ogmd_manual table and never uses the network.
#ifndef OGMD_TOUCH_MANUAL_VIEW_H
#define OGMD_TOUCH_MANUAL_VIEW_H

#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

@interface OGMDTouchManualView : UIView
@property (nonatomic, copy, nullable) void (^onClose)(void);
@end

NS_ASSUME_NONNULL_END

#endif // OGMD_TOUCH_MANUAL_VIEW_H
