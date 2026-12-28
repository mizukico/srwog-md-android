// SPDX-License-Identifier: GPL-2.0-or-later
//
// Safe scenario-save funds editor for the iOS port.
//
// Android 1.9 implements its built-in funds modifier by editing CUSA04712 scenario
// saves (SaveFunds.java): two big-endian int32 fields in SYSDATA.SAV and the
// matching "資金：N" DETAIL text in sce_sys/param.sfo and sce_sys/param.bin.
// This module is the same operation, restricted to explicit validated slots.
#ifndef OGMD_SAVE_FUNDS_H
#define OGMD_SAVE_FUNDS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OGMD_FUNDS_MAX 99999999

typedef enum OgmdFundsError {
    OGMD_FUNDS_OK = 0,
    OGMD_FUNDS_ERR_INVALID,      // NULL/empty argument or invalid path
    OGMD_FUNDS_ERR_UNSUPPORTED,  // not a CUSA04712 v4.5 scenario save / fields mismatch
    OGMD_FUNDS_ERR_RANGE,        // amount outside 0..OGMD_FUNDS_MAX
    OGMD_FUNDS_ERR_UNCHANGED,    // requested amount equals the current one
    OGMD_FUNDS_ERR_CHANGED,      // reviewed funds differ from the current save
    OGMD_FUNDS_ERR_IO,           // read/write/backup failure
    OGMD_FUNDS_ERR_NO_BACKUP,    // no previous slot backup for this save
} OgmdFundsError;

// Reads and fully validates one scenario slot.  No file is modified.
// *out_funds is written only on OGMD_FUNDS_OK.
OgmdFundsError ogmd_funds_read(const char *slot_dir, int *out_funds);

// Validated edit: current funds must equal expected, amount must be in
// 0..OGMD_FUNDS_MAX and differ from current.  The three changed files are
// backed up under the slot's user directory first, then written atomically
// and read back.  On any failure the original files are restored.
OgmdFundsError ogmd_funds_write(const char *slot_dir, int expected, int amount);

// Restores only the funds fields (SYSDATA 640/644 and the two linked DETAIL
// copies) of the current, still-valid save to the value stored in the last
// successful edit's backup.  Other progress written after the edit is kept.
// The backup and current slot are fully validated first.  The write is
// verified and rolled back on failure.
OgmdFundsError ogmd_funds_restore(const char *slot_dir, int *out_funds);

// Reads the funds value from the last edit backup (for the restore action).
OgmdFundsError ogmd_funds_read_backup(const char *slot_dir, int *out_funds);

// "SAVEDATA-OMI-SCN" followed by exactly 14 ASCII digits.
bool ogmd_funds_slot_name_valid(const char *name);

// W3303: resolves the base "saves" directory the iOS UI scans.  Explicit
// PS4_SAVEDATA_DIR wins; otherwise PS4RECOMP_DATA_DIR/saves; otherwise
// <documents>/PS4Recomp/saves (the host's normal Documents layout, so the
// modifier works even if the diagnostic/launch environment leaves both
// variables unset).  Empty/NULL inputs are skipped.  Returns false and leaves
// out empty when no input yields a path (or the buffer is too small).
bool ogmd_funds_saves_root(const char *savedata_dir, const char *data_dir,
                           const char *documents_dir, char *out, size_t out_size);

// Display label from param.bin[128..255], trimmed; falls back to the slot
// basename when unavailable.  This is the same label SaveFunds.title reads.
void ogmd_funds_slot_title(const char *slot_dir, char *out, size_t out_size);

const char *ogmd_funds_error_text(OgmdFundsError error);

// ---------------------------------------------------------------------------
// Funds UI presentation policy (W3310).
//
// UIKit must never present the next alert on top of a controller that is still
// dismissing.  This small, main-thread-only state machine is shared by the
// Objective-C presenter so host tests can exercise serialization, re-entrancy,
// queue limits, dismissal ordering and scene/root invalidation without UIKit.
// The ObjC side owns the UIAlertController queue; this state owns only counts,
// phase and the root/generation token.
// ---------------------------------------------------------------------------

#define OGMD_FUNDS_UI_QUEUE_MAX 16u

typedef enum OgmdFundsUiPhase {
    OGMD_FUNDS_UI_IDLE = 0,
    OGMD_FUNDS_UI_PRESENTING = 1,
    OGMD_FUNDS_UI_DISMISSING = 2,
} OgmdFundsUiPhase;

typedef enum OgmdFundsUiStep {
    OGMD_FUNDS_UI_STEP_NONE = 0,
    OGMD_FUNDS_UI_STEP_PRESENT = 1,
} OgmdFundsUiStep;

typedef struct OgmdFundsUiState {
    uintptr_t root_token;
    uint32_t generation;
    uint8_t phase;
    uint8_t reserved;
    uint16_t pending;
} OgmdFundsUiState;

// Initializes to IDLE with no root.  enqueue() rejects everything until a
// non-zero root token is installed with set_root().
void ogmd_funds_ui_state_init(OgmdFundsUiState *state);

// Installs a root token (zero detaches).  A changed token cancels queued
// alerts, returns the phase to IDLE and bumps the generation.  Callbacks from
// the previous root compare their captured generation and must do nothing.
void ogmd_funds_ui_state_set_root(OgmdFundsUiState *state, uintptr_t root_token);

uint32_t ogmd_funds_ui_state_generation(const OgmdFundsUiState *state);
unsigned ogmd_funds_ui_state_pending(const OgmdFundsUiState *state);

// Queues one alert.  Returns false when detached or the 16-entry bound is hit.
bool ogmd_funds_ui_state_enqueue(OgmdFundsUiState *state);

// Returns PRESENT once, atomically removing the oldest queued alert and
// entering PRESENTING.  Returns NONE while detached/busy/empty.  The caller
// must not present again until begin_dismiss() and dismissed() complete.
OgmdFundsUiStep ogmd_funds_ui_state_pump(OgmdFundsUiState *state);

// An alert action was selected.  Returns false when not currently presenting.
// The caller must dismiss the current alert on its root and wait for UIKit's
// completion before calling dismissed().
bool ogmd_funds_ui_state_begin_dismiss(OgmdFundsUiState *state);

// UIKit dismissal completed.  Returns to IDLE; the next pump() may present the
// next queued alert.  No-op when not DISMISSING.
void ogmd_funds_ui_state_dismissed(OgmdFundsUiState *state);

// Fail-closed reset: drops the queue, returns to IDLE and invalidates pending
// callbacks.  Used when a presentation cannot be completed or the root is lost.
void ogmd_funds_ui_state_abort(OgmdFundsUiState *state);

#ifdef OGMD_FUNDS_TEST_FAILPOINTS
// Deterministic host-only I/O fault injection for the transactional tests.
// Production and iOS SDK builds do not define OGMD_FUNDS_TEST_FAILPOINTS.
typedef enum OgmdFundsTestFailPoint {
    OGMD_FUNDS_TEST_FAIL_NONE = 0,
    OGMD_FUNDS_TEST_FAIL_BACKUP_AFTER_SYS = 1,
    OGMD_FUNDS_TEST_FAIL_BACKUP_BEFORE_VERIFY = 2,
    OGMD_FUNDS_TEST_FAIL_EDIT_AFTER_SYS = 3,
    OGMD_FUNDS_TEST_FAIL_EDIT_ROLLBACK_BEFORE_SYS = 4,
    OGMD_FUNDS_TEST_FAIL_RESTORE_AFTER_SYS = 5,
    OGMD_FUNDS_TEST_FAIL_RESTORE_ROLLBACK_BEFORE_SYS = 6,
} OgmdFundsTestFailPoint;

void ogmd_funds_test_arm_failure(int point);
void ogmd_funds_test_clear_failures(void);
#endif

#ifdef __cplusplus
}
#endif

#endif // OGMD_SAVE_FUNDS_H
