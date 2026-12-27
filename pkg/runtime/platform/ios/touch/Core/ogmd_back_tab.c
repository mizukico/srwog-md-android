// SPDX-License-Identifier: GPL-2.0-or-later
//
// W3159: vertical placement of the left-edge back pull-tab.
#include "ogmd_back_tab.h"

#include <math.h>

double ogmd_back_tab_center_y(double view_height) {
    if (!isfinite(view_height) || view_height <= 0.0) return 0.0;
    const double half = OGMD_BACK_TAB_HEIGHT * 0.5;
    if (view_height < OGMD_BACK_TAB_HEIGHT) return view_height * 0.5;

    // Base placement near the end of the top-left corner curve.  0.17 H gives
    // 68.34 pt on an 874x402 view (top 51.34, bottom 85.34) - the value chosen
    // from the device request, still far above the side Dynamic Island.
    double cy = view_height * 0.17;
    // Older notched iPhones have a much taller side obstruction (~210 pt,
    // centred on the side).  Keep 3 pt between the tab bottom and H/2 - 105.
    // 812x375: 0.17H would be 63.75 -> bottom 80.75 (only 1.75 pt gap); clamp
    // to 62.50 -> top 45.50, bottom 79.50, gap 3.0 pt.
    const double notch_limit =
        view_height * 0.5 - half - OGMD_BACK_TAB_OLD_NOTCH_HEIGHT * 0.5 - OGMD_BACK_TAB_NOTCH_CLEARANCE;
    if (cy > notch_limit) cy = notch_limit;

    if (cy < half) cy = half;
    if (cy > view_height - half) cy = view_height - half;
    return cy;
}
