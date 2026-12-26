// SPDX-License-Identifier: GPL-2.0-or-later
//
// Device, data and stage probes for the iOS host.
//
// ps4_ios_app.m redirects stderr to Documents/PS4Recomp/logs/runtime.log from its earliest
// initializer (+load / constructor), before the first probe, so every line here ends up in
// the user-exportable log. The shared runtime and the Metal presenter call these helpers too;
// the time stamp is one CLOCK_MONOTONIC anchor taken by that earliest initializer.

#ifndef PS4_IOS_PROBE_H
#define PS4_IOS_PROBE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Milliseconds on CLOCK_MONOTONIC since the earliest initializer anchor.
uint64_t ps4_ios_probe_elapsed_ms(void);

// Writes "[ios-probe] t=<ms>ms <text>" to stderr.
void ps4_ios_probe_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void ps4_ios_probe_stage(const char *stage);
// Writes "[ios-probe] ERROR t=<ms>ms <text>" to stderr.
void ps4_ios_probe_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
// Writes "[ios-probe] t=<ms>ms mem stage=<stage> phys_footprint=... resident_size=...
// virtual_size=... available=... physical=..." from task_info(TASK_VM_INFO), so the
// actual process footprint is distinguishable from the 7.35 GB of files on disk.
void ps4_ios_probe_mem(const char *stage);

#ifdef __cplusplus
}
#endif

#endif
