// SPDX-License-Identifier: GPL-2.0-or-later
//
// Monotonic microseconds for the iOS touch layer.  Guest-visible timing never
// uses wall-clock time; every deadline in this module is a monotonic host time.
#ifndef OGMD_CLOCK_H
#define OGMD_CLOCK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

uint64_t ogmd_now_us(void);

#ifdef __cplusplus
}
#endif

#endif // OGMD_CLOCK_H
