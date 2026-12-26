// SPDX-License-Identifier: GPL-2.0-or-later
//
// iOS port of SavePicker.java's slot model and confirmation state machine.
// The game still owns every save file: the runtime's libSceSaveDataDialog
// backend publishes a RAW list (type/focus header + per-entry time/title/detail
// UTF-8 triples) and receives the chosen original index through ogmd_save_choose.
// There are no save-file paths or formats in this module.
#ifndef OGMD_SAVE_SLOTS_H
#define OGMD_SAVE_SLOTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OGMD_SAVE_MAX_SLOTS 64
#define OGMD_SAVE_TITLE_MAX 256
#define OGMD_SAVE_DETAIL_MAX 512

// One entry of the native snapshot.  has_time == false is the "new save" row
// (Android: a null timestamp cell).
typedef struct OgmdSaveRow {
    bool has_time;
    int64_t time;        // seconds since the Unix epoch (game mtime)
    const char *title;   // UTF-8, may be NULL
    const char *detail;  // UTF-8, may be NULL
} OgmdSaveRow;

// One entry of the native snapshot.  has_time == false is the "new save" row
// (Android: a null timestamp cell).
typedef struct OgmdSaveSlot {
    int index; // original native list index; the value returned to the runtime
    int64_t time;
    bool fresh;
    char title[OGMD_SAVE_TITLE_MAX];
    char details[OGMD_SAVE_DETAIL_MAX];
} OgmdSaveSlot;

typedef struct OgmdSaveSnapshot {
    bool saving; // header[0] == 1 (ORBIS_SAVE_DATA_DIALOG_TYPE_SAVE)
    uint8_t focus; // header[1]
    int count;
    OgmdSaveSlot slots[OGMD_SAVE_MAX_SLOTS]; // sorted: fresh rows first, then newest first
} OgmdSaveSnapshot;

// Builds the display list: replaces whitespace runs in the title, keeps the
// first four lines of the detail joined by five spaces with U+25CF removed.
// Returns the number of valid slots (<= OGMD_SAVE_MAX_SLOTS).  raw_count 0 is
// allowed (empty list).
int ogmd_save_snapshot_build(OgmdSaveSnapshot *out, bool saving, uint8_t focus,
                             const OgmdSaveRow *rows, int raw_count);

// "yyyy-MM-dd  HH:mm:ss" in local time (two spaces), as Android's
// SimpleDateFormat("yyyy-MM-dd  HH:mm:ss", Locale.ROOT).  Empty string when
// time <= 0 or the buffer is too small.
void ogmd_save_format_time(int64_t time, char *out, size_t out_size);

enum {
    OGMD_SAVE_ACTION_NONE = 0,
    OGMD_SAVE_ACTION_SELECTED,   // highlight changed only
    OGMD_SAVE_ACTION_REFRESH,    // confirmation step entered/cancelled
    OGMD_SAVE_ACTION_CHOOSE,     // send index + confirmed to the runtime
    OGMD_SAVE_ACTION_CANCEL      // send index -1
};

typedef struct OgmdSavePickerModel {
    OgmdSaveSnapshot snapshot;
    int selected;
    bool confirming;
    bool overwrite;
    bool active;
} OgmdSavePickerModel;

void ogmd_save_model_begin(OgmdSavePickerModel *m, const OgmdSaveSnapshot *snapshot);
void ogmd_save_model_close(OgmdSavePickerModel *m);

// Direct slot tap (row i in sorted order).
int ogmd_save_model_tap_slot(OgmdSavePickerModel *m, int i);
// Footer/"activate" path.  tapped_button distinguishes the explicit accept
// button from a slot/confirm double action (Android activate(boolean)).
int ogmd_save_model_activate(OgmdSavePickerModel *m, bool tapped_button);
// Back / cancel: leaves the overwrite confirmation first, otherwise chooses -1.
int ogmd_save_model_back(OgmdSavePickerModel *m);
// d-pad up/down: confirms/cancels a confirmation, otherwise changes selection.
void ogmd_save_model_move(OgmdSavePickerModel *m, int delta);

// The pure policy of libSceSaveDataDialog: a SAVE over an existing slot needs
// an explicit confirm; a LOAD of the "new" row is invalid.  `index` is the
// ORIGINAL native index (!= sorted position).
bool ogmd_save_choice_allowed(const OgmdSaveSnapshot *snapshot, int native_index, bool confirmed);

// --- Text derived for the UI, identical to SavePicker.refresh/updateActions.
const char *ogmd_save_model_heading(const OgmdSavePickerModel *m);
void ogmd_save_model_counter(const OgmdSavePickerModel *m, char *out, size_t out_size);
void ogmd_save_model_accept_label(const OgmdSavePickerModel *m, char *out, size_t out_size);
const char *ogmd_save_model_cancel_label(const OgmdSavePickerModel *m);
void ogmd_save_model_warning(const OgmdSavePickerModel *m, char *out, size_t out_size);

#ifdef __cplusplus
}
#endif

#endif // OGMD_SAVE_SLOTS_H
