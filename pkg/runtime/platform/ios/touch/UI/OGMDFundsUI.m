// SPDX-License-Identifier: GPL-2.0-or-later
#import "OGMDFundsUI.h"
#import "ogmd_save_funds.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// W3310: one root, one alert at a time.  Every alert action goes through
// -finishAlert:continuation:, which first waits for UIKit to remove the old
// alert from the root (presentedViewController == nil) and only then runs the
// next step.  Never present on top of a controller that is still dismissing.
static const NSUInteger OGMDFundsBlockedPollLimit = 100;   // 50 ms each, ~5 s
static const NSUInteger OGMDFundsDismissPollLimit = 400;   // 20 ms each, ~8 s

@class OGMDFundsPresenter;

@interface OGMDFundsPresenter : NSObject
@property (nonatomic, weak, nullable) UIViewController *root;
@property (nonatomic, strong) NSMutableArray<UIAlertController *> *queue;
@property (nonatomic, strong, nullable) UIAlertController *currentAlert;
- (void)attachRoot:(UIViewController *)root;
- (void)enqueueAlert:(UIAlertController *)alert from:(UIViewController *)vc;
- (void)finishAlert:(UIAlertController *)alert
       continuation:(void (^ _Nullable)(void))continuation;
- (BOOL)canBeginFlow;
@end

@interface OGMDFundsPresenter ()
- (uint32_t)generation;
- (void)drain;
- (void)abortPresentation;
- (void)completeDismissal;
- (void)waitForAlert:(UIAlertController *)alert
        continuation:(void (^ _Nullable)(void))continuation
          generation:(uint32_t)generation;
@end

@implementation OGMDFundsPresenter {
    OgmdFundsUiState _state;
    NSUInteger _blockedPolls;
    NSUInteger _dismissPolls;
}

+ (instancetype)sharedPresenter {
    static OGMDFundsPresenter *presenter;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ presenter = [[OGMDFundsPresenter alloc] init]; });
    return presenter;
}

- (instancetype)init {
    self = [super init];
    if (self != nil) {
        _queue = [NSMutableArray array];
        ogmd_funds_ui_state_init(&_state);
    }
    return self;
}

- (uint32_t)generation {
    return ogmd_funds_ui_state_generation(&_state);
}

- (BOOL)canBeginFlow {
    return _state.root_token != 0 && _state.phase == OGMD_FUNDS_UI_IDLE &&
           _state.pending == 0 && self.currentAlert == nil;
}

- (void)attachRoot:(UIViewController *)root {
    if (![NSThread isMainThread]) {
        __weak OGMDFundsPresenter *weakSelf = self;
        dispatch_async(dispatch_get_main_queue(), ^{ [weakSelf attachRoot:root]; });
        return;
    }
    if (root == nil) return;
    const uintptr_t token = (uintptr_t)(__bridge void *)root;
    if (_state.root_token == token) return;
    // A new root means the old scene/flow is gone.  set_root() bumps the
    // generation and drops queued items, so stale callbacks cannot resume.
    ogmd_funds_ui_state_set_root(&_state, token);
    [self.queue removeAllObjects];
    self.currentAlert = nil;
    self.root = root;
    _blockedPolls = 0;
    _dismissPolls = 0;
}

- (void)enqueueAlert:(UIAlertController *)alert from:(UIViewController *)vc {
    if (![NSThread isMainThread]) {
        __weak OGMDFundsPresenter *weakSelf = self;
        dispatch_async(dispatch_get_main_queue(), ^{
            [weakSelf enqueueAlert:alert from:vc];
        });
        return;
    }
    if (vc == nil || self.root != vc || alert == nil) return;
    if (self.currentAlert == alert) return;
    if (!ogmd_funds_ui_state_enqueue(&_state)) return;
    [self.queue addObject:alert];
    [self drain];
}

- (void)drain {
    if (![NSThread isMainThread]) {
        __weak OGMDFundsPresenter *weakSelf = self;
        dispatch_async(dispatch_get_main_queue(), ^{ [weakSelf drain]; });
        return;
    }
    UIViewController *root = self.root;
    if (root == nil || _state.root_token == 0) return;
    if (_state.phase != OGMD_FUNDS_UI_IDLE || self.queue.count == 0) {
        _blockedPolls = 0;
        return;
    }
    if (root.viewIfLoaded.window == nil || root.isBeingDismissed) {
        [self abortPresentation];
        return;
    }
    if (root.presentedViewController != nil) {
        // Something else is still on screen (possibly an alert that is being
        // dismissed).  Wake up later and check again; never present on top.
        if (++_blockedPolls > OGMDFundsBlockedPollLimit) {
            [self abortPresentation];
            return;
        }
        const uint32_t generation = _state.generation;
        __weak OGMDFundsPresenter *weakSelf = self;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(50 * NSEC_PER_MSEC)),
                       dispatch_get_main_queue(), ^{
            OGMDFundsPresenter *strong = weakSelf;
            if (strong == nil || strong.generation != generation) return;
            [strong drain];
        });
        return;
    }
    _blockedPolls = 0;
    if (ogmd_funds_ui_state_pump(&_state) != OGMD_FUNDS_UI_STEP_PRESENT) return;
    UIAlertController *alert = self.queue.firstObject;
    if (alert == nil) {
        [self abortPresentation];
        return;
    }
    [self.queue removeObjectAtIndex:0];
    self.currentAlert = alert;
    const uint32_t generation = _state.generation;
    __weak OGMDFundsPresenter *weakSelf = self;
    [root presentViewController:alert animated:YES completion:^{
        OGMDFundsPresenter *strong = weakSelf;
        if (strong == nil || strong.generation != generation) return;
        if (strong.currentAlert != alert) return;
        if (root.presentedViewController != alert) {
            // Citation was refused (window/scene changed during the call).
            // Fail closed instead of leaving the queue stuck on a ghost alert.
            [strong abortPresentation];
        }
    }];
}

- (void)finishAlert:(UIAlertController *)alert
       continuation:(void (^ _Nullable)(void))continuation {
    if (![NSThread isMainThread]) {
        __weak OGMDFundsPresenter *weakSelf = self;
        dispatch_async(dispatch_get_main_queue(), ^{
            [weakSelf finishAlert:alert continuation:continuation];
        });
        return;
    }
    if (alert == nil || self.currentAlert != alert) return;
    if (!ogmd_funds_ui_state_begin_dismiss(&_state)) return;
    _dismissPolls = 0;
    [self waitForAlert:alert continuation:continuation generation:_state.generation];
}

- (void)waitForAlert:(UIAlertController *)alert
        continuation:(void (^ _Nullable)(void))continuation
          generation:(uint32_t)generation {
    if (_state.generation != generation) return;
    UIViewController *root = self.root;
    if (root == nil || root.viewIfLoaded.window == nil || root.isBeingDismissed) {
        [self abortPresentation];
        return;
    }
    UIViewController *presented = root.presentedViewController;
    if (presented == alert) {
        // UIAlertController dismisses itself after the selected action.  Wait
        // until the shared root actually reports no presented controller.
        if (++_dismissPolls > OGMDFundsDismissPollLimit) {
            [self abortPresentation];
            return;
        }
        __weak OGMDFundsPresenter *weakSelf = self;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(20 * NSEC_PER_MSEC)),
                       dispatch_get_main_queue(), ^{
            OGMDFundsPresenter *strong = weakSelf;
            if (strong == nil) return;
            [strong waitForAlert:alert continuation:continuation generation:generation];
        });
        return;
    }
    if (presented != nil) {
        // Our alert is gone but another controller took the root.  Drop this
        // flow's remaining queued messages instead of stacking underneath it.
        [self abortPresentation];
        return;
    }
    // Let the action handler unwind, then re-check the root before presenting.
    __weak OGMDFundsPresenter *weakSelf = self;
    dispatch_async(dispatch_get_main_queue(), ^{
        OGMDFundsPresenter *strong = weakSelf;
        if (strong == nil || strong.generation != generation) return;
        if (strong.root != root) return;
        if (root.viewIfLoaded.window == nil || root.isBeingDismissed) {
            [strong abortPresentation];
            return;
        }
        if (root.presentedViewController != nil) {
            [strong waitForAlert:alert continuation:continuation generation:generation];
            return;
        }
        [strong completeDismissal];
        if (continuation != nil) continuation();
        [strong drain];
    });
}

- (void)completeDismissal {
    self.currentAlert = nil;
    _dismissPolls = 0;
    ogmd_funds_ui_state_dismissed(&_state);
}

- (void)abortPresentation {
    UIAlertController *current = self.currentAlert;
    UIViewController *root = self.root;
    ogmd_funds_ui_state_abort(&_state);
    [self.queue removeAllObjects];
    self.currentAlert = nil;
    _blockedPolls = 0;
    _dismissPolls = 0;
    if (current != nil && root != nil && root.presentedViewController == current) {
        // Only our own alert is ever dismissed here.
        [root dismissViewControllerAnimated:NO completion:nil];
    }
}

@end

static void OGMDFundsShowMessage(UIViewController *vc, NSString *title, NSString *message);

static void OGMDFundsPresent(UIViewController *vc, UIAlertController *alert) {
    if (![NSThread isMainThread]) {
        dispatch_async(dispatch_get_main_queue(), ^{ OGMDFundsPresent(vc, alert); });
        return;
    }
    [[OGMDFundsPresenter sharedPresenter] enqueueAlert:alert from:vc];
}

static void OGMDFundsAddAction(UIAlertController *alert, NSString *title, UIAlertActionStyle style,
                               void (^ _Nullable handler)(UIAlertAction *action)) {
    __weak UIAlertController *weakAlert = alert;
    UIAlertAction *action = [UIAlertAction actionWithTitle:title style:style handler:^(UIAlertAction *selected) {
        UIAlertController *strongAlert = weakAlert;
        if (strongAlert == nil) return;
        void (^continuation)(void) = nil;
        if (handler != nil) continuation = ^{ handler(selected); };
        [[OGMDFundsPresenter sharedPresenter] finishAlert:strongAlert continuation:continuation];
    }];
    [alert addAction:action];
}

static NSString *OGMDFundsSlotName(NSString *path) {
    return path.lastPathComponent ?: @"";
}

static NSString *OGMDFundsSlotStamp(NSString *name) {
    // SAVEDATA-OMI-SCN + YYMMDDHHMMSSnn (Android PlayerTools.funds)
    if (name.length < 30) return name;
    NSString *d = [name substringFromIndex:name.length - 14];
    return [NSString stringWithFormat:@"%@-%@-%@  %@:%@",
            [d substringWithRange:NSMakeRange(0, 2)],
            [d substringWithRange:NSMakeRange(2, 2)],
            [d substringWithRange:NSMakeRange(4, 2)],
            [d substringWithRange:NSMakeRange(6, 2)],
            [d substringWithRange:NSMakeRange(8, 2)]];
}

static NSArray<NSDictionary *> *OGMDFundsFindSlots(void) {
    NSMutableArray<NSDictionary *> *result = [NSMutableArray array];
    NSFileManager *fm = [NSFileManager defaultManager];
    const char *sd = getenv("PS4_SAVEDATA_DIR");
    const char *data = getenv("PS4RECOMP_DATA_DIR");
    NSArray<NSString *> *docs =
        NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
    NSString *documents = docs.firstObject;
    char baseBuffer[2048];
    if (!ogmd_funds_saves_root(sd, data,
                               documents.length > 0 ? documents.fileSystemRepresentation : NULL,
                               baseBuffer, sizeof(baseBuffer)))
        return result;
    NSString *base = [NSString stringWithUTF8String:baseBuffer];
    if (base.length == 0) return result;
    BOOL isDir = NO;
    if (![fm fileExistsAtPath:base isDirectory:&isDir] || !isDir) return result;
    NSDirectoryEnumerator<NSString *> *enumerator = [fm enumeratorAtPath:base];
    NSUInteger scanned = 0;
    for (NSString *rel in enumerator) {
        if (++scanned > 20000) break;
        if (rel.length == 0 || [rel hasPrefix:@"."] || [rel rangeOfString:@"/."].location != NSNotFound)
            continue;
        NSString *leaf = rel.lastPathComponent;
        if (![leaf hasPrefix:@"SAVEDATA-OMI-SCN"]) continue;
        if (!ogmd_funds_slot_name_valid(leaf.UTF8String)) continue;
        NSString *path = [base stringByAppendingPathComponent:rel];
        if (![fm fileExistsAtPath:path isDirectory:&isDir] || !isDir) continue;
        [enumerator skipDescendants];
        int funds = 0;
        if (ogmd_funds_read(path.fileSystemRepresentation, &funds) != OGMD_FUNDS_OK) continue;
        char title[512];
        ogmd_funds_slot_title(path.fileSystemRepresentation, title, sizeof(title));
        NSString *titleString = [NSString stringWithUTF8String:title];
        if (titleString == nil) titleString = leaf;
        [result addObject:@{
            @"path": path,
            @"name": leaf,
            @"title": titleString,
            @"funds": @(funds),
        }];
        if (result.count >= 64) break;
    }
    [result sortUsingComparator:^NSComparisonResult(NSDictionary *a, NSDictionary *b) {
        return [(NSString *)b[@"name"] compare:(NSString *)a[@"name"]];
    }];
    return result;
}

static NSString *OGMDFundsErrorText(OgmdFundsError err, BOOL restoring) {
    switch (err) {
    case OGMD_FUNDS_ERR_CHANGED:
        return @"存档已变更，未修改。游戏可能刚刚存档；请重新打开资金修改器再试。";
    case OGMD_FUNDS_ERR_UNSUPPORTED:
        return @"此存档格式或资金记录不匹配，未修改。";
    case OGMD_FUNDS_ERR_RANGE:
        return @"金额必须在 0 至 99999999 之间，未修改。";
    case OGMD_FUNDS_ERR_UNCHANGED:
        return @"资金未改变。";
    case OGMD_FUNDS_ERR_NO_BACKUP:
        return @"没有可恢复的上次资金备份。";
    case OGMD_FUNDS_ERR_IO:
        return restoring
            ? @"还原时读写存档失败，操作未完成；已尝试回滚当前档。请回到游戏核对存档后再试。"
            : @"修改时读写存档失败，操作未完成；已尝试回滚原档。请回到游戏核对存档后再试。";
    default:
        return @"此存档格式或资金记录不匹配，未修改。";
    }
}

static void OGMDFundsShowMessage(UIViewController *vc, NSString *title, NSString *message) {
    UIAlertController *alert = [UIAlertController alertControllerWithTitle:title message:message
                                                             preferredStyle:UIAlertControllerStyleAlert];
    OGMDFundsAddAction(alert, @"好", UIAlertActionStyleDefault, nil);
    OGMDFundsPresent(vc, alert);
}

static bool OGMDFundsParseAmount(NSString *text, int *out_amount) {
    if (text.length == 0 || text.length > 8 || out_amount == NULL) return false;
    int value = 0;
    for (NSUInteger i = 0; i < text.length; ++i) {
        const unichar c = [text characterAtIndex:i];
        if (c < '0' || c > '9') return false;
        value = value * 10 + (int)(c - '0');
        if (value > OGMD_FUNDS_MAX) return false;
    }
    *out_amount = value;
    return true;
}

@implementation OGMDFundsUI

+ (void)restoreSlot:(NSDictionary *)slot from:(UIViewController *)vc {
    NSString *path = slot[@"path"];
    int backup = 0;
    const OgmdFundsError probe = ogmd_funds_read_backup(path.fileSystemRepresentation, &backup);
    if (probe != OGMD_FUNDS_OK) {
        OGMDFundsShowMessage(vc, @"无法恢复", OGMDFundsErrorText(probe, YES));
        return;
    }
    UIAlertController *confirm = [UIAlertController alertControllerWithTitle:@"恢复备份资金？"
        message:[NSString stringWithFormat:@"%@\n只会把当前存档的资金字段与两处 PSF 显示恢复为 %d；修改后写入的其它游戏进度会保留。\n恢复后请回到游戏从 LOAD 读取。",
                 OGMDFundsSlotName(path), backup]
        preferredStyle:UIAlertControllerStyleAlert];
    OGMDFundsAddAction(confirm, @"取消", UIAlertActionStyleCancel, nil);
    OGMDFundsAddAction(confirm, @"恢复备份资金", UIAlertActionStyleDestructive, ^(UIAlertAction *action) {
        // Runs from the presenter's post-dismissal continuation on the main
        // thread.  Keep the next step synchronous so no second tap can start a
        // different flow in between this operation and its result alert.
        int restored = 0;
        const OgmdFundsError err = ogmd_funds_restore(path.fileSystemRepresentation, &restored);
        fprintf(stderr, "[ios-touch] funds restore: err=%d funds=%d\n", (int)err, restored);
        if (err == OGMD_FUNDS_OK)
            OGMDFundsShowMessage(vc, [NSString stringWithFormat:@"已恢复资金 %d", restored],
                                 @"只恢复了资金字段与 PSF 显示，其它游戏进度保持不变。\n请回到游戏，从 LOAD 读取该关卡以套用。");
        else
            OGMDFundsShowMessage(vc, @"还原未完成", OGMDFundsErrorText(err, YES));
    });
    OGMDFundsPresent(vc, confirm);
}

+ (void)confirmSlot:(NSDictionary *)slot amount:(int)amount from:(UIViewController *)vc {
    NSString *path = slot[@"path"];
    const int old = [slot[@"funds"] intValue];
    UIAlertController *confirm = [UIAlertController alertControllerWithTitle:@"备份并修改资金？"
        message:[NSString stringWithFormat:@"%@\n%d  →  %d\n只写入 SYSDATA.SAV 与 PSF 的资金字段，并保留修改前的资金备份。\n修改后请回到游戏从 LOAD 读取；之后若游戏再存档，可再次修改，或用「恢复备份资金」只恢复资金。",
                 OGMDFundsSlotName(path), old, amount]
        preferredStyle:UIAlertControllerStyleAlert];
    OGMDFundsAddAction(confirm, @"取消", UIAlertActionStyleCancel, nil);
    OGMDFundsAddAction(confirm, @"确认修改", UIAlertActionStyleDefault, ^(UIAlertAction *action) {
        // Main-thread, post-dismissal continuation.  No dispatch_async gap:
        // the chip cannot open another flow before this result is enqueued.
        const OgmdFundsError err = ogmd_funds_write(path.fileSystemRepresentation, old, amount);
        fprintf(stderr, "[ios-touch] funds edit: old=%d amount=%d err=%d\n", old, amount, (int)err);
        if (err == OGMD_FUNDS_OK) {
            UIAlertController *done = [UIAlertController alertControllerWithTitle:
                [NSString stringWithFormat:@"已保存资金 %d", amount]
                message:@"存档已写入。请回到游戏，从 LOAD 读取该关卡以套用。\n已保留修改前资金备份；可只恢复资金，不会回滚其它进度。"
                preferredStyle:UIAlertControllerStyleAlert];
            OGMDFundsAddAction(done, @"好", UIAlertActionStyleDefault, nil);
            OGMDFundsAddAction(done, @"恢复备份资金", UIAlertActionStyleDestructive, ^(UIAlertAction *a) {
                [self restoreSlot:slot from:vc];
            });
            OGMDFundsPresent(vc, done);
        } else {
            OGMDFundsShowMessage(vc, @"修改未完成", OGMDFundsErrorText(err, NO));
        }
    });
    OGMDFundsPresent(vc, confirm);
}

+ (void)promptSlot:(NSDictionary *)slot from:(UIViewController *)vc {
    NSString *path = slot[@"path"];
    const int old = [slot[@"funds"] intValue];
    UIAlertController *alert = [UIAlertController alertControllerWithTitle:
        [NSString stringWithFormat:@"调整资金  ·  当前 %d", old]
        message:@"输入 0 至 99999999（最多 8 位数字）。\n本工具修改的是存档，不会修改当前游戏内存中的数值。"
        preferredStyle:UIAlertControllerStyleAlert];
    [alert addTextFieldWithConfigurationHandler:^(UITextField *field) {
        field.keyboardType = UIKeyboardTypeNumberPad;
        field.text = [NSString stringWithFormat:@"%d", old];
        field.textAlignment = NSTextAlignmentCenter;
        field.clearButtonMode = UITextFieldViewModeWhileEditing;
    }];
    __weak UIAlertController *weakAlert = alert;
    OGMDFundsAddAction(alert, @"取消", UIAlertActionStyleCancel, nil);
    int backup = 0;
    if (ogmd_funds_read_backup(path.fileSystemRepresentation, &backup) == OGMD_FUNDS_OK) {
        NSString *title = [NSString stringWithFormat:@"恢复备份资金（%d）", backup];
        OGMDFundsAddAction(alert, title, UIAlertActionStyleDefault, ^(UIAlertAction *a) {
            [self restoreSlot:slot from:vc];
        });
    }
    OGMDFundsAddAction(alert, @"下一步", UIAlertActionStyleDefault, ^(UIAlertAction *a) {
        UITextField *field = weakAlert.textFields.firstObject;
        int amount = 0;
        if (!OGMDFundsParseAmount(field.text, &amount)) {
            OGMDFundsShowMessage(vc, @"金额不合法", @"请输入 0 至 99999999 的整数。");
            return;
        }
        if (amount == old) {
            OGMDFundsShowMessage(vc, @"资金未改变", @"输入的金额与当前资金相同。");
            return;
        }
        [self confirmSlot:slot amount:amount from:vc];
    });
    OGMDFundsPresent(vc, alert);
}

+ (void)presentFromView:(UIView *)host {
    if (![NSThread isMainThread]) {
        dispatch_async(dispatch_get_main_queue(), ^{ [self presentFromView:host]; });
        return;
    }
    UIViewController *vc = host.window.rootViewController;
    if (vc == nil || vc.viewIfLoaded.window == nil || vc.isBeingDismissed) return;
    OGMDFundsPresenter *presenter = [OGMDFundsPresenter sharedPresenter];
    [presenter attachRoot:vc];
    if (![presenter canBeginFlow] || vc.presentedViewController != nil) return;
    NSArray<NSDictionary *> *slots = OGMDFundsFindSlots();
    if (slots.count == 0) {
        OGMDFundsShowMessage(vc, @"资金修改器", @"尚无可修改的关卡存档。请先在整备画面保存一个关卡存档。");
        return;
    }
    UIAlertController *sheet = [UIAlertController alertControllerWithTitle:@"资金修改器   /   关卡存档"
        message:@"选择已过关的关卡存档；修改后请回到游戏从 LOAD 读取。\n中途存档与系统存档不参与修改。\n只读写 SYSDATA.SAV 与 PSF 的资金字段。"
        preferredStyle:UIAlertControllerStyleActionSheet];
    for (NSDictionary *slot in slots) {
        NSString *name = slot[@"name"];
        NSString *title = slot[@"title"];
        NSString *label = [NSString stringWithFormat:@"%@  ·  资金 %@  ·  %@",
                           OGMDFundsSlotStamp(name), slot[@"funds"], title];
        OGMDFundsAddAction(sheet, label, UIAlertActionStyleDefault, ^(UIAlertAction *a) {
            [self promptSlot:slot from:vc];
        });
    }
    OGMDFundsAddAction(sheet, @"取消", UIAlertActionStyleCancel, nil);
    if (sheet.popoverPresentationController != nil) {
        sheet.popoverPresentationController.sourceView = host;
        sheet.popoverPresentationController.sourceRect = CGRectMake(CGRectGetMidX(host.bounds),
                                                                    CGRectGetMidY(host.bounds), 1, 1);
    }
    OGMDFundsPresent(vc, sheet);
}

@end
