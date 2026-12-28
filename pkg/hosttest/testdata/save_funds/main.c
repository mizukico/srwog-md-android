// SPDX-License-Identifier: GPL-2.0-or-later
//
// Synthetic-save host tests for pkg/runtime/platform/ios/touch/Core/ogmd_save_funds.c.
// No game data, account data, GPU or window is used.
#ifdef _WIN32
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#endif
#include "ogmd_save_funds.h"

#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#else
#include <unistd.h>
#endif

static int fails;
#define CHECK(cond, ...) do { \
    if (!(cond)) { ++fails; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

#define SYS_SIZE 26164u
#define SFO_SIZE 1600u
#define BIN_SIZE 1328u
#define SLOT_A "SAVEDATA-OMI-SCN26122720590501"

static void wr16le(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void wr32be(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static int mkdir_one(const char *path) {
#ifdef _WIN32
    int rc = _mkdir(path);
#else
    int rc = mkdir(path, 0700);
#endif
    return rc == 0 || errno == EEXIST;
}

static int write_file(const char *path, const void *data, size_t size) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    const int ok = fwrite(data, 1, size, f) == size && fclose(f) == 0;
    return ok;
}

static int read_file(const char *path, void *data, size_t size) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    const int ok = fread(data, 1, size, f) == size && fclose(f) == 0;
    return ok;
}

static void make_slot(const char *root, const char *slot_name, int funds, const char *detail) {
    char slot[1200], dir[1300], path[1400];
    snprintf(slot, sizeof(slot), "%s/%s", root, slot_name);
    snprintf(dir, sizeof(dir), "%s/sce_sys", slot);
    CHECK(mkdir_one(root), "mkdir root");
    CHECK(mkdir_one(slot), "mkdir slot");
    CHECK(mkdir_one(dir), "mkdir sce_sys");
    uint8_t sfo[SFO_SIZE], bin[BIN_SIZE], sys[SYS_SIZE];
    memset(sfo, 0, sizeof(sfo));
    memset(bin, 0, sizeof(bin));
    memset(sys, 0, sizeof(sys));
    wr32le(sfo, 0x46535000);
    wr32le(sfo + 4, 0x101);
    wr32le(sfo + 8, 148);
    wr32le(sfo + 12, 252);
    wr32le(sfo + 16, 8);
    const char *keys[8] = {"ACCOUNT_ID", "DETAIL", "MAINTITLE", "SAVEDATA_BLOCKS",
                           "SAVEDATA_DIRECTORY", "SAVEDATA_LIST_PARAM", "SUBTITLE", "TITLE_ID"};
    const uint16_t formats[8] = {4, 0x204, 0x204, 4, 0x204, 0x404, 0x204, 0x204};
    const uint32_t caps[8] = {8, 1024, 128, 8, 32, 4, 128, 16};
    const uint32_t offsets[8] = {0, 8, 1032, 1160, 1168, 1200, 1204, 1332};
    const char *slot_base = strrchr(slot_name, '/');
    slot_base = slot_base ? slot_base + 1 : slot_name;
    uint16_t keyoff = 0;
    for (int i = 0; i < 8; ++i) {
        uint8_t *e = sfo + 20 + i * 16;
        const size_t klen = strlen(keys[i]) + 1;
        memcpy(sfo + 148 + keyoff, keys[i], klen);
        wr16le(e, keyoff);
        unsigned format = formats[i];
        uint32_t len = 2;
        keyoff = (uint16_t)(keyoff + klen);
        uint32_t off = offsets[i];
        if (i == 0 || i == 3) len = 8;
        else if (i == 1) {
            len = (uint32_t)strlen(detail) + 1;
            memcpy(sfo + 252 + off, detail, len - 1);
        } else if (i == 2 || i == 6) {
            memcpy(sfo + 252 + off, "x", 2);
        } else if (i == 4) {
            len = (uint32_t)strlen(slot_base) + 1;
            if (len > 32) len = 32;
            memcpy(sfo + 252 + off, slot_base, len - 1);
        } else if (i == 5) {
            len = 4;
        } else if (i == 7) {
            memcpy(sfo + 252 + off, "CUSA04712", 10);
            len = 10;
        }
        wr16le(e + 2, (uint16_t)format);
        wr32le(e + 4, len);
        wr32le(e + 8, caps[i]);
        wr32le(e + 12, off);
    }
    memcpy(bin + 128, "OGMD Test Title", 15);
    memcpy(bin + 256, detail, strlen(detail));
    wr32be(sys, 0x40900000);
    wr32be(sys + 640, (uint32_t)funds);
    wr32be(sys + 644, (uint32_t)funds);
    snprintf(path, sizeof(path), "%s/PARMDAT.SAV", slot);
    const uint8_t p = 1;
    CHECK(write_file(path, &p, 1), "PARMDAT");
    snprintf(path, sizeof(path), "%s/SYSFLAG.SAV", slot);
    CHECK(write_file(path, &p, 1), "SYSFLAG");
    snprintf(path, sizeof(path), "%s/SYSDATA.SAV", slot);
    CHECK(write_file(path, sys, sizeof(sys)), "SYSDATA");
    snprintf(path, sizeof(path), "%s/sce_sys/param.sfo", slot);
    CHECK(write_file(path, sfo, sizeof(sfo)), "param.sfo");
    snprintf(path, sizeof(path), "%s/sce_sys/param.bin", slot);
    CHECK(write_file(path, bin, sizeof(bin)), "param.bin");
}

static void slot_path(char *out, size_t n, const char *root, const char *name) {
    snprintf(out, n, "%s/%s", root, name);
}

static void test_valid_and_edit(const char *root) {
    const char *detail = "●資金：1234\n●總回合數：12\n";
    make_slot(root, SLOT_A, 1234, detail);
    char slot[1200], path[1400], title[64];
    slot_path(slot, sizeof(slot), root, SLOT_A);
    int funds = -1;
    CHECK(ogmd_funds_read(slot, &funds) == OGMD_FUNDS_OK && funds == 1234, "read initial");
    ogmd_funds_slot_title(slot, title, sizeof(title));
    CHECK(strcmp(title, "OGMD Test Title") == 0, "title=%s", title);

    CHECK(ogmd_funds_write(slot, 1234, OGMD_FUNDS_MAX) == OGMD_FUNDS_OK, "write max");
    CHECK(ogmd_funds_read(slot, &funds) == OGMD_FUNDS_OK && funds == OGMD_FUNDS_MAX, "read max");
    uint8_t sys[SYS_SIZE], sfo[SFO_SIZE], bin[BIN_SIZE];
    snprintf(path, sizeof(path), "%s/SYSDATA.SAV", slot);
    CHECK(read_file(path, sys, sizeof(sys)), "read sys raw");
    CHECK(sys[640] == 0x05 && sys[643] == 0xff && sys[644] == 0x05 && sys[647] == 0xff, "two BE fields");
    snprintf(path, sizeof(path), "%s/sce_sys/param.sfo", slot);
    CHECK(read_file(path, sfo, sizeof(sfo)), "read sfo raw");
    snprintf(path, sizeof(path), "%s/sce_sys/param.bin", slot);
    CHECK(read_file(path, bin, sizeof(bin)), "read bin raw");
    const char *want = "●資金：99999999\n●總回合數：12\n";
    CHECK(memcmp(sfo + 260, want, strlen(want)) == 0 && sfo[260 + strlen(want)] == 0, "sfo detail updated");
    CHECK(memcmp(bin + 256, want, strlen(want)) == 0 && bin[256 + strlen(want)] == 0, "bin detail updated");
    CHECK((uint32_t)sfo[40] + ((uint32_t)sfo[41] << 8) == strlen(want) + 1, "DETAIL length");
    int back = -1;
    CHECK(ogmd_funds_read_backup(slot, &back) == OGMD_FUNDS_OK && back == 1234, "backup old value");
    CHECK(ogmd_funds_restore(slot, &funds) == OGMD_FUNDS_OK && funds == 1234, "restore");
    CHECK(ogmd_funds_read(slot, &funds) == OGMD_FUNDS_OK && funds == 1234, "read restored");

    CHECK(ogmd_funds_write(slot, 1234, 0) == OGMD_FUNDS_OK, "write zero");
    CHECK(ogmd_funds_write(slot, 0, 45) == OGMD_FUNDS_OK, "write 45");
    CHECK(ogmd_funds_read(slot, &funds) == OGMD_FUNDS_OK && funds == 45, "read 45");
    CHECK(ogmd_funds_read_backup(slot, &back) == OGMD_FUNDS_OK && back == 0, "second backup is 0");
    CHECK(ogmd_funds_write(slot, 45, 45) == OGMD_FUNDS_ERR_UNCHANGED && ogmd_funds_read(slot, &funds) == OGMD_FUNDS_OK && funds == 45,
          "unchanged rejected");
    CHECK(ogmd_funds_write(slot, 1234, 456) == OGMD_FUNDS_ERR_CHANGED && ogmd_funds_read(slot, &funds) == OGMD_FUNDS_OK && funds == 45,
          "changed rejected");
    CHECK(ogmd_funds_write(slot, 45, OGMD_FUNDS_MAX + 1) == OGMD_FUNDS_ERR_RANGE, "above max rejected");
    CHECK(ogmd_funds_write(slot, 45, -1) == OGMD_FUNDS_ERR_RANGE, "negative rejected");
    CHECK(ogmd_funds_write(slot, 45, 0) == OGMD_FUNDS_OK && ogmd_funds_read_backup(slot, &back) == OGMD_FUNDS_OK && back == 45, "45 -> 0 backup");
    CHECK(ogmd_funds_read(NULL, &funds) == OGMD_FUNDS_ERR_INVALID, "null path");
    CHECK(ogmd_funds_read(slot, NULL) == OGMD_FUNDS_ERR_INVALID, "null output");
}

static void test_rejects(const char *root) {
    char base[1200];
    const char *bad_name = "SAVEDATA-OMI-SCN123";
    make_slot(root, SLOT_A, 55, "●資金：55\n");
    slot_path(base, sizeof(base), root, SLOT_A);
    int funds = -1;
    CHECK(ogmd_funds_read(base, &funds) == OGMD_FUNDS_OK && funds == 55, "base valid");
    CHECK(ogmd_funds_write(base, 55, 56) == OGMD_FUNDS_OK, "base write");
    uint8_t before[SYS_SIZE];
    char path[1400];
    snprintf(path, sizeof(path), "%s/SYSDATA.SAV", base);
    CHECK(read_file(path, before, sizeof(before)), "read before");
    // Changed detail text (not canonical / no label / a second label / 9 digits).
    const char *bad_details[] = {
        "●資金：wrong\n", "no label here\n", "●資金：1\n●資金：2\n", "●資金：123456789\n",
    };
    uint8_t sfo[SFO_SIZE];
    snprintf(path, sizeof(path), "%s/sce_sys/param.sfo", base);
    CHECK(read_file(path, sfo, sizeof(sfo)), "read base sfo");
    uint8_t orig_sfo[SFO_SIZE], orig_bin[BIN_SIZE];
    memcpy(orig_sfo, sfo, sizeof(orig_sfo));
    snprintf(path, sizeof(path), "%s/sce_sys/param.bin", base);
    CHECK(read_file(path, orig_bin, sizeof(orig_bin)), "read base bin");
    for (int k = 0; k < 4; ++k) {
        uint8_t altered[SFO_SIZE];
        memcpy(altered, sfo, sizeof(altered));
        memset(altered + 260, 0, 1024);
        memcpy(altered + 260, bad_details[k], strlen(bad_details[k]));
        wr32le(altered + 40, (uint32_t)strlen(bad_details[k]) + 1);
        snprintf(path, sizeof(path), "%s/sce_sys/param.sfo", base);
        CHECK(write_file(path, altered, sizeof(altered)), "write bad detail sfo");
        // Also keep param.bin equal so only the funds text rule differs.
        uint8_t bin[BIN_SIZE];
        memset(bin, 0, sizeof(bin));
        memcpy(bin + 256, bad_details[k], strlen(bad_details[k]));
        snprintf(path, sizeof(path), "%s/sce_sys/param.bin", base);
        CHECK(write_file(path, bin, sizeof(bin)), "write bad detail bin");
        CHECK(ogmd_funds_read(base, &funds) == OGMD_FUNDS_ERR_UNSUPPORTED, "bad detail rejected k=%d", k);
        CHECK(ogmd_funds_write(base, 56, 57) == OGMD_FUNDS_ERR_UNSUPPORTED, "bad detail write rejected k=%d", k);
    }
    snprintf(path, sizeof(path), "%s/sce_sys/param.sfo", base);
    CHECK(write_file(path, orig_sfo, sizeof(orig_sfo)), "restore base sfo");
    snprintf(path, sizeof(path), "%s/sce_sys/param.bin", base);
    CHECK(write_file(path, orig_bin, sizeof(orig_bin)), "restore base bin");
    uint8_t after_bad[SYS_SIZE];
    snprintf(path, sizeof(path), "%s/SYSDATA.SAV", base);
    CHECK(read_file(path, after_bad, sizeof(after_bad)) && memcmp(before, after_bad, sizeof(before)) == 0,
          "failed writes never changed SYSDATA");
    CHECK(ogmd_funds_read(base, &funds) == OGMD_FUNDS_OK && funds == 56, "base readable again after rejects");
    // Wrong magic, field mismatch, missing parent, wrong basename.
    uint8_t sys[SYS_SIZE];
    snprintf(path, sizeof(path), "%s/SYSDATA.SAV", base);
    CHECK(read_file(path, sys, sizeof(sys)), "read sys");
    sys[0] = 0;
    CHECK(write_file(path, sys, sizeof(sys)), "write bad magic");
    CHECK(ogmd_funds_read(base, &funds) == OGMD_FUNDS_ERR_UNSUPPORTED, "bad magic rejected");
    sys[0] = 0x40; sys[1] = 0x90; sys[2] = 0; sys[3] = 0;
    CHECK(write_file(path, sys, sizeof(sys)), "restore magic");
    wr32be(sys + 644, 57);
    CHECK(write_file(path, sys, sizeof(sys)), "write mismatch");
    CHECK(ogmd_funds_read(base, &funds) == OGMD_FUNDS_ERR_UNSUPPORTED, "field mismatch rejected");
    char missing[1400];
    snprintf(missing, sizeof(missing), "%s/no-such-dir", root);
    CHECK(ogmd_funds_read(missing, &funds) == OGMD_FUNDS_ERR_UNSUPPORTED, "missing slot rejected");
    CHECK(!ogmd_funds_slot_name_valid(bad_name), "short name rejected");
    CHECK(ogmd_funds_slot_name_valid(SLOT_A), "good name accepted");
    CHECK(ogmd_funds_read_backup(missing, &funds) == OGMD_FUNDS_ERR_NO_BACKUP, "missing backup");

    // Missing / invalid layout: a non-slot directory name must fail before any write.
    char bad[1400];
    snprintf(bad, sizeof(bad), "%s/%s", root, bad_name);
    CHECK(mkdir_one(bad), "mkdir bad name");
    CHECK(ogmd_funds_write(bad, 0, 1) == OGMD_FUNDS_ERR_UNSUPPORTED, "bad slot name rejected");
    CHECK(ogmd_funds_write(NULL, 0, 1) == OGMD_FUNDS_ERR_INVALID, "null write");
}

static void test_unwritable(const char *root) {
    const char *slot_name = "SAVEDATA-OMI-SCN26122720590502";
    make_slot(root, slot_name, 100, "●資金：100\n");
    char slot[1200], sys[1400];
    slot_path(slot, sizeof(slot), root, slot_name);
    int funds = -1;
    CHECK(ogmd_funds_read(slot, &funds) == OGMD_FUNDS_OK && funds == 100, "unwritable base valid");
    uint8_t before[SYS_SIZE];
    snprintf(sys, sizeof(sys), "%s/SYSDATA.SAV", slot);
    CHECK(read_file(sys, before, sizeof(before)), "read before unwritable");
#ifdef _WIN32
    _chmod(sys, _S_IREAD);
#else
    chmod(slot, 0500);
#endif
    const OgmdFundsError err = ogmd_funds_write(slot, 100, 101);
    CHECK(err != OGMD_FUNDS_OK, "write must fail when the slot is unwritable (got %d)", err);
    uint8_t after[SYS_SIZE];
    CHECK(read_file(sys, after, sizeof(after)) && memcmp(before, after, sizeof(before)) == 0, "unwritable bytes unchanged");
#ifdef _WIN32
    _chmod(sys, _S_IREAD | _S_IWRITE);
#else
    chmod(slot, 0700);
#endif
}

// W3303: the iOS UI must find Documents/PS4Recomp/saves even when neither
// environment variable is available (Home-screen launch / stale diag.env).
static void test_saves_root(void) {
    char out[256];
    CHECK(ogmd_funds_saves_root("/explicit/sd", "/data/dir", "/docs", out, sizeof(out)) &&
              strcmp(out, "/explicit/sd") == 0,
          "PS4_SAVEDATA_DIR wins: %s", out);
    CHECK(ogmd_funds_saves_root("", "/data/dir", "/docs", out, sizeof(out)) &&
              strcmp(out, "/data/dir/saves") == 0,
          "PS4RECOMP_DATA_DIR/saves: %s", out);
    CHECK(ogmd_funds_saves_root(NULL, NULL, "/docs", out, sizeof(out)) &&
              strcmp(out, "/docs/PS4Recomp/saves") == 0,
          "Documents fallback: %s", out);
    CHECK(ogmd_funds_saves_root("", "", "/Users/me/Documents", out, sizeof(out)) &&
              strcmp(out, "/Users/me/Documents/PS4Recomp/saves") == 0,
          "empty env fallback: %s", out);
    out[0] = 'x';
    CHECK(!ogmd_funds_saves_root(NULL, "", NULL, out, sizeof(out)) && out[0] == 0,
          "no candidate clears output");
    char tiny[6];
    tiny[0] = 'x';
    CHECK(!ogmd_funds_saves_root("/explicit/sd", "/data", "/docs", tiny, sizeof(tiny)) &&
              tiny[0] == 0,
          "too-small buffer clears output");
    CHECK(!ogmd_funds_saves_root("/explicit/sd", "/data", "/docs", NULL, 0), "null output");
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: save_funds <temp-root>\n");
        return 2;
    }
    char a[1200], b[1200], c[1200];
    snprintf(a, sizeof(a), "%s/valid", argv[1]);
    snprintf(b, sizeof(b), "%s/bad", argv[1]);
    snprintf(c, sizeof(c), "%s/unwritable", argv[1]);
    mkdir_one(a); mkdir_one(b); mkdir_one(c);
    test_valid_and_edit(a);
    test_rejects(b);
    test_unwritable(c);
    test_saves_root();
    if (fails) {
        printf("FAILED %d\n", fails);
        return 1;
    }
    printf("PASS save_funds\n");
    return 0;
}
