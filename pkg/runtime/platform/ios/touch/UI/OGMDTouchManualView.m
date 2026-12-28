// SPDX-License-Identifier: GPL-2.0-or-later
#import "OGMDTouchManualView.h"

#import <QuartzCore/QuartzCore.h>

#include <stdint.h>
#include "ogmd_manual.h"

static UIColor *OGMDManualColor(uint32_t rgb) {
    return [UIColor colorWithRed:(CGFloat)((rgb >> 16) & 0xffu) / 255.0
                           green:(CGFloat)((rgb >> 8) & 0xffu) / 255.0
                            blue:(CGFloat)(rgb & 0xffu) / 255.0
                           alpha:1.0];
}

@implementation OGMDTouchManualView {
    UILabel *_heading;
    UILabel *_chapterTitle;
    UIButton *_close;
    UIButton *_chapterButtons[OGMD_MANUAL_CHAPTER_COUNT];
    UIScrollView *_scroll;
    UILabel *_text;
    NSInteger _chapter;
}

- (instancetype)initWithFrame:(CGRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        self.backgroundColor = [UIColor colorWithRed:9.0 / 255.0 green:18.0 / 255.0
                                              blue:38.0 / 255.0 alpha:0.97];
        self.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;

        _heading = [[UILabel alloc] initWithFrame:CGRectZero];
        _heading.text = @"操作指南";
        _heading.font = [UIFont boldSystemFontOfSize:20.0];
        _heading.textColor = OGMDManualColor(0xe6f4ff);
        [self addSubview:_heading];

        _chapterTitle = [[UILabel alloc] initWithFrame:CGRectZero];
        _chapterTitle.font = [UIFont boldSystemFontOfSize:15.0];
        _chapterTitle.textColor = OGMDManualColor(0xf4cf91);
        _chapterTitle.adjustsFontSizeToFitWidth = YES;
        _chapterTitle.minimumScaleFactor = 0.75;
        [self addSubview:_chapterTitle];

        _close = [UIButton buttonWithType:UIButtonTypeCustom];
        _close.titleLabel.font = [UIFont boldSystemFontOfSize:15.0];
        [_close setTitle:@"关闭" forState:UIControlStateNormal];
        [_close setTitleColor:OGMDManualColor(0xe6f4ff) forState:UIControlStateNormal];
        _close.backgroundColor = OGMDManualColor(0x1b354e);
        _close.layer.cornerRadius = 6.0;
        _close.layer.borderColor = OGMDManualColor(0x3f6f91).CGColor;
        _close.layer.borderWidth = 1.0;
        [_close addTarget:self action:@selector(closeTapped) forControlEvents:UIControlEventTouchUpInside];
        [self addSubview:_close];

        for (int i = 0; i < OGMD_MANUAL_CHAPTER_COUNT; ++i) {
            UIButton *b = [UIButton buttonWithType:UIButtonTypeCustom];
            b.tag = i;
            b.titleLabel.font = [UIFont systemFontOfSize:14.0];
            b.titleLabel.adjustsFontSizeToFitWidth = YES;
            b.titleLabel.minimumScaleFactor = 0.8;
            b.layer.cornerRadius = 6.0;
            b.layer.borderWidth = 1.0;
            const OgmdManualChapter *chapter = ogmd_manual_chapter(i);
            [b setTitle:[NSString stringWithUTF8String:chapter ? chapter->title : ""] ?: @""
               forState:UIControlStateNormal];
            [b addTarget:self action:@selector(chapterTapped:) forControlEvents:UIControlEventTouchUpInside];
            _chapterButtons[i] = b;
            [self addSubview:b];
        }

        _scroll = [[UIScrollView alloc] initWithFrame:CGRectZero];
        _scroll.showsVerticalScrollIndicator = YES;
        _scroll.alwaysBounceVertical = YES;
        _scroll.backgroundColor = [UIColor clearColor];
        [self addSubview:_scroll];

        _text = [[UILabel alloc] initWithFrame:CGRectZero];
        _text.numberOfLines = 0;
        _text.backgroundColor = [UIColor clearColor];
        _text.userInteractionEnabled = NO;
        [_scroll addSubview:_text];

        [self selectChapter:0];
    }
    return self;
}

- (void)closeTapped {
    if (self.onClose) self.onClose();
}

- (void)chapterTapped:(UIButton *)sender {
    [self selectChapter:(NSInteger)sender.tag];
}

- (void)selectChapter:(NSInteger)index {
    if (index < 0 || index >= OGMD_MANUAL_CHAPTER_COUNT) index = 0;
    _chapter = index;
    const OgmdManualChapter *chapter = ogmd_manual_chapter((int)index);
    NSString *title = chapter ? [NSString stringWithUTF8String:chapter->title] ?: @"" : @"";
    _chapterTitle.text = [NSString stringWithFormat:@"%02ld   /   %@", (long)(index + 1), title];

    NSMutableAttributedString *text = [[NSMutableAttributedString alloc] init];
    if (chapter) {
        for (int i = 0; i < chapter->paragraph_count; ++i) {
            const char *raw = chapter->paragraphs[i];
            NSString *s = raw ? [NSString stringWithUTF8String:raw] ?: @"" : @"";
            const BOOL heading = (i % 2) == 0;
            UIFont *font = heading ? [UIFont boldSystemFontOfSize:15.0] : [UIFont systemFontOfSize:14.0];
            UIColor *color = heading ? OGMDManualColor(0xf4cf91) : OGMDManualColor(0xd8eeff);
            NSMutableParagraphStyle *ps = [[NSMutableParagraphStyle alloc] init];
            ps.lineSpacing = 3.0;
            ps.paragraphSpacingBefore = heading ? 10.0 : 2.0;
            ps.paragraphSpacing = heading ? 0.0 : 9.0;
            ps.lineBreakMode = NSLineBreakByWordWrapping;
            [text appendAttributedString:[[NSAttributedString alloc] initWithString:[s stringByAppendingString:@"\n"]
                                                                         attributes:@{
                NSFontAttributeName : font,
                NSForegroundColorAttributeName : color,
                NSParagraphStyleAttributeName : ps,
            }]];
        }
    }
    _text.attributedText = text;
    _scroll.contentOffset = CGPointZero;
    [self refreshChapterButtons];
    [self setNeedsLayout];
}

- (void)refreshChapterButtons {
    for (int i = 0; i < OGMD_MANUAL_CHAPTER_COUNT; ++i) {
        UIButton *b = _chapterButtons[i];
        const BOOL active = (NSInteger)i == _chapter;
        b.backgroundColor = OGMDManualColor(active ? 0x244b66 : 0x13283d);
        b.layer.borderColor = OGMDManualColor(active ? 0x81e4f4 : 0x2c4b63).CGColor;
        [b setTitleColor:OGMDManualColor(active ? 0xffe5ad : 0xd8eeff) forState:UIControlStateNormal];
    }
}

- (void)layoutSubviews {
    [super layoutSubviews];
    const CGRect bounds = self.bounds;
    const CGFloat margin = 14.0;
    const CGFloat headerY = 6.0;
    const CGFloat headerH = 44.0;
    _heading.frame = CGRectMake(margin + 4.0, headerY, 96.0, headerH);
    const CGFloat closeW = 78.0, closeH = 36.0;
    _close.frame = CGRectMake(MAX(margin, bounds.size.width - margin - closeW),
                              headerY + (headerH - closeH) * 0.5, closeW, closeH);
    _chapterTitle.frame = CGRectMake(margin + 104.0, headerY,
                                     MAX(40.0, CGRectGetMinX(_close.frame) - margin - 104.0 - 8.0),
                                     headerH);

    const CGFloat top = headerY + headerH + 4.0;
    const CGFloat bottom = MAX(top + 40.0, bounds.size.height - 8.0);
    const CGFloat columnW = MIN(176.0, MAX(108.0, bounds.size.width * 0.20));
    const CGFloat avail = MAX(70.0, bottom - top);
    const CGFloat gap = 4.0;
    const CGFloat bh = MIN(54.0, MAX(34.0, (avail - gap * (OGMD_MANUAL_CHAPTER_COUNT - 1)) /
                                             OGMD_MANUAL_CHAPTER_COUNT));
    for (int i = 0; i < OGMD_MANUAL_CHAPTER_COUNT; ++i) {
        _chapterButtons[i].frame = CGRectMake(margin, top + (CGFloat)i * (bh + gap), columnW, bh);
    }
    const CGFloat readerX = margin + columnW + 12.0;
    const CGFloat readerW = MAX(80.0, bounds.size.width - margin - readerX);
    _scroll.frame = CGRectMake(readerX, top, readerW, avail);
    const CGFloat textW = MAX(40.0, readerW - 8.0);
    CGSize fit = CGSizeZero;
    if (_text.attributedText.length > 0) {
        fit = [_text sizeThatFits:CGSizeMake(textW, CGFLOAT_MAX)];
    }
    _text.frame = CGRectMake(0.0, 0.0, textW, MAX(fit.height, 1.0));
    _scroll.contentSize = CGSizeMake(readerW, MAX(fit.height, 1.0) + 16.0);
}

@end
