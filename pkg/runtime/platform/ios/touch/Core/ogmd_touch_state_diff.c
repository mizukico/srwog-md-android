// SPDX-License-Identifier: GPL-2.0-or-later
//
// W3189/W3201: opt-in read-only state-diff diagnostic.  See
// ogmd_touch_state_diff.h for the binary format and the hard limits.  This file
// never writes guest memory and never calls any input/button injection helper.
#if defined(_MSC_VER)
#define _CRT_SECURE_NO_WARNINGS 1
#endif
#include "ogmd_touch_state_diff.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#include <sys/types.h>
#endif

#include "recomp_context.h"

#define DIAG_INPUT_MANAGER_PTR 0x10c3608ULL
#define DIAG_INPUT_DISABLED_OFF 0xf0u
#define DIAG_INPUT_PLAYER_OFF 0xf4u
#define DIAG_DIRECTION_MASK 0xf0u

#define DIAG_MAX_BLOCKS (OGMD_TOUCH_STATE_DIFF_MAX_SCAN_BYTES / OGMD_TOUCH_STATE_DIFF_BLOCK_SIZE)

#if defined(__APPLE__)
typedef char diag_mincore_vec_t; // Darwin mincore takes char *
#else
typedef unsigned char diag_mincore_vec_t; // host-test shim signature
#endif

_Static_assert(OGMD_TOUCH_STATE_DIFF_FILE_HEADER_SIZE == 32, "file header is 32 bytes");
_Static_assert(OGMD_TOUCH_STATE_DIFF_EVENT_HEADER_SIZE == 64, "event header is 64 bytes");
_Static_assert(OGMD_TOUCH_STATE_DIFF_RECORD_SIZE == 16, "record is 16 bytes");
_Static_assert(OGMD_TOUCH_STATE_DIFF_FILE_HEADER_SIZE +
                       OGMD_TOUCH_STATE_DIFF_MAX_EVENTS *
                           (OGMD_TOUCH_STATE_DIFF_EVENT_HEADER_SIZE +
                            OGMD_TOUCH_STATE_DIFF_MAX_RECORDS * OGMD_TOUCH_STATE_DIFF_RECORD_SIZE) <=
                   OGMD_TOUCH_STATE_DIFF_MAX_FILE_BYTES,
               "worst-case output must fit the 1 MiB file cap");

typedef struct DiagRegion {
    uint64_t addr;
    size_t len;
} DiagRegion;

typedef struct DiagRecord {
    uint64_t addr;
    uint32_t before;
    uint32_t after;
} DiagRecord;

static DiagRegion g_regions[OGMD_TOUCH_STATE_DIFF_MAX_REGIONS];
static DiagRecord g_records[OGMD_TOUCH_STATE_DIFF_MAX_RECORDS];

/* Snapshot buffers: allocated once on the first event and retained until
 * ogmd_touch_state_diff_reset() (host tests) or process exit (device). */
static uint8_t *g_baseline;
static uint32_t *g_base_crc;
static uint8_t *g_base_valid;
static size_t g_peak_alloc_bytes;

/* Per-event metadata captured at the press edge. */
static size_t g_region_count;
static size_t g_blocks;
static size_t g_scanned_bytes;
static uint64_t g_eligible_bytes;
static bool g_scan_truncated;
static bool g_tail_skipped;
static uint32_t g_skipped_blocks;

/* Edge/event state machine. */
enum { DIAG_IDLE = 0, DIAG_WAIT_RELEASE = 1, DIAG_AFTER_WAIT = 2 };
static int g_state;
static bool g_finished;
static uint32_t g_events_written;
static uint32_t g_prev_buttons;
static uint32_t g_prev_player;
static bool g_prev_valid;
static uint32_t g_frame;
static uint32_t g_press_frame;
static uint32_t g_event_dirs;
static uint32_t g_event_player;
static uint32_t g_buttons_before;
static uint32_t g_buttons_after;
static uint32_t g_after_reads;
static bool g_buffers_ready;
static bool g_file_failed;
static bool g_ready_logged;

/* Output path and log sink configuration. */
static char g_output_override[1024];
static char g_resolved_path[1200];
static FILE *g_file;
static size_t g_file_bytes;
static void (*g_log_sink)(const char *line);

/* CRC32 (IEEE 802.3, reflected 0xEDB88320), a 256-entry table built on first use. */
static uint32_t g_crc_table[256];
static bool g_crc_ready;

// ---------------------------------------------------------------------------
// Logging / configuration
// ---------------------------------------------------------------------------

static void diag_log(const char *fmt, ...) {
    char line[640];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    if (g_log_sink) {
        g_log_sink(line);
    } else {
        fprintf(stderr, "[ios-touch-diag] %s\n", line);
    }
}

bool ogmd_touch_state_diff_env_enabled(void) {
    const char *value = getenv(OGMD_TOUCH_STATE_DIFF_ENV);
    return value != NULL && strcmp(value, "1") == 0;
}

void ogmd_touch_state_diff_set_output_path(const char *path) {
    if (path == NULL || path[0] == '\0') {
        g_output_override[0] = '\0';
    } else {
        snprintf(g_output_override, sizeof(g_output_override), "%s", path);
    }
    g_resolved_path[0] = '\0';
}

void ogmd_touch_state_diff_set_log(void (*sink)(const char *line)) { g_log_sink = sink; }

static const char *diag_resolve_path(void) {
    if (g_resolved_path[0] != '\0') return g_resolved_path;
    if (g_output_override[0] != '\0') {
        snprintf(g_resolved_path, sizeof(g_resolved_path), "%s", g_output_override);
        return g_resolved_path;
    }
    const char *home = getenv("HOME");
    if (home != NULL && home[0] != '\0') {
        snprintf(g_resolved_path, sizeof(g_resolved_path), "%s/%s", home,
                 OGMD_TOUCH_STATE_DIFF_REL_PATH);
    } else {
        snprintf(g_resolved_path, sizeof(g_resolved_path), "%s", OGMD_TOUCH_STATE_DIFF_REL_PATH);
    }
    return g_resolved_path;
}

const char *ogmd_touch_state_diff_output_path(void) { return diag_resolve_path(); }

size_t ogmd_touch_state_diff_peak_alloc_bytes(void) { return g_peak_alloc_bytes; }

// ---------------------------------------------------------------------------
// Read-only guest helpers
// ---------------------------------------------------------------------------

static bool diag_guest_bounds(const GuestContext *ctx, uint64_t addr, size_t len) {
    if (ctx == NULL || ctx->mem_base == NULL || ctx->mem_size == 0) return false;
    if (addr < OGMD_TOUCH_STATE_DIFF_MIN_GUEST_ADDR || addr > ctx->mem_size) return false;
    if (len > ctx->mem_size - addr) return false;
    return true;
}

// True only when [addr, addr+len) lies in a tracked, mapped, CPU-readable
// (not free/reserved, prot includes CPU_READ) extent, or in the untracked
// initial image below heap_ptr (the same initial-image rule as direct touch).
// LOCKED: caller must hold ctx->vm_mutex.  The extent list can be split/coalesced
// and its nodes freed by recomp_runtime.c while holding that mutex; walking or
// dereferencing it without the lock can race and use freed nodes.
static bool diag_range_readable(const GuestContext *ctx, uint64_t addr, size_t len) {
    uint64_t end;
    if (len == 0 || addr > UINT64_MAX - len) return false;
    end = addr + len;
    for (const GuestVMExtent *e = ctx->vm_extents; e != NULL; e = e->next) {
        const uint64_t e_end = (e->size > UINT64_MAX - e->addr) ? UINT64_MAX : e->addr + e->size;
        if (addr < e->addr || addr >= e_end) continue;
        if (e->is_free || e->is_reserved) return false;
        if ((e->prot & 3) != 3 || (e->prot & PROT_READ) == 0) return false;
        if (end > e_end) return false; // do not cross into a gap or another extent
        return true;
    }
    // Untracked initial image / TLS / args area below the initial heap_ptr.
    return ctx->heap_ptr > OGMD_TOUCH_STATE_DIFF_MIN_GUEST_ADDR && end <= ctx->heap_ptr;
}

static bool diag_bytes_resident(const GuestContext *ctx, uint64_t addr, size_t len) {
    const long ps_long = sysconf(_SC_PAGESIZE);
    const uintptr_t ps = (ps_long > 0) ? (uintptr_t)ps_long : (uintptr_t)4096;
    if (!diag_guest_bounds(ctx, addr, len) || ps < 256) return false;
    const uintptr_t h = (uintptr_t)(ctx->mem_base + addr);
    const uintptr_t p0 = h & ~(ps - 1);
    const uintptr_t p1 = (h + len - 1) & ~(ps - 1);
    for (uintptr_t p = p0;; p += ps) {
        diag_mincore_vec_t vec[1];
        memset(vec, 0, sizeof(vec));
        if (mincore((void *)p, (size_t)ps, vec) != 0 || (vec[0] & 1u) == 0) return false;
        if (p >= p1 || p1 - p < ps) break;
    }
    return true;
}

// Read-only copy from guest memory.  No fault-in: every touched host page
// must already be resident per mincore, and the range must pass the extent
// protection rules above.  Never used for writing.
// LOCKED: caller must hold ctx->vm_mutex (diag_range_readable walks extents).
static bool diag_read_bytes(const GuestContext *ctx, uint64_t addr, void *out, size_t len) {
    if (out == NULL || !diag_guest_bounds(ctx, addr, len)) return false;
    if (!diag_range_readable(ctx, addr, len)) return false;
    if (!diag_bytes_resident(ctx, addr, len)) return false;
    memcpy(out, ctx->mem_base + addr, len);
    return true;
}

// LOCKED: caller must hold ctx->vm_mutex.
static bool diag_read_u32(const GuestContext *ctx, uint64_t addr, uint32_t *out) {
    uint8_t bytes[4];
    if (!diag_read_bytes(ctx, addr, bytes, sizeof(bytes))) return false;
    *out = (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) |
           ((uint32_t)bytes[3] << 24);
    return true;
}

// LOCKED: caller must hold ctx->vm_mutex.
static bool diag_read_u64(const GuestContext *ctx, uint64_t addr, uint64_t *out) {
    uint8_t bytes[8];
    if (!diag_read_bytes(ctx, addr, bytes, sizeof(bytes))) return false;
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | bytes[i];
    *out = v;
    return true;
}

// ---------------------------------------------------------------------------
// CRC32 and block helpers
// ---------------------------------------------------------------------------

static void diag_crc_init(void) {
    if (g_crc_ready) return;
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        g_crc_table[i] = c;
    }
    g_crc_ready = true;
}

static uint32_t diag_crc32(const uint8_t *data, size_t len) {
    diag_crc_init();
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) c = g_crc_table[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static uint32_t diag_load_u32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static bool diag_block_valid(size_t block) {
    return ((g_base_valid[block >> 3] >> (block & 7u)) & 1u) != 0;
}

// Cached per-page residency for the block loops (256-byte blocks are aligned
// inside the page size used by iOS/Windows, which is >= 4 KiB).
static bool diag_page_cached(const GuestContext *ctx, uint64_t guest_addr, uint64_t *cache_page,
                             bool *cache_ok) {
    const long ps_long = sysconf(_SC_PAGESIZE);
    const uint64_t ps = (ps_long > 0) ? (uint64_t)ps_long : 4096ULL;
    const uint64_t h = (uint64_t)(uintptr_t)(ctx->mem_base + guest_addr);
    const uint64_t page = h & ~(ps - 1);
    if (page != *cache_page) {
        diag_mincore_vec_t vec[1];
        memset(vec, 0, sizeof(vec));
        *cache_ok = mincore((void *)(uintptr_t)page, (size_t)ps, vec) == 0 && (vec[0] & 1u) != 0;
        *cache_page = page;
    }
    return *cache_ok;
}

// ---------------------------------------------------------------------------
// Region selection: initial image + tracked anon/heap CPU-RW extents only
// ---------------------------------------------------------------------------

static bool diag_name_allowed(const GuestVMExtent *e) {
    if (e->name[0] == '\0') return true;
    if (strcmp(e->name, "anon") == 0) return true;
    if (strcmp(e->name, "heap") == 0) return true;
    // direct_mem, sync_objects and every named system/GPU/audio/font pool are
    // intentionally excluded: they are not anon/heap/initial-image game state.
    return false;
}

static bool diag_round_region(uint64_t *addr, size_t *len, bool *tail) {
    const uint64_t a = *addr;
    const size_t n = *len;
    if (n < OGMD_TOUCH_STATE_DIFF_BLOCK_SIZE || a > UINT64_MAX - n) return false;
    const uint64_t end = a + n;
    const uint64_t a2 = (a + (OGMD_TOUCH_STATE_DIFF_BLOCK_SIZE - 1)) &
                        ~((uint64_t)OGMD_TOUCH_STATE_DIFF_BLOCK_SIZE - 1);
    const uint64_t e2 = end & ~((uint64_t)OGMD_TOUCH_STATE_DIFF_BLOCK_SIZE - 1);
    if (e2 <= a2) return false;
    if (a2 != a || e2 != end) *tail = true;
    *addr = a2;
    *len = (size_t)(e2 - a2);
    return true;
}

static int diag_region_cmp(const void *pa, const void *pb) {
    const DiagRegion *a = (const DiagRegion *)pa;
    const DiagRegion *b = (const DiagRegion *)pb;
    if (a->addr < b->addr) return -1;
    if (a->addr > b->addr) return 1;
    return (a->len > b->len) - (a->len < b->len);
}

// Called with ctx->vm_mutex held (diag_begin_event is the only caller).
// Collects the bounded eligible set and applies the 64 MiB scan budget in
// ascending guest-address order.
static bool diag_collect_regions(GuestContext *ctx) {
    size_t count = 0;
    uint64_t eligible = 0;
    bool truncated = false;
    bool tail = false;

    uint64_t init_end = ctx->heap_ptr;
    if (init_end > OGMD_TOUCH_STATE_DIFF_INITIAL_MAX) init_end = OGMD_TOUCH_STATE_DIFF_INITIAL_MAX;
    if (init_end > ctx->mem_size) init_end = ctx->mem_size;
    const uint64_t init_start = OGMD_TOUCH_STATE_DIFF_MIN_GUEST_ADDR;
    uint64_t init_consumed = init_start;
    if (init_end > init_start) {
        uint64_t a = init_start;
        size_t n = (size_t)(init_end - init_start);
        if (diag_round_region(&a, &n, &tail)) {
            eligible += n;
            init_consumed = a + n;
            if (count < OGMD_TOUCH_STATE_DIFF_MAX_REGIONS) {
                g_regions[count].addr = a;
                g_regions[count].len = n;
                count++;
            } else {
                truncated = true;
            }
        }
    }

    for (const GuestVMExtent *e = ctx->vm_extents; e != NULL; e = e->next) {
        if (e->is_free || e->is_reserved) continue;
        if ((e->prot & 3) != 3) continue; // both CPU_READ and CPU_WRITE required
        if (!diag_name_allowed(e)) continue;
        if (e->size < OGMD_TOUCH_STATE_DIFF_BLOCK_SIZE) continue;
        if (e->addr >= ctx->mem_size) continue;
        uint64_t a = e->addr;
        size_t n = e->size;
        if ((uint64_t)n > ctx->mem_size - a) n = (size_t)(ctx->mem_size - a);
        if (a < init_consumed) {
            size_t skip = (size_t)(init_consumed - a);
            if (skip >= n) continue;
            a += skip;
            n -= skip;
        }
        if (!diag_round_region(&a, &n, &tail)) continue;
        eligible += n;
        if (count < OGMD_TOUCH_STATE_DIFF_MAX_REGIONS) {
            g_regions[count].addr = a;
            g_regions[count].len = n;
            count++;
        } else {
            truncated = true;
        }
    }

    qsort(g_regions, count, sizeof(g_regions[0]), diag_region_cmp);

    size_t scanned = 0;
    size_t remaining = OGMD_TOUCH_STATE_DIFF_MAX_SCAN_BYTES;
    size_t kept = 0;
    for (size_t i = 0; i < count; ++i) {
        if (remaining == 0) {
            truncated = true;
            break;
        }
        size_t take = g_regions[i].len;
        if (take > remaining) {
            take = remaining;
            truncated = true;
        }
        take &= ~((size_t)OGMD_TOUCH_STATE_DIFF_BLOCK_SIZE - 1);
        if (take == 0) continue;
        g_regions[kept].addr = g_regions[i].addr;
        g_regions[kept].len = take;
        kept++;
        scanned += take;
        remaining -= take;
        if (take < g_regions[i].len) break;
    }
    g_region_count = kept;
    g_scanned_bytes = scanned;
    g_eligible_bytes = eligible;
    g_blocks = scanned / OGMD_TOUCH_STATE_DIFF_BLOCK_SIZE;
    g_scan_truncated = truncated;
    g_tail_skipped = tail;
    return g_blocks > 0;
}

// ---------------------------------------------------------------------------
// Snapshot / diff
// ---------------------------------------------------------------------------

static bool diag_ensure_buffers(void) {
    if (g_buffers_ready) return true;
    const size_t blocks = DIAG_MAX_BLOCKS;
    const size_t valid_bytes = (blocks + 7) / 8;
    g_baseline = (uint8_t *)malloc(OGMD_TOUCH_STATE_DIFF_MAX_SCAN_BYTES);
    g_base_crc = (uint32_t *)malloc(blocks * sizeof(uint32_t));
    g_base_valid = (uint8_t *)calloc(valid_bytes, 1);
    if (!g_baseline || !g_base_crc || !g_base_valid) {
        free(g_baseline);
        free(g_base_crc);
        free(g_base_valid);
        g_baseline = NULL;
        g_base_crc = NULL;
        g_base_valid = NULL;
        diag_log("STATE_DIFF disabled reason=alloc_failed");
        return false;
    }
    g_peak_alloc_bytes = OGMD_TOUCH_STATE_DIFF_MAX_SCAN_BYTES + blocks * sizeof(uint32_t) + valid_bytes;
    g_buffers_ready = true;
    return true;
}

// Baseline snapshot: called with ctx->vm_mutex held (diag_begin_event is the
// only caller).  Copies each resident 256-byte block into g_baseline and
// records its CRC32; nonresident blocks are left invalid and counted as
// skipped (their pages are never touched).
static void diag_snapshot_baseline(GuestContext *ctx) {
    memset(g_base_valid, 0, (g_blocks + 7) / 8);
    g_skipped_blocks = 0;
    size_t block = 0;
    for (size_t r = 0; r < g_region_count; ++r) {
        uint64_t cache_page = ~(uint64_t)0;
        bool cache_ok = false;
        for (size_t off = 0; off < g_regions[r].len; off += OGMD_TOUCH_STATE_DIFF_BLOCK_SIZE) {
            const uint64_t addr = g_regions[r].addr + off;
            const size_t raw = block * OGMD_TOUCH_STATE_DIFF_BLOCK_SIZE;
            if (diag_page_cached(ctx, addr, &cache_page, &cache_ok)) {
                memcpy(g_baseline + raw, ctx->mem_base + addr, OGMD_TOUCH_STATE_DIFF_BLOCK_SIZE);
                g_base_valid[block >> 3] |= (uint8_t)(1u << (block & 7u));
                g_base_crc[block] = diag_crc32(g_baseline + raw, OGMD_TOUCH_STATE_DIFF_BLOCK_SIZE);
            } else {
                g_skipped_blocks++;
            }
            block++;
        }
    }
}

// ---------------------------------------------------------------------------
// Output file
// ---------------------------------------------------------------------------

static void diag_mkdir_p(const char *dir) {
    char tmp[1024];
    const size_t n = strlen(dir);
    if (n == 0 || n >= sizeof(tmp)) return;
    memcpy(tmp, dir, n + 1);
    for (char *p = tmp + 1; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            *p = '\0';
            if (tmp[0] != '\0') {
#ifdef _WIN32
                (void)_mkdir(tmp);
#else
                (void)mkdir(tmp, 0700);
#endif
            }
            *p = '/';
        }
    }
#ifdef _WIN32
    (void)_mkdir(tmp);
#else
    (void)mkdir(tmp, 0700);
#endif
}

static void diag_mkdir_for_file(const char *path) {
    char dir[1024];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = NULL;
    for (char *p = dir; *p != '\0'; ++p)
        if (*p == '/' || *p == '\\') slash = p;
    if (slash == NULL) return;
    *slash = '\0';
    if (dir[0] != '\0') diag_mkdir_p(dir);
}

static bool diag_write(FILE *f, const void *data, size_t len) {
    return len == 0 || fwrite(data, 1, len, f) == len;
}

static bool diag_put_u16(FILE *f, uint16_t v) {
    const uint8_t b[2] = {(uint8_t)(v & 0xFFu), (uint8_t)((v >> 8) & 0xFFu)};
    return diag_write(f, b, sizeof(b));
}

static bool diag_put_u32(FILE *f, uint32_t v) {
    const uint8_t b[4] = {(uint8_t)(v & 0xFFu), (uint8_t)((v >> 8) & 0xFFu),
                          (uint8_t)((v >> 16) & 0xFFu), (uint8_t)((v >> 24) & 0xFFu)};
    return diag_write(f, b, sizeof(b));
}

static bool diag_put_u64(FILE *f, uint64_t v) {
    uint8_t b[8];
    for (int i = 0; i < 8; ++i) b[i] = (uint8_t)((v >> (8 * i)) & 0xFFu);
    return diag_write(f, b, sizeof(b));
}

static bool diag_open_output(void) {
    if (g_file != NULL) return true;
    if (g_file_failed) return false;
    const char *path = diag_resolve_path();
    diag_mkdir_for_file(path);
    g_file = fopen(path, "wb");
    if (g_file == NULL) {
        g_file_failed = true;
        diag_log("STATE_DIFF disabled reason=file_open_failed path=%s errno=%d", path, errno);
        return false;
    }
    bool ok = diag_write(g_file, OGMD_TOUCH_STATE_DIFF_MAGIC, 8) &&
              diag_put_u32(g_file, OGMD_TOUCH_STATE_DIFF_VERSION) &&
              diag_put_u32(g_file, OGMD_TOUCH_STATE_DIFF_FILE_HEADER_SIZE) &&
              diag_put_u32(g_file, OGMD_TOUCH_STATE_DIFF_BLOCK_SIZE) &&
              diag_put_u32(g_file, OGMD_TOUCH_STATE_DIFF_MAX_EVENTS) &&
              diag_put_u32(g_file, OGMD_TOUCH_STATE_DIFF_MAX_RECORDS) &&
              diag_put_u32(g_file, OGMD_TOUCH_STATE_DIFF_RECORD_SIZE);
    if (!ok) {
        fclose(g_file);
        g_file = NULL;
        g_file_failed = true;
        diag_log("STATE_DIFF disabled reason=header_write_failed path=%s", path);
        return false;
    }
    g_file_bytes = OGMD_TOUCH_STATE_DIFF_FILE_HEADER_SIZE;
    fflush(g_file);
    return true;
}

// ---------------------------------------------------------------------------
// Event state machine
// ---------------------------------------------------------------------------

static void diag_abort_event(const char *reason, uint32_t buttons) {
    if (g_state == DIAG_IDLE) return;
    diag_log("STATE_DIFF abort reason=%s seq=%u dirs=0x%02x buttons=0x%08x", reason,
             (unsigned)g_events_written, (unsigned)g_event_dirs, (unsigned)buttons);
    g_state = DIAG_IDLE;
    g_after_reads = 0;
}

static bool diag_begin_event(GuestContext *ctx, uint32_t player, uint32_t buttons, uint32_t dirs) {
    if (g_finished) return false;
    if (!diag_ensure_buffers()) {
        g_finished = true;
        return false;
    }
    if (!diag_open_output()) {
        g_finished = true;
        return false;
    }
    pthread_mutex_lock(&ctx->vm_mutex);
    const bool ok = diag_collect_regions(ctx);
    if (ok) diag_snapshot_baseline(ctx);
    pthread_mutex_unlock(&ctx->vm_mutex);
    if (!ok) {
        diag_log("STATE_DIFF disabled reason=no_eligible_regions scanned=0 eligible=%llu",
                 (unsigned long long)g_eligible_bytes);
        g_finished = true;
        return false;
    }
    g_event_dirs = dirs;
    g_event_player = player;
    g_buttons_before = buttons;
    g_buttons_after = 0;
    g_press_frame = g_frame;
    g_after_reads = 0;
    g_state = DIAG_WAIT_RELEASE;
    if (!g_ready_logged) {
        g_ready_logged = true;
        diag_log("STATE_DIFF ready path=%s scanCap=%u maxEvents=%u maxRecords=%u block=%u",
                 diag_resolve_path(), (unsigned)OGMD_TOUCH_STATE_DIFF_MAX_SCAN_BYTES,
                 (unsigned)OGMD_TOUCH_STATE_DIFF_MAX_EVENTS,
                 (unsigned)OGMD_TOUCH_STATE_DIFF_MAX_RECORDS,
                 (unsigned)OGMD_TOUCH_STATE_DIFF_BLOCK_SIZE);
    }
    return true;
}

// Compare the same region layout against the baseline.  Called with
// ctx->vm_mutex held (diag_finish_event is the only caller).  Fills
// g_records[0..*out_records) and the counters.
static void diag_diff(GuestContext *ctx, uint32_t *out_records, uint32_t *out_changed,
                      uint32_t *out_blocks, uint32_t *out_skipped) {
    uint32_t records = 0;
    uint32_t changed = 0;
    uint32_t changed_blocks = 0;
    uint32_t skipped = g_skipped_blocks;
    size_t block = 0;
    for (size_t r = 0; r < g_region_count; ++r) {
        uint64_t cache_page = ~(uint64_t)0;
        bool cache_ok = false;
        for (size_t off = 0; off < g_regions[r].len; off += OGMD_TOUCH_STATE_DIFF_BLOCK_SIZE) {
            const uint64_t addr = g_regions[r].addr + off;
            if (!diag_block_valid(block)) {
                block++;
                continue;
            }
            if (!diag_page_cached(ctx, addr, &cache_page, &cache_ok)) {
                skipped++;
                block++;
                continue;
            }
            uint8_t cur[OGMD_TOUCH_STATE_DIFF_BLOCK_SIZE];
            memcpy(cur, ctx->mem_base + addr, sizeof(cur));
            const uint8_t *base = g_baseline + block * OGMD_TOUCH_STATE_DIFF_BLOCK_SIZE;
            if (diag_crc32(cur, sizeof(cur)) != g_base_crc[block]) {
                changed_blocks++;
                for (size_t w = 0; w < OGMD_TOUCH_STATE_DIFF_BLOCK_SIZE / 4; ++w) {
                    const uint32_t before = diag_load_u32(base + w * 4);
                    const uint32_t after = diag_load_u32(cur + w * 4);
                    if (before == after) continue;
                    changed++;
                    if (records < OGMD_TOUCH_STATE_DIFF_MAX_RECORDS) {
                        g_records[records].addr = addr + w * 4;
                        g_records[records].before = before;
                        g_records[records].after = after;
                        records++;
                    }
                }
            }
            block++;
        }
    }
    *out_records = records;
    *out_changed = changed;
    *out_blocks = changed_blocks;
    *out_skipped = skipped;
}

static void diag_finish_event(GuestContext *ctx, uint32_t buttons_after) {
    if (g_state != DIAG_AFTER_WAIT) return;
    uint32_t n_records = 0, n_changed = 0, n_blocks = 0, skipped = 0;
    pthread_mutex_lock(&ctx->vm_mutex);
    diag_diff(ctx, &n_records, &n_changed, &n_blocks, &skipped);
    pthread_mutex_unlock(&ctx->vm_mutex);

    const uint32_t frames = g_frame - g_press_frame;
    uint16_t flags = 0;
    if (g_scan_truncated) flags |= OGMD_TOUCH_STATE_DIFF_FLAG_SCAN_TRUNCATED;
    if (g_tail_skipped) flags |= OGMD_TOUCH_STATE_DIFF_FLAG_UNALIGNED_TAIL;
    if (skipped > 0) flags |= OGMD_TOUCH_STATE_DIFF_FLAG_SKIPPED_NONRESIDENT;
    if (n_changed > n_records) flags |= OGMD_TOUCH_STATE_DIFF_FLAG_RECORDS_TRUNCATED;

    // Hard total-file cap (normally unreachable with 8 events x 4096 records).
    if (g_file != NULL) {
        const size_t event_at_least = OGMD_TOUCH_STATE_DIFF_EVENT_HEADER_SIZE;
        if (g_file_bytes + event_at_least > OGMD_TOUCH_STATE_DIFF_MAX_FILE_BYTES) {
            flags |= OGMD_TOUCH_STATE_DIFF_FLAG_FILE_TRUNCATED;
            n_records = 0;
            diag_log("STATE_DIFF truncated=file cap=%u path=%s",
                     (unsigned)OGMD_TOUCH_STATE_DIFF_MAX_FILE_BYTES, diag_resolve_path());
        } else {
            const size_t room = OGMD_TOUCH_STATE_DIFF_MAX_FILE_BYTES - g_file_bytes - event_at_least;
            const size_t max_by_file = room / OGMD_TOUCH_STATE_DIFF_RECORD_SIZE;
            if (n_records > max_by_file) {
                n_records = (uint32_t)max_by_file;
                flags |= OGMD_TOUCH_STATE_DIFF_FLAG_FILE_TRUNCATED;
                diag_log("STATE_DIFF truncated=file stored=%u of=%u cap=%u path=%s", (unsigned)n_records,
                         (unsigned)n_changed, (unsigned)OGMD_TOUCH_STATE_DIFF_MAX_FILE_BYTES,
                         diag_resolve_path());
            }
        }
    }

    const uint32_t seq = g_events_written;
    bool write_ok = (g_file != NULL);
    if (g_file != NULL) {
        write_ok = diag_put_u32(g_file, OGMD_TOUCH_STATE_DIFF_EVENT_MAGIC) &&
                   diag_put_u16(g_file, (uint16_t)g_event_dirs) && diag_put_u16(g_file, flags) &&
                   diag_put_u32(g_file, seq) && diag_put_u32(g_file, g_event_player) &&
                   diag_put_u32(g_file, g_buttons_before) && diag_put_u32(g_file, buttons_after) &&
                   diag_put_u32(g_file, n_records) && diag_put_u32(g_file, n_changed) &&
                   diag_put_u32(g_file, n_blocks) && diag_put_u32(g_file, skipped) &&
                   diag_put_u64(g_file, (uint64_t)g_scanned_bytes) &&
                   diag_put_u64(g_file, g_eligible_bytes) && diag_put_u32(g_file, frames) &&
                   diag_put_u32(g_file, g_after_reads);
        for (uint32_t i = 0; write_ok && i < n_records; ++i) {
            write_ok = diag_put_u64(g_file, g_records[i].addr) &&
                       diag_put_u32(g_file, g_records[i].before) &&
                       diag_put_u32(g_file, g_records[i].after);
        }
        if (write_ok) {
            g_file_bytes += OGMD_TOUCH_STATE_DIFF_EVENT_HEADER_SIZE +
                            (size_t)n_records * OGMD_TOUCH_STATE_DIFF_RECORD_SIZE;
            fflush(g_file);
            if (ferror(g_file)) write_ok = false;
        }
        if (!write_ok) {
            diag_log("STATE_DIFF disabled reason=file_write_failed seq=%u path=%s", (unsigned)seq,
                     diag_resolve_path());
            g_finished = true;
        }
    } else {
        diag_log("STATE_DIFF disabled reason=no_output seq=%u", (unsigned)seq);
        g_finished = true;
    }

    if (write_ok) {
        g_events_written++;
        const char *trunc_rec = (flags & OGMD_TOUCH_STATE_DIFF_FLAG_RECORDS_TRUNCATED) ? " TRUNCATED_RECORDS" : "";
        const char *trunc_scan = (flags & OGMD_TOUCH_STATE_DIFF_FLAG_SCAN_TRUNCATED) ? " TRUNCATED_SCAN" : "";
        const char *trunc_file = (flags & OGMD_TOUCH_STATE_DIFF_FLAG_FILE_TRUNCATED) ? " TRUNCATED_FILE" : "";
        diag_log("STATE_DIFF event seq=%u dir=0x%02x player=%u buttonsBefore=0x%08x "
                 "buttonsAfter=0x%08x frames=%u afterReads=%u records=%u changed=%u blocks=%u "
                 "skipped=%u scanned=%llu eligible=%llu flags=0x%x fileBytes=%llu path=%s%s%s%s",
                 (unsigned)seq, (unsigned)g_event_dirs, (unsigned)g_event_player,
                 (unsigned)g_buttons_before, (unsigned)buttons_after, (unsigned)frames,
                 (unsigned)g_after_reads, (unsigned)n_records, (unsigned)n_changed,
                 (unsigned)n_blocks, (unsigned)skipped,
                 (unsigned long long)g_scanned_bytes, (unsigned long long)g_eligible_bytes,
                 (unsigned)flags, (unsigned long long)g_file_bytes, diag_resolve_path(), trunc_rec,
                 trunc_scan, trunc_file);
        if (flags & OGMD_TOUCH_STATE_DIFF_FLAG_SCAN_TRUNCATED) {
            diag_log("STATE_DIFF truncated=scan eligible=%llu scanned=%llu",
                     (unsigned long long)g_eligible_bytes, (unsigned long long)g_scanned_bytes);
        }
        for (uint32_t i = 0; i < n_records && i < 4; ++i) {
            diag_log("STATE_DIFF record seq=%u addr=0x%llx before=0x%08x after=0x%08x", (unsigned)seq,
                     (unsigned long long)g_records[i].addr, (unsigned)g_records[i].before,
                     (unsigned)g_records[i].after);
        }
        if (g_events_written >= OGMD_TOUCH_STATE_DIFF_MAX_EVENTS) {
            g_finished = true;
            diag_log("STATE_DIFF done events=%u", (unsigned)g_events_written);
        }
    }
    g_state = DIAG_IDLE;
    g_after_reads = 0;
}

void ogmd_touch_state_diff_on_pad_read(GuestContext *ctx, uint32_t buttons, bool valid) {
    if (!ogmd_touch_state_diff_env_enabled()) return;
    if (g_finished) return;
    if (!valid) return; // no delivered pad state: do not advance edges or frame count
    if (ctx == NULL || ctx->mem_base == NULL) return;
    // Same root-context rule as the direct-touch consume hook: worker pad
    // polls must not take snapshots or touch the root state machine.
    if (ctx->process_ctx != ctx) return;

    // Resolve the player metadata from the input manager while holding
    // ctx->vm_mutex.  The extent list is mutated (split/coalesced/freed) by
    // recomp_runtime.c under this mutex, and the renderer can take the same
    // mutex concurrently, so the extent walk inside diag_read_* is not safe
    // without it.  Release the mutex immediately after these reads: the
    // state-machine calls below (diag_begin_event / diag_finish_event) take
    // the mutex themselves and must never be entered while it is held.
    uint64_t input = 0;
    uint32_t disabled = 0;
    uint32_t slot = 0;
    uint32_t player = 0;
    int read_status = 0; // 0 ok, 1 input ptr, 2 input state, 3 disabled
    const int lock_rc = pthread_mutex_lock(&ctx->vm_mutex);
    if (lock_rc != 0) {
        diag_abort_event("vm_mutex_lock_failed", 0);
        g_prev_valid = false;
        g_prev_buttons = 0;
        return;
    }
    if (!diag_read_u64(ctx, DIAG_INPUT_MANAGER_PTR, &input) || input == 0) {
        read_status = 1;
    } else if (!diag_read_u32(ctx, input + DIAG_INPUT_DISABLED_OFF, &disabled) ||
               !diag_read_u32(ctx, input + DIAG_INPUT_PLAYER_OFF, &slot)) {
        read_status = 2;
    } else if (disabled != 0) {
        read_status = 3;
    } else {
        player = (slot < 4u) ? slot : 0u;
    }
    const int unlock_rc = pthread_mutex_unlock(&ctx->vm_mutex);
    if (unlock_rc != 0) {
        diag_abort_event("vm_mutex_unlock_failed", 0);
        g_prev_valid = false;
        g_prev_buttons = 0;
        return;
    }
    if (read_status == 1) {
        diag_abort_event("input_ptr_unreadable", 0);
        g_prev_valid = false;
        g_prev_buttons = 0;
        return;
    }
    if (read_status == 2) {
        diag_abort_event("input_state_unreadable", 0);
        g_prev_valid = false;
        g_prev_buttons = 0;
        return;
    }
    if (read_status == 3) {
        diag_abort_event("input_disabled", 0);
        g_prev_valid = false;
        g_prev_buttons = 0;
        return;
    }

    g_frame++;
    // `buttons` is the exact OrbisPadData.buttons just returned by the real
    // ScePad read.  Edges come from our own shadow, never from the guest's
    // previous-frame input+0x108 state.
    const uint32_t dirs = buttons & DIAG_DIRECTION_MASK;
    const uint32_t prev_dirs = g_prev_buttons & DIAG_DIRECTION_MASK;
    if (g_state == DIAG_WAIT_RELEASE && player != g_event_player) {
        diag_abort_event("player_changed", buttons);
    }
    if (g_state == DIAG_IDLE) {
        if (g_prev_valid && dirs != 0 && prev_dirs == 0 && player == g_prev_player) {
            if (g_events_written >= OGMD_TOUCH_STATE_DIFF_MAX_EVENTS) {
                g_finished = true;
                diag_log("STATE_DIFF done events=%u", (unsigned)g_events_written);
            } else if (diag_begin_event(ctx, player, buttons, dirs)) {
                // state entered DIAG_WAIT_RELEASE with the baseline captured
            }
        }
    } else if (g_state == DIAG_WAIT_RELEASE) {
        if (dirs == 0) {
            g_state = DIAG_AFTER_WAIT;
            g_after_reads = 0;
            g_buttons_after = buttons;
        } else if (g_frame - g_press_frame > OGMD_TOUCH_STATE_DIFF_MAX_HELD_READS) {
            diag_abort_event("held_timeout", buttons);
        }
    } else if (g_state == DIAG_AFTER_WAIT) {
        if (dirs != 0) {
            // A new press arrived before the settle window finished.  Close
            // the old event from the last zero-direction observation, then
            // open the new one on this same read (its baseline is still taken
            // before the guest executes the new press).
            diag_finish_event(ctx, g_buttons_after);
            if (!g_finished) {
                if (g_events_written >= OGMD_TOUCH_STATE_DIFF_MAX_EVENTS) {
                    g_finished = true;
                    diag_log("STATE_DIFF done events=%u", (unsigned)g_events_written);
                } else {
                    (void)diag_begin_event(ctx, player, buttons, dirs);
                }
            }
        } else {
            g_after_reads++;
            g_buttons_after = buttons;
            if (g_after_reads >= OGMD_TOUCH_STATE_DIFF_AFTER_READS) {
                diag_finish_event(ctx, buttons);
            }
        }
    }
    g_prev_buttons = buttons;
    g_prev_player = player;
    g_prev_valid = true;
}

void ogmd_touch_state_diff_reset(void) {
    if (g_file != NULL) {
        fclose(g_file);
        g_file = NULL;
    }
    free(g_baseline);
    free(g_base_crc);
    free(g_base_valid);
    g_baseline = NULL;
    g_base_crc = NULL;
    g_base_valid = NULL;
    g_buffers_ready = false;
    g_peak_alloc_bytes = 0;
    g_file_failed = false;
    g_file_bytes = 0;
    g_events_written = 0;
    g_state = DIAG_IDLE;
    g_finished = false;
    g_prev_buttons = 0;
    g_prev_player = 0;
    g_prev_valid = false;
    g_frame = 0;
    g_press_frame = 0;
    g_event_dirs = 0;
    g_event_player = 0;
    g_buttons_before = 0;
    g_buttons_after = 0;
    g_after_reads = 0;
    g_region_count = 0;
    g_blocks = 0;
    g_scanned_bytes = 0;
    g_eligible_bytes = 0;
    g_scan_truncated = false;
    g_tail_skipped = false;
    g_skipped_blocks = 0;
    g_ready_logged = false;
    g_resolved_path[0] = '\0';
}
