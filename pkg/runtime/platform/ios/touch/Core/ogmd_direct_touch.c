// SPDX-License-Identifier: GPL-2.0-or-later
//
// iOS port of android/native/aot_direct_touch.cpp (CUSA04712, app 01.01).
#include "ogmd_direct_touch.h"

#include <math.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <stdatomic.h>

#include "ogmd_clock.h"

// The generated AOT import veneers resolve shim_scePad* to this module's pad
// backend.  Button pulses/repeat are shared with the same backend.
#include "recomp_context.h"
#include "ogmd_ios_input.h"

#define OGMD_TAP_FRESH_US 200000ULL
#define OGMD_TAP_QUEUE 8

typedef struct PendingTap {
    float gx;
    float gy;
    uint64_t at_us;
    uint64_t viewport_revision;
} PendingTap;

static atomic_bool g_suppressed = false;
static atomic_bool g_has_tap = false;
static atomic_int g_scene_hint = 0;
static pthread_mutex_t g_taps_mutex = PTHREAD_MUTEX_INITIALIZER;
static PendingTap g_taps[OGMD_TAP_QUEUE];
static size_t g_tap_first = 0;
static size_t g_tap_count = 0;

static OgmdTouchHost g_host;
static bool g_host_installed = false;

static uint64_t host_now_us(void) {
    if (g_host_installed && g_host.now_us) return g_host.now_us(g_host.user);
    return ogmd_now_us();
}

static int host_scene_state(void) {
    return (g_host_installed && g_host.scene_state) ? g_host.scene_state(g_host.user) : 0;
}

static int host_background(void) {
    return (g_host_installed && g_host.is_background) ? g_host.is_background(g_host.user) : 0;
}

static int host_surface_fresh(void) {
    return (g_host_installed && g_host.surface_fresh) ? g_host.surface_fresh(g_host.user) : 0;
}

static bool host_read_presented(OgmdPresentedViewport *vp, uint64_t *revision) {
    if (g_host_installed && g_host.read_presented)
        return g_host.read_presented(g_host.user, vp, revision);
    return ogmd_viewport_read_into(vp, revision);
}

static void touch_diag(const char *fmt, ...) {
    if (!g_host_installed || !g_host.diag) return;
    char line[640]; // W3093: guest_range detail + extent lines need > 256
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    g_host.diag(g_host.user, line);
}

void ogmd_direct_touch_configure(const OgmdTouchHost *host) {
    pthread_mutex_lock(&g_taps_mutex);
    if (host) {
        g_host = *host;
        g_host_installed = true;
    } else {
        memset(&g_host, 0, sizeof(g_host));
        g_host_installed = false;
    }
    g_tap_first = 0;
    g_tap_count = 0;
    atomic_store_explicit(&g_has_tap, false, memory_order_release);
    atomic_store_explicit(&g_suppressed, false, memory_order_release);
    atomic_store_explicit(&g_scene_hint, 0, memory_order_relaxed);
    pthread_mutex_unlock(&g_taps_mutex);
}

int ogmd_direct_touch_scene_hint(void) {
    return atomic_load_explicit(&g_scene_hint, memory_order_relaxed);
}

void ogmd_direct_touch_cancel_pending(void) {
    pthread_mutex_lock(&g_taps_mutex);
    g_tap_first = 0;
    g_tap_count = 0;
    atomic_store_explicit(&g_has_tap, false, memory_order_release);
    pthread_mutex_unlock(&g_taps_mutex);
}

void ogmd_direct_touch_set_suppressed(bool suppressed) {
    atomic_store_explicit(&g_suppressed, suppressed, memory_order_release);
    if (suppressed) ogmd_direct_touch_cancel_pending();
}

int ogmd_direct_touch_pending_count(void) {
    pthread_mutex_lock(&g_taps_mutex);
    const int count = (int)g_tap_count;
    pthread_mutex_unlock(&g_taps_mutex);
    return count;
}

// ---------------------------------------------------------------------------
// Guest memory access (same no-fault-in rule as the Android release).
// ---------------------------------------------------------------------------

typedef struct CursorPoint {
    float x;
    float y;
    float z;
} CursorPoint;

_Static_assert(sizeof(CursorPoint) == 3 * sizeof(float), "cursor is three floats");

typedef struct GuestAccess {
    GuestContext *context;
} GuestAccess;

// W3093 diagnostics: why the last guest_range() returned NULL.  resolve_tap()
// runs on the root guest thread under vm_mutex, so plain statics are enough.
// The detail is printed once per tap with MAP_CURSOR_READ_FAIL (not per read).
static char g_gr_detail[400];

// Returns a host pointer for [addr, addr+len) only when the range is inside one
// tracked mapping (or the initial heap) with the requested protection and every
// touched host page is resident.  Never faults in a page.
static uint8_t *guest_range(const GuestContext *ctx, uint64_t addr, size_t len, int prot) {
    g_gr_detail[0] = '\0';
    if (!ctx->mem_base || ctx->mem_size < 0x20000000ULL || addr < 0x100000ULL ||
        addr >= ctx->mem_size || len > ctx->mem_size - addr) {
        snprintf(g_gr_detail, sizeof(g_gr_detail),
                 "bounds addr=0x%llx len=%zu prot=0x%x mem_base=%p mem_size=0x%llx heap=0x%llx",
                 (unsigned long long)addr, len, prot, (void *)ctx->mem_base,
                 (unsigned long long)ctx->mem_size, (unsigned long long)ctx->heap_ptr);
        return NULL;
    }

    bool tracked = false;
    for (const GuestVMExtent *extent = ctx->vm_extents; extent; extent = extent->next) {
        if (addr < extent->addr) {
            // A range must not cross into the next extent.
            if (len > extent->addr - addr) {
                snprintf(g_gr_detail, sizeof(g_gr_detail),
                         "gap addr=0x%llx len=%zu next=0x%llx next_size=0x%zx", (unsigned long long)addr,
                         len, (unsigned long long)extent->addr, extent->size);
                return NULL;
            }
            break;
        }
        if (addr - extent->addr >= extent->size) continue;
        tracked = true;
        if (extent->is_free || extent->is_reserved) {
            snprintf(g_gr_detail, sizeof(g_gr_detail),
                     "%s addr=0x%llx len=%zu ext=0x%llx ext_size=0x%zx ext_prot=0x%x flags=0x%x name=%s",
                     extent->is_free ? "free_extent" : "reserved_extent", (unsigned long long)addr, len,
                     (unsigned long long)extent->addr, extent->size, extent->prot, extent->flags,
                     extent->name);
            return NULL;
        }
        if (len > extent->size - (addr - extent->addr)) {
            snprintf(g_gr_detail, sizeof(g_gr_detail),
                     "cross_end addr=0x%llx len=%zu ext=0x%llx ext_size=0x%zx ext_prot=0x%x name=%s",
                     (unsigned long long)addr, len, (unsigned long long)extent->addr, extent->size,
                     extent->prot, extent->name);
            return NULL;
        }
        if ((extent->prot & prot) != prot) {
            snprintf(g_gr_detail, sizeof(g_gr_detail),
                     "prot addr=0x%llx len=%zu want=0x%x ext=0x%llx ext_size=0x%zx ext_prot=0x%x flags=0x%x "
                     "name=%s",
                     (unsigned long long)addr, len, prot, (unsigned long long)extent->addr, extent->size,
                     extent->prot, extent->flags, extent->name);
            return NULL;
        }
        break;
    }
    if (!tracked && !(addr < ctx->heap_ptr && len <= ctx->heap_ptr - addr)) {
        snprintf(g_gr_detail, sizeof(g_gr_detail),
                 "untracked addr=0x%llx len=%zu prot=0x%x heap=0x%llx extents=%p", (unsigned long long)addr,
                 len, prot, (unsigned long long)ctx->heap_ptr, (void *)ctx->vm_extents);
        return NULL;
    }
    (void)tracked;

    const long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) {
        snprintf(g_gr_detail, sizeof(g_gr_detail), "page_size=%ld errno=%d", page_size, errno);
        return NULL;
    }
    const uintptr_t ptr = (uintptr_t)(ctx->mem_base + addr);
    const uintptr_t page_start = ptr & ~(uintptr_t)(page_size - 1);
    const size_t span = (size_t)(ptr - page_start) + len;
    const size_t pages = (span + (size_t)page_size - 1) / (size_t)page_size;
    unsigned char residence[2];
    memset(residence, 0, sizeof(residence));
    if (pages == 0 || pages > sizeof(residence)) {
        snprintf(g_gr_detail, sizeof(g_gr_detail), "mincore_pages=%zu page_size=%ld len=%zu", pages,
                 page_size, len);
        return NULL;
    }
    errno = 0;
    const int mc = mincore((void *)page_start, pages * (size_t)page_size, residence);
    if (mc != 0) {
        snprintf(g_gr_detail, sizeof(g_gr_detail),
                 "mincore_fail ret=%d errno=%d pages=%zu page_size=%ld addr=0x%llx page_start=0x%llx", mc,
                 errno, pages, page_size, (unsigned long long)addr, (unsigned long long)page_start);
        return NULL;
    }
    for (size_t i = 0; i < pages; ++i)
        if ((residence[i] & 1u) == 0) {
            snprintf(g_gr_detail, sizeof(g_gr_detail),
                     "nonresident pages=%zu page_size=%ld addr=0x%llx vec=%02x%02x", pages, page_size,
                     (unsigned long long)addr, residence[0], residence[1]);
            return NULL;
        }
    return ctx->mem_base + addr;
}

static bool guest_read(const GuestAccess *guest, uint64_t addr, void *out, size_t len) {
    uint8_t *src = guest_range(guest->context, addr, len, PROT_READ);
    if (!src) return false;
    memcpy(out, src, len);
    return true;
}

static bool guest_write(const GuestAccess *guest, uint64_t addr, const void *value, size_t len) {
    uint8_t *dst = guest_range(guest->context, addr, len, PROT_READ | PROT_WRITE);
    if (!dst) return false;
    memcpy(dst, value, len);
    return true;
}

// The supported ARM64 host can CAS the aligned cursor record as one unit.  The
// fourth word is preserved: it is not part of the cursor.  A concurrent writer
// (CAS failure) discards the stale spatial command.
static bool guest_commit_cursor(const GuestAccess *guest, const CursorPoint *original,
                                const CursorPoint *replacement) {
    typedef unsigned __int128 Word;
    _Static_assert(__atomic_always_lock_free(sizeof(Word), 0),
                   "the iOS AOT cursor must support a single lock-free commit");
    _Static_assert(OGMD_ADDR_MAP_CURSOR_X % sizeof(Word) == 0, "cursor alignment");
    Word *addr = (Word *)(void *)guest_range(guest->context, OGMD_ADDR_MAP_CURSOR_X,
                                             sizeof(Word), PROT_READ | PROT_WRITE);
    if (!addr) return false;
    Word expected = __atomic_load_n(addr, __ATOMIC_RELAXED);
    float current[3];
    memcpy(current, &expected, sizeof(CursorPoint));
    if (current[0] != original->x || current[1] != original->y || current[2] != original->z)
        return false;
    Word desired = expected;
    memcpy(&desired, replacement, sizeof(*replacement));
    return __atomic_compare_exchange_n(addr, &expected, desired, false, __ATOMIC_RELEASE,
                                       __ATOMIC_RELAXED);
}

// W3093: one-time dump of the root context's VM extents, and the extents
// around the map cursor.  Printed only when a tap reaches the resolver so a
// normal (non-tap) run logs nothing.
static void diag_vm_extents_once(const GuestAccess *guest) {
    static bool dumped = false;
    if (dumped) return;
    dumped = true;
    int n = 0;
    for (const GuestVMExtent *e = guest->context->vm_extents; e; e = e->next) {
        if (n < 24)
            touch_diag("VM_EXTENT[%d] addr=0x%llx size=0x%zx prot=0x%x flags=0x%x mtype=%d free=%d res=%d name=%s",
                       n, (unsigned long long)e->addr, e->size, e->prot, e->flags, e->mtype,
                       e->is_free ? 1 : 0, e->is_reserved ? 1 : 0, e->name);
        n++;
    }
    touch_diag("VM_EXTENT count=%d (first 24 shown) ctx=%p", n, (void *)guest->context);
}

static void diag_extent_for_cursor(const GuestAccess *guest, uint64_t addr) {
    int n = 0;
    for (const GuestVMExtent *e = guest->context->vm_extents; e; e = e->next, n++) {
        if (addr >= e->addr && addr < e->addr + e->size) {
            touch_diag("MAP_EXTENT cursor idx=%d addr=0x%llx size=0x%zx prot=0x%x flags=0x%x mtype=%d free=%d "
                       "res=%d name=%s",
                       n, (unsigned long long)e->addr, e->size, e->prot, e->flags, e->mtype,
                       e->is_free ? 1 : 0, e->is_reserved ? 1 : 0, e->name);
            if (e->prev)
                touch_diag("MAP_EXTENT prev addr=0x%llx size=0x%zx prot=0x%x flags=0x%x free=%d res=%d name=%s",
                           (unsigned long long)e->prev->addr, e->prev->size, e->prev->prot, e->prev->flags,
                           e->prev->is_free ? 1 : 0, e->prev->is_reserved ? 1 : 0, e->prev->name);
            if (e->next)
                touch_diag("MAP_EXTENT next addr=0x%llx size=0x%zx prot=0x%x flags=0x%x free=%d res=%d name=%s",
                           (unsigned long long)e->next->addr, e->next->size, e->next->prot, e->next->flags,
                           e->next->is_free ? 1 : 0, e->next->is_reserved ? 1 : 0, e->next->name);
            return;
        }
    }
    touch_diag("MAP_EXTENT cursor addr=0x%llx not in any of %d extents", (unsigned long long)addr, n);
}

static bool is_half_tile(float v) {
    if (!isfinite(v) || fabsf(v) > 256.0f) return false;
    const float snapped = floorf(v) + 0.5f;
    return fabsf(v - snapped) < 0.08f;
}

// ---------------------------------------------------------------------------
// Tap resolution.  Mirrors ResolveTap() line for line.
// ---------------------------------------------------------------------------
// W3102: consume() must tell a deliberate "let the normal Circle confirm
// happen" (menu row already selected, dialogue safe zone, same map tile,
// cutscene lock) apart from a map tap whose cursor/view-projection data was
// unreadable or invalid.  Only the former may pulse Circle: on the iOS map a
// prot=0x2 cursor extent (2604: every map cursor read) must not turn into an
// immediate confirm.  Android conflates both in a false return -> CIRCLE.
typedef enum {
    TAP_RESOLVE_HANDLED = 0, // consumed here: teleport / jump / step
    TAP_RESOLVE_PASS_CIRCLE, // the normal Circle confirm is intended
    TAP_RESOLVE_REJECT       // drop the tap without any Circle
} TapResolution;

static TapResolution resolve_tap(const GuestAccess *guest, float gx, float gy, uint64_t t0) {
    diag_vm_extents_once(guest);
    // Branch A: Intermission root menu (7 rows on the left).
    uint64_t interm_vt = 0;
    uint32_t interm_sub = 0;
    if (guest_read(guest, OGMD_ADDR_INTERM_VTABLE, &interm_vt, sizeof(interm_vt)) &&
        interm_vt == OGMD_INTERM_VTABLE_SIG &&
        guest_read(guest, OGMD_ADDR_INTERM_SUBSTATE, &interm_sub, sizeof(interm_sub)) &&
        interm_sub == 0u) {
        const double dt = (double)(host_now_us() - t0) * 0.001;
        if (gx < 0.030f || gx > 0.270f) {
            touch_diag("INTERMISSION_MISS gx=%.3f gy=%.3f (outside column) dt=%.2fms", gx, gy, dt);
            return TAP_RESOLVE_PASS_CIRCLE;
        }
        const float y0 = 191.0f / 1080.0f;
        const float dy = 75.0f / 1080.0f;
        const int row = (int)floorf((gy - y0) / dy);
        if (row < 0 || row > 6) {
            touch_diag("INTERMISSION_MISS gx=%.3f gy=%.3f row=%d (outside rows) dt=%.2fms", gx, gy, row,
                       dt);
            return TAP_RESOLVE_PASS_CIRCLE;
        }
        int32_t cur = -1;
        if (!guest_read(guest, OGMD_ADDR_INTERM_ROW, &cur, sizeof(cur)) || cur < 0 || cur > 6) {
            touch_diag("INTERMISSION_ROW_READ_FAIL row=%d cur=%d dt=%.2fms", row, (int)cur, dt);
            return TAP_RESOLVE_PASS_CIRCLE;
        }
        if (cur == row) {
            touch_diag("INTERMISSION_CONFIRM row=%d dt=%.2fms", row, dt);
            return TAP_RESOLVE_PASS_CIRCLE; // already highlighted -> normal CIRCLE confirm
        }
        const int32_t pre = (row > 0) ? (row - 1) : 1;
        const uint32_t dir = (row > 0) ? OGMD_PAD_DOWN : OGMD_PAD_UP;
        if (guest_write(guest, OGMD_ADDR_INTERM_ROW, &pre, sizeof(pre))) {
            ogmd_ios_input_pulse_buttons(dir, 50);
            touch_diag("INTERMISSION_JUMP %d->%d dt=%.2fms", (int)cur, row, dt);
            return TAP_RESOLVE_HANDLED;
        }
        touch_diag("INTERMISSION_ROW_WRITE_FAIL row=%d cur=%d dt=%.2fms", row, (int)cur, dt);
        return TAP_RESOLVE_PASS_CIRCLE; // intermission open: never fall through to map teleport
    }

    // Branch B & C: tactical map command menus (empty tile 7 items / unit 3..5).
    uint64_t menu_obj = 0;
    if (guest_read(guest, OGMD_ADDR_TACT_MENU_ROOT, &menu_obj, sizeof(menu_obj)) &&
        menu_obj >= 0x20000000ULL && menu_obj < 0x80000000ULL && (menu_obj & 7ULL) == 0ULL) {
        uint64_t obj_head = 0;
        if (guest_read(guest, menu_obj, &obj_head, sizeof(obj_head))) {
            // Branch B: empty-tile 7-item COMMAND.
            uint32_t f120 = 0, f128 = 0;
            int32_t cur7 = -1;
            if (obj_head == 0ULL &&
                guest_read(guest, menu_obj + 0x128ULL, &f128, sizeof(f128)) && f128 == 1u &&
                guest_read(guest, menu_obj + 0x120ULL, &f120, sizeof(f120)) &&
                (f120 & 0xffu) == 1u &&
                guest_read(guest, menu_obj + 0x124ULL, &cur7, sizeof(cur7)) && cur7 >= 0 &&
                cur7 <= 6) {
                if (gx >= 0.735f && gx <= 0.955f) {
                    const float y0 = 128.0f / 1080.0f;
                    const float dy = 69.0f / 1080.0f;
                    const int row = (int)floorf((gy - y0) / dy);
                    if (row >= 0 && row <= 6) {
                        if (cur7 == row) {
                            touch_diag("CMD7_CONFIRM row=%d dt=%.2fms", row,
                                       (double)(host_now_us() - t0) * 0.001);
                            return TAP_RESOLVE_PASS_CIRCLE;
                        }
                        const int32_t pre = (row > 0) ? (row - 1) : 1;
                        const uint32_t dir = (row > 0) ? OGMD_PAD_DOWN : OGMD_PAD_UP;
                        if (guest_write(guest, menu_obj + 0x124ULL, &pre, sizeof(pre))) {
                            ogmd_ios_input_pulse_buttons(dir, 50);
                            touch_diag("CMD7_JUMP %d->%d dt=%.2fms", (int)cur7, row,
                                       (double)(host_now_us() - t0) * 0.001);
                            return TAP_RESOLVE_HANDLED;
                        }
                    }
                }
                touch_diag("CMD7_MISS gx=%.3f gy=%.3f cur=%d", gx, gy, (int)cur7);
                return TAP_RESOLVE_PASS_CIRCLE; // menu open: do not teleport the cursor behind the menu
            }

            // Branch C: unit COMMAND menu (3..5 items), short d-pad step queue.
            int32_t cur_u = -1;
            if (obj_head == OGMD_UNIT_MENU_VTABLE_SIG &&
                guest_read(guest, menu_obj + 0x6c28ULL, &cur_u, sizeof(cur_u)) && cur_u >= 0 &&
                cur_u <= 5) {
                if (gx >= 0.735f && gx <= 0.955f) {
                    const float y0 = 128.0f / 1080.0f;
                    const float dy = 69.0f / 1080.0f;
                    const int row = (int)floorf((gy - y0) / dy);
                    if (row >= 0 && row <= 5) {
                        if (cur_u == row) {
                            touch_diag("UNIT_CMD_CONFIRM row=%d dt=%.2fms", row,
                                       (double)(host_now_us() - t0) * 0.001);
                            return TAP_RESOLVE_PASS_CIRCLE;
                        }
                        const int delta = row - cur_u;
                        const int steps = delta > 0 ? delta : -delta;
                        if (steps >= 1 && steps <= 4) {
                            ogmd_ios_input_pulse_repeat(delta > 0 ? OGMD_PAD_DOWN : OGMD_PAD_UP,
                                                        steps, 32, 32);
                            touch_diag("UNIT_CMD_STEP %d->%d (steps=%d) dt=%.2fms", (int)cur_u,
                                       row, steps, (double)(host_now_us() - t0) * 0.001);
                            return TAP_RESOLVE_HANDLED;
                        }
                    }
                }
                touch_diag("UNIT_CMD_MISS gx=%.3f gy=%.3f cur=%d", gx, gy, (int)cur_u);
                return TAP_RESOLVE_PASS_CIRCLE; // unit menu open: do not teleport the cursor behind the menu
            }
        }
    }

    // Branch D: neutral tactical map -> 3D ground-plane ray intersect -> cursor.
    // Bottom dialogue-box safe zone: never intercept dialogue-advance taps.
    if (gy >= 0.72f) {
        touch_diag("MAP_SAFEZONE gy=%.3f >= 0.72 (dialogue advance)", gy);
        return TAP_RESOLVE_PASS_CIRCLE;
    }

    CursorPoint cursor;
    memset(&cursor, 0, sizeof(cursor));
    _Static_assert(OGMD_ADDR_MAP_CURSOR_Y == OGMD_ADDR_MAP_CURSOR_X + sizeof(float), "cursor Y");
    _Static_assert(OGMD_ADDR_MAP_CURSOR_Z == OGMD_ADDR_MAP_CURSOR_X + 2 * sizeof(float), "cursor Z");
    if (!guest_read(guest, OGMD_ADDR_MAP_CURSOR_X, &cursor, sizeof(cursor))) {
        touch_diag("MAP_CURSOR_READ_FAIL gx=%.3f gy=%.3f range: %s", gx, gy, g_gr_detail);
        diag_extent_for_cursor(guest, OGMD_ADDR_MAP_CURSOR_X);
        return TAP_RESOLVE_REJECT;
    }
    const float cx = cursor.x, cy = cursor.y, cz = cursor.z;
    if (!is_half_tile(cx) || !is_half_tile(cz) || !isfinite(cy) || fabsf(cy) > 128.0f) {
        touch_diag("MAP_CURSOR_HALF x=%.4f y=%.4f z=%.4f (not a half-tile)", cx, cy, cz);
        return TAP_RESOLVE_REJECT;
    }

    // Cutscene-lock detector: an in-map cutscene that snapped the cursor back to
    // the exact tile we teleported from within 2.5 s must get CIRCLE instead.
    static uint64_t last_tp_us = 0; // statics: mirrors Android, only root thread touches them
    static float last_from_x = 1e9f, last_from_z = 1e9f;
    if (last_tp_us != 0 && (t0 - last_tp_us) < 2500000ULL &&
        fabsf(cx - last_from_x) < 0.05f && fabsf(cz - last_from_z) < 0.05f) {
        last_tp_us = 0;
        touch_diag("MAP_CUTSCENE_LOCK (%.1f,%.1f) -> pass CIRCLE", cx, cz);
        return TAP_RESOLVE_PASS_CIRCLE;
    }

    float vp[16];
    if (!guest_read(guest, OGMD_ADDR_VIEW_PROJ, vp, sizeof(vp))) {
        touch_diag("MAP_VP_READ_FAIL gx=%.3f gy=%.3f", gx, gy);
        return TAP_RESOLVE_REJECT;
    }
    for (int i = 0; i < 16; ++i)
        if (!isfinite(vp[i])) {
            touch_diag("MAP_VP_NONFINITE i=%d gx=%.3f gy=%.3f", i, gx, gy);
            return TAP_RESOLVE_REJECT;
        }

    const float ndc_x = gx * 2.0f - 1.0f;
    const float ndc_y = 1.0f - gy * 2.0f;

    // Column-major VP: clip = col0*wx + col1*cy + col2*wz + col3.
    const float a00 = vp[0] - ndc_x * vp[3];
    const float a01 = vp[8] - ndc_x * vp[11];
    const float b0 = ndc_x * (vp[7] * cy + vp[15]) - (vp[4] * cy + vp[12]);

    const float a10 = vp[1] - ndc_y * vp[3];
    const float a11 = vp[9] - ndc_y * vp[11];
    const float b1 = ndc_y * (vp[7] * cy + vp[15]) - (vp[5] * cy + vp[13]);

    const float det = a00 * a11 - a01 * a10;
    if (fabsf(det) < 1e-4f) {
        touch_diag("MAP_VP_DET det=%.7g gx=%.3f gy=%.3f", det, gx, gy);
        return TAP_RESOLVE_REJECT;
    }

    const float wx = (b0 * a11 - a01 * b1) / det;
    const float wz = (a00 * b1 - b0 * a10) / det;
    const float cw = vp[3] * wx + vp[7] * cy + vp[11] * wz + vp[15];
    if (!isfinite(wx) || !isfinite(wz) || cw <= 1.0f || fabsf(wx) > 256.0f ||
        fabsf(wz) > 256.0f) {
        touch_diag("MAP_PROJECT_INVALID wx=%.3f wz=%.3f cw=%.3f gx=%.3f gy=%.3f", wx, wz, cw, gx, gy);
        return TAP_RESOLVE_REJECT;
    }

    const float tx = floorf(wx) + 0.5f;
    const float tz = floorf(wz) + 0.5f;

    // Tapping the tile where the cursor already sits -> CIRCLE (select/open menu).
    if (fabsf(tx - cx) < 0.15f && fabsf(tz - cz) < 0.15f) {
        touch_diag("MAP_SAME_TILE (%.1f,%.1f) -> pass CIRCLE dt=%.2fms", tx, tz,
                   (double)(host_now_us() - t0) * 0.001);
        return TAP_RESOLVE_PASS_CIRCLE;
    }

    // Both coordinates are committed at one guest input boundary; elevation stays.
    const CursorPoint replacement = {tx, cy, tz};
    if (guest_commit_cursor(guest, &cursor, &replacement)) {
        last_tp_us = t0;
        last_from_x = cx;
        last_from_z = cz;
        touch_diag("MAP_TELEPORT uv=(%.3f,%.3f) (%.1f,%.1f)->(%.1f,%.1f) dt=%.2fms", gx, gy, cx, cz,
                   tx, tz, (double)(host_now_us() - t0) * 0.001);
        return TAP_RESOLVE_HANDLED;
    }
    // Record changed before commit; discard the stale command rather than turn
    // it into an unrelated confirm on the current selection.
    touch_diag("MAP_CAS_FAIL (%.1f,%.1f)->(%.1f,%.1f) dt=%.2fms", cx, cz, tx, tz,
               (double)(host_now_us() - t0) * 0.001);
    if (g_gr_detail[0])
        touch_diag("MAP_CAS_RANGE_FAIL range: %s", g_gr_detail);
    return TAP_RESOLVE_HANDLED;
}

// Provisional iOS scene hint (see header): only report 1 while the guest memory
// shows one of the states the resolver itself can act on (intermission root
// menu, an open tactical command/unit menu, or a neutral map with a readable
// half-tile cursor and an invertible view-projection).  Title/black screens
// leave these fields zero-invalid.  The real Android-style draw-metric
// classifier (scene 2 battle / videos) is still a follow-up; while this hint
// is 0 the overlay stays out of the way and single taps fall back to CIRCLE.
void ogmd_direct_touch_observe_scene(GuestContext *context) {
    if (!context || context->process_ctx != context || !context->mem_base ||
        context->mem_size < 0x20000000ULL)
        return;
    if (pthread_mutex_lock(&context->vm_mutex) != 0) return;
    const GuestAccess guest = {context};
    int hint = 0;

    uint64_t interm_vt = 0;
    uint32_t interm_sub = 0;
    int32_t interm_row = -1;
    if (guest_read(&guest, OGMD_ADDR_INTERM_VTABLE, &interm_vt, sizeof(interm_vt)) &&
        interm_vt == OGMD_INTERM_VTABLE_SIG &&
        guest_read(&guest, OGMD_ADDR_INTERM_SUBSTATE, &interm_sub, sizeof(interm_sub)) &&
        interm_sub == 0u &&
        guest_read(&guest, OGMD_ADDR_INTERM_ROW, &interm_row, sizeof(interm_row)) &&
        interm_row >= 0 && interm_row <= 6) {
        hint = 1;
    }

    if (!hint) {
        uint64_t menu_obj = 0;
        if (guest_read(&guest, OGMD_ADDR_TACT_MENU_ROOT, &menu_obj, sizeof(menu_obj)) &&
            menu_obj >= 0x20000000ULL && menu_obj < 0x80000000ULL && (menu_obj & 7ULL) == 0ULL) {
            uint64_t obj_head = 0;
            if (guest_read(&guest, menu_obj, &obj_head, sizeof(obj_head))) {
                int32_t cur = -1;
                if (obj_head == 0ULL) {
                    uint32_t f120 = 0, f128 = 0;
                    if (guest_read(&guest, menu_obj + 0x120ULL, &f120, sizeof(f120)) &&
                        (f120 & 0xffu) == 1u &&
                        guest_read(&guest, menu_obj + 0x128ULL, &f128, sizeof(f128)) &&
                        f128 == 1u &&
                        guest_read(&guest, menu_obj + 0x124ULL, &cur, sizeof(cur)) && cur >= 0 &&
                        cur <= 6)
                        hint = 1;
                } else if (obj_head == OGMD_UNIT_MENU_VTABLE_SIG &&
                           guest_read(&guest, menu_obj + 0x6c28ULL, &cur, sizeof(cur)) &&
                           cur >= 0 && cur <= 5) {
                    hint = 1;
                }
            }
        }
    }

    if (!hint) {
        CursorPoint cursor;
        float vp[16];
        memset(&cursor, 0, sizeof(cursor));
        if (guest_read(&guest, OGMD_ADDR_MAP_CURSOR_X, &cursor, sizeof(cursor)) &&
            is_half_tile(cursor.x) && is_half_tile(cursor.z) && isfinite(cursor.y) &&
            fabsf(cursor.y) <= 128.0f &&
            guest_read(&guest, OGMD_ADDR_VIEW_PROJ, vp, sizeof(vp))) {
            bool finite = true;
            for (int i = 0; i < 16; ++i)
                if (!isfinite(vp[i])) finite = false;
            if (finite) {
                const float det = vp[0] * vp[9] - vp[1] * vp[8];
                if (fabsf(det) >= 1e-4f) hint = 1;
            }
        }
    }

    atomic_store_explicit(&g_scene_hint, hint, memory_order_relaxed);
    pthread_mutex_unlock(&context->vm_mutex);
}

void ogmd_direct_touch_consume(GuestContext *context, uint64_t now_us) {
    // The root process owns gameplay; worker pad polls must not mutate the cursor.
    if (!context || context->process_ctx != context) {
        if (atomic_load_explicit(&g_has_tap, memory_order_acquire))
            touch_diag("consume reject=not_root");
        return;
    }
    if (!atomic_load_explicit(&g_has_tap, memory_order_acquire)) return;

    pthread_mutex_lock(&g_taps_mutex);
    if (g_tap_count == 0) {
        pthread_mutex_unlock(&g_taps_mutex);
        return;
    }
    const PendingTap tap = g_taps[g_tap_first];
    g_tap_first = (g_tap_first + 1) % OGMD_TAP_QUEUE;
    --g_tap_count;
    atomic_store_explicit(&g_has_tap, g_tap_count != 0, memory_order_release);
    pthread_mutex_unlock(&g_taps_mutex);

    const double age_ms = (double)(now_us - tap.at_us) * 0.001;
    if (atomic_load_explicit(&g_suppressed, memory_order_acquire)) {
        touch_diag("consume reject=suppressed gx=%.4f gy=%.4f age=%.2fms", tap.gx, tap.gy, age_ms);
        return;
    }
    if (host_background()) {
        touch_diag("consume reject=background gx=%.4f gy=%.4f", tap.gx, tap.gy);
        return;
    }
    if (!host_surface_fresh()) {
        touch_diag("consume reject=surface_stale gx=%.4f gy=%.4f", tap.gx, tap.gy);
        return;
    }
    if (!context->mem_base) {
        touch_diag("consume reject=no_guest_memory gx=%.4f gy=%.4f", tap.gx, tap.gy);
        return;
    }
    if (now_us < tap.at_us) {
        touch_diag("consume reject=time_went_back age=%.2fms", age_ms);
        return;
    }
    if (now_us - tap.at_us > OGMD_TAP_FRESH_US) {
        touch_diag("consume reject=expired age=%.2fms gx=%.4f gy=%.4f", age_ms, tap.gx, tap.gy);
        return;
    }
    if (host_scene_state() != 1) {
        touch_diag("consume reject=scene=%d gx=%.4f gy=%.4f", host_scene_state(), tap.gx, tap.gy);
        return;
    }
    {
        OgmdPresentedViewport current;
        uint64_t revision = 0;
        memset(&current, 0, sizeof(current));
        (void)host_read_presented(&current, &revision);
        if (tap.viewport_revision != revision) {
            touch_diag("consume reject=revision tap=%llu now=%llu gx=%.4f gy=%.4f",
                       (unsigned long long)tap.viewport_revision, (unsigned long long)revision, tap.gx, tap.gy);
            return;
        }
    }

    if (pthread_mutex_lock(&context->vm_mutex) != 0) {
        touch_diag("consume reject=vm_mutex gx=%.4f gy=%.4f", tap.gx, tap.gy);
        return;
    }
    const GuestAccess guest = {context};
    const TapResolution resolution = resolve_tap(&guest, tap.gx, tap.gy, now_us);
    // W3102: a map tap whose cursor/projection could not be resolved (2604:
    // every cursor read was rejected by prot=0x2) is dropped without Circle.
    // Only the deliberate pass-Circle outcomes keep the normal confirm pulse.
    if (resolution == TAP_RESOLVE_PASS_CIRCLE)
        ogmd_ios_input_pulse_buttons(OGMD_PAD_CIRCLE, 110);
    pthread_mutex_unlock(&context->vm_mutex);
    const char *outcome = resolution == TAP_RESOLVE_HANDLED ? "handled"
                          : resolution == TAP_RESOLVE_PASS_CIRCLE ? "fallback CIRCLE(110ms)"
                                                                  : "reject(no Circle)";
    touch_diag("consume %s gx=%.4f gy=%.4f age=%.2fms", outcome, tap.gx, tap.gy, age_ms);
}

bool ogmd_direct_touch_on_tap(float norm_x, float norm_y, int win_w, int win_h) {
    // Preserve the original HUD safe zone before unprojecting the actual blit.
    if (!isfinite(norm_x) || !isfinite(norm_y) || norm_x < 0.025f || norm_x > 0.945f ||
        norm_y < 0.065f || norm_y > 0.915f) {
        touch_diag("direct_on_tap reject=safe_zone norm=(%.3f,%.3f) win=%dx%d", norm_x, norm_y, win_w, win_h);
        return false;
    }
    if (host_scene_state() != 1) {
        touch_diag("direct_on_tap reject=scene=%d norm=(%.3f,%.3f)", host_scene_state(), norm_x, norm_y);
        return false;
    }
    if (atomic_load_explicit(&g_suppressed, memory_order_acquire)) {
        touch_diag("direct_on_tap reject=suppressed norm=(%.3f,%.3f)", norm_x, norm_y);
        return false;
    }
    if (host_background()) {
        touch_diag("direct_on_tap reject=background norm=(%.3f,%.3f)", norm_x, norm_y);
        return false;
    }
    if (!host_surface_fresh()) {
        touch_diag("direct_on_tap reject=surface_stale norm=(%.3f,%.3f)", norm_x, norm_y);
        return false;
    }
    OgmdPresentedViewport presented;
    uint64_t revision = 0;
    memset(&presented, 0, sizeof(presented));
    if (!host_read_presented(&presented, &revision)) {
        touch_diag("direct_on_tap reject=no_viewport norm=(%.3f,%.3f)", norm_x, norm_y);
        return false;
    }

    float gx = 0, gy = 0;
    if (!ogmd_viewport_unproject(&presented, norm_x, norm_y, win_w, win_h, &gx, &gy)) {
        touch_diag("direct_on_tap reject=unproject norm=(%.3f,%.3f) win=%dx%d vp=(%d,%d,%d,%d %dx%d)",
                   norm_x, norm_y, win_w, win_h, presented.left, presented.top, presented.right,
                   presented.bottom, presented.width, presented.height);
        return false;
    }

    pthread_mutex_lock(&g_taps_mutex);
    if (atomic_load_explicit(&g_suppressed, memory_order_acquire) || host_background() ||
        !host_surface_fresh()) {
        pthread_mutex_unlock(&g_taps_mutex);
        touch_diag("direct_on_tap reject=state_changed gx=%.4f gy=%.4f", gx, gy);
        return false;
    }
    if (g_tap_count == OGMD_TAP_QUEUE) {
        // Never turn a saturated direct tap into a confirm.
        pthread_mutex_unlock(&g_taps_mutex);
        touch_diag("direct_on_tap queue_full -> dropped(consumed) gx=%.4f gy=%.4f", gx, gy);
        return true;
    }
    PendingTap tap;
    tap.gx = gx;
    tap.gy = gy;
    tap.at_us = host_now_us();
    tap.viewport_revision = revision;
    g_taps[(g_tap_first + g_tap_count++) % OGMD_TAP_QUEUE] = tap;
    atomic_store_explicit(&g_has_tap, true, memory_order_release);
    pthread_mutex_unlock(&g_taps_mutex);
    touch_diag("direct_on_tap queued gx=%.4f gy=%.4f rev=%llu", gx, gy, (unsigned long long)revision);
    return true;
}
