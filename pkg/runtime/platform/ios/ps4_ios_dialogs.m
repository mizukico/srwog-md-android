// SPDX-License-Identifier: GPL-2.0-or-later
//
// Compile stubs for the AppKit dialog windows (libSceErrorDialog, ... /libSceImeDialog,
// libSceMsgDialog and friends). The macOS implementations import Cocoa and are excluded on iOS.
// The shared C state machines still call these *_ui_show functions, so the symbols must exist.
//
// I1 goal is compiling and booting the iOS target. Returning false is the same "no window can be
// shown" answer the AppKit implementations give when they cannot create a panel; the C state
// machines then use their headless path. UIKit versions are a P3 task.

#import <Foundation/Foundation.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "ps4_error_dialog.h"
#include "ps4_game_custom_data_dialog.h"
#include "ps4_ime_ui.h"
#include "ps4_ime_dialog_ui.h"
#include "ps4_invitation_dialog.h"
#include "ps4_msg_dialog.h"
#include "ps4_np_commerce.h"
#include "ps4_np_profile_dialog.h"

static void ps4_ios_dialog_unavailable(const char *what) {
    static bool warned;
    if (!warned) {
        warned = true;
        fprintf(stderr, "[ps4-ios] AppKit dialog backend '%s' is not implemented; using its headless path\n", what);
    }
}

// libSceErrorDialog/ps4_error_dialog_ui.m
bool ps4_error_dialog_ui_show(uint32_t serial, const char *message) {
    (void)serial; (void)message;
    ps4_ios_dialog_unavailable("ps4_error_dialog_ui_show");
    return false;
}
void ps4_error_dialog_ui_dismiss(void) {}

// libSceGameCustomDataDialog/ps4_game_custom_data_dialog_ui.m
bool ps4_gcdd_ui_show(const GcddView *view) {
    (void)view;
    ps4_ios_dialog_unavailable("ps4_gcdd_ui_show");
    return false;
}
void ps4_gcdd_ui_dismiss(void) {}

// libSceIme/ps4_ime_ui.m
bool ps4_ime_ui_show(const ImeView *view) {
    (void)view;
    ps4_ios_dialog_unavailable("ps4_ime_ui_show");
    return false;
}
void ps4_ime_ui_set_text(uint32_t serial, const uint16_t *text, uint32_t len, uint32_t caret) {
    (void)serial; (void)text; (void)len; (void)caret;
}
void ps4_ime_ui_set_caret(uint32_t serial, uint32_t caret) { (void)serial; (void)caret; }
void ps4_ime_ui_dismiss(void) {}

// libSceImeDialog/ps4_ime_dialog_ui.m
bool ps4_ime_dialog_ui_show(const ImeDialogView *view) {
    (void)view;
    ps4_ios_dialog_unavailable("ps4_ime_dialog_ui_show");
    return false;
}
void ps4_ime_dialog_ui_set_text(uint32_t serial, const uint16_t *text, uint32_t len, uint32_t caret) {
    (void)serial; (void)text; (void)len; (void)caret;
}
void ps4_ime_dialog_ui_dismiss(void) {}

// libSceInvitationDialog/ps4_invitation_dialog_ui.m
bool ps4_invitation_dialog_ui_show(const InvitationDialogView *view) {
    (void)view;
    ps4_ios_dialog_unavailable("ps4_invitation_dialog_ui_show");
    return false;
}
void ps4_invitation_dialog_ui_dismiss(void) {}

// libSceMsgDialog/ps4_msg_dialog_ui.m
bool ps4_msg_dialog_ui_show(const MsgDialogView *view) {
    (void)view;
    ps4_ios_dialog_unavailable("ps4_msg_dialog_ui_show");
    return false;
}
void ps4_msg_dialog_ui_progress(uint32_t serial, const char *msg, uint32_t value) {
    (void)serial; (void)msg; (void)value;
}
void ps4_msg_dialog_ui_dismiss(void) {}

// libSceNpCommerce/ps4_np_commerce_ui.m
bool ps4_np_commerce_ui_show(const NpCommerceView *view) {
    (void)view;
    ps4_ios_dialog_unavailable("ps4_np_commerce_ui_show");
    return false;
}
void ps4_np_commerce_ui_dismiss(void) {}
void ps4_np_commerce_ui_icon(bool shown, int32_t pos, int32_t layout) {
    (void)shown; (void)pos; (void)layout;
}

// libSceNpProfileDialog/ps4_np_profile_dialog_ui.m
bool ps4_np_profile_dialog_ui_show(const NpProfileDialogView *view) {
    (void)view;
    ps4_ios_dialog_unavailable("ps4_np_profile_dialog_ui_show");
    return false;
}
void ps4_np_profile_dialog_ui_dismiss(void) {}
