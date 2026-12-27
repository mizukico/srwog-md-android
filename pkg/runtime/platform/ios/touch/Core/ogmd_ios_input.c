// SPDX-License-Identifier: GPL-2.0-or-later
//
// iOS ScePad backend and touch-input commands.
//
// Port of android/native/ps4_null_input.c (commit 25343f3) without Android
// logging.  The guest-facing ABI functions (scePad*, shim_scePad*, sceKeyboard*)
// keep the exact names, layouts and return codes of the Android backend.
#include "ogmd_ios_input.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "ogmd_clock.h"
#include "ogmd_direct_touch.h"
#include "ogmd_touch_state_diff.h"

#include "ps4_pad.h"
#include "ps4_pad_map.h"
#include "ps4_keyboard.h"
#include "recomp_context.h"
#include "recomp_runtime.h"

// ---------------------------------------------------------------------------
// Time and optional tracing
// ---------------------------------------------------------------------------

#ifdef OGMD_TOUCH_HOST_TEST
static uint64_t (*g_test_clock)(void) = NULL;

void ogmd_ios_pad_test_set_clock(uint64_t (*clock_us)(void)) { g_test_clock = clock_us; }
#endif

static uint64_t pad_now_us(void) {
#ifdef OGMD_TOUCH_HOST_TEST
    if (g_test_clock) return g_test_clock();
#endif
    return ogmd_now_us();
}

static void (*g_trace_sink)(const char *line) = NULL;

void ogmd_ios_input_set_trace(void (*sink)(const char *line)) { g_trace_sink = sink; }

static void pad_trace(const char *fmt, ...) {
    if (!g_trace_sink) return;
    char line[192];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    g_trace_sink(line);
}

// ---------------------------------------------------------------------------
// State: same lifetimes and locks as the Android backend
// ---------------------------------------------------------------------------

// Implicit left stick: 0x8080 is "no override; use the controller's left stick".
static _Atomic uint32_t g_left_stick = 0x8080;

void ogmd_ios_input_set_left_stick(uint8_t x, uint8_t y) {
    atomic_store_explicit(&g_left_stick, (uint32_t)x | ((uint32_t)y << 8), memory_order_relaxed);
}

// Live hardware/virtual buttons and timed touch commands have separate lifetimes.
static _Atomic uint32_t g_live_buttons = 0;

// Per-button expiration preserves overlaps without extending other buttons.
// Serialize update and snapshot as one operation over the whole pulse mask.
static pthread_mutex_t g_pulse_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_pulse_deadlines[32];
// One coherent snapshot for both sticks, triggers, hats and held keys.
static ps4_pad_mapped g_gamepad = {.lx = 128, .ly = 128, .rx = 128, .ry = 128};

void ogmd_ios_input_set_gamepad(uint32_t buttons, float lx, float ly, float rx, float ry,
                                float l2, float r2) {
    // MotionEvent Y increases downwards; the shared mapper accepts Y-up.
    const ps4_pad_gc_input input = {
        .lx = lx,
        .ly = -ly,
        .rx = rx,
        .ry = -ry,
        .l2 = l2,
        .r2 = r2,
        .l2_pressed = (buttons & ORBIS_PAD_BUTTON_L2) != 0,
        .r2_pressed = (buttons & ORBIS_PAD_BUTTON_R2) != 0,
    };
    ps4_pad_cal cal = {0};
    ps4_pad_mapped mapped;
    memset(&mapped, 0, sizeof(mapped));
    ps4_pad_map(PS4_PAD_KIND_GENERIC, PS4_PAD_LAYOUT_POSITION, &input, &cal, &mapped);
    mapped.buttons |= buttons;
    pthread_mutex_lock(&g_pulse_mu);
    g_gamepad = mapped;
    pthread_mutex_unlock(&g_pulse_mu);
}

// Only a single atomic touch command may request the fast-forward chord.
static const uint32_t kTouchFastForward = ORBIS_PAD_BUTTON_R1 | ORBIS_PAD_BUTTON_CIRCLE;
static uint32_t g_touch_button;
static uint64_t g_touch_until;

// Multi-step non-blocking repeat queue for the direct-touch unit menu hops.
static pthread_mutex_t g_rep_mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_rep_mask = 0;
static int g_rep_remaining = 0;
static uint64_t g_rep_on_us = 32000;
static uint64_t g_rep_gap_us = 32000;
static uint64_t g_rep_phase_until_us = 0;
static bool g_rep_high = false;

void ogmd_ios_input_pulse_repeat(uint32_t mask, int count, uint32_t on_ms, uint32_t gap_ms) {
    if (!mask || count <= 0) return;
    if (count > 8) count = 8;
    const uint64_t now = pad_now_us();
    pthread_mutex_lock(&g_rep_mu);
    g_rep_mask = mask;
    g_rep_remaining = count;
    g_rep_on_us = (uint64_t)(on_ms ? on_ms : 32u) * 1000ull;
    g_rep_gap_us = (uint64_t)(gap_ms ? gap_ms : 32u) * 1000ull;
    g_rep_high = true;
    g_rep_phase_until_us = now + g_rep_on_us;
    pthread_mutex_unlock(&g_rep_mu);
    pad_trace("repeat mask=0x%x count=%d on=%ums gap=%ums", mask, count, on_ms, gap_ms);
}

static _Atomic uint32_t g_last_logged_buttons = 0;

void ogmd_ios_input_pulse_buttons(uint32_t mask, uint32_t duration_ms) {
    if (!mask || !duration_ms) return;
    pthread_mutex_lock(&g_pulse_mu);
    const uint64_t until = pad_now_us() + (uint64_t)duration_ms * 1000ull;
    for (unsigned bit = 0; bit < 32; ++bit) {
        if ((mask & (UINT32_C(1) << bit)) && g_pulse_deadlines[bit] < until)
            g_pulse_deadlines[bit] = until;
    }
    pthread_mutex_unlock(&g_pulse_mu);
    pad_trace("pulse mask=0x%x ms=%u", mask, duration_ms);
}

// Ordinary taps expire after one press.  The long-press gesture renews its own
// deadline every 100 ms, so a stalled UI cannot latch fast-forward.
void ogmd_ios_input_set_touch_buttons(uint32_t mask, int down) {
    pthread_mutex_lock(&g_pulse_mu);
    if (down) {
        g_touch_button = mask;
        g_touch_until = pad_now_us() + (mask == kTouchFastForward ? 350000 : 68000);
    } else {
        g_touch_button &= ~mask;
    }
    pthread_mutex_unlock(&g_pulse_mu);
}

void ogmd_ios_input_reset_transient(void) {
    pthread_mutex_lock(&g_pulse_mu);
    g_touch_button = 0;
    g_touch_until = 0;
    for (unsigned bit = 0; bit < 32; ++bit) g_pulse_deadlines[bit] = 0;
    ps4_pad_mapped cleared = {.lx = 128, .ly = 128, .rx = 128, .ry = 128};
    g_gamepad = cleared;
    pthread_mutex_unlock(&g_pulse_mu);
    pthread_mutex_lock(&g_rep_mu);
    g_rep_mask = 0;
    g_rep_remaining = 0;
    g_rep_high = false;
    g_rep_phase_until_us = 0;
    pthread_mutex_unlock(&g_rep_mu);
    atomic_store_explicit(&g_live_buttons, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_left_stick, 0x8080u, memory_order_relaxed);
    atomic_store_explicit(&g_last_logged_buttons, 0u, memory_order_relaxed);
    pad_trace("reset transient");
}

// ---------------------------------------------------------------------------
// scePad ABI (identical to ps4_null_input.c)
// ---------------------------------------------------------------------------

#define MAX_PAD_HANDLES 4

typedef struct {
    int in_use;
    int32_t handle;
    int32_t user;
} PadSlot;

static PadSlot g_pads[MAX_PAD_HANDLES];
static int32_t g_next_handle = 1;

static PadSlot *find_free_slot(void) {
    for (int i = 0; i < MAX_PAD_HANDLES; i++) {
        if (!g_pads[i].in_use) return &g_pads[i];
    }
    return NULL;
}

static PadSlot *find_slot(int32_t handle) {
    for (int i = 0; i < MAX_PAD_HANDLES; i++) {
        if (g_pads[i].in_use && g_pads[i].handle == handle) return &g_pads[i];
    }
    return NULL;
}

int32_t scePadInit(void) { return 0; }

int32_t scePadOpen(int32_t userID, int32_t type, int32_t index, void *param) {
    (void)type;
    (void)index;
    (void)param;
    PadSlot *slot = find_free_slot();
    if (!slot) return ORBIS_PAD_ERROR_INVALID_HANDLE;
    slot->in_use = 1;
    slot->handle = g_next_handle++;
    slot->user = userID;
    return slot->handle;
}

int32_t scePadClose(int32_t handle) {
    PadSlot *slot = find_slot(handle);
    if (!slot) return ORBIS_PAD_ERROR_INVALID_HANDLE;
    slot->in_use = 0;
    return 0;
}

int32_t scePadReadState(int32_t handle, OrbisPadData *data) {
    if (!data) return ORBIS_PAD_ERROR_INVALID_ARG;
    if (!find_slot(handle)) return ORBIS_PAD_ERROR_INVALID_HANDLE;
    memset(data, 0, sizeof(*data));
    pthread_mutex_lock(&g_pulse_mu);
    const uint64_t now = pad_now_us();
    const ps4_pad_mapped pad = g_gamepad;
    const uint32_t held = pad.buttons | atomic_load_explicit(&g_live_buttons, memory_order_relaxed);
    uint32_t buttons = held;
    const uint32_t touch = now < g_touch_until ? g_touch_button : 0;
    buttons |= touch;
    for (unsigned bit = 0; bit < 32; ++bit) {
        if (now < g_pulse_deadlines[bit]) buttons |= UINT32_C(1) << bit;
    }
    pthread_mutex_unlock(&g_pulse_mu);
    pthread_mutex_lock(&g_rep_mu);
    if (g_rep_remaining > 0) {
        if (now >= g_rep_phase_until_us) {
            if (g_rep_high) {
                g_rep_high = false;
                g_rep_remaining--;
                g_rep_phase_until_us = now + g_rep_gap_us;
            } else {
                g_rep_high = true;
                g_rep_phase_until_us = now + g_rep_on_us;
            }
        }
        if (g_rep_remaining > 0 && g_rep_high) buttons |= g_rep_mask;
    }
    pthread_mutex_unlock(&g_rep_mu);
    // Independent touch pulses (next unit, confirm, story skip) must never
    // synthesize fast-forward.  Only an intentional chord from one source is valid.
    const uint32_t fast = kTouchFastForward;
    if ((buttons & fast) == fast && (held & fast) != fast && touch != fast) {
        buttons &= ~(held & ORBIS_PAD_BUTTON_CIRCLE ? ORBIS_PAD_BUTTON_R1 : ORBIS_PAD_BUTTON_CIRCLE);
    }
    const uint32_t prev =
        atomic_exchange_explicit(&g_last_logged_buttons, buttons, memory_order_relaxed);
    if (buttons != prev) pad_trace("delivered buttons=0x%x", buttons);
    data->buttons = buttons;
    const uint32_t axes = atomic_load_explicit(&g_left_stick, memory_order_relaxed);
    data->leftStick = axes == 0x8080 ? (stick){pad.lx, pad.ly}
                                    : (stick){(uint8_t)axes, (uint8_t)(axes >> 8)};
    data->rightStick = (stick){pad.rx, pad.ry};
    data->analogButtons.l2 = pad.l2 ? pad.l2 : (buttons & ORBIS_PAD_BUTTON_L2 ? 255 : 0);
    data->analogButtons.r2 = pad.r2 ? pad.r2 : (buttons & ORBIS_PAD_BUTTON_R2 ? 255 : 0);
    data->connected = 1;
    data->count = 1;
    data->timestamp = now;
    return 0;
}

int32_t scePadRead(int32_t handle, OrbisPadData *data, int32_t count) {
    if (!data || count <= 0) return ORBIS_PAD_ERROR_INVALID_ARG;
    int32_t rc = scePadReadState(handle, data);
    return rc != 0 ? rc : 1;
}

int32_t scePadGetHandle(int32_t userID, int32_t type, int32_t index) {
    for (int i = 0; i < MAX_PAD_HANDLES; i++) {
        if (g_pads[i].in_use && g_pads[i].user == userID) return g_pads[i].handle;
    }
    return scePadOpen(userID, type, index, NULL);
}

int32_t scePadSetMotionSensorState(int32_t handle, int32_t enable) {
    (void)enable;
    return find_slot(handle) ? 0 : ORBIS_PAD_ERROR_INVALID_HANDLE;
}

int32_t scePadSetTiltCorrectionState(int32_t handle, int32_t enable) {
    (void)enable;
    return find_slot(handle) ? 0 : ORBIS_PAD_ERROR_INVALID_HANDLE;
}

int32_t scePadSetAngularVelocityDeadbandState(int32_t handle, int32_t enable) {
    (void)enable;
    return find_slot(handle) ? 0 : ORBIS_PAD_ERROR_INVALID_HANDLE;
}

int32_t scePadResetLightBar(int32_t handle) {
    return find_slot(handle) ? 0 : ORBIS_PAD_ERROR_INVALID_HANDLE;
}
int32_t scePadResetOrientation(int32_t handle) {
    return find_slot(handle) ? 0 : ORBIS_PAD_ERROR_INVALID_HANDLE;
}

int32_t scePadSetLightBar(int32_t handle, const OrbisPadColor *color) {
    (void)color;
    return find_slot(handle) ? 0 : ORBIS_PAD_ERROR_INVALID_HANDLE;
}

int32_t scePadSetVibration(int32_t handle, const OrbisPadVibrationParam *param) {
    (void)param;
    return find_slot(handle) ? 0 : ORBIS_PAD_ERROR_INVALID_HANDLE;
}

int32_t scePadGetControllerInformation(int32_t handle, OrbisPadControllerInformation *info) {
    if (!info) return ORBIS_PAD_ERROR_INVALID_ARG;
    if (!find_slot(handle)) return ORBIS_PAD_ERROR_INVALID_HANDLE;
    memset(info, 0, sizeof(*info));
    info->touchPadPixelDensity = 1.0f;
    info->touchPadResolutionX = 1920;
    info->touchPadResolutionY = 943;
    info->deadZoneLeft = 1;
    info->deadZoneRight = 1;
    info->connectionType = ORBIS_PAD_CONNECTION_TYPE_LOCAL;
    info->connectedCount = 1;
    info->connected = 1;
    info->deviceClass = ORBIS_PAD_DEVICE_CLASS_STANDARD;
    return 0;
}

int32_t scePadDeviceClassGetExtendedInformation(int32_t handle, void *info) {
    if (!find_slot(handle)) return ORBIS_PAD_ERROR_INVALID_HANDLE;
    if (info) memset(info, 0, sizeof(OrbisPadExtendedControllerInformation));
    return scePadGetControllerInformation(
        handle, info ? &((OrbisPadExtendedControllerInformation *)info)->base : NULL);
}

int32_t scePadDeviceClassParseData(int32_t handle, const OrbisPadData *data, void *out) {
    (void)data;
    if (out) memset(out, 0, 64);
    return find_slot(handle) ? 0 : ORBIS_PAD_ERROR_INVALID_HANDLE;
}

int32_t scePadEnableSpecificDeviceClass(int32_t deviceClass) {
    (void)deviceClass;
    return 0;
}

int32_t scePadOpenExt(int32_t userId, int32_t type, int32_t index, const void *param) {
    (void)param;
    return scePadOpen(userId, type, index, NULL);
}

int32_t scePadOutputReport(int32_t handle, uint8_t reportId, void *buffer, size_t size) {
    (void)reportId;
    (void)buffer;
    (void)size;
    return find_slot(handle) ? 0 : ORBIS_PAD_ERROR_INVALID_HANDLE;
}

int32_t scePadGetExtControllerInformation(int32_t handle,
                                         OrbisPadExtendedControllerInformation *info) {
    if (!info) return ORBIS_PAD_ERROR_INVALID_ARG;
    memset(info, 0, sizeof(*info));
    return scePadGetControllerInformation(handle, &info->base);
}

int32_t scePadGetFeatureReport(int32_t handle, uint8_t reportId, void *buffer, size_t size) {
    (void)reportId;
    if (!find_slot(handle)) return ORBIS_PAD_ERROR_INVALID_HANDLE;
    if (buffer && size) memset(buffer, 0, size);
    return 0;
}

int32_t sceKernelGetOpenPsId(void *psId) {
    if (!psId) return -22;
    static const uint8_t id[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    memcpy(psId, id, sizeof(id));
    return 0;
}

// ---------------------------------------------------------------------------
// Guest ABI shims.  The generated AOT import veneers call these by name.
// ---------------------------------------------------------------------------

#define SHIM_RET_CODE(code)                                \
    do {                                                   \
        ctx->rax = (uint64_t)(int64_t)(int32_t)(uint32_t)(code); \
        SHIM_RETURN();                                     \
    } while (0)

void shim_scePadInit(GuestContext *ctx) { SHIM_RET_CODE(scePadInit()); }
void shim_scePadOpen(GuestContext *ctx) {
    void *param = ctx->rcx ? (void *)(ctx->mem_base + ctx->rcx) : NULL;
    SHIM_RET_CODE(scePadOpen((int32_t)ctx->rdi, (int32_t)ctx->rsi, (int32_t)ctx->rdx, param));
}
void shim_scePadClose(GuestContext *ctx) { SHIM_RET_CODE(scePadClose((int32_t)ctx->rdi)); }

// The direct-touch hook: every root guest pad read first drains one queued
// direct touch, exactly where Android links --wrap=shim_scePadReadState/Read.
static _Atomic unsigned g_scene_observe_tick = 0;

// Refresh the provisional scene hint from guest memory every 4th root pad
// read (about 15 Hz at 60 fps).  Read-only except the hint's own atomic.
static void observe_scene_periodic(GuestContext *ctx) {
    if ((atomic_fetch_add_explicit(&g_scene_observe_tick, 1u, memory_order_relaxed) & 3u) == 0u)
        ogmd_direct_touch_observe_scene(ctx);
}

void shim_scePadReadState(GuestContext *ctx) {
    ogmd_direct_touch_consume(ctx, pad_now_us());
    observe_scene_periodic(ctx);
    OrbisPadData *data = ctx->rsi ? (OrbisPadData *)(ctx->mem_base + ctx->rsi) : NULL;
    const int32_t rc = scePadReadState((int32_t)ctx->rdi, data);
    // W3201: observe the button mask actually returned to the guest.  This
    // runs after the real read and before SHIM_RETURN, so a new-press baseline
    // is captured in the same guest frame before the guest consumes it.
    const bool diag_ok = (rc == 0 && data != NULL);
    ogmd_touch_state_diff_on_pad_read(ctx, diag_ok ? data->buttons : 0u, diag_ok);
    SHIM_RET_CODE(rc);
}
void shim_scePadRead(GuestContext *ctx) {
    ogmd_direct_touch_consume(ctx, pad_now_us());
    observe_scene_periodic(ctx);
    OrbisPadData *data = ctx->rsi ? (OrbisPadData *)(ctx->mem_base + ctx->rsi) : NULL;
    const int32_t rc = scePadRead((int32_t)ctx->rdi, data, (int32_t)ctx->rdx);
    const bool diag_ok = (rc > 0 && data != NULL);
    ogmd_touch_state_diff_on_pad_read(ctx, diag_ok ? data->buttons : 0u, diag_ok);
    SHIM_RET_CODE(rc);
}
void shim_scePadGetHandle(GuestContext *ctx) {
    SHIM_RET_CODE(scePadGetHandle((int32_t)ctx->rdi, (int32_t)ctx->rsi, (int32_t)ctx->rdx));
}
void shim_scePadSetVibration(GuestContext *ctx) {
    const OrbisPadVibrationParam *p =
        ctx->rsi ? (const OrbisPadVibrationParam *)(ctx->mem_base + ctx->rsi) : NULL;
    SHIM_RET_CODE(scePadSetVibration((int32_t)ctx->rdi, p));
}
void shim_scePadGetControllerInformation(GuestContext *ctx) {
    OrbisPadControllerInformation *info =
        ctx->rsi ? (OrbisPadControllerInformation *)(ctx->mem_base + ctx->rsi) : NULL;
    SHIM_RET_CODE(scePadGetControllerInformation((int32_t)ctx->rdi, info));
}
void shim_scePadSetLightBar(GuestContext *ctx) {
    const OrbisPadColor *c =
        ctx->rsi ? (const OrbisPadColor *)(ctx->mem_base + ctx->rsi) : NULL;
    SHIM_RET_CODE(scePadSetLightBar((int32_t)ctx->rdi, c));
}
void shim_scePadResetOrientation(GuestContext *ctx) {
    SHIM_RET_CODE(scePadResetOrientation((int32_t)ctx->rdi));
}
void shim_scePadResetLightBar(GuestContext *ctx) {
    SHIM_RET_CODE(scePadResetLightBar((int32_t)ctx->rdi));
}
void shim_scePadSetMotionSensorState(GuestContext *ctx) {
    SHIM_RET_CODE(scePadSetMotionSensorState((int32_t)ctx->rdi, (int32_t)ctx->rsi));
}
void shim_scePadSetTiltCorrectionState(GuestContext *ctx) {
    SHIM_RET_CODE(scePadSetTiltCorrectionState((int32_t)ctx->rdi, (int32_t)ctx->rsi));
}
void shim_scePadSetAngularVelocityDeadbandState(GuestContext *ctx) {
    SHIM_RET_CODE(scePadSetAngularVelocityDeadbandState((int32_t)ctx->rdi, (int32_t)ctx->rsi));
}
void shim_scePadDeviceClassGetExtendedInformation(GuestContext *ctx) {
    void *info = ctx->rsi ? (void *)(ctx->mem_base + ctx->rsi) : NULL;
    SHIM_RET_CODE(scePadDeviceClassGetExtendedInformation((int32_t)ctx->rdi, info));
}
void shim_scePadDeviceClassParseData(GuestContext *ctx) {
    const OrbisPadData *data =
        ctx->rsi ? (const OrbisPadData *)(ctx->mem_base + ctx->rsi) : NULL;
    void *out = ctx->rdx ? (void *)(ctx->mem_base + ctx->rdx) : NULL;
    SHIM_RET_CODE(scePadDeviceClassParseData((int32_t)ctx->rdi, data, out));
}
void shim_scePadEnableSpecificDeviceClass(GuestContext *ctx) {
    SHIM_RET_CODE(scePadEnableSpecificDeviceClass((int32_t)ctx->rdi));
}
void shim_scePadOpenExt(GuestContext *ctx) {
    SHIM_RET_CODE(scePadOpenExt((int32_t)ctx->rdi, (int32_t)ctx->rsi, (int32_t)ctx->rdx, NULL));
}
void shim_scePadOutputReport(GuestContext *ctx) {
    void *buf = ctx->rdx ? (void *)(ctx->mem_base + ctx->rdx) : NULL;
    SHIM_RET_CODE(scePadOutputReport((int32_t)ctx->rdi, (uint8_t)ctx->rsi, buf, (size_t)ctx->rcx));
}
void shim_scePadGetExtControllerInformation(GuestContext *ctx) {
    OrbisPadExtendedControllerInformation *info =
        ctx->rsi ? (OrbisPadExtendedControllerInformation *)(ctx->mem_base + ctx->rsi) : NULL;
    SHIM_RET_CODE(scePadGetExtControllerInformation((int32_t)ctx->rdi, info));
}
void shim_scePadGetFeatureReport(GuestContext *ctx) {
    void *buf = ctx->rdx ? (void *)(ctx->mem_base + ctx->rdx) : NULL;
    SHIM_RET_CODE(scePadGetFeatureReport((int32_t)ctx->rdi, (uint8_t)ctx->rsi, buf, (size_t)ctx->rcx));
}
void shim_sceKernelGetOpenPsId(GuestContext *ctx) {
    void *id = ctx->rdi ? (void *)(ctx->mem_base + ctx->rdi) : NULL;
    SHIM_RET_CODE(sceKernelGetOpenPsId(id));
}

// ---------------------------------------------------------------------------
// Keyboard: the title needs no text entry for touch play; keep the Android
// backend's inert-keyboard behaviour so the guest imports resolve.
// ---------------------------------------------------------------------------

static int g_keyboard_handle = 1;

int32_t sceKeyboardInit(void) { return 0; }
int32_t sceKeyboardOpen(int32_t userID, int32_t type, int32_t index, void *param) {
    (void)userID;
    (void)type;
    (void)index;
    (void)param;
    return g_keyboard_handle;
}
int32_t sceKeyboardClose(int32_t handle) {
    return handle == g_keyboard_handle ? 0 : ORBIS_PAD_ERROR_INVALID_HANDLE;
}
int32_t sceKeyboardReadState(int32_t handle, OrbisKeyboardData *data) {
    if (handle != g_keyboard_handle) return ORBIS_PAD_ERROR_INVALID_HANDLE;
    if (!data) return ORBIS_PAD_ERROR_INVALID_ARG;
    memset(data, 0, sizeof(*data));
    return 0;
}
int32_t sceKeyboardGetKey2Char(int32_t handle, bool unknown, int32_t locks, int32_t mods,
                               int32_t keycode, OrbisKeyboardKey2Char *data) {
    (void)unknown;
    (void)locks;
    (void)mods;
    (void)keycode;
    if (handle != g_keyboard_handle || !data) return ORBIS_PAD_ERROR_INVALID_HANDLE;
    memset(data, 0, sizeof(*data));
    return 0;
}
int32_t sceKeyboardGetHandle(int32_t userID, int32_t type, int32_t index) {
    (void)userID;
    (void)type;
    (void)index;
    return g_keyboard_handle;
}

void ps4_keyboard_destroy(void) {}
void ps4_keyboard_handle_key(unsigned short keyCode, int isDown, uintptr_t modifierFlags) {
    (void)keyCode;
    (void)isDown;
    (void)modifierFlags;
}
void ps4_keyboard_handle_flags(uintptr_t modifierFlags) { (void)modifierFlags; }

void shim_sceKeyboardInit(GuestContext *ctx) { SHIM_RET_CODE(sceKeyboardInit()); }
void shim_sceKeyboardOpen(GuestContext *ctx) {
    SHIM_RET_CODE(sceKeyboardOpen((int32_t)ctx->rdi, (int32_t)ctx->rsi, (int32_t)ctx->rdx, NULL));
}
void shim_sceKeyboardClose(GuestContext *ctx) { SHIM_RET_CODE(sceKeyboardClose((int32_t)ctx->rdi)); }
void shim_sceKeyboardReadState(GuestContext *ctx) {
    OrbisKeyboardData *data =
        ctx->rsi ? (OrbisKeyboardData *)(ctx->mem_base + ctx->rsi) : NULL;
    SHIM_RET_CODE(sceKeyboardReadState((int32_t)ctx->rdi, data));
}
void shim_sceKeyboardGetKey2Char(GuestContext *ctx) {
    OrbisKeyboardKey2Char *data =
        ctx->r9 ? (OrbisKeyboardKey2Char *)(ctx->mem_base + ctx->r9) : NULL;
    SHIM_RET_CODE(sceKeyboardGetKey2Char((int32_t)ctx->rdi, (bool)ctx->rsi, (int32_t)ctx->rdx,
                                         (int32_t)ctx->rcx, (int32_t)ctx->r8, data));
}
void shim_sceKeyboardGetHandle(GuestContext *ctx) {
    SHIM_RET_CODE(sceKeyboardGetHandle((int32_t)ctx->rdi, (int32_t)ctx->rsi, (int32_t)ctx->rdx));
}

#define KEYBOARD_STUB(name) \
    void shim_##name(GuestContext *ctx) { SHIM_RET_CODE(0); }
KEYBOARD_STUB(sceKeyboardConnectPort)
KEYBOARD_STUB(sceKeyboardDebugGetDeviceId)
KEYBOARD_STUB(sceKeyboardDeviceOpen)
KEYBOARD_STUB(sceKeyboardDisconnectDevice)
KEYBOARD_STUB(sceKeyboardDisconnectPort)
KEYBOARD_STUB(sceKeyboardGetConnection)
KEYBOARD_STUB(sceKeyboardGetDeviceInfo)
KEYBOARD_STUB(sceKeyboardMbusInit)
KEYBOARD_STUB(sceKeyboardRead)
KEYBOARD_STUB(sceKeyboardSetProcessFocus)
KEYBOARD_STUB(sceKeyboardSetProcessPrivilege)
KEYBOARD_STUB(Func_97BEA3A6D1DF8B33)
KEYBOARD_STUB(sceDbgKeyboardClose)
KEYBOARD_STUB(sceDbgKeyboardGetKey2Char)
KEYBOARD_STUB(sceDbgKeyboardInit)
KEYBOARD_STUB(sceDbgKeyboardOpen)
KEYBOARD_STUB(sceDbgKeyboardRead)
KEYBOARD_STUB(sceDbgKeyboardReadState)
