// SPDX-License-Identifier: GPL-2.0-or-later
//
// W3189: opt-in, strictly read-only state-diff diagnostic for locating the
// PS4 map cursor/target state on a real device.  Default OFF: exactly
// PS4_GNM_TOUCH_STATE_DIFF=1 enables it; every other value (including unset)
// leaves this module completely inert (no allocation, no file, no log).
//
// The pad shims in ogmd_ios_input.c call ogmd_touch_state_diff_on_pad_read()
// once per root scePadReadState/Read.  The diagnostic only reads:
//   * *(uint64_t*)0x10c3608  input-manager object pointer (initial image)
//   * input+0xf0 (disabled), input+0xf4 (current slot)
//   * input+0x108+player*0xbc (held button mask) for direction-edge detection
//   * CPU-readable/CPU-writable "anon"/"heap" extents and the initial image
// It never writes guest memory, never pulses buttons, never touches the
// direct-touch queue or the normal touch path.
//
// Binary output (little-endian; Documents/PS4Recomp/diag/touch_state_diff.bin):
//   File header (32 bytes):
//     0  char   magic[8]   "OGMDSD01"
//     8  u32    version    1
//     12 u32    header_size 32
//     16 u32    block_size 256
//     20 u32    max_events 8
//     24 u32    max_records 4096
//     28 u32    record_size 16
//   Each event: 64-byte event header then n_records * 16-byte records.
//   Event header:
//     0  u32    magic        0x31545645 ("EVT1")
//     4  u16    dir_bits     direction bits held at the press edge (0x10/0x20/0x40/0x80)
//     6  u16    flags        bit0 records truncated, bit1 scan budget truncated,
//                            bit2 file cap truncated, bit3 nonresident blocks skipped,
//                            bit4 unaligned tails skipped
//     8  u32    seq          0-based event number
//     12 u32    player       resolved controller slot (0..3)
//     16 u32    held_before  held mask at the press edge
//     20 u32    held_after   held mask at the after snapshot
//     24 u32    n_records    records stored in this event
//     28 u32    n_changed    changed 4-byte words detected (may exceed n_records)
//     32 u32    n_blocks     changed 256-byte blocks
//     36 u32    skipped_blocks  blocks skipped because a page was nonresident
//     40 u64    scanned_bytes   bytes covered by this event's snapshot
//     48 u64    eligible_bytes  total bytes eligible before the 64 MiB budget
//     56 u32    frames_press_to_after  pad-read count from press to after snapshot
//     60 u32    reserved     0
//   Record (16 bytes):
//     0  u64    guest_addr
//     8  u32    before
//     12 u32    after
//
// Hard limits: scan <= 64 MiB per event (peak heap allocation 68,190,208 B,
// 65.03 MiB), <= 8 events, <= 4096 records/event, output <= 1 MiB (largest
// possible file: 32 + 8*(64 + 4096*16) = 524,832 B).  Truncation is always
// reported both in the event header flags and in the stderr/runtime.log line.
#ifndef OGMD_TOUCH_STATE_DIFF_H
#define OGMD_TOUCH_STATE_DIFF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct GuestContext;

#define OGMD_TOUCH_STATE_DIFF_ENV "PS4_GNM_TOUCH_STATE_DIFF"
#define OGMD_TOUCH_STATE_DIFF_REL_PATH "Documents/PS4Recomp/diag/touch_state_diff.bin"
#define OGMD_TOUCH_STATE_DIFF_MAGIC "OGMDSD01"
#define OGMD_TOUCH_STATE_DIFF_VERSION 1u
#define OGMD_TOUCH_STATE_DIFF_EVENT_MAGIC 0x31545645u /* "EVT1" little-endian */

enum {
    OGMD_TOUCH_STATE_DIFF_BLOCK_SIZE = 256,
    OGMD_TOUCH_STATE_DIFF_MAX_SCAN_BYTES = 64 * 1024 * 1024,
    OGMD_TOUCH_STATE_DIFF_MAX_EVENTS = 8,
    OGMD_TOUCH_STATE_DIFF_MAX_RECORDS = 4096,
    OGMD_TOUCH_STATE_DIFF_FILE_HEADER_SIZE = 32,
    OGMD_TOUCH_STATE_DIFF_EVENT_HEADER_SIZE = 64,
    OGMD_TOUCH_STATE_DIFF_RECORD_SIZE = 16,
    OGMD_TOUCH_STATE_DIFF_MAX_FILE_BYTES = 1024 * 1024,
    OGMD_TOUCH_STATE_DIFF_INITIAL_MAX = 32 * 1024 * 1024,
    OGMD_TOUCH_STATE_DIFF_MIN_GUEST_ADDR = 0x100000,
    OGMD_TOUCH_STATE_DIFF_MAX_REGIONS = 256,
    OGMD_TOUCH_STATE_DIFF_MAX_HELD_READS = 600,
    OGMD_TOUCH_STATE_DIFF_AFTER_READS = 2,
};

enum {
    OGMD_TOUCH_STATE_DIFF_FLAG_RECORDS_TRUNCATED = 0x0001,
    OGMD_TOUCH_STATE_DIFF_FLAG_SCAN_TRUNCATED = 0x0002,
    OGMD_TOUCH_STATE_DIFF_FLAG_FILE_TRUNCATED = 0x0004,
    OGMD_TOUCH_STATE_DIFF_FLAG_SKIPPED_NONRESIDENT = 0x0008,
    OGMD_TOUCH_STATE_DIFF_FLAG_UNALIGNED_TAIL = 0x0010,
};

// True only for the exact environment value "1" (unset/"0"/"true"/"01" -> false).
bool ogmd_touch_state_diff_env_enabled(void);

// Read-only per-pad-read hook.  Safe with NULL / partial contexts; returns
// immediately when the environment switch is off.
void ogmd_touch_state_diff_on_pad_read(struct GuestContext *context);

// Session reset for host tests: closes the output, frees buffers, clears the
// event/edge state.  The configured output path and log sink are preserved.
void ogmd_touch_state_diff_reset(void);

// Host/test configuration: absolute or relative output file path.  NULL
// restores the default "$HOME/Documents/PS4Recomp/diag/touch_state_diff.bin".
// This is not an environment/diag.env switch.
void ogmd_touch_state_diff_set_output_path(const char *path);

// Optional log sink (line without trailing newline).  NULL -> stderr with the
// "[ios-touch-diag] " prefix.
void ogmd_touch_state_diff_set_log(void (*sink)(const char *line));

// Resolved output path of the current/last session (for diagnostics/tests).
const char *ogmd_touch_state_diff_output_path(void);

// Peak bytes allocated by the snapshot buffers (0 until first event).
size_t ogmd_touch_state_diff_peak_alloc_bytes(void);

#ifdef __cplusplus
}
#endif
#endif
