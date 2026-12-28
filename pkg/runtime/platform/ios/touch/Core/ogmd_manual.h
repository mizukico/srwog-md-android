// SPDX-License-Identifier: GPL-2.0-or-later
//
// W3301: offline seven-chapter operation manual for the iOS port.  The text is
// compiled into the app (no network, no bundled resource to lose) and rendered
// by OGMDTouchManualView.  It describes iOS behaviour only: no Android
// launcher/APK/install steps and no internal diagnostics.
#ifndef OGMD_MANUAL_H
#define OGMD_MANUAL_H

#ifdef __cplusplus
extern "C" {
#endif

#define OGMD_MANUAL_CHAPTER_COUNT 7

typedef struct OgmdManualChapter {
    const char *title;
    int paragraph_count;
    // Alternating heading, body, heading, body, ... (UTF-8).
    const char *const *paragraphs;
} OgmdManualChapter;

// 0 <= index < OGMD_MANUAL_CHAPTER_COUNT; NULL otherwise.
const OgmdManualChapter *ogmd_manual_chapter(int index);

#ifdef __cplusplus
}
#endif

#endif // OGMD_MANUAL_H
