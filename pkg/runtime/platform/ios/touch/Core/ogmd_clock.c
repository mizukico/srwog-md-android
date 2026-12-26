// SPDX-License-Identifier: GPL-2.0-or-later
#include "ogmd_clock.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

uint64_t ogmd_now_us(void) {
    static LARGE_INTEGER frequency;
    static LARGE_INTEGER start;
    if (frequency.QuadPart == 0) {
        QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&start);
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const uint64_t ticks = (uint64_t)(now.QuadPart - start.QuadPart);
    const uint64_t freq = (uint64_t)frequency.QuadPart;
    // Split to avoid a 64-bit overflow in ticks * 1,000,000 on a long uptime.
    return (ticks / freq) * 1000000ULL + ((ticks % freq) * 1000000ULL) / freq;
}
#else
#include <time.h>

uint64_t ogmd_now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
}
#endif
