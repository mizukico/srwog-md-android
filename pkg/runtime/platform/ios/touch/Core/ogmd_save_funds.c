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

static OgmdFundsError write_slot_files(const char *slot_dir, const OgmdLoadedSlot *src) {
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
    if (!write_file_atomic(sfo, src->sfo, OGMD_SFO_SIZE)) return OGMD_FUNDS_ERR_IO;
    if (!write_file_atomic(bin, src->bin, OGMD_BIN_SIZE)) return OGMD_FUNDS_ERR_IO;
    return OGMD_FUNDS_OK;
}

static OgmdFundsError save_backup(const char *slot_dir, const OgmdLoadedSlot *orig) {
    char norm[OGMD_PATH_MAX], parent[OGMD_PATH_MAX], base[OGMD_PATH_MAX];
    const char *name = NULL;
    if (!path_slice(slot_dir, norm, sizeof(norm), &name)) return OGMD_FUNDS_ERR_INVALID;
    if (!backup_paths(norm, name, parent, sizeof(parent), base, sizeof(base))) return OGMD_FUNDS_ERR_IO;
    char backup_sce[OGMD_PATH_MAX];
    if (!join_path(backup_sce, sizeof(backup_sce), base, "sce_sys")) return OGMD_FUNDS_ERR_IO;
    if (!make_path_dirs(backup_sce)) return OGMD_FUNDS_ERR_IO;
    char sys[OGMD_PATH_MAX], sfo[OGMD_PATH_MAX], bin[OGMD_PATH_MAX];
    if (!join_path(sys, sizeof(sys), base, "SYSDATA.SAV") ||
        !join_path(sfo, sizeof(sfo), backup_sce, "param.sfo") ||
        !join_path(bin, sizeof(bin), backup_sce, "param.bin"))
        return OGMD_FUNDS_ERR_IO;
    if (!write_file_atomic(sys, orig->sys, OGMD_SYS_SIZE)) return OGMD_FUNDS_ERR_IO;
    if (!write_file_atomic(sfo, orig->sfo, OGMD_SFO_SIZE)) return OGMD_FUNDS_ERR_IO;
    if (!write_file_atomic(bin, orig->bin, OGMD_BIN_SIZE)) return OGMD_FUNDS_ERR_IO;
    // The backup is validated by the same loader as a real slot, so it needs
    // non-empty PARMDAT/SYSFLAG markers.  Restore never overwrites these two.
    char marker[OGMD_PATH_MAX];
    const uint8_t marker_byte = 1u;
    if (!join_path(marker, sizeof(marker), base, "PARMDAT.SAV") ||
        !write_file_atomic(marker, &marker_byte, 1)) return OGMD_FUNDS_ERR_IO;
    if (!join_path(marker, sizeof(marker), base, "SYSFLAG.SAV") ||
        !write_file_atomic(marker, &marker_byte, 1)) return OGMD_FUNDS_ERR_IO;
    return OGMD_FUNDS_OK;
}

static OgmdFundsError load_backup(const char *slot_dir, OgmdLoadedSlot *out) {
    char norm[OGMD_PATH_MAX], budget[OGMD_PATH_MAX], base[OGMD_PATH_MAX];
    const char *name = NULL;
    if (!path_slice(slot_dir, norm, sizeof(norm), &name)) return OGMD_FUNDS_ERR_INVALID;
    if (!backup_paths(norm, name, budget, sizeof(budget), base, sizeof(base))) return OGMD_FUNDS_ERR_NO_BACKUP;
    char sys[OGMD_PATH_MAX];
    if (!join_path(sys, sizeof(sys), base, "SYSDATA.SAV") || !file_nonempty(sys))
        return OGMD_FUNDS_ERR_NO_BACKUP;
    return load_slot(base, out);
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
    char number[16];
    const int nw = snprintf(number, sizeof(number), "%d", amount);
    if (nw <= 0 || (size_t)nw >= sizeof(number)) {
        ogmd_funds_unlock();
        return OGMD_FUNDS_ERR_INVALID;
    }
    const size_t old_detail_len = rd32le(orig.sfo + 40) - 1;
    if (old_detail_len >= OGMD_DETAIL_CAP || orig.digit_end > old_detail_len ||
        orig.digit_start > orig.digit_end) {
        ogmd_funds_unlock();
        return OGMD_FUNDS_ERR_UNSUPPORTED;
    }
    const size_t new_len = (size_t)nw;
    const size_t prefix = orig.digit_start;
    const size_t suffix = old_detail_len - orig.digit_end;
    const size_t updated_len = prefix + new_len + suffix;
    if (updated_len >= OGMD_DETAIL_CAP) {
        ogmd_funds_unlock();
        return OGMD_FUNDS_ERR_UNSUPPORTED;
    }
    uint8_t new_detail[OGMD_DETAIL_CAP];
    memset(new_detail, 0, sizeof(new_detail));
    memcpy(new_detail, orig.sfo + OGMD_SFO_DETAIL, prefix);
    memcpy(new_detail + prefix, number, new_len);
    memcpy(new_detail + prefix + new_len, orig.sfo + OGMD_SFO_DETAIL + orig.digit_end, suffix);
    memset(next.sfo + OGMD_SFO_DETAIL, 0, OGMD_DETAIL_CAP);
    memset(next.bin + OGMD_BIN_DETAIL, 0, OGMD_DETAIL_CAP);
    memcpy(next.sfo + OGMD_SFO_DETAIL, new_detail, updated_len);
    memcpy(next.bin + OGMD_BIN_DETAIL, new_detail, updated_len);
    wr32le(next.sfo + 40, (uint32_t)(updated_len + 1));
    wr32be(next.sys + OGMD_SYS_FUNDS_A, (uint32_t)amount);
    wr32be(next.sys + OGMD_SYS_FUNDS_B, (uint32_t)amount);
    // The backup is the same three files before any change (source of restore).
    err = save_backup(slot_dir, &orig);
    if (err != OGMD_FUNDS_OK) {
        ogmd_funds_unlock();
        return err;
    }
    err = write_slot_files(slot_dir, &next);
    if (err == OGMD_FUNDS_OK) {
        OgmdLoadedSlot verify;
        err = load_slot(slot_dir, &verify);
        if (err != OGMD_FUNDS_OK || verify.funds != amount) err = OGMD_FUNDS_ERR_IO;
        if (err == OGMD_FUNDS_ERR_IO) write_slot_files(slot_dir, &orig);
    } else {
        // Roll back any atomic per-file rename that already happened.
        write_slot_files(slot_dir, &orig);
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
    char norm[OGMD_PATH_MAX], sce_sys[OGMD_PATH_MAX], budget[OGMD_PATH_MAX], base[OGMD_PATH_MAX];
    const char *name = NULL;
    if (!slot_parts(slot_dir, norm, sizeof(norm), &name, sce_sys, sizeof(sce_sys))) {
        ogmd_funds_unlock();
        return OGMD_FUNDS_ERR_UNSUPPORTED;
    }
    if (path_is_symlink(norm) || path_is_symlink(sce_sys)) {
        ogmd_funds_unlock();
        return OGMD_FUNDS_ERR_UNSUPPORTED;
    }
    if (!backup_paths(norm, name, budget, sizeof(budget), base, sizeof(base))) {
        ogmd_funds_unlock();
        return OGMD_FUNDS_ERR_NO_BACKUP;
    }
    OgmdLoadedSlot backup;
    OgmdFundsError err = load_slot(base, &backup);
    if (err != OGMD_FUNDS_OK) {
        ogmd_funds_unlock();
        return err;
    }
    err = write_slot_files(slot_dir, &backup);
    if (err == OGMD_FUNDS_OK) {
        OgmdLoadedSlot verify;
        if (load_slot(slot_dir, &verify) != OGMD_FUNDS_OK || verify.funds != backup.funds)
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
