#ifndef PS4_HOSTTEST_WIN_TIME_STUB_H
#define PS4_HOSTTEST_WIN_TIME_STUB_H
#include <time.h>
#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 1
#endif
static inline int clock_gettime(int clk, struct timespec *ts) {
    (void)clk;
    if (ts) { ts->tv_sec = 0; ts->tv_nsec = 0; }
    return 0;
}
#endif
