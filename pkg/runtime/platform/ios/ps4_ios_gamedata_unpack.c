// SPDX-License-Identifier: GPL-2.0-or-later
//
// Stored-Zip64 extraction of GameData.zip/app0 for the iOS first-launch gate. See the header.
// The parser lives here in plain C so the same code can be compiled for a host fixture test.

#include "ps4_ios_gamedata_unpack.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <zlib.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <direct.h>
#include <io.h>
#define PS4_GD_FSEEK _fseeki64
#define PS4_GD_FTELL _ftelli64
#else
#include <sys/mount.h>
#include <unistd.h>
#define PS4_GD_FSEEK fseeko
#define PS4_GD_FTELL ftello
#endif

#define PS4_GD_PATH_MAX 4096
#define PS4_GD_MAX_ENTRIES 4096
#define PS4_GD_NAME_MAX 512
#define PS4_GD_CHUNK (4u * 1024u * 1024u)

const Ps4IosGameDataFile ps4_ios_gamedata_files[PS4_IOS_GAMEDATA_FILE_COUNT] = {
    {"sce_sys/param.sfo", 1564},
    {"archive/sound.zpsarc", 1065613730ULL},
    {"archive/general3d.zpsarc", 399225457ULL},
    {"archive/common.zpsarc", 4973804ULL},
    {"archive/archive#1.zpsarc", 26798ULL},
    {"archive/general2d.zpsarc", 501553750ULL},
    {"archive/logic.zpsarc", 60162925ULL},
    {"archive/battle.zpsarc", 1780838079ULL},
    {"archive/sound#1.zpsarc", 800061677ULL},
    {"archive/lang.zpsarc", 20959262ULL},
    {"archive/general2d#1.zpsarc", 153405432ULL},
    {"archive/general3d#1.zpsarc", 501727794ULL},
    {"PATCH/Patch0101.zpsarc", 447503881ULL},
    {"movie/mv_general#1.slim.cpk", 76472448ULL},
    {"movie/mv_general.slim.cpk", 17776784ULL},
    {"movie/mv_archive.slim.cpk", 1502401320ULL},
    {"overlay/@Zh/overlay.png", 172133ULL},
};

static void gd_error(char *detail, size_t detail_cap, const char *fmt, ...) {
    if (!detail || detail_cap == 0) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(detail, detail_cap, fmt, ap);
    va_end(ap);
}

static uint16_t gd_u16(const unsigned char *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t gd_u32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t gd_u64(const unsigned char *p) {
    return (uint64_t)gd_u32(p) | ((uint64_t)gd_u32(p + 4) << 32);
}

static int gd_path_join(char *dst, size_t cap, const char *dir, const char *rel) {
    const int n = snprintf(dst, cap, "%s/%s", dir ? dir : "", rel ? rel : "");
    return n > 0 && (size_t)n < cap;
}

static int gd_stat_regular(const char *path, uint64_t *size) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
#if defined(_WIN32)
    if ((st.st_mode & _S_IFMT) != _S_IFREG) return 0;
#else
    if (!S_ISREG(st.st_mode)) return 0;
#endif
    if (size) *size = (uint64_t)st.st_size;
    return 1;
}

static int gd_sep(char c) {
#if defined(_WIN32)
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

static void gd_mkdir_p(const char *path) {
    char tmp[PS4_GD_PATH_MAX];
    const size_t len = path ? strlen(path) : 0;
    if (len == 0 || len >= sizeof tmp) return;
    memcpy(tmp, path, len + 1);
    for (char *p = tmp + 1; *p; p++) {
        if (!gd_sep(*p)) continue;
        const char saved = *p;
        *p = '\0';
#if defined(_WIN32)
        if (tmp[0] && !(tmp[1] == ':' && tmp[2] == '\0')) (void)_mkdir(tmp);
#else
        (void)mkdir(tmp, 0755);
#endif
        *p = saved;
    }
#if defined(_WIN32)
    (void)_mkdir(tmp);
#else
    (void)mkdir(tmp, 0755);
#endif
}

static void gd_mkdir_parent(const char *file_path) {
    char tmp[PS4_GD_PATH_MAX];
    const size_t len = file_path ? strlen(file_path) : 0;
    if (len == 0 || len >= sizeof tmp) return;
    memcpy(tmp, file_path, len + 1);
    for (size_t i = len; i-- > 0;) {
        if (!gd_sep(tmp[i])) continue;
        tmp[i] = '\0';
        gd_mkdir_p(tmp);
        return;
    }
}

int ps4_ios_gamedata_check_files(const char *app0_dir, const Ps4IosGameDataFile *files,
                                 int file_count, int *present, int *missing) {
    int p = 0;
    int m = 0;
    if (!app0_dir || !files || file_count < 0) {
        if (present) *present = 0;
        if (missing) *missing = file_count > 0 ? file_count : 0;
        return 1;
    }
    for (int i = 0; i < file_count; i++) {
        char path[PS4_GD_PATH_MAX];
        uint64_t size = 0;
        if (gd_path_join(path, sizeof path, app0_dir, files[i].relative_path) &&
            gd_stat_regular(path, &size) && size == files[i].size) {
            p++;
        } else {
            m++;
        }
    }
    if (present) *present = p;
    if (missing) *missing = m;
    return m == 0 ? 0 : 1;
}

int ps4_ios_gamedata_check(const char *app0_dir, int *present, int *missing) {
    return ps4_ios_gamedata_check_files(app0_dir, ps4_ios_gamedata_files,
                                        PS4_IOS_GAMEDATA_FILE_COUNT, present, missing);
}

// ---------------------------------------------------------------------------
// Zip64 central-directory parser
// ---------------------------------------------------------------------------

typedef struct {
    char name[PS4_GD_NAME_MAX];
    uint16_t flags;
    uint16_t method;
    uint32_t crc;
    uint64_t compressed_size;
    uint64_t uncompressed_size;
    uint64_t local_header_offset;
    uint64_t data_offset; // computed while validating the local header
} Ps4IosZipEntry;

typedef struct {
    uint64_t file_size;
    uint64_t entry_count;
    uint64_t cd_offset;
    uint64_t cd_size;
    int zip64;
    Ps4IosZipEntry *entries;
} Ps4IosZipListing;

static void gd_listing_free(Ps4IosZipListing *lst) {
    if (!lst) return;
    free(lst->entries);
    lst->entries = NULL;
    lst->entry_count = 0;
}

static int gd_read_at(FILE *fp, uint64_t offset, void *buf, size_t len) {
    if (PS4_GD_FSEEK(fp, (int64_t)offset, SEEK_SET) != 0) return 0;
    return fread(buf, 1, len, fp) == len;
}

static int gd_zip_parse(const char *zip_path, Ps4IosZipListing *out, char *detail,
                        size_t detail_cap) {
    const size_t kTailMax = 22 + 65535 + 20; // classic EOCD + max comment + zip64 locator
    memset(out, 0, sizeof *out);
    FILE *fp = fopen(zip_path, "rb");
    if (!fp) {
        gd_error(detail, detail_cap, "open zip failed: %s", strerror(errno));
        return 0;
    }
    if (PS4_GD_FSEEK(fp, 0, SEEK_END) != 0) {
        gd_error(detail, detail_cap, "zip seek failed: %s", strerror(errno));
        fclose(fp);
        return 0;
    }
    const int64_t fsz = PS4_GD_FTELL(fp);
    if (fsz < 22) {
        gd_error(detail, detail_cap, "zip too small");
        fclose(fp);
        return 0;
    }
    const uint64_t file_size = (uint64_t)fsz;
    const size_t tail_len = (size_t)(file_size < kTailMax ? file_size : kTailMax);
    unsigned char *tail = (unsigned char *)malloc(tail_len);
    if (!tail) {
        gd_error(detail, detail_cap, "out of memory (tail)");
        fclose(fp);
        return 0;
    }
    if (!gd_read_at(fp, file_size - tail_len, tail, tail_len)) {
        gd_error(detail, detail_cap, "cannot read zip tail");
        free(tail);
        fclose(fp);
        return 0;
    }

    intptr_t eocd = -1;
    for (size_t p = tail_len - 22 + 1; p-- > 0;) {
        if (memcmp(tail + p, "PK\x05\x06", 4) != 0) continue;
        const uint16_t comment_len = gd_u16(tail + p + 20);
        if (p + 22 + comment_len == tail_len) {
            eocd = (intptr_t)p;
            break;
        }
    }
    if (eocd < 0) {
        gd_error(detail, detail_cap, "EOCD not found");
        free(tail);
        fclose(fp);
        return 0;
    }

    const unsigned char *e = tail + eocd;
    uint64_t total_entries = 0;
    uint64_t cd_size = 0;
    uint64_t cd_offset = 0;
    int zip64 = 0;
    if (eocd >= 20 && memcmp(tail + eocd - 20, "PK\x06\x07", 4) == 0) {
        const unsigned char *loc = tail + eocd - 20;
        const uint32_t z64_disk = gd_u32(loc + 4);
        const uint64_t z64_off = gd_u64(loc + 8);
        const uint32_t z64_disks = gd_u32(loc + 16);
        if (z64_disk != 0 || z64_disks != 1) {
            gd_error(detail, detail_cap, "multi-disk zip64 unsupported");
            free(tail);
            fclose(fp);
            return 0;
        }
        unsigned char z[56];
        if (z64_off > file_size || file_size - z64_off < sizeof z ||
            !gd_read_at(fp, z64_off, z, sizeof z)) {
            gd_error(detail, detail_cap, "zip64 EOCD unreadable");
            free(tail);
            fclose(fp);
            return 0;
        }
        if (memcmp(z, "PK\x06\x06", 4) != 0 || gd_u64(z + 4) < 44) {
            gd_error(detail, detail_cap, "bad zip64 EOCD record");
            free(tail);
            fclose(fp);
            return 0;
        }
        if (gd_u32(z + 16) != 0 || gd_u32(z + 20) != 0) {
            gd_error(detail, detail_cap, "multi-disk zip64 unsupported");
            free(tail);
            fclose(fp);
            return 0;
        }
        const uint64_t ent_disk = gd_u64(z + 24);
        total_entries = gd_u64(z + 32);
        cd_size = gd_u64(z + 40);
        cd_offset = gd_u64(z + 48);
        if (ent_disk != total_entries) {
            gd_error(detail, detail_cap, "zip64 entry count mismatch");
            free(tail);
            fclose(fp);
            return 0;
        }
        zip64 = 1;
    } else {
        const uint16_t disk = gd_u16(e + 4);
        const uint16_t cd_disk = gd_u16(e + 6);
        const uint16_t ent_disk = gd_u16(e + 8);
        const uint16_t ent_total = gd_u16(e + 10);
        const uint32_t cd_size32 = gd_u32(e + 12);
        const uint32_t cd_off32 = gd_u32(e + 16);
        if (disk != 0 || cd_disk != 0 || ent_disk != ent_total) {
            gd_error(detail, detail_cap, "multi-disk zip unsupported");
            free(tail);
            fclose(fp);
            return 0;
        }
        if (ent_total == 0xFFFF || cd_size32 == 0xFFFFFFFFu || cd_off32 == 0xFFFFFFFFu) {
            gd_error(detail, detail_cap, "zip64 sentinel without locator");
            free(tail);
            fclose(fp);
            return 0;
        }
        total_entries = ent_total;
        cd_size = cd_size32;
        cd_offset = cd_off32;
    }
    free(tail);
    tail = NULL;

    if (total_entries == 0 || total_entries > PS4_GD_MAX_ENTRIES) {
        gd_error(detail, detail_cap, "unsupported entry count %llu",
                 (unsigned long long)total_entries);
        fclose(fp);
        return 0;
    }
    if (cd_offset > file_size || cd_size > file_size - cd_offset) {
        gd_error(detail, detail_cap, "central directory out of range");
        fclose(fp);
        return 0;
    }

    Ps4IosZipEntry *entries =
        (Ps4IosZipEntry *)calloc((size_t)total_entries, sizeof(Ps4IosZipEntry));
    if (!entries) {
        gd_error(detail, detail_cap, "out of memory (entries)");
        fclose(fp);
        return 0;
    }

    int ok = 0;
    uint64_t cursor = cd_offset;
    for (uint64_t i = 0; i < total_entries; i++) {
        unsigned char h[46];
        if (cursor > file_size || file_size - cursor < sizeof h ||
            !gd_read_at(fp, cursor, h, sizeof h)) {
            gd_error(detail, detail_cap, "central header %llu unreadable",
                     (unsigned long long)i);
            goto done;
        }
        if (memcmp(h, "PK\x01\x02", 4) != 0) {
            gd_error(detail, detail_cap, "central header %llu bad signature",
                     (unsigned long long)i);
            goto done;
        }
        const uint16_t flags = gd_u16(h + 8);
        const uint16_t method = gd_u16(h + 10);
        const uint32_t crc = gd_u32(h + 16);
        const uint32_t c32 = gd_u32(h + 20);
        const uint32_t u32 = gd_u32(h + 24);
        const uint16_t nlen = gd_u16(h + 28);
        const uint16_t elen = gd_u16(h + 30);
        const uint16_t clen = gd_u16(h + 32);
        const uint16_t disk16 = gd_u16(h + 34);
        const uint32_t off32 = gd_u32(h + 42);
        if (nlen == 0 || nlen >= PS4_GD_NAME_MAX) {
            gd_error(detail, detail_cap, "bad name length %u at entry %llu", nlen,
                     (unsigned long long)i);
            goto done;
        }
        unsigned char namebuf[PS4_GD_NAME_MAX];
        if (!gd_read_at(fp, cursor + 46, namebuf, nlen)) {
            gd_error(detail, detail_cap, "entry name unreadable at %llu",
                     (unsigned long long)i);
            goto done;
        }
        namebuf[nlen] = 0;
        if (memchr(namebuf, '\0', nlen) != NULL) {
            gd_error(detail, detail_cap, "embedded NUL in entry name");
            goto done;
        }

        uint64_t uncomp = u32;
        uint64_t comp = c32;
        uint64_t loff = off32;
        uint32_t disk32 = disk16;
        const uint64_t extra_off = cursor + 46 + nlen;
        if (elen > 0 && extra_off <= file_size && elen <= file_size - extra_off) {
            unsigned char *extra = (unsigned char *)malloc(elen);
            if (!extra) {
                gd_error(detail, detail_cap, "out of memory (extra)");
                goto done;
            }
            if (!gd_read_at(fp, extra_off, extra, elen)) {
                free(extra);
                gd_error(detail, detail_cap, "entry extra unreadable at %llu",
                         (unsigned long long)i);
                goto done;
            }
            size_t q = 0;
            while (q + 4 <= elen) {
                const uint16_t id = gd_u16(extra + q);
                const uint16_t sz = gd_u16(extra + q + 2);
                q += 4;
                if (q + sz > elen) break; // malformed extra: leave unresolved sentinels
                if (id == 0x0001) {
                    const unsigned char *p = extra + q;
                    size_t left = sz;
                    if (u32 == 0xFFFFFFFFu) {
                        if (left < 8) break;
                        uncomp = gd_u64(p);
                        p += 8;
                        left -= 8;
                    }
                    if (c32 == 0xFFFFFFFFu) {
                        if (left < 8) break;
                        comp = gd_u64(p);
                        p += 8;
                        left -= 8;
                    }
                    if (off32 == 0xFFFFFFFFu) {
                        if (left < 8) break;
                        loff = gd_u64(p);
                        p += 8;
                        left -= 8;
                    }
                    if (disk16 == 0xFFFFu) {
                        if (left < 4) break;
                        disk32 = gd_u32(p);
                        p += 4;
                        left -= 4;
                    }
                }
                q += sz;
            }
            free(extra);
        }
        if (uncomp == 0xFFFFFFFFu || comp == 0xFFFFFFFFu || loff == 0xFFFFFFFFu ||
            disk32 == 0xFFFFu) {
            gd_error(detail, detail_cap, "unresolved zip64 sentinel at entry %llu",
                     (unsigned long long)i);
            goto done;
        }
        if (disk32 != 0) {
            gd_error(detail, detail_cap, "multi-disk entry unsupported");
            goto done;
        }

        Ps4IosZipEntry *ent = &entries[i];
        memcpy(ent->name, namebuf, (size_t)nlen + 1);
        ent->flags = flags;
        ent->method = method;
        ent->crc = crc;
        ent->compressed_size = comp;
        ent->uncompressed_size = uncomp;
        ent->local_header_offset = loff;

        const uint64_t adv = 46 + (uint64_t)nlen + (uint64_t)elen + (uint64_t)clen;
        if (adv > UINT64_MAX - cursor) {
            gd_error(detail, detail_cap, "central directory cursor overflow");
            goto done;
        }
        cursor += adv;
    }
    if (cursor > cd_offset + cd_size) {
        gd_error(detail, detail_cap, "central directory exceeds its declared size");
        goto done;
    }
    ok = 1;

done:
    if (!ok) {
        free(entries);
        fclose(fp);
        return 0;
    }
    out->file_size = file_size;
    out->entry_count = total_entries;
    out->cd_offset = cd_offset;
    out->cd_size = cd_size;
    out->zip64 = zip64;
    out->entries = entries;
    fclose(fp);
    return 1;
}

static int gd_entry_expected_index(const Ps4IosGameDataFile *files, int file_count,
                                   const char *name) {
    if (strncmp(name, "app0/", 5) != 0) return -1;
    const char *rel = name + 5;
    for (int i = 0; i < file_count; i++) {
        if (strcmp(rel, files[i].relative_path) == 0) return i;
    }
    return -2; // unknown app0/ entry
}

static int gd_validate_listing(const char *zip_path, Ps4IosZipListing *lst,
                               const Ps4IosGameDataFile *files, int file_count, char *detail,
                               size_t detail_cap) {
    unsigned char *seen = (unsigned char *)calloc((size_t)file_count, 1);
    if (!seen) {
        gd_error(detail, detail_cap, "out of memory (seen)");
        return 0;
    }
    int ok = 0;
    for (uint64_t i = 0; i < lst->entry_count; i++) {
        Ps4IosZipEntry *e = &lst->entries[i];
        const int idx = gd_entry_expected_index(files, file_count, e->name);
        if (idx == -1) continue; // non-app0 entry, e.g. guest_image.bin: skipped
        if (idx == -2) {
            gd_error(detail, detail_cap, "unknown app0 entry: %s", e->name);
            goto done;
        }
        if (seen[idx]) {
            gd_error(detail, detail_cap, "duplicate entries for app0/%s",
                     files[idx].relative_path);
            goto done;
        }
        if (e->flags & 0x0001u) {
            gd_error(detail, detail_cap, "encrypted entry: %s", e->name);
            goto done;
        }
        if (e->method != 0) {
            gd_error(detail, detail_cap, "entry not stored (method=%u): %s", e->method, e->name);
            goto done;
        }
        if (e->uncompressed_size != files[idx].size || e->compressed_size != files[idx].size) {
            gd_error(detail, detail_cap, "size mismatch in zip for app0/%s: %llu/%llu expected %llu",
                     files[idx].relative_path, (unsigned long long)e->uncompressed_size,
                     (unsigned long long)e->compressed_size, (unsigned long long)files[idx].size);
            goto done;
        }
        seen[idx] = 1;
    }
    for (int j = 0; j < file_count; j++) {
        if (!seen[j]) {
            gd_error(detail, detail_cap, "missing zip entry: app0/%s", files[j].relative_path);
            goto done;
        }
    }

    // Verify each expected entry's local header and compute its data offset.
    FILE *fp = fopen(zip_path, "rb");
    if (!fp) {
        gd_error(detail, detail_cap, "open zip failed: %s", strerror(errno));
        goto done;
    }
    for (int j = 0; j < file_count; j++) {
        char want[PS4_GD_NAME_MAX];
        const int wn = snprintf(want, sizeof want, "app0/%s", files[j].relative_path);
        if (wn <= 0 || (size_t)wn >= sizeof want) {
            gd_error(detail, detail_cap, "expected name too long");
            fclose(fp);
            goto done;
        }
        Ps4IosZipEntry *ent = NULL;
        for (uint64_t i = 0; i < lst->entry_count; i++) {
            if (strcmp(lst->entries[i].name, want) == 0) {
                ent = &lst->entries[i];
                break;
            }
        }
        if (!ent) {
            gd_error(detail, detail_cap, "missing zip entry: %s", want);
            fclose(fp);
            goto done;
        }
        if (ent->local_header_offset > lst->file_size ||
            lst->file_size - ent->local_header_offset < 30) {
            gd_error(detail, detail_cap, "local header out of range for %s", want);
            fclose(fp);
            goto done;
        }
        unsigned char lh[30];
        if (!gd_read_at(fp, ent->local_header_offset, lh, sizeof lh) ||
            memcmp(lh, "PK\x03\x04", 4) != 0) {
            gd_error(detail, detail_cap, "bad local header for %s", want);
            fclose(fp);
            goto done;
        }
        const uint16_t lnlen = gd_u16(lh + 26);
        const uint16_t lelen = gd_u16(lh + 28);
        const uint64_t lname_off = ent->local_header_offset + 30;
        if (lnlen != (uint16_t)wn) {
            gd_error(detail, detail_cap, "local name length mismatch for %s", want);
            fclose(fp);
            goto done;
        }
        if (lname_off > lst->file_size || (uint64_t)lnlen > lst->file_size - lname_off) {
            gd_error(detail, detail_cap, "local name out of range for %s", want);
            fclose(fp);
            goto done;
        }
        unsigned char lname[PS4_GD_NAME_MAX];
        if (!gd_read_at(fp, lname_off, lname, lnlen) || memcmp(lname, want, lnlen) != 0) {
            gd_error(detail, detail_cap, "local header name mismatch for %s", want);
            fclose(fp);
            goto done;
        }
        const uint64_t data_off = lname_off + (uint64_t)lnlen + (uint64_t)lelen;
        if (data_off > lst->file_size ||
            ent->compressed_size > lst->file_size - data_off) {
            gd_error(detail, detail_cap, "entry data out of range for %s", want);
            fclose(fp);
            goto done;
        }
        ent->data_offset = data_off;
    }
    fclose(fp);
    ok = 1;

done:
    free(seen);
    return ok;
}

int ps4_ios_gamedata_zip_validate(const char *zip_path, const Ps4IosGameDataFile *files,
                                  int file_count, char *detail, size_t detail_cap) {
    if (detail && detail_cap) detail[0] = '\0';
    if (!zip_path || !files || file_count <= 0) {
        gd_error(detail, detail_cap, "invalid arguments");
        return 0;
    }
    Ps4IosZipListing lst;
    if (!gd_zip_parse(zip_path, &lst, detail, detail_cap)) return 0;
    const int ok = gd_validate_listing(zip_path, &lst, files, file_count, detail, detail_cap);
    gd_listing_free(&lst);
    return ok;
}

// ---------------------------------------------------------------------------
// Extraction
// ---------------------------------------------------------------------------

static int gd_free_space(const char *path, uint64_t *free_out, char *detail, size_t cap) {
#if defined(_WIN32)
    ULARGE_INTEGER avail;
    ULARGE_INTEGER total;
    ULARGE_INTEGER total_free;
    if (!GetDiskFreeSpaceExA(path, &avail, &total, &total_free)) {
        gd_error(detail, cap, "GetDiskFreeSpaceEx failed: %lu", (unsigned long)GetLastError());
        return 0;
    }
    *free_out = (uint64_t)avail.QuadPart;
    return 1;
#else
    struct statfs st;
    if (statfs(path, &st) != 0) {
        gd_error(detail, cap, "statfs(%s) failed: %s", path, strerror(errno));
        return 0;
    }
    *free_out = (uint64_t)st.f_bavail * (uint64_t)st.f_bsize;
    return 1;
#endif
}

static void gd_fsync(FILE *fp) {
#if defined(_WIN32)
    (void)_commit(_fileno(fp));
#else
    (void)fsync(fileno(fp));
#endif
}

int ps4_ios_gamedata_unpack_zip(const char *zip_path, const char *app0_dir,
                                const Ps4IosGameDataFile *files, int file_count,
                                ps4_ios_gamedata_progress_fn progress, void *progress_ctx,
                                char *detail, size_t detail_cap) {
    if (detail && detail_cap) detail[0] = '\0';
    if (!zip_path || !app0_dir || !files || file_count <= 0) {
        gd_error(detail, detail_cap, "invalid arguments");
        return 0;
    }

    Ps4IosZipListing lst;
    if (!gd_zip_parse(zip_path, &lst, detail, detail_cap)) return 0;
    if (!gd_validate_listing(zip_path, &lst, files, file_count, detail, detail_cap)) {
        gd_listing_free(&lst);
        return 0;
    }

    uint64_t total = 0;
    for (int i = 0; i < file_count; i++) {
        if (files[i].size > UINT64_MAX - total) {
            gd_error(detail, detail_cap, "size table overflow");
            gd_listing_free(&lst);
            return 0;
        }
        total += files[i].size;
    }

    uint64_t free_bytes = 0;
    if (!gd_free_space(app0_dir, &free_bytes, detail, detail_cap)) {
        gd_listing_free(&lst);
        return 0;
    }
    const uint64_t margin = (uint64_t)PS4_IOS_UNPACK_SPACE_MARGIN;
    if (free_bytes < total || free_bytes - total < margin) {
        gd_error(detail, detail_cap,
                 "not enough free space: free=%llu need=%llu margin=%llu dir=%s",
                 (unsigned long long)free_bytes, (unsigned long long)total,
                 (unsigned long long)margin, app0_dir);
        gd_listing_free(&lst);
        return 0;
    }

    FILE *zip = fopen(zip_path, "rb");
    if (!zip) {
        gd_error(detail, detail_cap, "open zip failed: %s", strerror(errno));
        gd_listing_free(&lst);
        return 0;
    }
    unsigned char *buf = (unsigned char *)malloc(PS4_GD_CHUNK);
    if (!buf) {
        gd_error(detail, detail_cap, "out of memory (chunk)");
        fclose(zip);
        gd_listing_free(&lst);
        return 0;
    }

    uint64_t step = total / 20;
    if (step == 0 || step > (256ULL << 20)) step = (256ULL << 20);
    if (step == 0) step = 1;
    uint64_t next_report = step;
    uint64_t done = 0;
    int entries_done = 0;
    if (progress) progress(progress_ctx, 0, total, 0, file_count);

    int ok = 0;
    char temp[PS4_GD_PATH_MAX];
    int temp_open = 0;
    FILE *out = NULL;

    for (int j = 0; j < file_count; j++) {
        char want[PS4_GD_NAME_MAX];
        const int wn = snprintf(want, sizeof want, "app0/%s", files[j].relative_path);
        if (wn <= 0 || (size_t)wn >= sizeof want) {
            gd_error(detail, detail_cap, "expected name too long");
            goto done;
        }
        Ps4IosZipEntry *ent = NULL;
        for (uint64_t i = 0; i < lst.entry_count; i++) {
            if (strcmp(lst.entries[i].name, want) == 0) {
                ent = &lst.entries[i];
                break;
            }
        }
        if (!ent || ent->method != 0 || ent->uncompressed_size != files[j].size ||
            ent->compressed_size != files[j].size) {
            gd_error(detail, detail_cap, "entry changed or invalid for %s", want);
            goto done;
        }

        char target[PS4_GD_PATH_MAX];
        if (!gd_path_join(target, sizeof target, app0_dir, files[j].relative_path)) {
            gd_error(detail, detail_cap, "target path too long for %s", files[j].relative_path);
            goto done;
        }
        const int tn = snprintf(temp, sizeof temp, "%s.part", target);
        if (tn <= 0 || (size_t)tn >= sizeof temp) {
            gd_error(detail, detail_cap, "temp path too long for %s", files[j].relative_path);
            goto done;
        }
        gd_mkdir_parent(target);
        out = fopen(temp, "wb");
        if (!out) {
            gd_error(detail, detail_cap, "cannot create %s: %s", temp, strerror(errno));
            goto done;
        }
        temp_open = 1;
        if (PS4_GD_FSEEK(zip, (int64_t)ent->data_offset, SEEK_SET) != 0) {
            gd_error(detail, detail_cap, "seek zip data failed for %s: %s", want, strerror(errno));
            goto done;
        }
        unsigned long crc = crc32(0L, Z_NULL, 0);
        uint64_t remaining = ent->uncompressed_size;
        while (remaining > 0) {
            const size_t want_chunk =
                remaining < (uint64_t)PS4_GD_CHUNK ? (size_t)remaining : (size_t)PS4_GD_CHUNK;
            if (fread(buf, 1, want_chunk, zip) != want_chunk) {
                gd_error(detail, detail_cap, "short read in zip for %s", want);
                goto done;
            }
            if (fwrite(buf, 1, want_chunk, out) != want_chunk) {
                gd_error(detail, detail_cap, "write failed for %s: %s", temp, strerror(errno));
                goto done;
            }
            crc = crc32(crc, buf, (unsigned int)want_chunk);
            remaining -= want_chunk;
            done += want_chunk;
            if (progress && done >= next_report) {
                progress(progress_ctx, done, total, entries_done, file_count);
                while (next_report <= done) next_report += step;
            }
        }
        if (fflush(out) != 0 || ferror(out)) {
            gd_error(detail, detail_cap, "flush failed for %s: %s", temp, strerror(errno));
            goto done;
        }
        gd_fsync(out);
        fclose(out);
        out = NULL;
        temp_open = 0;
        if ((uint32_t)crc != ent->crc) {
            gd_error(detail, detail_cap, "CRC mismatch for %s: got %08x want %08x", want,
                     (unsigned)(uint32_t)crc, (unsigned)ent->crc);
            (void)remove(temp);
            goto done;
        }
#if defined(_WIN32)
        (void)remove(target); // Windows rename does not replace an existing file
#endif
        if (rename(temp, target) != 0) {
            gd_error(detail, detail_cap, "rename %s -> %s failed: %s", temp, target, strerror(errno));
            (void)remove(temp);
            goto done;
        }
        entries_done++;
    }

    if (progress) progress(progress_ctx, total, total, entries_done, file_count);
    ok = 1;

done:
    if (out) fclose(out);
    if (temp_open) (void)remove(temp);
    free(buf);
    fclose(zip);
    gd_listing_free(&lst);
    return ok;
}
