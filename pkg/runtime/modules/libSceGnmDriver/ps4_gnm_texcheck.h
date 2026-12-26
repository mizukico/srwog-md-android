// SPDX-License-Identifier: GPL-2.0-or-later
//
// Exact CPU-write detection for sampled guest textures. TextureCache hashes every readable
// 4 KiB page at upload time and compares every page on each check; no page is left for a later
// pass. The 8-lane hash is the same one formerly used by HashGuestPage.
#ifndef PS4_GNM_TEXCHECK_H
#define PS4_GNM_TEXCHECK_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace ps4gnm_texcheck {

constexpr uint64_t kPage = 4096;

// Eight independent lanes: in one chain each word waits for the one before it, which made hashing
// what a frame uploads (30 MB in the menu of Uncharted: The Nathan Drake Collection) most of the
// encoder thread.
static inline uint64_t PageHash(const uint8_t* p, uint64_t n) {
    constexpr uint64_t kMul = 0x9e3779b97f4a7c15ULL;
    uint64_t h[8];
    for (uint64_t l = 0; l < 8; ++l) h[l] = (n ^ 0x517cc1b727220a95ULL) + l * kMul;
    uint64_t i = 0, w;
    for (; i + 64 <= n; i += 64)
        for (uint64_t l = 0; l < 8; ++l) {
            memcpy(&w, p + i + l * 8, 8);
            h[l] = (h[l] ^ w) * kMul;
            h[l] ^= h[l] >> 32;
        }
    uint64_t r = n;
    for (uint64_t l = 0; l < 8; ++l) {
        r = (r ^ h[l]) * kMul;
        r ^= r >> 32;
    }
    for (; i < n; i += 8) {
        w = 0;
        const uint64_t left = n - i;
        memcpy(&w, p + i, (size_t)(left < 8 ? left : 8));
        r = (r ^ w) * kMul;
        r ^= r >> 32;
    }
    return r;
}

// True only when every page hash matches and the page count covers exactly readable_bytes.
// bytes_checked receives all bytes hashed, including the differing page on a mismatch.
static inline bool PagesUnchanged(const uint8_t* base, uint64_t readable_bytes,
                                  const uint64_t* hashes, size_t hash_count,
                                  uint64_t* bytes_checked = nullptr) {
    if (bytes_checked) *bytes_checked = 0;
    if (!base || !readable_bytes || !hashes || !hash_count) return false;
    const uint64_t pages = (readable_bytes + kPage - 1) / kPage;
    if (pages != hash_count) return false;
    uint64_t checked = 0;
    for (uint64_t k = 0; k < pages; ++k) {
        const uint64_t off = k * kPage;
        const uint64_t left = readable_bytes - off;
        const uint64_t len = left < kPage ? left : kPage;
        checked += len;
        if (PageHash(base + off, len) != hashes[k]) {
            if (bytes_checked) *bytes_checked = checked;
            return false;
        }
    }
    if (bytes_checked) *bytes_checked = checked;
    return true;
}

} // namespace ps4gnm_texcheck

#endif // PS4_GNM_TEXCHECK_H
