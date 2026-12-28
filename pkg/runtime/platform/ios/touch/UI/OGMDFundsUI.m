// SPDX-License-Identifier: GPL-2.0-or-later
#import "OGMDFundsUI.h"
#import "ogmd_save_funds.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

@implementation OGMDFundsUI

static UIViewController *OGMDFundsTopController(UIView *host) {
    UIViewController *vc = host.window.rootViewController;
    while (vc.presentedViewController != nil) vc = vc.presentedViewController;
    return vc;
}

static void OGMDFundsPresent(UIViewController *vc, UIAlertController *alert) {
    if (vc == nil || alert == nil) return;
    if (vc.presentedViewController != nil) {
        // A handler runs before the previous alert has finished dismissing.
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.15 * NSEC_PER_SEC)),
                       dispatch_get_main_queue(), ^{
            UIViewController *top = vc.presentedViewController;
            if (top != nil) OGMDFundsPresent(top, alert);
            else [vc presentViewController:alert animated:YES completion:nil];
        });
        return;
    }
    [vc presentViewController:alert animated:YES completion:nil];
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
    NSString *base = nil;
    if (sd && *sd) base = [NSString stringWithUTF8String:sd];
    else if (data && *data) base = [[NSString stringWithUTF8String:data] stringByAppendingPathComponent:@"saves"];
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

static NSString *OGMDFundsErrorText(OgmdFundsError err) {
    switch (err) {
    case OGMD_FUNDS_ERR_CHANGED:
        return @"存檔已變更，未修改。遊戲可能剛剛存檔；請重新開啟資金修改器再試。";
    case OGMD_FUNDS_ERR_UNSUPPORTED:
        return @"此存檔格式或資金記錄不匹配，未修改。";
    case OGMD_FUNDS_ERR_RANGE:
        return @"金額必須在 0 至 99999999 之間，未修改。";
    case OGMD_FUNDS_ERR_UNCHANGED:
        return @"資金未改變。";
    case OGMD_FUNDS_ERR_NO_BACKUP:
        return @"沒有可還原的上次備份。";
    case OGMD_FUNDS_ERR_IO:
        return @"讀寫存檔失敗，未修改。請確認遊戲不在寫入該存檔，並稍後再試。";
    default:
        return @"此存檔格式或資金記錄不匹配，未修改。";
    }
}

static void OGMDFundsShowMessage(UIViewController *vc, NSString *title, NSString *message) {
    UIAlertController *alert = [UIAlertController alertControllerWithTitle:title message:message
                                                             preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction actionWithTitle:@"好" style:UIAlertActionStyleDefault handler:nil]];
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

+ (void)restoreSlot:(NSDictionary *)slot from:(UIViewController *)vc {
    NSString *path = slot[@"path"];
    int backup = 0;
    const OgmdFundsError probe = ogmd_funds_read_backup(path.fileSystemRepresentation, &backup);
    if (probe != OGMD_FUNDS_OK) {
        OGMDFundsShowMessage(vc, @"無法還原", OGMDFundsErrorText(probe));
        return;
    }
    UIAlertController *confirm = [UIAlertController alertControllerWithTitle:@"還原上次修改前備份？"
        message:[NSString stringWithFormat:@"%@\n會還原 SYSDATA.SAV 與 PSF 的資金欄位為 %d。\n還原後請回到遊戲從 LOAD 讀取。",
                 OGMDFundsSlotName(path), backup]
        preferredStyle:UIAlertControllerStyleAlert];
    [confirm addAction:[UIAlertAction actionWithTitle:@"取消" style:UIAlertActionStyleCancel handler:nil]];
    [confirm addAction:[UIAlertAction actionWithTitle:@"還原" style:UIAlertActionStyleDestructive handler:^(UIAlertAction *action) {
        dispatch_async(dispatch_get_main_queue(), ^{
            int restored = 0;
            const OgmdFundsError err = ogmd_funds_restore(path.fileSystemRepresentation, &restored);
            fprintf(stderr, "[ios-touch] funds restore: err=%d funds=%d\n", (int)err, restored);
            if (err == OGMD_FUNDS_OK)
                OGMDFundsShowMessage(vc, [NSString stringWithFormat:@"已還原資金 %d", restored],
                                     @"請回到遊戲，從 LOAD 讀取該關卡以套用。");
            else
                OGMDFundsShowMessage(vc, @"還原失敗", OGMDFundsErrorText(err));
        });
    }]];
    OGMDFundsPresent(vc, confirm);
}

+ (void)confirmSlot:(NSDictionary *)slot amount:(int)amount from:(UIViewController *)vc {
    NSString *path = slot[@"path"];
    const int old = [slot[@"funds"] intValue];
    UIAlertController *confirm = [UIAlertController alertControllerWithTitle:@"備份並修改資金？"
        message:[NSString stringWithFormat:@"%@\n%d  →  %d\n將寫入 SYSDATA.SAV 與 PSF 的資金欄位，並保留一份上次備份。\n修改後請回到遊戲從 LOAD 讀取；若之後遊戲再存檔，可能覆蓋此修改。",
                 OGMDFundsSlotName(path), old, amount]
        preferredStyle:UIAlertControllerStyleAlert];
    [confirm addAction:[UIAlertAction actionWithTitle:@"取消" style:UIAlertActionStyleCancel handler:nil]];
    [confirm addAction:[UIAlertAction actionWithTitle:@"確認修改" style:UIAlertActionStyleDefault handler:^(UIAlertAction *action) {
        dispatch_async(dispatch_get_main_queue(), ^{
            const OgmdFundsError err = ogmd_funds_write(path.fileSystemRepresentation, old, amount);
            fprintf(stderr, "[ios-touch] funds edit: old=%d amount=%d err=%d\n", old, amount, (int)err);
            if (err == OGMD_FUNDS_OK) {
                UIAlertController *done = [UIAlertController alertControllerWithTitle:
                    [NSString stringWithFormat:@"已保存資金 %d", amount]
                    message:@"存檔已寫入。請回到遊戲，從 LOAD 讀取該關卡以套用。\n已建立上次修改前的備份。"
                    preferredStyle:UIAlertControllerStyleAlert];
                [done addAction:[UIAlertAction actionWithTitle:@"好" style:UIAlertActionStyleDefault handler:nil]];
                [done addAction:[UIAlertAction actionWithTitle:@"還原上次備份" style:UIAlertActionStyleDestructive handler:^(UIAlertAction *a) {
                    dispatch_async(dispatch_get_main_queue(), ^{ [self restoreSlot:slot from:vc]; });
                }]];
                OGMDFundsPresent(vc, done);
            } else {
                OGMDFundsShowMessage(vc, @"資金未修改", OGMDFundsErrorText(err));
            }
        });
    }]];
    OGMDFundsPresent(vc, confirm);
}

+ (void)promptSlot:(NSDictionary *)slot from:(UIViewController *)vc {
    NSString *path = slot[@"path"];
    const int old = [slot[@"funds"] intValue];
    UIAlertController *alert = [UIAlertController alertControllerWithTitle:
        [NSString stringWithFormat:@"調整資金  ·  目前 %d", old]
        message:@"輸入 0 至 99999999（最多 8 位數）。\n本工具修改的是存檔，不會修改目前遊戲記憶體中的數值。"
        preferredStyle:UIAlertControllerStyleAlert];
    [alert addTextFieldWithConfigurationHandler:^(UITextField *field) {
        field.keyboardType = UIKeyboardTypeNumberPad;
        field.text = [NSString stringWithFormat:@"%d", old];
        field.textAlignment = NSTextAlignmentCenter;
        field.clearButtonMode = UITextFieldViewModeWhileEditing;
    }];
    __weak UIAlertController *weakAlert = alert;
    [alert addAction:[UIAlertAction actionWithTitle:@"取消" style:UIAlertActionStyleCancel handler:nil]];
    int backup = 0;
    if (ogmd_funds_read_backup(path.fileSystemRepresentation, &backup) == OGMD_FUNDS_OK) {
        [alert addAction:[UIAlertAction actionWithTitle:[NSString stringWithFormat:@"還原上次備份（%d）", backup]
                                                 style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) {
            dispatch_async(dispatch_get_main_queue(), ^{ [self restoreSlot:slot from:vc]; });
        }]];
    }
    [alert addAction:[UIAlertAction actionWithTitle:@"下一步" style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) {
        UITextField *field = weakAlert.textFields.firstObject;
        int amount = 0;
        if (!OGMDFundsParseAmount(field.text, &amount)) {
            dispatch_async(dispatch_get_main_queue(), ^{
                OGMDFundsShowMessage(vc, @"金額不合法", @"請輸入 0 至 99999999 的整數。");
            });
            return;
        }
        if (amount == old) {
            dispatch_async(dispatch_get_main_queue(), ^{
                OGMDFundsShowMessage(vc, @"資金未改變", @"輸入的金額與目前資金相同。");
            });
            return;
        }
        dispatch_async(dispatch_get_main_queue(), ^{ [self confirmSlot:slot amount:amount from:vc]; });
    }]];
    OGMDFundsPresent(vc, alert);
}

+ (void)presentFromView:(UIView *)host {
    UIViewController *vc = OGMDFundsTopController(host);
    if (vc == nil || vc.presentedViewController != nil) return;
    NSArray<NSDictionary *> *slots = OGMDFundsFindSlots();
    if (slots.count == 0) {
        OGMDFundsShowMessage(vc, @"資金修改器", @"尚無可修改的關卡存檔。請先在整備畫面保存一個關卡存檔。");
        return;
    }
    UIAlertController *sheet = [UIAlertController alertControllerWithTitle:@"資金修改器   /   關卡存檔"
        message:@"選擇已過關的關卡存檔；修改後請回到遊戲從 LOAD 讀取。\n中途檔與系統檔不參與修改。\n只讀寫 SYSDATA.SAV 與 PSF 的資金欄位。"
        preferredStyle:UIAlertControllerStyleActionSheet];
    for (NSDictionary *slot in slots) {
        NSString *name = slot[@"name"];
        NSString *title = slot[@"title"];
        NSString *label = [NSString stringWithFormat:@"%@  ·  資金 %@  ·  %@",
                           OGMDFundsSlotStamp(name), slot[@"funds"], title];
        [sheet addAction:[UIAlertAction actionWithTitle:label style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) {
            dispatch_async(dispatch_get_main_queue(), ^{ [self promptSlot:slot from:vc]; });
        }]];
    }
    [sheet addAction:[UIAlertAction actionWithTitle:@"取消" style:UIAlertActionStyleCancel handler:nil]];
    if (sheet.popoverPresentationController != nil) {
        sheet.popoverPresentationController.sourceView = host;
        sheet.popoverPresentationController.sourceRect = CGRectMake(CGRectGetMidX(host.bounds),
                                                                    CGRectGetMidY(host.bounds), 1, 1);
    }
    OGMDFundsPresent(vc, sheet);
}

@end
