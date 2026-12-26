// Host-only test of the sampled-T# / cached Color-target layout compatibility helper (W3123).
// Pure header: no Metal device, no Objective-C++.
//
// Build: clang++ -std=c++17 -O2 -Wall -Wextra tests/gnm_texalias_test.cpp -o texalias_test
#include "../pkg/runtime/modules/libSceGnmDriver/ps4_gnm_texalias.h"

#include <cstdio>

using ps4gnm_texalias::Compatible;
using ps4gnm_texalias::Layout;

static int failures = 0;
#define CHECK(expr) do { if (!(expr)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)

// A cached GPU Color target: 2560x1440 (CB pitch 2560), RGBA8, display-tiled (tile 14).
static Layout Color2560x1440() { return Layout{14, 2560, 0, false, false, false}; }

int main() {
    // The W3122 false alias: a CPU-uploaded 1024x1024 Thin-tiled texture (tile 13) reuses the
    // address of an older 2560x1440 display-tiled Color target (tile 14). The old checks only
    // looked at bytes/element, samples and the byte size, so this was accepted and an alias copy
    // of the target's top-left corner was sampled instead of the sprite atlas. Must be rejected.
    CHECK(!Compatible(Layout{13, 1024, 0, false, false, false}, Color2560x1440()));

    // Legitimate GPU-owned target read with a smaller T#: same tile and same row pitch as the
    // target (the T# describes a sub-region of the target's rows). Must still be accepted.
    CHECK(Compatible(Layout{14, 2560, 0, false, false, false}, Color2560x1440()));

    // Same size, same tile: the existing view path (identity-style layout). Accepted.
    CHECK(Compatible(Layout{14, 2560, 0, false, false, false}, Color2560x1440()));

    // Same tile but a different row pitch is a different surface: the alias copy would not be
    // the T# texel grid. Reject even when tile and dimensions match.
    CHECK(!Compatible(Layout{14, 1024, 0, false, false, false}, Color2560x1440()));

    // Weird / other tile values: equality only, never a blanket accept. A linear T# (tile 8 or
    // 31) over a display-tiled target and out-of-table values are different surfaces.
    CHECK(!Compatible(Layout{8, 2560, 0, false, false, false}, Color2560x1440()));
    CHECK(!Compatible(Layout{31, 2560, 0, false, false, false}, Color2560x1440()));
    CHECK(!Compatible(Layout{99, 2560, 0, false, false, false}, Color2560x1440()));
    CHECK(Compatible(Layout{31, 2560, 0, false, false, false}, Layout{31, 2560, 0, false, false, false}));
    CHECK(Compatible(Layout{8, 2560, 0, false, false, false}, Layout{8, 2560, 0, false, false, false}));

    // Tile family must match as a whole: Thin1DThin / Thin2DThin / Display2DThin differ.
    CHECK(!Compatible(Layout{13, 2560, 0, false, false, false}, Layout{14, 2560, 0, false, false, false}));
    CHECK(!Compatible(Layout{14, 2560, 0, false, false, false}, Layout{10, 2560, 0, false, false, false}));

    // Neo alternate macro tiling / bank swizzle: the Color side carries alt=false / banks=0, so
    // an alternate-tiled T# is not the same surface.
    CHECK(!Compatible(Layout{14, 2560, 0, true, false, false}, Color2560x1440()));
    CHECK(!Compatible(Layout{14, 2560, 3, false, false, false}, Color2560x1440()));
    CHECK(Compatible(Layout{14, 2560, 3, true, false, false}, Layout{14, 2560, 3, true, false, false}));

    // POW2PAD changes the layout of the levels after the first (and of padded array layers);
    // the Color target is never POW2PAD, so such a T# is not the target's view.
    CHECK(!Compatible(Layout{14, 2560, 0, false, true, false}, Color2560x1440()));
    // Block-coded sampled images do not take the Color path at all (compressed guard in
    // GetTextureImpl); the helper still refuses a block/linear mismatch on its own.
    CHECK(!Compatible(Layout{14, 2560, 0, false, false, true}, Color2560x1440()));

    // Both sides of the same real target read (1280x720 color, tile 14, pitch 1280) accept,
    // and a Thin-tiled 1280x720 CPU texture at the same address is refused.
    const Layout c720{14, 1280, 0, false, false, false};
    CHECK(Compatible(Layout{14, 1280, 0, false, false, false}, c720));
    CHECK(!Compatible(Layout{13, 1280, 0, false, false, false}, c720));

    if (failures) {
        std::printf("gnm_texalias_test: %d FAILED\n", failures);
        return 1;
    }
    std::printf("gnm_texalias_test: all passed\n");
    return 0;
}
