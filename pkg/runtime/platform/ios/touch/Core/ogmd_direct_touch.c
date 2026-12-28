// SPDX-License-Identifier: GPL-2.0-or-later
//
// iOS port of android/native/aot_direct_touch.cpp (CUSA04712, app 01.01).
#if defined(_MSC_VER)
#define _CRT_SECURE_NO_WARNINGS 1
#endif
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

// W3227: pending engine-state map direct-touch target.  resolve_tap() runs on
// the root guest thread under vm_mutex and stashes the planned cell here;
// ogmd_direct_touch_consume() commits it (guest SetCursor call) after
// releasing vm_mutex.  No other thread reads these fields.
static OgmdMapCell g_map_direct_cell;
static uint64_t g_map_direct_mlr = 0;
static bool g_map_direct_pending = false;
// W3284: the validated plan snapshot is kept until consume() has committed the
// cell; the auto-confirm then compares later landing reads against this map
// identity/geometry.  Root-thread only, like the pending target above.
static OgmdMapDirectState g_map_direct_plan_state;

// W3251: snapshot of the last root-thread read_state() result, published for
// the UIKit sample callback.  The overlay checks this before suppressing the
// colour classifier: only a ready engine-state chain may turn MAP_DIRECT taps
// into direct-only.  When the chain is unavailable (e.g. reason=b_*) the
// classifier's already-computed MOVE/CONFIRM is allowed to run unchanged.
static _Atomic int g_map_engine_ready = 0;
static _Atomic(const char *) g_map_engine_reason = NULL;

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

// W3284: pending automatic Circle after a committed map-direct move.  All
// fields are guarded by g_taps_mutex; the plan snapshot is large but the state
// changes only on the root pad-read thread (plus cancellation from the main
// thread).  g_map_confirm_epoch detects a cancellation that races the guest
// SetCursor call: consume() only arms the wait if no cancel happened since it
// popped the tap.
typedef struct MapDirectConfirm {
    bool active;
    OgmdMapCell cell;
    uint64_t commit_us;
    uint64_t first_arrival_us;
    uint32_t arrival_polls; // >= 1 once the planned cell centre was observed
    OgmdMapDirectState expected;
} MapDirectConfirm;

static MapDirectConfirm g_map_confirm;
static uint64_t g_map_confirm_epoch = 0;

static void map_confirm_cancel_locked(const char *reason, uint64_t now_us) {
    g_map_confirm_epoch++;
    if (!g_map_confirm.active) return;
    const uint64_t commit_us = g_map_confirm.commit_us;
    g_map_confirm.active = false;
    g_map_confirm.arrival_polls = 0;
    if (reason != NULL) {
        const double elapsed_ms =
            now_us >= commit_us ? (double)(now_us - commit_us) * 0.001 : 0.0;
        touch_diag("MAP_DIRECT confirm cancel reason=%s elapsed_ms=%.2f", reason, elapsed_ms);
    }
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
    g_map_direct_pending = false;
    g_map_direct_mlr = 0;
    memset(&g_map_direct_plan_state, 0, sizeof(g_map_direct_plan_state));
    memset(&g_map_confirm, 0, sizeof(g_map_confirm));
    g_map_confirm_epoch++;
    atomic_store_explicit(&g_map_engine_ready, 0, memory_order_relaxed);
    atomic_store_explicit(&g_map_engine_reason, "unobserved", memory_order_relaxed);
    atomic_store_explicit(&g_has_tap, false, memory_order_release);
    atomic_store_explicit(&g_suppressed, false, memory_order_release);
    atomic_store_explicit(&g_scene_hint, 0, memory_order_relaxed);
    pthread_mutex_unlock(&g_taps_mutex);
}

int ogmd_direct_touch_scene_hint(void) {
    return atomic_load_explicit(&g_scene_hint, memory_order_relaxed);
}

static void map_engine_publish(bool ok, const char *reason) {
    atomic_store_explicit(&g_map_engine_ready, ok ? 1 : 0, memory_order_relaxed);
    atomic_store_explicit(&g_map_engine_reason, reason ? reason : "unknown", memory_order_relaxed);
}

bool ogmd_direct_touch_map_engine_ready(void) {
    return atomic_load_explicit(&g_map_engine_ready, memory_order_relaxed) != 0;
}

const char *ogmd_direct_touch_map_engine_reason(void) {
    const char *reason = atomic_load_explicit(&g_map_engine_reason, memory_order_relaxed);
    return reason ? reason : "unobserved";
}

void ogmd_direct_touch_cancel_pending(void) {
    pthread_mutex_lock(&g_taps_mutex);
    g_tap_first = 0;
    g_tap_count = 0;
    atomic_store_explicit(&g_has_tap, false, memory_order_release);
    map_confirm_cancel_locked("cancel_pending", host_now_us());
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
    bool *writeonly_direct_read; // map-state reader only; NULL everywhere else
} GuestAccess;

// W3093 diagnostics: why the last guest_range() returned NULL.  resolve_tap()
// runs on the root guest thread under vm_mutex, so plain statics are enough.
// The detail is printed once per tap with MAP_CURSOR_READ_FAIL (not per read).
static char g_gr_detail[400];

// W3256: the game's SceLibcParam malloc replacement maps its 2 GB "Global Heap"
// as direct_mem with CPU_WRITE only (prot=0x2).  The arena, operator new and the
// map-logic objects allocated from it are live, but a guest PROT_READ request
// fails the bookkeeping check.  Only map-state reads may cross that protection
// bit, and only for a non-free/non-reserved "direct_mem" extent whose exact
// protection is PROT_WRITE.  The host arena itself is RW; this changes no guest
// mapping or protection and grants no write access.  Cursor/CAS reads and all
// guest_write callers keep the strict gate below.
static bool writeonly_direct_map_read_allowed(const GuestVMExtent *extent, int prot) {
    return prot == PROT_READ && extent->prot == PROT_WRITE &&
           strcmp(extent->name, "direct_mem") == 0;
}

// Returns a host pointer for [addr, addr+len) only when the range is inside one
// tracked mapping (or the initial heap) with the requested protection and every
// touched host page is resident.  Never faults in a page.  `map_state_read`
// enables only the narrow write-only direct_mem exception described above.
static uint8_t *guest_range_impl(const GuestContext *ctx, uint64_t addr, size_t len, int prot,
                                 bool map_state_read, bool *used_writeonly_direct) {
    if (used_writeonly_direct) *used_writeonly_direct = false;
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
        if ((extent->prot & prot) != prot &&
            !(map_state_read && writeonly_direct_map_read_allowed(extent, prot))) {
            snprintf(g_gr_detail, sizeof(g_gr_detail),
                     "prot addr=0x%llx len=%zu want=0x%x ext=0x%llx ext_size=0x%zx ext_prot=0x%x flags=0x%x "
                     "name=%s",
                     (unsigned long long)addr, len, prot, (unsigned long long)extent->addr, extent->size,
                     extent->prot, extent->flags, extent->name);
            return NULL;
        }
        if ((extent->prot & prot) != prot && used_writeonly_direct)
            *used_writeonly_direct = true;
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
#if defined(__APPLE__)
    const int mc = mincore((void *)page_start, pages * (size_t)page_size, (char *)residence);
#else
    const int mc = mincore((void *)page_start, pages * (size_t)page_size, residence);
#endif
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

static uint8_t *guest_range(const GuestContext *ctx, uint64_t addr, size_t len, int prot) {
    return guest_range_impl(ctx, addr, len, prot, false, NULL);
}

static bool guest_read(const GuestAccess *guest, uint64_t addr, void *out, size_t len) {
    uint8_t *src = guest_range(guest->context, addr, len, PROT_READ);
    if (!src) return false;
    memcpy(out, src, len);
    return true;
}

// W3256: read-state-only read.  The exception is confined to this function;
// every other guest_read() caller still uses the strict guest_range() above.
static bool guest_read_map_state(GuestAccess *guest, uint64_t addr, void *out, size_t len) {
    bool used = false;
    uint8_t *src = guest_range_impl(guest->context, addr, len, PROT_READ, true, &used);
    if (!src) return false;
    if (used && guest->writeonly_direct_read) *guest->writeonly_direct_read = true;
    memcpy(out, src, len);
    return true;
}

static bool guest_write(const GuestAccess *guest, uint64_t addr, const void *value, size_t len) {
    uint8_t *dst = guest_range(guest->context, addr, len, PROT_READ | PROT_WRITE);
    if (!dst) return false;
    memcpy(dst, value, len);
    return true;
}

// ---------------------------------------------------------------------------
// W3227/W3284: engine-state map direct touch (default on).
// ---------------------------------------------------------------------------

bool ogmd_map_direct_enabled(const char *env_value) {
    // W3284: default ON; only the exact value "0" restores the old pixel path.
    // "1" (the r018 diagnostic file) and every other value stay enabled.
    return env_value == NULL || strcmp(env_value, "0") != 0;
}

static bool map_direct_feature_on(void) {
    return ogmd_map_direct_enabled(getenv("PS4_GNM_TOUCH_MAP_DIRECT"));
}

// PS4 01.01 map-state addresses/values established by the read-only R3/R4
// analyses (W3197/W3202/W3223).  They are validated at read time; a mismatch
// fails the plan closed instead of dereferencing a guessed object.
enum {
    OGMD_ADDR_MAP_ROOT_HOLDER = 0x00fa4130, // P = *(u64*)P, then B = *(u64*)(P+0x8038)
    OGMD_MAP_R_VTABLE = 0x00e5d690,
    OGMD_ADDR_MAP_CURSOR_FIELDS = 0x01037b320, // legacy Android cursor (kept, unused below)
    // W3272: real map camera chain: P -> Rm=*(P+0x8030) -> C=*(Rm+0x20).
    // The old 0x01047090/0x01046fa0 addresses are per-draw cache slots and
    // are intentionally not referenced anywhere in the touch code now.
    OGMD_ADDR_MAP_RM_OFFSET = 0x8030,
    OGMD_ADDR_MAP_C_OFFSET = 0x20,
    OGMD_ADDR_MAP_C_WORLD_OFFSET = 0x100,
    OGMD_ADDR_MAP_C_PROJ_OFFSET = 0x190,
    OGMD_ADDR_MAP_C_VP_OFFSET = 0x1d0,
    OGMD_ADDR_MAP_C_NEAR_OFFSET = 0x218,
    OGMD_ADDR_MAP_C_FAR_OFFSET = 0x21c,
    OGMD_ADDR_MAP_C_VP_SNAP_OFFSET = 0x2b0,
    OGMD_ADDR_MAP_C_ASPECT_OFFSET = 0x220, // W3271 optional PCamera probe
    OGMD_ADDR_MAP_C_FOV_OFFSET = 0x224,
};

// W3272: source VP and PCamera snapshot should be a same-frame copy.  Retry
// once if a read raced the map camera setup, then fail closed; never mix a
// source matrix with a snapshot from another camera update.
#define OGMD_MAP_VP_MATCH_EPS 1e-5f

static float map_vp_max_rel_diff(const float a[16], const float b[16]) {
    float worst = 0.0f;
    for (int i = 0; i < 16; ++i) {
        const float d = fabsf(a[i] - b[i]);
        float scale = fmaxf(fabsf(a[i]), fabsf(b[i]));
        if (scale < 1.0f) scale = 1.0f;
        const float rel = d / scale;
        if (rel > worst) worst = rel;
    }
    return worst;
}

// W3271 §4.2: PCameraPerspective projection (C+0x190) has the build shape
// [Fx 0 0 0; 0 Fy 0 0; cx cy cz -1; 0 0 cw 0].  The combined row-major VP
// (C+0x1d0 / C+0x2b0) does not: only projection gets this structural gate.
static bool map_projection_shape_ok(const float p[16], float near_plane, float far_plane) {
    static const int zero_idx[] = {1, 2, 3, 4, 6, 7, 12, 13, 15};
    const float eps = 1e-5f;
    if (!(near_plane > 0.0f) || !(far_plane > near_plane)) return false;
    if (!(p[0] > 0.0f) || !(p[5] > 0.0f)) return false;
    if (!(p[10] < 0.0f) || !(p[14] < 0.0f)) return false;
    if (fabsf(p[11] + 1.0f) > eps) return false;
    for (size_t i = 0; i < sizeof(zero_idx) / sizeof(zero_idx[0]); ++i)
        if (fabsf(p[zero_idx[i]]) > eps) return false;
    return true;
}

// W3272: minimal same-chain camera read used by the flag-OFF legacy colour
// path and the provisional scene hint.  It uses the same map-state read
// validation, never the old per-draw cache slots.
static bool map_read_camera_source(GuestContext *context, uint64_t p, uint64_t *rm_out,
                                   uint64_t *c_out, float vp[16]) {
    if (context == NULL || context->mem_base == NULL || p == 0) return false;
    bool relaxed = false;
    GuestAccess guest = {context, &relaxed};
    uint64_t rm = 0, cam = 0;
    if (!guest_read_map_state(&guest, p + OGMD_ADDR_MAP_RM_OFFSET, &rm, sizeof(rm)) || rm == 0 ||
        (rm & 7ULL) != 0ULL)
        return false;
    if (!guest_read_map_state(&guest, rm + OGMD_ADDR_MAP_C_OFFSET, &cam, sizeof(cam)) || cam == 0 ||
        (cam & 15ULL) != 0ULL)
        return false;
    if (!guest_read_map_state(&guest, cam + OGMD_ADDR_MAP_C_VP_OFFSET, vp, 16 * sizeof(float)))
        return false;
    // The legacy colour path uses a synthetic 3-term diagonal fixture in the
    // host tests; its raycast has its own ground-plane determinant.  Only
    // finite values are required here.  The new map-state path applies the
    // full generic 4x4 non-singularity gate separately.
    if (!ogmd_map_floats_finite(vp, 16)) return false;
    if (rm_out) *rm_out = rm;
    if (c_out) *c_out = cam;
    return true;
}

// W3251: record a read failure with the guest_range explanation.  The two
// helpers keep the legacy coarse `error` strings (so old call sites and tests
// remain meaningful) while `reason` now separates the cases that used to
// collapse into error="b": p_read_fail / p_zero / b_read_fail / b_zero.
static bool map_state_fail(OgmdMapDirectState *out, const char *error, const char *reason) {
    out->error = error;
    out->reason = reason;
    return false;
}

static bool map_state_fail_read(OgmdMapDirectState *out, const char *error, const char *reason,
                                uint64_t addr) {
    out->error = error;
    out->reason = reason;
    out->failed_addr = addr;
    snprintf(out->range_detail, sizeof(out->range_detail), "%s", g_gr_detail);
    return false;
}

// W3284: read and validate the map logic/geometry/cursor chain.  This is the
// first phase of ogmd_map_direct_read_state() and is shared with the
// post-SetCursor arrival check, which must keep working while the camera is
// updating and the VP snapshot is transiently inconsistent (r018 logs).
static bool map_direct_read_anchor(GuestAccess *guest, OgmdMapDirectState *out) {
    uint64_t p = 0, b = 0, w = 0, q = 0, mlr = 0, r = 0;
    if (!guest_read_map_state(guest, OGMD_ADDR_MAP_ROOT_HOLDER, &p, sizeof(p))) {
        return map_state_fail_read(out, "p", "p_read_fail", OGMD_ADDR_MAP_ROOT_HOLDER);
    }
    out->p = p;
    if (p == 0) return map_state_fail(out, "p", "p_zero");
    const uint64_t b_addr = p + 0x8038ULL;
    out->p_b_addr = b_addr;
    if (!guest_read_map_state(guest, b_addr, &b, sizeof(b))) {
        return map_state_fail_read(out, "b", "b_read_fail", b_addr);
    }
    out->b = b;
    if (b == 0) return map_state_fail(out, "b", "b_zero");
    if (!guest_read_map_state(guest, b + 0x678ULL, &w, sizeof(w))) {
        return map_state_fail_read(out, "w", "w_read_fail", b + 0x678ULL);
    }
    out->w = w;
    if (w == 0) return map_state_fail(out, "w", "w_zero");
    if (!guest_read_map_state(guest, w + 0x10ULL, &q, sizeof(q))) {
        return map_state_fail_read(out, "q", "q_read_fail", w + 0x10ULL);
    }
    out->q = q;
    if (q == 0) return map_state_fail(out, "q", "q_zero");
    mlr = q + 0x1700ULL;
    out->mlr = mlr;
    if (!guest_read_map_state(guest, mlr, &r, sizeof(r))) {
        return map_state_fail_read(out, "r", "r_read_fail", mlr);
    }
    out->r = r;
    if (r == 0) return map_state_fail(out, "r", "r_zero");
    if (r != b + 0x5e0ULL) return map_state_fail(out, "r_mismatch", "r_mismatch");
    uint32_t vtable = 0;
    if (!guest_read_map_state(guest, r, &vtable, sizeof(vtable))) {
        return map_state_fail_read(out, "r_vtable_read", "r_vtable_read", r);
    }
    out->r_vtable = vtable;
    if (vtable != (uint32_t)OGMD_MAP_R_VTABLE)
        return map_state_fail(out, "r_vtable", "r_vtable");
    uint64_t backlink = 0;
    if (!guest_read_map_state(guest, r + 8ULL, &backlink, sizeof(backlink))) {
        return map_state_fail_read(out, "r_backlink", "r_backlink_read", r + 8ULL);
    }
    if (backlink != b) return map_state_fail(out, "r_backlink", "r_backlink");
    uint64_t visual = 0, h = 0;
    if (!guest_read_map_state(guest, b + 0x8b50ULL, &visual, sizeof(visual))) {
        return map_state_fail_read(out, "visual", "visual_read", b + 0x8b50ULL);
    }
    out->visual = visual;
    if (visual == 0) return map_state_fail(out, "visual", "visual_zero");
    if (!guest_read_map_state(guest, visual + 0x1e0ULL, &h, sizeof(h))) {
        return map_state_fail_read(out, "h", "h_read", visual + 0x1e0ULL);
    }
    out->geometry_obj = h;
    if (h == 0) return map_state_fail(out, "h", "h_zero");

    OgmdMapGeometry g;
    memset(&g, 0, sizeof(g));
    if (!guest_read_map_state(guest, h + 0xe8ULL, &g.width, sizeof(g.width)) ||
        !guest_read_map_state(guest, h + 0xecULL, &g.height, sizeof(g.height)) ||
        !guest_read_map_state(guest, h + 0x310ULL, &g.min_x, sizeof(g.min_x)) ||
        !guest_read_map_state(guest, h + 0x314ULL, &g.min_y, sizeof(g.min_y)) ||
        !guest_read_map_state(guest, h + 0x318ULL, &g.max_x, sizeof(g.max_x)) ||
        !guest_read_map_state(guest, h + 0x31cULL, &g.max_y, sizeof(g.max_y)) ||
        !guest_read_map_state(guest, h + 0x320ULL, &g.origin_x, sizeof(g.origin_x)) ||
        !guest_read_map_state(guest, h + 0x324ULL, &g.origin_z, sizeof(g.origin_z))) {
        return map_state_fail_read(out, "geometry_read", "geometry_read", h);
    }
    out->geometry = g;
    if (!ogmd_map_geometry_valid(&g)) return map_state_fail(out, "geometry_invalid", "geometry_invalid");
    // W3260: H+0x300 is the per-cell array.  _fn_0x32ef80 indexes it as
    // (row * width + col) * 0x1c0 and _fn_0x4be980 returns the average of the
    // four corner heights at +0x14/+0x24/+0x34/+0x44 when byte +0xa0 has bit
    // 0x10.  This is the grid->world elevation source (R+0x68 / _fn_0x35c500),
    // unlike B+0x385c4 which is only the last cursor's elevation.
    uint64_t cell_table = 0;
    if (!guest_read_map_state(guest, h + 0x300ULL, &cell_table, sizeof(cell_table))) {
        return map_state_fail_read(out, "cell_table_read", "cell_table_read", h + 0x300ULL);
    }
    out->cell_table = cell_table;

    float plane_y = 0.0f, cursor_x = 0.0f, cursor_z = 0.0f;
    if (!guest_read_map_state(guest, b + 0x385c4ULL, &plane_y, sizeof(plane_y))) {
        return map_state_fail_read(out, "plane_read", "plane_read", b + 0x385c4ULL);
    }
    out->plane_y = plane_y;
    if (!isfinite(plane_y) || fabsf(plane_y) > 128.0f)
        return map_state_fail(out, "plane_invalid", "plane_invalid");
    (void)guest_read_map_state(guest, b + 0x385c0ULL, &cursor_x, sizeof(cursor_x));
    (void)guest_read_map_state(guest, b + 0x385c8ULL, &cursor_z, sizeof(cursor_z));
    out->cursor_x = cursor_x;
    out->cursor_z = cursor_z;
    return true;
}

bool ogmd_map_direct_read_state(GuestContext *context, OgmdMapDirectState *out) {
    if (out == NULL) return false;
    memset(out, 0, sizeof(*out));
    out->error = "null_context";
    out->reason = "null_context";
    if (context == NULL || context->mem_base == NULL)
        return map_state_fail(out, "null_context", context == NULL ? "null_context" : "no_mem_base");
    GuestAccess guest = {context, &out->writeonly_direct_read};
    if (!map_direct_read_anchor(&guest, out)) return false;
    const uint64_t p = out->p;

    // W3272: the real camera chain (W3267): P -> Rm=*(P+0x8030) ->
    // C=*(Rm+0x20); source VP= C+0x1d0, PCamera snapshot C+0x2b0 (the
    // authoritative screen VP per W3271 after both are verified stable and
    // equal), projection C+0x190, world C+0x100, near/far C+0x218/+21c.
    // The old 0x01047090 / 0x01046fa0 draw-cache slots are never read here.
    float vp[16], vp_snap[16], prev_src[16], prev_snap[16], proj[16], world_m[16];
    uint64_t rm = 0, cam = 0;
    float near_plane = 0.0f, far_plane = 0.0f;
    int stable_pairs = 0;
    bool saw_mismatch = false;
    // W3271: source C+0x1d0 and the PCamera snapshot C+0x2b0 must match and
    // both pairs must be unchanged across two consecutive reads.  The screen
    // uses the snapshot, so out->view_proj is C+0x2b0 (equal to source when
    // accepted).  Retry a few times to pass a camera-update window; otherwise
    // fail closed and never mix matrices from different frames.
    for (int attempt = 0; attempt < 5 && stable_pairs < 2; ++attempt) {
        if (!guest_read_map_state(&guest, p + OGMD_ADDR_MAP_RM_OFFSET, &rm, sizeof(rm))) {
            return map_state_fail_read(out, "camera_rm_read", "camera_rm_read",
                                       p + OGMD_ADDR_MAP_RM_OFFSET);
        }
        out->rm = rm;
        if (rm == 0) return map_state_fail(out, "camera_rm", "rm_zero");
        if ((rm & 7ULL) != 0ULL) return map_state_fail(out, "camera_rm", "rm_unaligned");
        if (!guest_read_map_state(&guest, rm + OGMD_ADDR_MAP_C_OFFSET, &cam, sizeof(cam))) {
            return map_state_fail_read(out, "camera_c_read", "camera_c_read",
                                       rm + OGMD_ADDR_MAP_C_OFFSET);
        }
        out->camera = cam;
        if (cam == 0) return map_state_fail(out, "camera_c", "c_zero");
        if ((cam & 15ULL) != 0ULL) return map_state_fail(out, "camera_c", "c_unaligned");
        if (!guest_read_map_state(&guest, cam + OGMD_ADDR_MAP_C_VP_OFFSET, vp, sizeof(vp))) {
            return map_state_fail_read(out, "vp_read", "vp_read", cam + OGMD_ADDR_MAP_C_VP_OFFSET);
        }
        if (!guest_read_map_state(&guest, cam + OGMD_ADDR_MAP_C_VP_SNAP_OFFSET, vp_snap,
                                  sizeof(vp_snap))) {
            return map_state_fail_read(out, "vp_snapshot_read", "vp_snapshot_read",
                                       cam + OGMD_ADDR_MAP_C_VP_SNAP_OFFSET);
        }
        memcpy(out->view_proj_source, vp, sizeof(vp));
        memcpy(out->view_proj, vp_snap, sizeof(vp_snap));
        out->vp_max_diff = map_vp_max_rel_diff(vp, vp_snap);
        if (!ogmd_map_floats_finite(vp, 16))
            return map_state_fail(out, "vp_nonfinite", "vp_nonfinite");
        if (!ogmd_map_floats_finite(vp_snap, 16))
            return map_state_fail(out, "vp_snapshot_nonfinite", "vp_snapshot_nonfinite");
        if (out->vp_max_diff > OGMD_MAP_VP_MATCH_EPS) {
            saw_mismatch = true;
            stable_pairs = 0;
            continue;
        }
        if (stable_pairs == 1 &&
            map_vp_max_rel_diff(prev_src, vp) <= OGMD_MAP_VP_MATCH_EPS &&
            map_vp_max_rel_diff(prev_snap, vp_snap) <= OGMD_MAP_VP_MATCH_EPS) {
            stable_pairs = 2;
            break;
        }
        memcpy(prev_src, vp, sizeof(prev_src));
        memcpy(prev_snap, vp_snap, sizeof(prev_snap));
        stable_pairs = 1;
    }
    if (stable_pairs < 2) {
        return map_state_fail(out, "vp_snapshot",
                              saw_mismatch ? "vp_snapshot_mismatch" : "vp_snapshot_unstable");
    }
    out->vp_snapshot_match = true;
    // W3271: screen-visible camera is the verified PCamera snapshot C+0x2b0.
    // It equals source C+0x1d0 here, so ogmd_map_project_content() and
    // ogmd_map_raycast_content_w() keep their row-major/row-vector indexing.
    if (!ogmd_map_view_proj_plausible(out->view_proj))
        return map_state_fail(out, "vp_implausible", "vp_implausible");

    if (!guest_read_map_state(&guest, cam + OGMD_ADDR_MAP_C_PROJ_OFFSET, proj, sizeof(proj))) {
        return map_state_fail_read(out, "proj_read", "proj_read", cam + OGMD_ADDR_MAP_C_PROJ_OFFSET);
    }
    if (!guest_read_map_state(&guest, cam + OGMD_ADDR_MAP_C_WORLD_OFFSET, world_m, sizeof(world_m))) {
        return map_state_fail_read(out, "world_read", "world_read", cam + OGMD_ADDR_MAP_C_WORLD_OFFSET);
    }
    if (!guest_read_map_state(&guest, cam + OGMD_ADDR_MAP_C_NEAR_OFFSET, &near_plane, sizeof(near_plane))) {
        return map_state_fail_read(out, "nearfar_read", "nearfar_read", cam + OGMD_ADDR_MAP_C_NEAR_OFFSET);
    }
    if (!guest_read_map_state(&guest, cam + OGMD_ADDR_MAP_C_FAR_OFFSET, &far_plane, sizeof(far_plane))) {
        return map_state_fail_read(out, "nearfar_read", "nearfar_read", cam + OGMD_ADDR_MAP_C_FAR_OFFSET);
    }
    if (!ogmd_map_floats_finite(proj, 16)) return map_state_fail(out, "proj_nonfinite", "proj_nonfinite");
    if (!ogmd_map_floats_finite(world_m, 16)) return map_state_fail(out, "world_nonfinite", "world_nonfinite");
    if (!isfinite(near_plane) || !isfinite(far_plane) || !(near_plane > 0.0f) ||
        !(far_plane > near_plane))
        return map_state_fail(out, "nearfar_invalid", "nearfar_invalid");
    if (!ogmd_map_view_proj_plausible(proj)) return map_state_fail(out, "proj_implausible", "proj_implausible");
    if (!ogmd_map_view_proj_plausible(world_m)) return map_state_fail(out, "world_implausible", "world_implausible");
    if (!map_projection_shape_ok(proj, near_plane, far_plane))
        return map_state_fail(out, "proj_shape", "proj_shape");
    memcpy(out->projection, proj, sizeof(proj));
    memcpy(out->world_matrix, world_m, sizeof(world_m));
    out->near_plane = near_plane;
    out->far_plane = far_plane;
    // W3271 optional PCameraPerspective fields; medium confidence, logged for
    // r018 validation but not used in the plan.
    float aspect = 0.0f, fov = 0.0f;
    if (guest_read_map_state(&guest, cam + OGMD_ADDR_MAP_C_ASPECT_OFFSET, &aspect, sizeof(aspect)) &&
        guest_read_map_state(&guest, cam + OGMD_ADDR_MAP_C_FOV_OFFSET, &fov, sizeof(fov)) &&
        isfinite(aspect) && isfinite(fov)) {
        out->aspect = aspect;
        out->fov = fov;
        out->aspect_fov_valid = true;
    }

    out->valid = true;
    out->error = "ok";
    out->reason = "ok";
    return true;
}

static bool map_geometry_same(const OgmdMapGeometry *a, const OgmdMapGeometry *b) {
    return a->width == b->width && a->height == b->height && a->min_x == b->min_x &&
           a->min_y == b->min_y && a->max_x == b->max_x && a->max_y == b->max_y &&
           a->origin_x == b->origin_x && a->origin_z == b->origin_z;
}

// W3284: post-SetCursor arrival check.  It shares the map-state read helper
// and the logic/geometry/cursor validation with read_state() but deliberately
// does not touch the camera or VP: r018's log contains vp_snapshot_mismatch
// while the cursor is already at the planned cell because the camera is still
// moving.  Identity and the exact cell centre are required so a cursor that
// was moved elsewhere (or a different map) can never be confirmed.
OgmdMapLanding ogmd_map_direct_landing(GuestContext *context,
                                       const OgmdMapDirectState *expected,
                                       const OgmdMapCell *planned, OgmdMapCell *landed_cell,
                                       float *world_x, float *world_y, float *world_z,
                                       const char **reason) {
    if (reason) *reason = "null";
    if (landed_cell) landed_cell->x = landed_cell->y = 0;
    if (world_x) *world_x = 0.0f;
    if (world_y) *world_y = 0.0f;
    if (world_z) *world_z = 0.0f;
    if (context == NULL || context->mem_base == NULL || expected == NULL || planned == NULL)
        return OGMD_MAP_LANDING_UNREADABLE;
    OgmdMapDirectState s;
    memset(&s, 0, sizeof(s));
    GuestAccess guest = {context, &s.writeonly_direct_read};
    if (!map_direct_read_anchor(&guest, &s)) {
        if (reason) *reason = s.reason ? s.reason : "read_state";
        return OGMD_MAP_LANDING_UNREADABLE;
    }
    if (world_x) *world_x = s.cursor_x;
    if (world_y) *world_y = s.plane_y;
    if (world_z) *world_z = s.cursor_z;
    if (s.p != expected->p || s.b != expected->b || s.mlr != expected->mlr ||
        s.geometry_obj != expected->geometry_obj ||
        !map_geometry_same(&s.geometry, &expected->geometry)) {
        if (reason) *reason = "map_changed";
        return OGMD_MAP_LANDING_CHANGED;
    }
    OgmdMapCell got = {0, 0};
    if (!ogmd_map_raw_cell_from_world(&s.geometry, s.cursor_x, s.cursor_z, &got)) {
        if (reason) *reason = "cursor_invalid";
        return OGMD_MAP_LANDING_UNREADABLE;
    }
    if (landed_cell) *landed_cell = got;
    float ex = 0.0f, ez = 0.0f;
    ogmd_map_cell_centre_xz(&s.geometry, planned->x, planned->y, &ex, &ez);
    if (!ogmd_map_cell_in_grid(&s.geometry, planned->x, planned->y) || got.x != planned->x ||
        got.y != planned->y || fabsf(s.cursor_x - ex) > 0.05f ||
        fabsf(s.cursor_z - ez) > 0.05f) {
        if (reason) *reason = "elsewhere";
        return OGMD_MAP_LANDING_ELSEWHERE;
    }
    if (reason) *reason = "arrived";
    return OGMD_MAP_LANDING_ARRIVED;
}

static void map_log_matrix16(const char *tag, const float m[16]) {
    touch_diag("%s=[%.7g,%.7g,%.7g,%.7g | %.7g,%.7g,%.7g,%.7g | %.7g,%.7g,%.7g,%.7g | "
               "%.7g,%.7g,%.7g,%.7g]",
               tag, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11],
               m[12], m[13], m[14], m[15]);
}

// W3272 verification log: P/Rm/C, near/far, C+0x1d0 source and C+0x2b0
// snapshot (plus C+0x190 projection and C+0x100 world) and the current
// cursor world->screen projection.  Pure read-only diagnostics.
static void log_map_projection_diag(const OgmdMapDirectState *s) {
    if (s == NULL) return;
    if (s->camera == 0) {
        if (s->p != 0)
            touch_diag("MAP_DIRECT camera P=0x%llx Rm=0x%llx C=0x%llx unavailable reason=%s",
                       (unsigned long long)s->p, (unsigned long long)s->rm,
                       (unsigned long long)s->camera, s->reason ? s->reason : "?");
        return;
    }
    touch_diag("MAP_DIRECT camera P=0x%llx Rm=0x%llx C=0x%llx near=%.7g far=%.7g "
               "aspect=%.5g fov=%.5g aspect_fov_valid=%d vp_diff=%.7g snapshot_match=%d valid=%d",
               (unsigned long long)s->p, (unsigned long long)s->rm, (unsigned long long)s->camera,
               s->near_plane, s->far_plane, s->aspect, s->fov, s->aspect_fov_valid ? 1 : 0,
               s->vp_max_diff, s->vp_snapshot_match ? 1 : 0, s->valid ? 1 : 0);
    // vp16 is the authoritative PCamera snapshot (C+0x2b0, equal to source
    // when accepted); vp16_src is the kept C+0x1d0 source for the comparison.
    map_log_matrix16("MAP_DIRECT vp16", s->view_proj);
    map_log_matrix16("MAP_DIRECT vp16_src", s->view_proj_source);
    map_log_matrix16("MAP_DIRECT vp16_proj", s->projection);
    map_log_matrix16("MAP_DIRECT vp16_world", s->world_matrix);
    float cgx = 0.0f, cgy = 0.0f, ccw = 0.0f;
    if (ogmd_map_project_content(s->view_proj, s->cursor_x, s->plane_y, s->cursor_z, &cgx,
                                 &cgy, &ccw)) {
        touch_diag("MAP_DIRECT cursor_proj gx=%.4f gy=%.4f sample=(%.1f,%.1f) "
                   "world=(%.3f,%.3f,%.3f) cw=%.4f",
                   cgx, cgy, cgx * 384.0f, cgy * 216.0f, s->cursor_x, s->plane_y, s->cursor_z, ccw);
    } else {
        touch_diag("MAP_DIRECT cursor_proj FAILED world=(%.3f,%.3f,%.3f)", s->cursor_x,
                   s->plane_y, s->cursor_z);
    }
}

bool ogmd_map_direct_plan(const OgmdMapDirectState *state, float gx, float gy, OgmdMapCell *cell) {
    if (state == NULL || cell == NULL || !state->valid) return false;
    if (!isfinite(gx) || !isfinite(gy) || gx < 0.0f || gx > 1.0f || gy < 0.0f || gy > 1.0f)
        return false;
    float wx = 0.0f, wz = 0.0f;
    if (!ogmd_map_raycast_content(state->view_proj, gx, gy, state->plane_y, &wx, &wz)) return false;
    OgmdMapCell raw;
    if (!ogmd_map_raw_cell_from_world(&state->geometry, wx, wz, &raw)) return false;
    // Never clamp an outside tap onto an edge cell: reject it instead.
    if (!ogmd_map_cell_in_grid(&state->geometry, raw.x, raw.y)) return false;
    if (!ogmd_map_cell_in_view(&state->geometry, raw.x, raw.y)) return false;
    cell->x = raw.x;
    cell->y = raw.y;
    return true;
}

// W3260: the engine cell objects are 0x1c0 bytes.  The height getter at
// _fn_0x4be980 returns (corner[0]+corner[1]+corner[2]+corner[3])*0.25 when
// byte +0xa0 has bit 0x10, else 0.  A single 0x1c0-byte read covers all of it
// while keeping the same guest_range/mincore validation (max two 16 KiB
// pages).  This is only used by the map-state/tap path, never by cursor/CAS.
static bool map_cell_ground_height(GuestAccess *guest, const OgmdMapDirectState *state,
                                   int32_t x, int32_t y, float *out_height) {
    if (guest == NULL || guest->context == NULL || state == NULL || out_height == NULL) return false;
    if (state->cell_table == 0 || !ogmd_map_geometry_valid(&state->geometry)) return false;
    if (!ogmd_map_cell_in_grid(&state->geometry, x, y)) return false;
    const uint64_t index =
        (uint64_t)(uint32_t)y * (uint64_t)(uint32_t)state->geometry.width + (uint64_t)(uint32_t)x;
    uint8_t raw[0x1c0];
    if (!guest_read_map_state(guest, state->cell_table + index * 0x1c0ULL, raw, sizeof(raw)))
        return false;
    if ((raw[0xa0] & 0x10u) == 0u) {
        *out_height = 0.0f;
        return true;
    }
    float corners[4];
    memcpy(&corners[0], raw + 0x14, sizeof(float));
    memcpy(&corners[1], raw + 0x24, sizeof(float));
    memcpy(&corners[2], raw + 0x34, sizeof(float));
    memcpy(&corners[3], raw + 0x44, sizeof(float));
    const float h = (corners[0] + corners[1] + corners[2] + corners[3]) * 0.25f;
    if (!isfinite(h)) return false;
    *out_height = h;
    return true;
}

bool ogmd_map_direct_plan_ground(GuestContext *context, const OgmdMapDirectState *state,
                                 float gx, float gy, OgmdMapCell *cell, float *ground_y,
                                 int *hit_count) {
    if (hit_count) *hit_count = 0;
    if (ground_y) *ground_y = 0.0f;
    if (state == NULL || cell == NULL || !state->valid) return false;
    if (!isfinite(gx) || !isfinite(gy) || gx < 0.0f || gx > 1.0f || gy < 0.0f || gy > 1.0f)
        return false;
    // Old fixtures / a map without a cell array keep the single-plane solve.
    // Real maps (r017) always take the height-field branch below.
    if (state->cell_table == 0) {
        if (!ogmd_map_direct_plan(state, gx, gy, cell)) return false;
        if (ground_y) *ground_y = state->plane_y;
        return true;
    }
    if (context == NULL || context->mem_base == NULL) return false;
    bool relaxed = false;
    GuestAccess guest = {context, &relaxed};
    bool found = false;
    int hits = 0;
    OgmdMapCell best = {0, 0};
    float best_h = 0.0f, best_w = 0.0f;
    for (int32_t y = state->geometry.min_y; y <= state->geometry.max_y; ++y) {
        for (int32_t x = state->geometry.min_x; x <= state->geometry.max_x; ++x) {
            float h = 0.0f, wx = 0.0f, wz = 0.0f, cw = 0.0f;
            if (!map_cell_ground_height(&guest, state, x, y, &h)) continue;
            if (!ogmd_map_raycast_content_w(state->view_proj, gx, gy, h, &wx, &wz, &cw)) continue;
            OgmdMapCell raw;
            if (!ogmd_map_raw_cell_from_world(&state->geometry, wx, wz, &raw)) continue;
            if (raw.x != x || raw.y != y) continue;
            if (!ogmd_map_cell_in_view(&state->geometry, raw.x, raw.y)) continue;
            ++hits;
            if (!found || cw < best_w) {
                found = true;
                best = raw;
                best_h = h;
                best_w = cw;
            }
        }
    }
    if (hit_count) *hit_count = hits;
    if (!found) return false;
    *cell = best;
    if (ground_y) *ground_y = best_h;
    return true;
}

// W3227: commit through the game's own SetCursor path.  Must run on the root
// guest thread inside a pad shim, from the same context, with vm_mutex NOT
// held.  _fn_0x19f970 constructs the MapPoint (type 3 at +0x10, grid pair at
// +0x1c/+0x20); _fn_0x19de20(MapLogicRoot, point, 0) performs the grid -> world
// conversion, calls R+0x98, and clears MapLogicRoot's transition state.
// Scratch memory lives in the free gap below the current guest rsp, above the
// nested call's rsp, so the guest setter never sees it.
#ifndef OGMD_TOUCH_HOST_TEST
static bool map_direct_commit_guest(GuestContext *ctx, uint64_t mlr, const OgmdMapCell *cell) {
    if (ctx == NULL || ctx->mem_base == NULL || ctx->mem_size < 0x20000000ULL || mlr == 0) return false;
    const uint64_t call_rsp = (ctx->rsp - 0x400ULL) & ~(uint64_t)15;
    if (call_rsp < 0x10000ULL || call_rsp + 0x80ULL >= ctx->mem_size) return false;
    const uint64_t scratch = call_rsp + 0x10ULL;
    memset(ctx->mem_base + scratch, 0, 0x30);
    (void)recomp_shim_call_guest(ctx, 0x19f970ULL, call_rsp, scratch, 0, 0, 0);
    memcpy(ctx->mem_base + scratch + 0x1cULL, &cell->x, sizeof(cell->x));
    memcpy(ctx->mem_base + scratch + 0x20ULL, &cell->y, sizeof(cell->y));
    (void)recomp_shim_call_guest(ctx, 0x19de20ULL, call_rsp, mlr, scratch, 0, 0);
    return true;
}
#else
// Host tests cannot execute lifted guest code.  They may install a callback
// that writes the same cursor world point the guest SetCursor does (W3284),
// so the auto-confirm state machine can be exercised end to end.  There is no
// such hook in production builds.
static OgmdMapDirectTestCommitFn g_test_commit_fn = NULL;
static void *g_test_commit_user = NULL;

void ogmd_map_direct_test_set_commit(OgmdMapDirectTestCommitFn fn, void *user) {
    g_test_commit_fn = fn;
    g_test_commit_user = user;
}

static bool map_direct_commit_guest(GuestContext *ctx, uint64_t mlr, const OgmdMapCell *cell) {
    (void)ctx;
    if (g_test_commit_fn == NULL) return false;
    return g_test_commit_fn(g_test_commit_user, mlr, cell);
}
#endif

static bool ogmd_map_direct_commit(GuestContext *ctx, const OgmdMapCell *cell) {
    if (!g_map_direct_pending) return false;
    return map_direct_commit_guest(ctx, g_map_direct_mlr, cell);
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
    TAP_RESOLVE_REJECT,      // drop the tap without any Circle
    TAP_RESOLVE_MAP_DIRECT   // W3227: commit the planned grid via SetCursor after unlock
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
    // W3260: when the map-direct feature is on, this resolver is only reached
    // for map-routed taps (the overlay keeps dialogue CONFIRM on the classifier
    // path).  Applying the legacy lower-screen dialogue rule here turned real
    // map clicks into a CIRCLE pulse (r017: 13 MAP_SAFEZONE hits, all logged
    // action=MOVE menu=MAP on_map=1).  Keep the old rule unchanged when the
    // formal-normalized path is off.
    if (gy >= 0.72f && !map_direct_feature_on()) {
        touch_diag("MAP_SAFEZONE gy=%.3f >= 0.72 (dialogue advance)", gy);
        return TAP_RESOLVE_PASS_CIRCLE;
    }

    // W3227/W3284: engine-state normalized map direct touch (default ON; only
    // PS4_GNM_TOUCH_MAP_DIRECT=0 disables it).  The legacy path below reads the
    // GPU-only 0x1037b320 cursor (prot=0x2) and can never commit on retail;
    // when enabled we instead resolve the tap through the PS4 map geometry /
    // view-projection and stage an absolute grid cell.  The guest SetCursor
    // call happens in consume() after vm_mutex is released.
    g_map_direct_pending = false;
    if (map_direct_feature_on()) {
        OgmdMapDirectState state;
        OgmdMapCell cell;
        const bool state_ok = ogmd_map_direct_read_state(guest->context, &state);
        map_engine_publish(state_ok, state.reason ? state.reason : "unknown");
        log_map_projection_diag(&state);
        float ground_y = state.plane_y;
        int ground_hits = 0;
        if (state_ok && ogmd_map_direct_plan_ground(guest->context, &state, gx, gy, &cell,
                                                    &ground_y, &ground_hits)) {
            g_map_direct_cell = cell;
            g_map_direct_mlr = state.mlr;
            g_map_direct_plan_state = state; // W3284: expected map identity/geometry
            g_map_direct_pending = true;
            touch_diag("MAP_DIRECT plan gx=%.4f gy=%.4f cell=(%d,%d) size=%dx%d view=[%d..%d,%d..%d] "
                       "origin=(%.4f,%.4f) plane_y=%.4f ground_y=%.4f hits=%d P=0x%llx B=0x%llx "
                       "R=0x%llx H=0x%llx",
                       gx, gy, cell.x, cell.y, state.geometry.width, state.geometry.height,
                       state.geometry.min_x, state.geometry.max_x, state.geometry.min_y,
                       state.geometry.max_y, state.geometry.origin_x, state.geometry.origin_z,
                       state.plane_y, ground_y, ground_hits,
                       (unsigned long long)state.p, (unsigned long long)state.b,
                       (unsigned long long)state.r, (unsigned long long)state.geometry_obj);
            return TAP_RESOLVE_MAP_DIRECT;
        }
        if (state_ok) {
            touch_diag("MAP_DIRECT miss gx=%.4f gy=%.4f reason=plan_failed P=0x%llx B=0x%llx "
                       "p_b_addr=0x%llx size=%dx%d view=[%d..%d,%d..%d] plane_y=%.4f",
                       gx, gy, (unsigned long long)state.p, (unsigned long long)state.b,
                       (unsigned long long)state.p_b_addr, state.geometry.width,
                       state.geometry.height, state.geometry.min_x, state.geometry.max_x,
                       state.geometry.min_y, state.geometry.max_y, state.plane_y);
        } else {
            touch_diag("MAP_DIRECT miss gx=%.4f gy=%.4f reason=%s error=%s P=0x%llx p_b_addr=0x%llx "
                       "B=0x%llx failed_addr=0x%llx range=\"%.140s\"",
                       gx, gy, state.reason ? state.reason : "?", state.error ? state.error : "?",
                       (unsigned long long)state.p, (unsigned long long)state.p_b_addr,
                       (unsigned long long)state.b, (unsigned long long)state.failed_addr,
                       state.range_detail);
        }
        // W3244: with the flag on the engine-state path is the only map
        // path.  Never fall through to the legacy GPU-cursor read/teleport
        // (a second path) and never turn the miss into a blind Circle.
        touch_diag("MAP_DIRECT miss -> drop (W3244: no legacy cursor fallback, no Circle)");
        return TAP_RESOLVE_REJECT;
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

    uint64_t cam_p = 0, cam_rm = 0, cam_c = 0;
    float vp[16];
    if (!guest_read(guest, OGMD_ADDR_MAP_ROOT_HOLDER, &cam_p, sizeof(cam_p)) || cam_p == 0 ||
        !map_read_camera_source(guest->context, cam_p, &cam_rm, &cam_c, vp)) {
        touch_diag("MAP_VP_READ_FAIL gx=%.3f gy=%.3f", gx, gy);
        return TAP_RESOLVE_REJECT;
    }

    const float ndc_x = gx * 2.0f - 1.0f;
    const float ndc_y = 1.0f - gy * 2.0f;

    // W3272 real camera VP (row-major/row-vector; same coefficient order of
    // the existing flat array): clip = col0*wx + col1*cy + col2*wz + col3.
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
    const GuestAccess guest = {context, NULL};
    int hint = 0;

    // W3227/W3251: default-on, read-only map-state observation.  It runs from
    // the root pad-read path (about 15 Hz) and logs whenever the state
    // signature changes: validity, the fine-grained failure reason (p_read_fail
    // / p_zero / b_read_fail / b_zero ...), P/B/R/H, or the map geometry (so a
    // new map is logged even while validity stayed true).  It never writes guest
    // memory.  The same result publishes the atomic readiness checked by the
    // overlay's colour-fallback decision.
    {
        static char s_map_state_sig[512];
        static bool s_map_state_logged = false;
        OgmdMapDirectState st;
        const int ok = ogmd_map_direct_read_state(context, &st) ? 1 : 0;
        map_engine_publish(ok != 0, st.reason ? st.reason : "unknown");
        char sig[512];
        if (ok) {
            snprintf(sig, sizeof sig, "1|%s|%llx|%llx|%llx|%llx|%d|%d|%d|%d|%d|%d|%.6g|%.6g|%x|%d|%llx|%llx|%.6g|%d",
                     st.reason ? st.reason : "?", (unsigned long long)st.p, (unsigned long long)st.b,
                     (unsigned long long)st.r, (unsigned long long)st.geometry_obj,
                     st.geometry.width, st.geometry.height, st.geometry.min_x, st.geometry.min_y,
                     st.geometry.max_x, st.geometry.max_y, (double)st.geometry.origin_x,
                     (double)st.geometry.origin_z, (unsigned)st.r_vtable,
                     st.writeonly_direct_read ? 1 : 0, (unsigned long long)st.rm,
                     (unsigned long long)st.camera, (double)st.vp_max_diff,
                     st.vp_snapshot_match ? 1 : 0);
        } else {
            snprintf(sig, sizeof sig, "0|%s|%s|%llx|%llx|%llx|%llx|%llx|%d|%llx|%llx|%.6g|%d|%s",
                     st.error ? st.error : "?", st.reason ? st.reason : "?",
                     (unsigned long long)st.p, (unsigned long long)st.p_b_addr,
                     (unsigned long long)st.b, (unsigned long long)st.failed_addr,
                     (unsigned long long)st.w, st.writeonly_direct_read ? 1 : 0,
                     (unsigned long long)st.rm, (unsigned long long)st.camera,
                     (double)st.vp_max_diff, st.vp_snapshot_match ? 1 : 0, st.range_detail);
        }
        if (!s_map_state_logged || strcmp(sig, s_map_state_sig) != 0) {
            s_map_state_logged = true;
            snprintf(s_map_state_sig, sizeof s_map_state_sig, "%s", sig);
            touch_diag("MAP_STATE ok=%d reason=%s error=%s P=0x%llx B=0x%llx W=0x%llx Q=0x%llx "
                       "MLR=0x%llx R=0x%llx vtable=0x%x V=0x%llx H=0x%llx p_b_addr=0x%llx "
                       "failed_addr=0x%llx size=%dx%d view=[%d..%d,%d..%d] origin=(%.4f,%.4f) "
                       "plane_y=%.4f cursor=(%.4f,%.4f) vp0=(%.6g,%.6g,%.6g,%.6g) "
                       "Rm=0x%llx C=0x%llx near=%.5g far=%.5g aspect=%.5g fov=%.5g "
                       "vp_diff=%.4g snap=%d",
                       ok, st.reason ? st.reason : "?", st.error ? st.error : "?",
                       (unsigned long long)st.p, (unsigned long long)st.b,
                       (unsigned long long)st.w, (unsigned long long)st.q,
                       (unsigned long long)st.mlr, (unsigned long long)st.r,
                       (unsigned)st.r_vtable, (unsigned long long)st.visual,
                       (unsigned long long)st.geometry_obj, (unsigned long long)st.p_b_addr,
                       (unsigned long long)st.failed_addr, st.geometry.width, st.geometry.height,
                       st.geometry.min_x, st.geometry.max_x, st.geometry.min_y, st.geometry.max_y,
                       st.geometry.origin_x, st.geometry.origin_z, st.plane_y, st.cursor_x,
                       st.cursor_z, st.view_proj[0], st.view_proj[1], st.view_proj[2],
                       st.view_proj[3], (unsigned long long)st.rm, (unsigned long long)st.camera,
                       st.near_plane, st.far_plane, st.aspect, st.fov, st.vp_max_diff,
                       st.vp_snapshot_match ? 1 : 0);
            if (st.writeonly_direct_read)
                touch_diag("MAP_STATE writeonly_direct_read=1 (W3256: read-only map-state path; no guest write)");
            if (st.range_detail[0]) touch_diag("MAP_STATE range: %s", st.range_detail);
        }
    }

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
        uint64_t cam_p = 0, cam_rm = 0, cam_c = 0;
        float vp[16];
        memset(&cursor, 0, sizeof(cursor));
        if (guest_read(&guest, OGMD_ADDR_MAP_CURSOR_X, &cursor, sizeof(cursor)) &&
            is_half_tile(cursor.x) && is_half_tile(cursor.z) && isfinite(cursor.y) &&
            fabsf(cursor.y) <= 128.0f &&
            guest_read(&guest, OGMD_ADDR_MAP_ROOT_HOLDER, &cam_p, sizeof(cam_p)) && cam_p != 0 &&
            map_read_camera_source(guest.context, cam_p, &cam_rm, &cam_c, vp))
            hint = 1;
    }

    atomic_store_explicit(&g_scene_hint, hint, memory_order_relaxed);
    pthread_mutex_unlock(&context->vm_mutex);
}

// W3284: apply one tap popped from the queue.  The old body of consume(); a
// new tap already superseded any pending auto-confirm before this runs and
// `confirm_epoch` is the resulting epoch so a cancel during the guest commit
// prevents the wait from being armed again.
static void consume_tap(GuestContext *context, const PendingTap *tap_in, uint64_t now_us,
                        uint64_t confirm_epoch) {
    const PendingTap tap = *tap_in;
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
    const GuestAccess guest = {context, NULL};
    const TapResolution resolution = resolve_tap(&guest, tap.gx, tap.gy, now_us);
    // W3102: a map tap whose cursor/projection could not be resolved (2604:
    // every cursor read was rejected by prot=0x2) is dropped without Circle.
    // Only the deliberate pass-Circle outcomes keep the normal confirm pulse.
    if (resolution == TAP_RESOLVE_PASS_CIRCLE)
        ogmd_ios_input_pulse_buttons(OGMD_PAD_CIRCLE, 110);
    pthread_mutex_unlock(&context->vm_mutex);
    if (resolution == TAP_RESOLVE_MAP_DIRECT) {
        // W3227: the game's SetCursor path is guest code; it must not run under
        // the host VM-extent mutex.  consume() is called from the root pad shim
        // with the live guest context, which is exactly what recomp_shim_call_guest
        // needs (same contract as the runtime's font/IME callbacks).
        const bool committed = ogmd_map_direct_commit(context, &g_map_direct_cell);
        touch_diag("MAP_DIRECT commit cell=(%d,%d) ok=%d", g_map_direct_cell.x, g_map_direct_cell.y,
                   committed ? 1 : 0);
        const OgmdMapCell planned = g_map_direct_cell;
        const bool committed_ok = committed;
        if (committed_ok) {
            // W3260/W3284: read the actual post-SetCursor world point
            // (B+0x385c0/c4/c8) with the same H formula.  This first read is
            // diagnostic and the first arrival observation only: the Circle
            // pulse never happens in this consume() call.  The landing read
            // deliberately ignores the camera/VP because r018 shows
            // vp_snapshot_mismatch while the camera catches up with the move.
            OgmdMapCell landed = {0, 0};
            float wx = 0.0f, wy = 0.0f, wz = 0.0f;
            const char *why = "unread";
            OgmdMapLanding landing = OGMD_MAP_LANDING_UNREADABLE;
            if (pthread_mutex_lock(&context->vm_mutex) == 0) {
                landing = ogmd_map_direct_landing(context, &g_map_direct_plan_state, &planned,
                                                  &landed, &wx, &wy, &wz, &why);
                pthread_mutex_unlock(&context->vm_mutex);
            }
            if (landing == OGMD_MAP_LANDING_ARRIVED) {
                touch_diag("MAP_DIRECT landed cell=(%d,%d) planned=(%d,%d) match=1 "
                           "world=(%.4f,%.4f,%.4f)",
                           landed.x, landed.y, planned.x, planned.y, wx, wy, wz);
            } else if (landing == OGMD_MAP_LANDING_ELSEWHERE) {
                touch_diag("MAP_DIRECT landed cell=(%d,%d) planned=(%d,%d) match=0 "
                           "world=(%.4f,%.4f,%.4f) reason=elsewhere",
                           landed.x, landed.y, planned.x, planned.y, wx, wy, wz);
            } else if (landing == OGMD_MAP_LANDING_CHANGED) {
                touch_diag("MAP_DIRECT landed map_changed planned=(%d,%d) world=(%.4f,%.4f,%.4f) "
                           "reason=map_changed",
                           planned.x, planned.y, wx, wy, wz);
            } else {
                touch_diag("MAP_DIRECT landed unreadable planned=(%d,%d) reason=%s", planned.x,
                           planned.y, why);
            }
            const bool arrived = landing == OGMD_MAP_LANDING_ARRIVED;
            // Arm the one-shot auto-confirm.  It can only pulse from a later
            // pad read after SETTLE/STABLE time; a cancel that raced the guest
            // call (epoch changed) leaves it disarmed.
            pthread_mutex_lock(&g_taps_mutex);
            if (g_map_confirm_epoch == confirm_epoch) {
                memset(&g_map_confirm, 0, sizeof(g_map_confirm));
                g_map_confirm.active = true;
                g_map_confirm.cell = planned;
                g_map_confirm.commit_us = now_us;
                g_map_confirm.expected = g_map_direct_plan_state;
                g_map_confirm.arrival_polls = arrived ? 1u : 0u;
                g_map_confirm.first_arrival_us = arrived ? now_us : 0ULL;
                touch_diag("MAP_DIRECT confirm armed cell=(%d,%d) settle_ms=%d stable_ms=%d "
                           "deadline_ms=%d pulse_ms=%d initial_landed=%d",
                           planned.x, planned.y, OGMD_MAP_CONFIRM_SETTLE_MS,
                           OGMD_MAP_CONFIRM_STABLE_MS, OGMD_MAP_CONFIRM_DEADLINE_MS,
                           OGMD_MAP_CONFIRM_PULSE_MS, arrived ? 1 : 0);
            } else {
                touch_diag("MAP_DIRECT confirm not armed cell=(%d,%d) reason=cancelled_during_commit",
                           planned.x, planned.y);
            }
            pthread_mutex_unlock(&g_taps_mutex);
        } else {
            // A failed SetCursor commit must never produce a Circle.
            touch_diag("MAP_DIRECT confirm not armed cell=(%d,%d) reason=commit_failed", planned.x,
                       planned.y);
        }
        g_map_direct_pending = false;
    }
    const char *outcome = (resolution == TAP_RESOLVE_HANDLED || resolution == TAP_RESOLVE_MAP_DIRECT)
                              ? "handled"
                          : resolution == TAP_RESOLVE_PASS_CIRCLE ? "fallback CIRCLE(110ms)"
                                                                  : "reject(no Circle)";
    touch_diag("consume %s gx=%.4f gy=%.4f age=%.2fms", outcome, tap.gx, tap.gy, age_ms);
}

// W3284: the resolver's branch B/C (tactical command/unit menu) and the
// intermission root menu are open.  Read-only with the same fields/validation
// styles the resolver uses.  A menu that appeared after SetCursor was queued
// means the pending auto-confirm is stale and must not fire into it.
static bool map_direct_game_menu_open(const GuestAccess *guest) {
    uint64_t interm_vt = 0;
    uint32_t interm_sub = 0;
    int32_t interm_row = -1;
    if (guest_read(guest, OGMD_ADDR_INTERM_VTABLE, &interm_vt, sizeof(interm_vt)) &&
        interm_vt == OGMD_INTERM_VTABLE_SIG &&
        guest_read(guest, OGMD_ADDR_INTERM_SUBSTATE, &interm_sub, sizeof(interm_sub)) &&
        interm_sub == 0u &&
        guest_read(guest, OGMD_ADDR_INTERM_ROW, &interm_row, sizeof(interm_row)) &&
        interm_row >= 0 && interm_row <= 6)
        return true;
    uint64_t menu_obj = 0;
    if (guest_read(guest, OGMD_ADDR_TACT_MENU_ROOT, &menu_obj, sizeof(menu_obj)) &&
        menu_obj >= 0x20000000ULL && menu_obj < 0x80000000ULL && (menu_obj & 7ULL) == 0ULL) {
        uint64_t obj_head = 0;
        if (guest_read(guest, menu_obj, &obj_head, sizeof(obj_head))) {
            if (obj_head == 0ULL) {
                uint32_t f120 = 0, f128 = 0;
                int32_t cur7 = -1;
                if (guest_read(guest, menu_obj + 0x128ULL, &f128, sizeof(f128)) && f128 == 1u &&
                    guest_read(guest, menu_obj + 0x120ULL, &f120, sizeof(f120)) &&
                    (f120 & 0xffu) == 1u &&
                    guest_read(guest, menu_obj + 0x124ULL, &cur7, sizeof(cur7)) && cur7 >= 0 &&
                    cur7 <= 6)
                    return true;
            } else if (obj_head == OGMD_UNIT_MENU_VTABLE_SIG) {
                int32_t cur_u = -1;
                if (guest_read(guest, menu_obj + 0x6c28ULL, &cur_u, sizeof(cur_u)) &&
                    cur_u >= 0 && cur_u <= 5)
                    return true;
            }
        }
    }
    return false;
}

// W3284: one auto-confirm tick, called from consume() on every root pad read
// (with or without a new tap).  It takes g_taps_mutex around state updates;
// guest reads happen under context->vm_mutex with the queue mutex released so
// the main thread can always cancel/supersede promptly.  A one-shot Circle is
// armed while still holding g_taps_mutex, so a tap that arrives after the
// empty-queue check is ordered after this pulse (it is a new input, and it
// supersedes any later pending state).
static void map_confirm_service(GuestContext *context, uint64_t now_us) {
    pthread_mutex_lock(&g_taps_mutex);
    if (!g_map_confirm.active) {
        pthread_mutex_unlock(&g_taps_mutex);
        return;
    }
    if (g_tap_count > 0) {
        map_confirm_cancel_locked("superseded_by_tap", now_us);
        pthread_mutex_unlock(&g_taps_mutex);
        return;
    }
    if (atomic_load_explicit(&g_suppressed, memory_order_acquire) || host_background() ||
        !host_surface_fresh() || host_scene_state() != 1) {
        map_confirm_cancel_locked("state", now_us);
        pthread_mutex_unlock(&g_taps_mutex);
        return;
    }
    const uint64_t epoch = g_map_confirm_epoch;
    const uint64_t commit_us = g_map_confirm.commit_us;
    if (now_us < commit_us) {
        map_confirm_cancel_locked("time_went_back", now_us);
        pthread_mutex_unlock(&g_taps_mutex);
        return;
    }
    const uint64_t elapsed_us = now_us - commit_us;
    if (elapsed_us > (uint64_t)OGMD_MAP_CONFIRM_DEADLINE_MS * 1000ULL) {
        map_confirm_cancel_locked("timeout", now_us);
        pthread_mutex_unlock(&g_taps_mutex);
        return;
    }
    const MapDirectConfirm local = g_map_confirm;
    pthread_mutex_unlock(&g_taps_mutex);

    bool menu_open = false;
    OgmdMapCell landed = {0, 0};
    float wx = 0.0f, wy = 0.0f, wz = 0.0f;
    const char *why = "vm_mutex";
    OgmdMapLanding landing = OGMD_MAP_LANDING_UNREADABLE;
    if (pthread_mutex_lock(&context->vm_mutex) == 0) {
        const GuestAccess guest = {context, NULL};
        menu_open = map_direct_game_menu_open(&guest);
        if (!menu_open) {
            why = "unread";
            landing = ogmd_map_direct_landing(context, &local.expected, &local.cell, &landed, &wx,
                                              &wy, &wz, &why);
        }
        pthread_mutex_unlock(&context->vm_mutex);
    }

    pthread_mutex_lock(&g_taps_mutex);
    // A cancel/supersede/new commit while the guest was being read wins.
    if (!g_map_confirm.active || g_map_confirm_epoch != epoch ||
        g_map_confirm.commit_us != commit_us) {
        pthread_mutex_unlock(&g_taps_mutex);
        return;
    }
    if (g_tap_count > 0) {
        map_confirm_cancel_locked("superseded_by_tap", now_us);
        pthread_mutex_unlock(&g_taps_mutex);
        return;
    }
    if (menu_open) {
        map_confirm_cancel_locked("menu_open", now_us);
        pthread_mutex_unlock(&g_taps_mutex);
        return;
    }
    switch (landing) {
    case OGMD_MAP_LANDING_CHANGED:
        map_confirm_cancel_locked("map_changed", now_us);
        pthread_mutex_unlock(&g_taps_mutex);
        return;
    case OGMD_MAP_LANDING_UNREADABLE:
        // Transient read failure: retry on the next pad read until the
        // deadline.  It is never a confirmation and never cancels a move that
        // may already have landed (e.g. a VP snapshot race).
        pthread_mutex_unlock(&g_taps_mutex);
        return;
    case OGMD_MAP_LANDING_ELSEWHERE:
        if (g_map_confirm.arrival_polls > 0) {
            // The cursor was already at the target and has since been moved by
            // someone else: confirming now would hit an unrelated selection.
            map_confirm_cancel_locked("moved_away", now_us);
        }
        // Otherwise the game may not have processed SetCursor yet: keep
        // waiting (bounded by the deadline).
        pthread_mutex_unlock(&g_taps_mutex);
        return;
    case OGMD_MAP_LANDING_ARRIVED:
        if (now_us < g_map_confirm.first_arrival_us) {
            map_confirm_cancel_locked("time_went_back", now_us);
            pthread_mutex_unlock(&g_taps_mutex);
            return;
        }
        if (g_map_confirm.arrival_polls == 0) {
            g_map_confirm.first_arrival_us = now_us;
            g_map_confirm.arrival_polls = 1;
            touch_diag("MAP_DIRECT arrival cell=(%d,%d) after_ms=%.2f world=(%.4f,%.4f,%.4f)",
                       landed.x, landed.y, (double)elapsed_us * 0.001, wx, wy, wz);
        } else {
            g_map_confirm.arrival_polls++;
        }
        if (elapsed_us >= (uint64_t)OGMD_MAP_CONFIRM_SETTLE_MS * 1000ULL &&
            now_us - g_map_confirm.first_arrival_us >=
                (uint64_t)OGMD_MAP_CONFIRM_STABLE_MS * 1000ULL) {
            // The only Circle pulse of this move.  Deactivate first so nothing
            // after the pulse can emit a second one for the same commit.
            ogmd_ios_input_pulse_buttons(OGMD_PAD_CIRCLE, OGMD_MAP_CONFIRM_PULSE_MS);
            touch_diag("MAP_DIRECT confirm pulse cell=(%d,%d) elapsed_ms=%.2f stable_ms=%.2f "
                       "pulse_ms=%d arrival_polls=%u world=(%.4f,%.4f,%.4f)",
                       landed.x, landed.y, (double)elapsed_us * 0.001,
                       (double)(now_us - g_map_confirm.first_arrival_us) * 0.001,
                       OGMD_MAP_CONFIRM_PULSE_MS, g_map_confirm.arrival_polls, wx, wy, wz);
            g_map_confirm.active = false;
            g_map_confirm.arrival_polls = 0;
            g_map_confirm_epoch++;
        }
        pthread_mutex_unlock(&g_taps_mutex);
        return;
    }
    pthread_mutex_unlock(&g_taps_mutex);
}

void ogmd_direct_touch_consume(GuestContext *context, uint64_t now_us) {
    // The root process owns gameplay; worker pad polls must not mutate the cursor.
    if (!context || context->process_ctx != context) {
        if (atomic_load_explicit(&g_has_tap, memory_order_acquire))
            touch_diag("consume reject=not_root");
        return;
    }
    if (atomic_load_explicit(&g_has_tap, memory_order_acquire)) {
        pthread_mutex_lock(&g_taps_mutex);
        if (g_tap_count == 0) {
            pthread_mutex_unlock(&g_taps_mutex);
        } else {
            const PendingTap tap = g_taps[g_tap_first];
            g_tap_first = (g_tap_first + 1) % OGMD_TAP_QUEUE;
            --g_tap_count;
            atomic_store_explicit(&g_has_tap, g_tap_count != 0, memory_order_release);
            // W3284: a new tap supersedes the previous tap's pending
            // auto-confirm; only the newest tap may ever be confirmed.
            map_confirm_cancel_locked("new_tap", now_us);
            const uint64_t confirm_epoch = g_map_confirm_epoch;
            pthread_mutex_unlock(&g_taps_mutex);
            consume_tap(context, &tap, now_us, confirm_epoch);
        }
    }
    // No tap needed: every root pad read is a tick for the pending confirm.
    map_confirm_service(context, now_us);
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
