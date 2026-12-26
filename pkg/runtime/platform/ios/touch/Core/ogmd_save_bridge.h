// SPDX-License-Identifier: GPL-2.0-or-later
//
// Contract between the iOS libSceSaveDataDialog backend (the port of
// android/native/ps4_null_dialog.c) and OGMDTouchOverlayView's save/load panel.
//
// The game owns every save byte.  The backend publishes a generation number
// while a LIST-mode SAVE/LOAD dialog is running, a RAW snapshot of its entry
// list, and accepts/rejects the user's choice against that generation.  The
// selection semantics (overwrite confirmation, no loading the "new" row) are
// enforced both in ogmd_save_model_* and again by the backend when choosing.
//
// These three functions are the only symbols the overlay needs; the Android
// JNI functions Java_dev_wie_ps4recomp_SavePicker_{pending,snapshot,choose} map
// onto them one-to-one.  See ios/docs/触屏模块设计.md section "存档面板桥".
#ifndef OGMD_SAVE_BRIDGE_H
#define OGMD_SAVE_BRIDGE_H

#include <stdint.h>
#include "ogmd_save_slots.h"

#ifdef __cplusplus
extern "C" {
#endif

// 0 when no interactive LIST dialog is running; a non-zero, monotonically
// changing generation otherwise.
uint64_t ogmd_save_dialog_pending(void);

// Snapshot the currently pending dialog into *out (sorted by ogmd_save_snapshot_build).
// Returns 1 on success, 0 if the generation is no longer current or the dialog
// is not an interactive LIST SAVE/LOAD dialog.
int ogmd_save_dialog_snapshot(uint64_t generation, OgmdSaveSnapshot *out);

// index == -1 cancels the dialog.  Otherwise index is the ORIGINAL native entry
// index.  `confirmed` must be true to overwrite an existing save slot.
// Returns 1 if the choice was accepted (dialog finished), 0 if rejected.
int ogmd_save_dialog_choose(uint64_t generation, int index, int confirmed);

#ifdef __cplusplus
}
#endif

#endif // OGMD_SAVE_BRIDGE_H
