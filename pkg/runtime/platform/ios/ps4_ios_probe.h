// SPDX-License-Identifier: GPL-2.0-or-later
//
// Device, data and stage probes for the iOS host.
//
// ps4_ios_app.m redirects stderr to Documents/PS4Recomp/logs/runtime.log before the first
// probe, so every line here ends up in the user-exportable log. The shared runtime and the
// Metal presenter call these helpers too; the time stamp is one CLOCK_MONOTONIC anchor taken
// by the priority-101 constructor at process start.

#ifndef PS4_IOS_PROBE_H
#define PS4_IOS_PROBE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Milliseconds on CLOCK_MONOTONIC since the priority-101 constructor anchor.
uint64_t ps4_ios_probe_elapsed_ms(void);

// Writes "[ios-probe] t=<ms>ms <text>" to stderr.
void ps4_ios_probe_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void ps4_ios_probe_stage(const char *stage);
// Writes "[ios-probe] ERROR t=<ms>ms <text>" to stderr.
void ps4_ios_probe_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#ifdef __cplusplus
}
#endif

#endif
