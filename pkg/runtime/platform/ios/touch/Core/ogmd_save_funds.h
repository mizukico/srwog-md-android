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

// Restores the previous contents of SYSDATA.SAV and the two metadata files
// written by the last successful edit.  The backup is validated like a slot.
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

#ifdef __cplusplus
}
#endif

#endif // OGMD_SAVE_FUNDS_H
