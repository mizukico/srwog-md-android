// SPDX-License-Identifier: GPL-2.0-or-later
//
// W3134/W3203: runtime limit wheel-wing state (labels and cycle).  The core
// maps 60 to flip-rate override 0 and 30 to override 1; original clears it.
#include "ogmd_present_limit.h"

bool ogmd_present_limit_supported(int fps) {
    return fps == OGMD_PRESENT_LIMIT_ORIGINAL || fps == OGMD_PRESENT_LIMIT_30 ||
           fps == OGMD_PRESENT_LIMIT_60;
}

int ogmd_present_limit_normalize(int fps) {
    return ogmd_present_limit_supported(fps) ? fps : OGMD_PRESENT_LIMIT_ORIGINAL;
}

int ogmd_present_limit_next(int fps) {
    switch (ogmd_present_limit_normalize(fps)) {
    case OGMD_PRESENT_LIMIT_60:
        return OGMD_PRESENT_LIMIT_30;
    case OGMD_PRESENT_LIMIT_30:
        return OGMD_PRESENT_LIMIT_ORIGINAL;
    default:
        return OGMD_PRESENT_LIMIT_60;
    }
}

const char *ogmd_present_limit_label(int fps) {
    switch (ogmd_present_limit_normalize(fps)) {
    case OGMD_PRESENT_LIMIT_60:
        return "限帧 60";
    case OGMD_PRESENT_LIMIT_30:
        return "限帧 30";
    default:
        return "限帧 原";
    }
}
