// SPDX-License-Identifier: GPL-2.0-or-later
//
// Port of android/.../SaveFunds.java (Android 1.9) for the iOS touch overlay.
// Only the funds fields and their linked PSF DETAIL copy are changed.
#ifdef _WIN32
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#endif
#include "ogmd_save_funds.h"

#include <ctype.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sched.h>
#include <unistd.h>
#endif

#define OGMD_SYS_SIZE 26164u
#define OGMD_SFO_SIZE 1600u
#define OGMD_BIN_SIZE 1328u
#define OGMD_SYS_MAGIC 0x40900000u
#define OGMD_SYS_FUNDS_A 640u
#define OGMD_SYS_FUNDS_B 644u
#define OGMD_SFO_DETAIL 260u
#define OGMD_BIN_DETAIL 256u
#define OGMD_DETAIL_CAP 1024u
#define OGMD_PATH_MAX 2048
#define OGMD_ERROR_TEXT_MAX 192

typedef struct OgmdLoadedSlot {
    uint8_t sys[OGMD_SYS_SIZE];
    uint8_t sfo[OGMD_SFO_SIZE];
    uint8_t bin[OGMD_BIN_SIZE];
    int funds;
    size_t digit_start; // byte offset in the DETAIL string (at SFO 260)
    size_t digit_end;
} OgmdLoadedSlot;

static atomic_flag g_ogmd_funds_lock = ATOMIC_FLAG_INIT;

#ifdef OGMD_FUNDS_TEST_FAILPOINTS
static uint32_t g_ogmd_test_fail_mask;

void ogmd_funds_test_arm_failure(int point) {
    if (point > 0 && point < 32) g_ogmd_test_fail_mask |= (1u << point);
}

void ogmd_funds_test_clear_failures(void) {
    g_ogmd_test_fail_mask = 0;
}

static bool ogmd_test_take_failure(int point) {
    if (point <= 0 || point >= 32) return false;
    const uint32_t bit = 1u << point;
    if ((g_ogmd_test_fail_mask & bit) == 0) return false;
    g_ogmd_test_fail_mask &= ~bit;
    return true;
}
#define OGMD_TEST_FAIL_BACKUP_AFTER_SYS OGMD_FUNDS_TEST_FAIL_BACKUP_AFTER_SYS
#define OGMD_TEST_FAIL_BACKUP_BEFORE_VERIFY OGMD_FUNDS_TEST_FAIL_BACKUP_BEFORE_VERIFY
#define OGMD_TEST_FAIL_EDIT_AFTER_SYS OGMD_FUNDS_TEST_FAIL_EDIT_AFTER_SYS
#define OGMD_TEST_FAIL_EDIT_ROLLBACK_BEFORE_SYS OGMD_FUNDS_TEST_FAIL_EDIT_ROLLBACK_BEFORE_SYS
#define OGMD_TEST_FAIL_RESTORE_AFTER_SYS OGMD_FUNDS_TEST_FAIL_RESTORE_AFTER_SYS
#define OGMD_TEST_FAIL_RESTORE_ROLLBACK_BEFORE_SYS OGMD_FUNDS_TEST_FAIL_RESTORE_ROLLBACK_BEFORE_SYS
#else
#define ogmd_test_take_failure(point) (false)
#define OGMD_TEST_FAIL_BACKUP_AFTER_SYS 0
#define OGMD_TEST_FAIL_BACKUP_BEFORE_VERIFY 0
#define OGMD_TEST_FAIL_EDIT_AFTER_SYS 0
#define OGMD_TEST_FAIL_EDIT_ROLLBACK_BEFORE_SYS 0
#define OGMD_TEST_FAIL_RESTORE_AFTER_SYS 0
#define OGMD_TEST_FAIL_RESTORE_ROLLBACK_BEFORE_SYS 0
#endif

static void ogmd_funds_lock(void) {
    while (atomic_flag_test_and_set_explicit(&g_ogmd_funds_lock, memory_order_acquire)) {
#ifdef _WIN32
        Sleep(0);
#else
        sched_yield();
#endif
    }
}

static void ogmd_funds_unlock(void) {
    atomic_flag_clear_explicit(&g_ogmd_funds_lock, memory_order_release);
}

static uint16_t rd16le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t rd32be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void wr32le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void wr32be(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xffu);
    p[1] = (uint8_t)((v >> 16) & 0xffu);
    p[2] = (uint8_t)((v >> 8) & 0xffu);
    p[3] = (uint8_t)(v & 0xffu);
}

static bool path_slice(const char *path, char *out, size_t out_size, const char **name_out) {
    if (!path || !*path || out_size == 0) return false;
    size_t len = strlen(path);
    while (len > 1 && (path[len - 1] == '/' || path[len - 1] == '\\')) --len;
    if (len >= out_size) return false;
    memcpy(out, path, len);
    out[len] = '\0';
    if (name_out) {
        const char *slash = strrchr(out, '/');
        const char *bslash = strrchr(out, '\\');
        if (bslash && (!slash || bslash > slash)) slash = bslash;
        *name_out = slash ? slash + 1 : out;
    }
    return true;
}

bool ogmd_funds_slot_name_valid(const char *name) {
    static const char prefix[] = "SAVEDATA-OMI-SCN";
    if (!name || strncmp(name, prefix, sizeof(prefix) - 1) != 0) return false;
    const size_t plen = sizeof(prefix) - 1;
    if (strlen(name) != plen + 14) return false;
    for (size_t i = 0; i < 14; ++i) {
        if (name[plen + i] < '0' || name[plen + i] > '9') return false;
    }
    return true;
}

static bool path_is_symlink(const char *path) {
#ifdef _WIN32
    (void)path;
    return false;
#else
    struct stat st;
    if (lstat(path, &st) != 0) return false;
    return S_ISLNK(st.st_mode) != 0;
#endif
}

static bool path_exists(const char *path) {
#ifdef _WIN32
    struct _stat st;
    return _stat(path, &st) == 0;
#else
    struct stat st;
    return lstat(path, &st) == 0;
#endif
}

static bool path_is_directory(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return false;
    return (st.st_mode & S_IFDIR) != 0;
}

static bool remove_file_if_exists(const char *path) {
    if (!path_exists(path)) return true;
    return remove(path) == 0;
}

static bool remove_dir_if_exists(const char *path) {
    if (!path_exists(path)) return true;
#ifdef _WIN32
    return _rmdir(path) == 0;
#else
    return rmdir(path) == 0;
#endif
}

static bool file_size(const char *path, long *out_size) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    const long n = ftell(f);
    fclose(f);
    if (n < 0) return false;
    if (out_size) *out_size = n;
    return true;
}

static bool file_nonempty(const char *path) {
    long size = 0;
    return file_size(path, &size) && size > 0;
}

static bool read_exact_file(const char *path, uint8_t *dst, size_t size) {
    if (path_is_symlink(path)) return false;
    long actual = 0;
    if (!file_size(path, &actual) || actual != (long)size) return false;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    const size_t got = fread(dst, 1, size, f);
    const int extra = fgetc(f);
    fclose(f);
    return got == size && extra == EOF;
}

static bool join_path(char *out, size_t out_size, const char *base, const char *leaf) {
    if (!out || out_size == 0) return false;
    const int n = snprintf(out, out_size, "%s/%s", base, leaf);
    return n > 0 && (size_t)n < out_size;
}

bool ogmd_funds_saves_root(const char *savedata_dir, const char *data_dir,
                           const char *documents_dir, char *out, size_t out_size) {
    if (!out || out_size == 0) return false;
    out[0] = '\0';
    int n = -1;
    if (savedata_dir && *savedata_dir) {
        n = snprintf(out, out_size, "%s", savedata_dir);
    } else if (data_dir && *data_dir) {
        n = snprintf(out, out_size, "%s/saves", data_dir);
    } else if (documents_dir && *documents_dir) {
        n = snprintf(out, out_size, "%s/PS4Recomp/saves", documents_dir);
    } else {
        return false;
    }
    if (n <= 0 || (size_t)n >= out_size) {
        out[0] = '\0';
        return false;
    }
    return true;
}

#ifdef _WIN32
static bool make_dir(const char *path) {
    if (_mkdir(path) == 0) return true;
    return errno == EEXIST;
}
#else
static bool make_dir(const char *path) {
    if (mkdir(path, 0700) == 0) return true;
    return errno == EEXIST;
}
#endif

static bool make_path_dirs(const char *path) {
    char tmp[OGMD_PATH_MAX];
    if (!path || strlen(path) >= sizeof(tmp)) return false;
    strcpy(tmp, path);
    char *p = tmp + 1;
#ifdef _WIN32
    if (isalpha((unsigned char)tmp[0]) && tmp[1] == ':') p = tmp + 2;
#endif
    for (; *p; ++p) {
        if (*p != '/' && *p != '\\') continue;
#ifdef _WIN32
        if (p == tmp + 2 && tmp[1] == ':') continue; // "C:" is a drive, not a directory to create
#endif
        const char saved = *p;
        *p = '\0';
        if (*tmp && !make_dir(tmp) && errno != EEXIST) return false;
        *p = saved;
    }
    return make_dir(tmp);
}

static bool write_file_atomic(const char *path, const uint8_t *data, size_t size) {
    char tmp[OGMD_PATH_MAX];
    const int n = snprintf(tmp, sizeof(tmp), "%s.ogmd-tmp", path);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return false;
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    const size_t put = fwrite(data, 1, size, f);
    const int flush_rc = fflush(f);
#ifndef _WIN32
    const int sync_rc = fsync(fileno(f));
#else
    const int sync_rc = 0;
#endif
    const int close_rc = fclose(f);
    if (put != size || flush_rc != 0 || sync_rc != 0 || close_rc != 0) {
        remove(tmp);
        return false;
    }
#ifdef _WIN32
    remove(path);
#endif
    if (rename(tmp, path) != 0) {
        remove(tmp);
        return false;
    }
    return true;
}

static bool slot_parts(const char *slot_dir, char *norm, size_t norm_size, const char **name,
                       char *sce_sys, size_t sce_sys_size) {
    if (!path_slice(slot_dir, norm, norm_size, name)) return false;
    if (!ogmd_funds_slot_name_valid(*name)) return false;
    if (!join_path(sce_sys, sce_sys_size, norm, "sce_sys")) return false;
    return true;
}

static bool backup_paths(const char *norm, const char *name, char *budget, size_t budget_size,
                         char *backup_dir, size_t backup_dir_size) {
    char parent[OGMD_PATH_MAX];
    if (strlen(norm) >= sizeof(parent)) return false;
    strcpy(parent, norm);
    char *slash = strrchr(parent, '/');
    if (!slash) slash = strrchr(parent, '\\');
    if (!slash || slash == parent) return false;
    *slash = '\0';
    if (!join_path(budget, budget_size, parent, ".moon-funds-backup")) return false;
    if (!join_path(backup_dir, backup_dir_size, budget, name)) return false;
    return true;
}

typedef struct OgmdBackupPaths {
    char budget[OGMD_PATH_MAX];
    char base[OGMD_PATH_MAX];
    char stage[OGMD_PATH_MAX];
    char old[OGMD_PATH_MAX];
} OgmdBackupPaths;

typedef struct OgmdBuyBackupTxn {
    OgmdBackupPaths paths;
    bool had_previous;
    bool published;
} OgmdBuyBackupTxn;

static bool backup_layout(const char *norm, const char *name, OgmdBackupPaths *out) {
    if (!out) return false;
    if (!backup_paths(norm, name, out->budget, sizeof(out->budget),
                      out->base, sizeof(out->base)))
        return false;
    // Keep the leaf name equal to the slot name so the normal slot loader
    // (including its SFO directory field check) can validate each backup.
    const int ns = snprintf(out->stage, sizeof(out->stage), "%s/.staging/%s",
                            out->budget, name);
    const int no = snprintf(out->old, sizeof(out->old), "%s/.previous/%s",
                            out->budget, name);
    return ns > 0 && (size_t)ns < sizeof(out->stage) &&
           no > 0 && (size_t)no < sizeof(out->old);
}

// Remove only the five files and two directories owned by a backup tree.
// Unexpected extra entries make the final rmdir fail, which keeps the
// caller fail-closed instead of recursively deleting unknown data.
static bool remove_known_backup_tree(const char *base) {
    if (!path_exists(base)) return true;
    if (path_is_symlink(base)) return remove(base) == 0;
    if (!path_is_directory(base)) return false;
    char sce[OGMD_PATH_MAX], path[OGMD_PATH_MAX];
    if (!join_path(sce, sizeof(sce), base, "sce_sys")) return false;
    if (path_is_symlink(sce)) return false;
    if (!join_path(path, sizeof(path), base, "SYSDATA.SAV") || !remove_file_if_exists(path)) return false;
    if (!join_path(path, sizeof(path), base, "PARMDAT.SAV") || !remove_file_if_exists(path)) return false;
    if (!join_path(path, sizeof(path), base, "SYSFLAG.SAV") || !remove_file_if_exists(path)) return false;
    if (!join_path(path, sizeof(path), sce, "param.sfo") || !remove_file_if_exists(path)) return false;
    if (!join_path(path, sizeof(path), sce, "param.bin") || !remove_file_if_exists(path)) return false;
    if (path_exists(sce) && !remove_dir_if_exists(sce)) return false;
    return remove_dir_if_exists(base);
}

// Java SaveFunds.text(): a NUL terminated UTF-8 string inside a fixed field.
static bool bounded_cstr(const uint8_t *base, size_t cap, size_t *out_len) {
    for (size_t i = 0; i < cap; ++i) {
        if (base[i] == 0) {
            *out_len = i;
            return true;
        }
    }
    return false;
}

static bool string_is(const uint8_t *value, uint32_t length, const char *expected) {
    const size_t want = strlen(expected);
    if (!value || length != want + 1) return false;
    return memcmp(value, expected, want) == 0 && value[want] == 0;
}

// Port of SaveMetadata.check(file, slot).  Only the eight-field CUSA04712
// scenario PSF is accepted; unsigned/size arithmetic is bounds checked.
static bool check_sfo_metadata(const uint8_t sfo[OGMD_SFO_SIZE], const char *slot) {
    if (rd32le(sfo) != 0x46535000u || rd32le(sfo + 4) != 0x101u) return false;
    const uint32_t keys = rd32le(sfo + 8);
    const uint32_t data = rd32le(sfo + 12);
    const uint32_t count = rd32le(sfo + 16);
    if (count == 0 || count > (OGMD_SFO_SIZE - 20) / 16) return false;
    if (keys < 20 + count * 16 || keys >= data || data >= OGMD_SFO_SIZE || (data & 3u) != 0) return false;
    bool used[OGMD_SFO_SIZE];
    memset(used, 0, sizeof(used));
    char names[64][64];
    if (count > 64) return false;
    bool has_title_id = false;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *e = sfo + 20 + (size_t)i * 16;
        const uint32_t k = keys + rd16le(e);
        const uint32_t format = rd16le(e + 2);
        const uint32_t length = rd32le(e + 4);
        const uint32_t capacity = rd32le(e + 8);
        const uint32_t offset = rd32le(e + 12);
        if (k >= data || (k != keys && sfo[k - 1] != 0)) return false;
        if (length > capacity || capacity == 0 || (offset & 3u) != 0) return false;
        if ((uint64_t)data + offset + capacity > OGMD_SFO_SIZE) return false;
        size_t nlen = 0;
        while (k + nlen < data && sfo[k + nlen] != 0) ++nlen;
        if (nlen == 0 || k + nlen >= data || nlen >= sizeof(names[0])) return false;
        char name[64];
        memcpy(name, sfo + k, nlen);
        name[nlen] = '\0';
        for (uint32_t j = 0; j < i; ++j) {
            if (strcmp(names[j], name) == 0) return false;
        }
        memcpy(names[i], name, nlen + 1);
        const uint32_t start = data + offset;
        for (uint32_t j = 0; j < capacity; ++j) {
            if (used[start + j]) return false;
            used[start + j] = true;
        }
        if (format != 4 && format != 0x204 && !(format == 0x404 && length == 4 && capacity == 4)) return false;
        const uint8_t *value = NULL;
        if (format == 0x204) {
            if (length == 0 || sfo[start + length - 1] != 0) return false;
            for (uint32_t j = 0; j + 1 < length; ++j) {
                if (sfo[start + j] == 0) return false;
            }
            value = sfo + start;
        }
        if (strcmp(name, "TITLE_ID") == 0) {
            if (!string_is(value, length, "CUSA04712") || capacity != 16) return false;
            has_title_id = true;
        }
        if (strcmp(name, "SAVEDATA_DIRECTORY") == 0) {
            if (!string_is(value, length, slot) || capacity != 32) return false;
        } else if (strcmp(name, "ACCOUNT_ID") == 0 || strcmp(name, "SAVEDATA_BLOCKS") == 0) {
            if (format != 4 || length != 8 || capacity != 8) return false;
        } else if (strcmp(name, "SAVEDATA_LIST_PARAM") == 0) {
            if (format != 0x404) return false;
        } else if (strcmp(name, "MAINTITLE") == 0 || strcmp(name, "SUBTITLE") == 0) {
            if (!value || capacity != 128) return false;
        } else if (strcmp(name, "DETAIL") == 0) {
            if (!value || capacity != 1024) return false;
        } else if (strcmp(name, "TITLE_ID") != 0) {
            return false;
        }
    }
    return has_title_id && count == 8;
}

static bool digits_equal_int(const uint8_t *digits, size_t n, int value) {
    char buf[16];
    const int w = snprintf(buf, sizeof(buf), "%d", value);
    return w > 0 && (size_t)w == n && memcmp(digits, buf, n) == 0;
}

// Counterpart of SaveFunds.FIELD = "資金：([0-9]{1,8})(?=\\r?\\n|$)".
// We deliberately require the full digit run after the label to be 1..8
// digits; Android's regex could match a suffix of a 9-digit malformed number.
static bool find_funds_text(const uint8_t *detail, size_t len, int old, size_t *out_start,
                            size_t *out_end) {
    static const uint8_t label[] = {
        0xe8, 0xb3, 0x87, // 資
        0xe9, 0x87, 0x91, // 金
        0xef, 0xbc, 0x9a  // ：
    };
    size_t found_start = 0, found_end = 0;
    int found = 0;
    for (size_t i = 0; i + sizeof(label) <= len; ++i) {
        if (memcmp(detail + i, label, sizeof(label)) != 0) continue;
        const size_t d = i + sizeof(label);
        size_t q = d;
        while (q < len && detail[q] >= '0' && detail[q] <= '9') ++q;
        const size_t nd = q - d;
        const bool term = q == len || detail[q] == '\n' ||
                          (detail[q] == '\r' && q + 1 < len && detail[q + 1] == '\n');
        if (nd < 1 || nd > 8 || !term) continue;
        if (!digits_equal_int(detail + d, nd, old)) return false;
        found_start = d;
        found_end = q;
        ++found;
        if (found > 1) return false;
    }
    if (found != 1) return false;
    *out_start = found_start;
    *out_end = found_end;
    return true;
}

static OgmdFundsError load_slot(const char *slot_dir, OgmdLoadedSlot *out) {
    if (!slot_dir || !out) return OGMD_FUNDS_ERR_INVALID;
    char norm[OGMD_PATH_MAX], sce_sys[OGMD_PATH_MAX];
    const char *name = NULL;
    if (!slot_parts(slot_dir, norm, sizeof(norm), &name, sce_sys, sizeof(sce_sys)))
        return OGMD_FUNDS_ERR_UNSUPPORTED;
    if (path_is_symlink(norm) || path_is_symlink(sce_sys)) return OGMD_FUNDS_ERR_UNSUPPORTED;
    char path[OGMD_PATH_MAX];
    if (!join_path(path, sizeof(path), norm, "PARMDAT.SAV") || !file_nonempty(path) || path_is_symlink(path))
        return OGMD_FUNDS_ERR_UNSUPPORTED;
    if (!join_path(path, sizeof(path), norm, "SYSFLAG.SAV") || !file_nonempty(path) || path_is_symlink(path))
        return OGMD_FUNDS_ERR_UNSUPPORTED;
    if (!join_path(path, sizeof(path), norm, "SYSDATA.SAV")) return OGMD_FUNDS_ERR_UNSUPPORTED;
    if (!read_exact_file(path, out->sys, OGMD_SYS_SIZE)) return OGMD_FUNDS_ERR_UNSUPPORTED;
    if (rd32be(out->sys) != OGMD_SYS_MAGIC) return OGMD_FUNDS_ERR_UNSUPPORTED;
    const int old = (int)rd32be(out->sys + OGMD_SYS_FUNDS_A);
    if (old < 0 || old > OGMD_FUNDS_MAX) return OGMD_FUNDS_ERR_UNSUPPORTED;
    if ((int)rd32be(out->sys + OGMD_SYS_FUNDS_B) != old) return OGMD_FUNDS_ERR_UNSUPPORTED;
    if (!join_path(path, sizeof(path), sce_sys, "param.sfo") || !read_exact_file(path, out->sfo, OGMD_SFO_SIZE))
        return OGMD_FUNDS_ERR_UNSUPPORTED;
    if (!join_path(path, sizeof(path), sce_sys, "param.bin") || !read_exact_file(path, out->bin, OGMD_BIN_SIZE))
        return OGMD_FUNDS_ERR_UNSUPPORTED;
    if (!check_sfo_metadata(out->sfo, name)) return OGMD_FUNDS_ERR_UNSUPPORTED;
    // SaveFunds.java's fixed layout checks for the DETAIL record.
    if (rd32le(out->sfo + 12) != 252 || rd32le(out->sfo + 44) != 1024 ||
        rd32le(out->sfo + 48) != 8 || rd16le(out->sfo + 38) != 0x204)
        return OGMD_FUNDS_ERR_UNSUPPORTED;
    const uint32_t keys = rd32le(out->sfo + 8);
    const uint32_t nameoff = keys + rd16le(out->sfo + 36);
    if (nameoff > 245 || memcmp(out->sfo + nameoff, "DETAIL\0", 7) != 0) return OGMD_FUNDS_ERR_UNSUPPORTED;
    size_t sfo_len = 0, bin_len = 0;
    if (!bounded_cstr(out->sfo + OGMD_SFO_DETAIL, OGMD_DETAIL_CAP, &sfo_len) ||
        !bounded_cstr(out->bin + OGMD_BIN_DETAIL, OGMD_DETAIL_CAP, &bin_len))
        return OGMD_FUNDS_ERR_UNSUPPORTED;
    if (sfo_len != bin_len || sfo_len == 0 ||
        memcmp(out->sfo + OGMD_SFO_DETAIL, out->bin + OGMD_BIN_DETAIL, sfo_len) != 0)
        return OGMD_FUNDS_ERR_UNSUPPORTED;
    if (sfo_len + 1 != rd32le(out->sfo + 40)) return OGMD_FUNDS_ERR_UNSUPPORTED;
    if (!find_funds_text(out->sfo + OGMD_SFO_DETAIL, sfo_len, old, &out->digit_start, &out->digit_end))
        return OGMD_FUNDS_ERR_UNSUPPORTED;
    out->funds = old;
    return OGMD_FUNDS_OK;
}

static OgmdFundsError apply_funds(OgmdLoadedSlot *slot, int amount) {
    if (!slot || amount < 0 || amount > OGMD_FUNDS_MAX) return OGMD_FUNDS_ERR_RANGE;
    char number[16];
    const int nw = snprintf(number, sizeof(number), "%d", amount);
    if (nw <= 0 || (size_t)nw >= sizeof(number)) return OGMD_FUNDS_ERR_INVALID;
    const uint32_t encoded_len = rd32le(slot->sfo + 40);
    if (encoded_len == 0) return OGMD_FUNDS_ERR_UNSUPPORTED;
    const size_t old_detail_len = encoded_len - 1;
    if (old_detail_len >= OGMD_DETAIL_CAP || slot->digit_end > old_detail_len ||
        slot->digit_start > slot->digit_end)
        return OGMD_FUNDS_ERR_UNSUPPORTED;
    const size_t new_len = (size_t)nw;
    const size_t prefix = slot->digit_start;
    const size_t suffix = old_detail_len - slot->digit_end;
    const size_t updated_len = prefix + new_len + suffix;
    if (updated_len >= OGMD_DETAIL_CAP) return OGMD_FUNDS_ERR_UNSUPPORTED;
    uint8_t new_detail[OGMD_DETAIL_CAP];
    memset(new_detail, 0, sizeof(new_detail));
    memcpy(new_detail, slot->sfo + OGMD_SFO_DETAIL, prefix);
    memcpy(new_detail + prefix, number, new_len);
    memcpy(new_detail + prefix + new_len,
           slot->sfo + OGMD_SFO_DETAIL + slot->digit_end, suffix);
    memset(slot->sfo + OGMD_SFO_DETAIL, 0, OGMD_DETAIL_CAP);
    memset(slot->bin + OGMD_BIN_DETAIL, 0, OGMD_DETAIL_CAP);
    memcpy(slot->sfo + OGMD_SFO_DETAIL, new_detail, updated_len);
    memcpy(slot->bin + OGMD_BIN_DETAIL, new_detail, updated_len);
    wr32le(slot->sfo + 40, (uint32_t)(updated_len + 1));
    wr32be(slot->sys + OGMD_SYS_FUNDS_A, (uint32_t)amount);
    wr32be(slot->sys + OGMD_SYS_FUNDS_B, (uint32_t)amount);
    slot->funds = amount;
    return OGMD_FUNDS_OK;
}

static bool slot_matches_bytes(const char *slot_dir, const OgmdLoadedSlot *src) {
    char norm[OGMD_PATH_MAX], sce_sys[OGMD_PATH_MAX];
    const char *name = NULL;
    if (!src || !slot_parts(slot_dir, norm, sizeof(norm), &name, sce_sys, sizeof(sce_sys)))
        return false;
    char path[OGMD_PATH_MAX];
    uint8_t buf[OGMD_SYS_SIZE];
    if (!join_path(path, sizeof(path), norm, "SYSDATA.SAV") ||
        !read_exact_file(path, buf, OGMD_SYS_SIZE) ||
        memcmp(buf, src->sys, OGMD_SYS_SIZE) != 0)
        return false;
    if (!join_path(path, sizeof(path), sce_sys, "param.sfo") ||
        !read_exact_file(path, buf, OGMD_SFO_SIZE) ||
        memcmp(buf, src->sfo, OGMD_SFO_SIZE) != 0)
        return false;
    if (!join_path(path, sizeof(path), sce_sys, "param.bin") ||
        !read_exact_file(path, buf, OGMD_BIN_SIZE) ||
        memcmp(buf, src->bin, OGMD_BIN_SIZE) != 0)
        return false;
    return true;
}

// after_sys_failpoint is non-zero only in host fault-injection builds.  It
// simulates a failure after the first of the three renames has landed, which
// is the case where the in-memory rollback is essential.
static OgmdFundsError write_slot_files(const char *slot_dir, const OgmdLoadedSlot *src,
                                       int after_sys_failpoint) {
    (void)after_sys_failpoint;
    char norm[OGMD_PATH_MAX], sce_sys[OGMD_PATH_MAX];
    const char *name = NULL;
    if (!slot_parts(slot_dir, norm, sizeof(norm), &name, sce_sys, sizeof(sce_sys)))
        return OGMD_FUNDS_ERR_UNSUPPORTED;
    char sys[OGMD_PATH_MAX], sfo[OGMD_PATH_MAX], bin[OGMD_PATH_MAX];
    if (!join_path(sys, sizeof(sys), norm, "SYSDATA.SAV") ||
        !join_path(sfo, sizeof(sfo), sce_sys, "param.sfo") ||
        !join_path(bin, sizeof(bin), sce_sys, "param.bin"))
        return OGMD_FUNDS_ERR_IO;
    if (!write_file_atomic(sys, src->sys, OGMD_SYS_SIZE)) return OGMD_FUNDS_ERR_IO;
    if (ogmd_test_take_failure(after_sys_failpoint)) return OGMD_FUNDS_ERR_IO;
    if (!write_file_atomic(sfo, src->sfo, OGMD_SFO_SIZE)) return OGMD_FUNDS_ERR_IO;
    if (!write_file_atomic(bin, src->bin, OGMD_BIN_SIZE)) return OGMD_FUNDS_ERR_IO;
    return OGMD_FUNDS_OK;
}

// Stage and verify a complete three-file backup, then rotate it into place.
// The previous backup is only moved to .previous after the new stage has
// passed an exact byte comparison and the normal slot loader.  A failure in
// any earlier step leaves both the current save and the old backup untouched.
static OgmdFundsError begin_backup(const char *slot_dir, const OgmdLoadedSlot *orig,
                                   OgmdBuyBackupTxn *txn) {
    if (!txn || !orig) return OGMD_FUNDS_ERR_INVALID;
    memset(txn, 0, sizeof(*txn));
    char norm[OGMD_PATH_MAX], sce_sys[OGMD_PATH_MAX], stage_sce[OGMD_PATH_MAX];
    char stage_root[OGMD_PATH_MAX], previous_root[OGMD_PATH_MAX];
    char sys[OGMD_PATH_MAX], sfo[OGMD_PATH_MAX], bin[OGMD_PATH_MAX];
    char marker[OGMD_PATH_MAX];
    const uint8_t marker_byte = 1u;
    OgmdLoadedSlot check;
    const char *name = NULL;
    if (!slot_parts(slot_dir, norm, sizeof(norm), &name, sce_sys, sizeof(sce_sys)))
        return OGMD_FUNDS_ERR_UNSUPPORTED;
    if (!backup_layout(norm, name, &txn->paths)) return OGMD_FUNDS_ERR_IO;
    OgmdBackupPaths *bp = &txn->paths;
    if (!make_path_dirs(bp->budget)) return OGMD_FUNDS_ERR_IO;
    const int nsr = snprintf(stage_root, sizeof(stage_root), "%s/.staging", bp->budget);
    const int npr = snprintf(previous_root, sizeof(previous_root), "%s/.previous", bp->budget);
    if (nsr <= 0 || (size_t)nsr >= sizeof(stage_root) ||
        npr <= 0 || (size_t)npr >= sizeof(previous_root) ||
        !make_path_dirs(stage_root) || !make_path_dirs(previous_root))
        return OGMD_FUNDS_ERR_IO;
    if (path_is_symlink(bp->budget) || !path_is_directory(bp->budget) ||
        path_is_symlink(stage_root) || !path_is_directory(stage_root) ||
        path_is_symlink(previous_root) || !path_is_directory(previous_root) ||
        path_is_symlink(bp->base) || path_is_symlink(bp->stage) || path_is_symlink(bp->old))
        return OGMD_FUNDS_ERR_IO;
    if (path_exists(bp->stage)) {
        if (!path_is_directory(bp->stage) || !remove_known_backup_tree(bp->stage))
            return OGMD_FUNDS_ERR_IO;
    }
    if (!join_path(stage_sce, sizeof(stage_sce), bp->stage, "sce_sys") ||
        !make_path_dirs(stage_sce))
        return OGMD_FUNDS_ERR_IO;
    if (path_is_symlink(stage_sce) || !path_is_directory(stage_sce)) {
        (void)remove_known_backup_tree(bp->stage);
        return OGMD_FUNDS_ERR_IO;
    }
    if (!join_path(sys, sizeof(sys), bp->stage, "SYSDATA.SAV") ||
        !join_path(sfo, sizeof(sfo), stage_sce, "param.sfo") ||
        !join_path(bin, sizeof(bin), stage_sce, "param.bin"))
        goto fail;
    if (!write_file_atomic(sys, orig->sys, OGMD_SYS_SIZE)) goto fail;
    if (ogmd_test_take_failure(OGMD_TEST_FAIL_BACKUP_AFTER_SYS)) goto fail;
    if (!write_file_atomic(sfo, orig->sfo, OGMD_SFO_SIZE)) goto fail;
    if (!write_file_atomic(bin, orig->bin, OGMD_BIN_SIZE)) goto fail;
    // The backup is validated by the same loader as a real slot, so it needs
    // non-empty PARMDAT/SYSFLAG markers.  Restore never overwrites these two.
    if (!join_path(marker, sizeof(marker), bp->stage, "PARMDAT.SAV") ||
        !write_file_atomic(marker, &marker_byte, 1)) goto fail;
    if (!join_path(marker, sizeof(marker), bp->stage, "SYSFLAG.SAV") ||
        !write_file_atomic(marker, &marker_byte, 1)) goto fail;
    if (ogmd_test_take_failure(OGMD_TEST_FAIL_BACKUP_BEFORE_VERIFY)) goto fail;
    if (!slot_matches_bytes(bp->stage, orig) || load_slot(bp->stage, &check) != OGMD_FUNDS_OK ||
        check.funds != orig->funds)
        goto fail;
    // Recover an interrupted previous rotation before creating another one.
    if (!path_exists(bp->base) && path_exists(bp->old)) {
        if (path_is_symlink(bp->old) || !path_is_directory(bp->old) ||
            rename(bp->old, bp->base) != 0)
            goto fail;
    }
    if (path_exists(bp->old)) {
        if (!path_is_directory(bp->old) || !remove_known_backup_tree(bp->old))
            goto fail;
    }
    if (path_exists(bp->base)) {
        if (!path_is_directory(bp->base) || rename(bp->base, bp->old) != 0)
            goto fail;
        txn->had_previous = true;
    }
    if (rename(bp->stage, bp->base) != 0) {
        if (txn->had_previous) (void)rename(bp->old, bp->base);
        goto fail;
    }
    txn->published = true;
    return OGMD_FUNDS_OK;

fail:
    (void)remove_known_backup_tree(bp->stage);
    return OGMD_FUNDS_ERR_IO;
}

static void finalize_backup(OgmdBuyBackupTxn *txn) {
    if (!txn || !txn->published) return;
    if (txn->had_previous) (void)remove_known_backup_tree(txn->paths.old);
    txn->published = false;
}

// Undo a just-published backup if the original write failed.  The previous
// valid backup is kept in .previous until the edit has been verified, so a
// failed edit can put it back instead of replacing it with an identical copy.
static bool abort_backup(OgmdBuyBackupTxn *txn) {
    if (!txn || !txn->published) return true;
    const OgmdBackupPaths *bp = &txn->paths;
    bool ok = true;
    if (path_exists(bp->base) && !remove_known_backup_tree(bp->base)) ok = false;
    if (txn->had_previous) {
        if (!ok) return false;
        if (!path_exists(bp->old) || rename(bp->old, bp->base) != 0) ok = false;
    } else if (path_exists(bp->base)) {
        ok = false;
    }
    txn->published = false;
    return ok;
}

static OgmdFundsError load_backup(const char *slot_dir, OgmdLoadedSlot *out) {
    char norm[OGMD_PATH_MAX];
    const char *name = NULL;
    if (!path_slice(slot_dir, norm, sizeof(norm), &name)) return OGMD_FUNDS_ERR_INVALID;
    OgmdBackupPaths bp;
    if (!backup_layout(norm, name, &bp)) return OGMD_FUNDS_ERR_NO_BACKUP;
    OgmdFundsError first = OGMD_FUNDS_ERR_NO_BACKUP;
    if (path_exists(bp.base)) {
        first = load_slot(bp.base, out);
        if (first == OGMD_FUNDS_OK) return OGMD_FUNDS_OK;
    }
    if (path_exists(bp.old)) {
        const OgmdFundsError fallback = load_slot(bp.old, out);
        if (fallback == OGMD_FUNDS_OK) return OGMD_FUNDS_OK;
        if (first == OGMD_FUNDS_ERR_NO_BACKUP) first = fallback;
    }
    return first;
}

OgmdFundsError ogmd_funds_read(const char *slot_dir, int *out_funds) {
    if (!slot_dir || !out_funds) return OGMD_FUNDS_ERR_INVALID;
    ogmd_funds_lock();
    OgmdLoadedSlot slot;
    const OgmdFundsError err = load_slot(slot_dir, &slot);
    if (err == OGMD_FUNDS_OK) *out_funds = slot.funds;
    ogmd_funds_unlock();
    return err;
}

OgmdFundsError ogmd_funds_write(const char *slot_dir, int expected, int amount) {
    if (!slot_dir) return OGMD_FUNDS_ERR_INVALID;
    if (amount < 0 || amount > OGMD_FUNDS_MAX) return OGMD_FUNDS_ERR_RANGE;
    ogmd_funds_lock();
    OgmdLoadedSlot orig;
    OgmdFundsError err = load_slot(slot_dir, &orig);
    if (err != OGMD_FUNDS_OK) {
        ogmd_funds_unlock();
        return err;
    }
    if (orig.funds != expected) {
        ogmd_funds_unlock();
        return OGMD_FUNDS_ERR_CHANGED;
    }
    if (amount == orig.funds) {
        ogmd_funds_unlock();
        return OGMD_FUNDS_ERR_UNCHANGED;
    }
    OgmdLoadedSlot next = orig;
    err = apply_funds(&next, amount);
    if (err != OGMD_FUNDS_OK) {
        ogmd_funds_unlock();
        return err;
    }
    // The backup is the same three files before any change.  It is staged and
    // byte-verified before the original slot is touched; the previous backup
    // stays in .previous until this edit has also been verified.
    OgmdBuyBackupTxn txn;
    err = begin_backup(slot_dir, &orig, &txn);
    if (err != OGMD_FUNDS_OK) {
        ogmd_funds_unlock();
        return err;
    }
    err = write_slot_files(slot_dir, &next, OGMD_TEST_FAIL_EDIT_AFTER_SYS);
    if (err == OGMD_FUNDS_OK) {
        OgmdLoadedSlot verify;
        if (!slot_matches_bytes(slot_dir, &next) || load_slot(slot_dir, &verify) != OGMD_FUNDS_OK ||
            verify.funds != amount)
            err = OGMD_FUNDS_ERR_IO;
    }
    if (err != OGMD_FUNDS_OK) {
        // Roll back any atomic per-file rename that already happened.  A
        // failed rollback is still reported as IO; the restored .previous
        // backup remains a recovery source if the filesystem allows reads.
        bool rolled_back = true;
        if (ogmd_test_take_failure(OGMD_TEST_FAIL_EDIT_ROLLBACK_BEFORE_SYS)) {
            rolled_back = false;
        } else {
            rolled_back = write_slot_files(slot_dir, &orig, 0) == OGMD_FUNDS_OK &&
                          slot_matches_bytes(slot_dir, &orig);
        }
        // Only rotate the old backup back after the original write rolled
        // back.  If rollback itself failed, keep the just-verified pre-edit
        // snapshot as the newest recovery source (and .previous as fallback).
        if (rolled_back) {
            const bool backup_aborted = abort_backup(&txn);
            (void)backup_aborted;
        }
        (void)rolled_back;
        err = OGMD_FUNDS_ERR_IO;
    } else {
        finalize_backup(&txn);
    }
    ogmd_funds_unlock();
    return err;
}

OgmdFundsError ogmd_funds_read_backup(const char *slot_dir, int *out_funds) {
    if (!slot_dir || !out_funds) return OGMD_FUNDS_ERR_INVALID;
    ogmd_funds_lock();
    OgmdLoadedSlot backup;
    OgmdFundsError err = load_backup(slot_dir, &backup);
    if (err == OGMD_FUNDS_OK) *out_funds = backup.funds;
    ogmd_funds_unlock();
    return err;
}

OgmdFundsError ogmd_funds_restore(const char *slot_dir, int *out_funds) {
    if (!slot_dir) return OGMD_FUNDS_ERR_INVALID;
    ogmd_funds_lock();
    OgmdLoadedSlot backup;
    OgmdFundsError err = load_backup(slot_dir, &backup);
    if (err != OGMD_FUNDS_OK) {
        ogmd_funds_unlock();
        return err;
    }
    OgmdLoadedSlot current;
    err = load_slot(slot_dir, &current);
    if (err != OGMD_FUNDS_OK) {
        ogmd_funds_unlock();
        return err;
    }
    if (current.funds == backup.funds) {
        if (out_funds) *out_funds = backup.funds;
        ogmd_funds_unlock();
        return OGMD_FUNDS_OK;
    }
    // Field-level restore: start from the current save (so newer progress is
    // kept) and change only the two funds integers plus the two DETAIL copies.
    OgmdLoadedSlot next = current;
    err = apply_funds(&next, backup.funds);
    if (err != OGMD_FUNDS_OK) {
        ogmd_funds_unlock();
        return err;
    }
    err = write_slot_files(slot_dir, &next, OGMD_TEST_FAIL_RESTORE_AFTER_SYS);
    if (err == OGMD_FUNDS_OK) {
        OgmdLoadedSlot verify;
        if (!slot_matches_bytes(slot_dir, &next) || load_slot(slot_dir, &verify) != OGMD_FUNDS_OK ||
            verify.funds != backup.funds)
            err = OGMD_FUNDS_ERR_IO;
    }
    if (err != OGMD_FUNDS_OK) {
        bool rolled_back = true;
        if (ogmd_test_take_failure(OGMD_TEST_FAIL_RESTORE_ROLLBACK_BEFORE_SYS)) {
            rolled_back = false;
        } else {
            rolled_back = write_slot_files(slot_dir, &current, 0) == OGMD_FUNDS_OK &&
                          slot_matches_bytes(slot_dir, &current);
        }
        (void)rolled_back;
        err = OGMD_FUNDS_ERR_IO;
    }
    if (err == OGMD_FUNDS_OK && out_funds) *out_funds = backup.funds;
    ogmd_funds_unlock();
    return err;
}

void ogmd_funds_slot_title(const char *slot_dir, char *out, size_t out_size) {
    char norm[OGMD_PATH_MAX], sce_sys[OGMD_PATH_MAX], path[OGMD_PATH_MAX];
    uint8_t bin[OGMD_BIN_SIZE];
    const char *name = NULL;
    if (out_size == 0) return;
    out[0] = '\0';
    if (!slot_parts(slot_dir, norm, sizeof(norm), &name, sce_sys, sizeof(sce_sys))) {
        snprintf(out, out_size, "%s", name ? name : "?");
        return;
    }
    snprintf(out, out_size, "%s", name);
    if (!join_path(path, sizeof(path), sce_sys, "param.bin") ||
        !read_exact_file(path, bin, OGMD_BIN_SIZE))
        return;
    size_t start = 128, end = 128;
    while (end < 256 && bin[end] != 0) ++end;
    while (end > start && bin[end - 1] <= 0x20) --end;
    while (start < end && bin[start] <= 0x20) ++start;
    if (end > start && end - start < 36) {
        const size_t len = end - start;
        bool newline = false;
        for (size_t i = 0; i < len; ++i) {
            if (bin[start + i] == '\n' || bin[start + i] == '\r') newline = true;
        }
        if (!newline) {
            const size_t copy = len < out_size - 1 ? len : out_size - 1;
            memcpy(out, bin + start, copy);
            out[copy] = '\0';
        }
    }
}

void ogmd_funds_ui_state_init(OgmdFundsUiState *state) {
    if (!state) return;
    memset(state, 0, sizeof(*state));
    state->phase = OGMD_FUNDS_UI_IDLE;
}

void ogmd_funds_ui_state_set_root(OgmdFundsUiState *state, uintptr_t root_token) {
    if (!state || state->root_token == root_token) return;
    state->root_token = root_token;
    ++state->generation;
    state->phase = OGMD_FUNDS_UI_IDLE;
    state->pending = 0;
}

uint32_t ogmd_funds_ui_state_generation(const OgmdFundsUiState *state) {
    return state ? state->generation : 0;
}

unsigned ogmd_funds_ui_state_pending(const OgmdFundsUiState *state) {
    return state ? state->pending : 0;
}

bool ogmd_funds_ui_state_enqueue(OgmdFundsUiState *state) {
    if (!state || state->root_token == 0 || state->pending >= OGMD_FUNDS_UI_QUEUE_MAX)
        return false;
    ++state->pending;
    return true;
}

OgmdFundsUiStep ogmd_funds_ui_state_pump(OgmdFundsUiState *state) {
    if (!state || state->root_token == 0 || state->phase != OGMD_FUNDS_UI_IDLE ||
        state->pending == 0)
        return OGMD_FUNDS_UI_STEP_NONE;
    --state->pending;
    state->phase = OGMD_FUNDS_UI_PRESENTING;
    return OGMD_FUNDS_UI_STEP_PRESENT;
}

bool ogmd_funds_ui_state_begin_dismiss(OgmdFundsUiState *state) {
    if (!state || state->phase != OGMD_FUNDS_UI_PRESENTING) return false;
    state->phase = OGMD_FUNDS_UI_DISMISSING;
    return true;
}

void ogmd_funds_ui_state_dismissed(OgmdFundsUiState *state) {
    if (!state || state->phase != OGMD_FUNDS_UI_DISMISSING) return;
    state->phase = OGMD_FUNDS_UI_IDLE;
}

void ogmd_funds_ui_state_abort(OgmdFundsUiState *state) {
    if (!state) return;
    state->pending = 0;
    state->phase = OGMD_FUNDS_UI_IDLE;
    ++state->generation;
}

const char *ogmd_funds_error_text(OgmdFundsError error) {
    switch (error) {
    case OGMD_FUNDS_OK: return "ok";
    case OGMD_FUNDS_ERR_INVALID: return "invalid argument";
    case OGMD_FUNDS_ERR_UNSUPPORTED: return "unsupported save layout or funds record";
    case OGMD_FUNDS_ERR_RANGE: return "amount out of range";
    case OGMD_FUNDS_ERR_UNCHANGED: return "amount unchanged";
    case OGMD_FUNDS_ERR_CHANGED: return "save changed since it was reviewed";
    case OGMD_FUNDS_ERR_IO: return "read/write failed";
    case OGMD_FUNDS_ERR_NO_BACKUP: return "no previous backup";
    default: return "unknown";
    }
}
