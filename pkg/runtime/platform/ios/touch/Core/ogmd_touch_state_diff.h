// SPDX-License-Identifier: GPL-2.0-or-later
//
// W3189: opt-in, strictly read-only state-diff diagnostic for locating the
// PS4 map cursor/target state on a real device.  Default OFF: exactly
// PS4_GNM_TOUCH_STATE_DIFF=1 enables it; every other value (including unset)
// leaves this module completely inert (no allocation, no file, no log).
//
// W3201: the two pad shims in ogmd_ios_input.c call the real ScePad read
// FIRST, then pass the exact button mask just returned to that shim into
// ogmd_touch_state_diff_on_pad_read().  The call happens after the read but
// before the shim returns to the guest, so a press baseline is captured in the
// same guest frame in which the guest first sees the new press and before the
// guest executes that frame's input/cursor logic.  The diagnostic keeps its
// own previous-buttons shadow for press/release edges.  It never uses the
// guest's previously-written input+0x108 held word for an edge.
//
// W3209: triggering is completely independent of the guest input manager.
// No input-manager pointer/state/slot is read, and no metadata failure or
// disabled flag can block an event.  The event-header `player` field is
// always 0 (not parsed).
//
// W3211: state machine is strictly root-only.  Only a context with
// `context->process_ctx == context` may touch the state machine, armed flag,
// edge shadow, file or vm_mutex.  Worker (non-root) contexts return after at
// most one atomic-guarded `STATE_DIFF ignore nonroot ...` line; they never
// set armed, open a file, advance after-reads or take a vm_mutex lock.
//
// The diagnostic still only reads guest memory:
//   * CPU-readable/CPU-writable "anon"/"heap" extents and the initial image
// It never writes guest memory, never pulses buttons, never touches the
// direct-touch queue, pad data or the normal touch path.  The root's first
// valid pad read under the exact env "1" emits one mandatory `STATE_DIFF
// armed` line (raw buttons + context state) even when no direction press ever
// becomes an event.
//
// After the direction bits fall to zero, the event stays open for eight more
// pad-read calls.  It takes one FINAL diff against the press baseline at the
// eighth call (not the union of intermediate frames): this covers cursor
// updates delayed by a few guest frames without collecting transient animation
// words.  A new direction press before the window ends finalizes the old event
// at that read and starts the next event from the same read, so rapid taps are
// not dropped.  The number of after reads actually used is stored per event.
//
// Binary output (little-endian; Documents/PS4Recomp/diag/touch_state_diff.bin):
//   File header (32 bytes):
//     0  char   magic[8]   "OGMDSD01"
//     8  u32    version    2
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
//     12 u32    player       always 0 (W3209: input-manager slot is not parsed)
//     16 u32    buttons_before  raw buttons returned by the pad read at the press edge
//     20 u32    buttons_after   raw buttons at the final zero-direction after read
//     24 u32    n_records    records stored in this event
//     28 u32    n_changed    changed 4-byte words detected (may exceed n_records)
//     32 u32    n_blocks     changed 256-byte blocks
//     36 u32    skipped_blocks  blocks skipped because a page was nonresident
//     40 u64    scanned_bytes   bytes covered by this event's snapshot
//     48 u64    eligible_bytes  total bytes eligible before the 64 MiB budget
//     56 u32    frames_press_to_after  pad-read count from press to final after snapshot
//     60 u32    after_reads      zero-direction pad reads observed after release (0..8)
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
#define OGMD_TOUCH_STATE_DIFF_VERSION 2u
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
    OGMD_TOUCH_STATE_DIFF_AFTER_READS = 8,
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

// Read-only hook called by the pad shims after the real ScePad read and
// before returning to the guest.  `buttons` is the exact raw OrbisPadData
// .buttons value just returned; `valid` is false when the real read failed or
// the guest data pointer was NULL (an invalid read advances neither the
// previous-buttons shadow nor the frame counter).  Only the root context
// (`context != NULL && context->process_ctx == context`) drives state,
// extents/mutex and events; its first valid call under env exact "1" logs one
// `STATE_DIFF armed ...` line before any g_finished/mem early return.  Worker
// or invalid contexts return without touching state; the first such call
// under env "1" logs one atomic-guarded `STATE_DIFF ignore nonroot ...` line.
// Returns immediately when the environment switch is off.
void ogmd_touch_state_diff_on_pad_read(struct GuestContext *context, uint32_t buttons, bool valid);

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
