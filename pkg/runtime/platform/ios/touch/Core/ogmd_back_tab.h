// SPDX-License-Identifier: GPL-2.0-or-later
//
// W3159: vertical placement of the left-edge back pull-tab.
//
// The tab used to sit at 0.30 * height, which falls inside / right beside the
// long (~210 pt) camera-indent area of older notched iPhones in landscape.
// It now sits near the lower edge of the top-left corner radius (0.17 H) and,
// on short (older) screens, is clamped so its bottom keeps a 3 pt gap above an
// estimated 210 pt tall notch centred on the side.
#ifndef OGMD_BACK_TAB_H
#define OGMD_BACK_TAB_H

#ifdef __cplusplus
extern "C" {
#endif

#define OGMD_BACK_TAB_HEIGHT 34.0
#define OGMD_BACK_TAB_OLD_NOTCH_HEIGHT 210.0
#define OGMD_BACK_TAB_NOTCH_CLEARANCE 3.0

// Vertical centre (view points) of the 34 pt tall tab for a view height.
// Nominal centre = 0.17 * height (874x402 -> 68.34).  The centre is clamped
// above the old-notch clearance line (812x375 -> 62.50 -> bottom 79.50, 3 pt
// above the estimated notch top at 82.50), and kept inside the view with a
// full tab height when possible.  For heights below the tab height (cannot fit)
// the tab is centred; non-finite / non-positive heights return 0.
double ogmd_back_tab_center_y(double view_height);

#ifdef __cplusplus
}
#endif

#endif // OGMD_BACK_TAB_H
