// SPDX-License-Identifier: GPL-2.0-or-later
//
// UIKit entry point for the scenario-save funds modifier.  The list and
// numeric prompts use system alerts so the number pad and accessibility
// controls are the same as the rest of iOS.
#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

@interface OGMDFundsUI : NSObject
// Called from a tap on the overlay's "資金修改器" chip.  No-op without a
// presenting view controller or while another alert is already presented.
+ (void)presentFromView:(UIView *)host;
@end

NS_ASSUME_NONNULL_END
