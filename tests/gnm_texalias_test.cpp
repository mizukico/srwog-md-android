// Host-only test of the sampled-T# / cached Color-target layout compatibility helper (W3123/W3126).
// Pure header: no Metal device, no Objective-C++.
//
// Build: clang++ -std=c++17 -O2 -Wall -Wextra tests/gnm_texalias_test.cpp -o texalias_test
#include "../pkg/runtime/modules/libSceGnmDriver/ps4_gnm_texalias.h"

#include <cstdio>

using ps4gnm_texalias::Compatible;
using ps4gnm_texalias::ColorAliasSuperseded;
using ps4gnm_texalias::DepthColorAllows;
using ps4gnm_texalias::DepthCompatible;
using ps4gnm_texalias::DepthAuthorityAllowed;
using ps4gnm_texalias::Layout;
using ps4gnm_texalias::NewerDepthSupersedesColorAlias;
using ps4gnm_texalias::Pow2PadIsNoOp;

static int failures = 0;
static int checks = 0;
#define CHECK(expr) do { ++checks; if (!(expr)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)

// A cached GPU Color target: display-tiled (tile 14), RGBA8, one layer. The Color side now
// carries its real alt_tile/bank_swizzle (CB_COLOR_INFO bit 31 + base-address bits) just like a
// T# does, so alt/bank comparisons below are between two real descriptions.
static Layout Color(uint32_t tile, uint32_t pitch, uint32_t height, bool alt = false, uint32_t bank = 0) {
    return Layout{tile, pitch, height, 1, bank, alt, false, false, 1, 1};
}
// A sampled T#; `pow2` is T#.POW2PAD, `layers` the layout slice count after POW2PAD padding.
static Layout Sampled(uint32_t tile, uint32_t pitch, uint32_t height, bool pow2 = false, bool alt = false,
                      uint32_t bank = 0, bool block = false, uint32_t layers = 1, uint32_t logical = 1) {
    return Layout{tile, pitch, height, 1, bank, alt, pow2, block, layers, logical};
}
// A cached depth target as described by DepthTarget::ToSurfaceDesc(): it has no reliable
// Neo alt/bank source, so those fields stay at their defaults here.
static Layout Depth(uint32_t tile, uint32_t pitch, uint32_t height, bool block = false) {
    return Layout{tile, pitch, height, 1, 0, false, false, block, 1, 1};
}

int main() {
    // ---- The W3122 false alias -----------------------------------------------------------
    // A CPU-uploaded 1024x1024 Thin-tiled texture (tile 13) reuses the address of an older
    // 2560x1440 display-tiled Color target (tile 14). The old checks only looked at
    // bytes/element, samples and the byte size, so the target "covered" the T# and an alias
    // copy of its top-left corner was sampled instead of the sprite atlas. Must be rejected.
    CHECK(!Compatible(Sampled(13, 1024, 1024), Color(14, 2560, 1440)));

    // ---- Legitimate GPU-owned target reads stay accepted ---------------------------------
    // Same tile and same row pitch, smaller T#: a sub-region of the target's rows
    // (the existing different-size alias-copy path). Must still be accepted.
    CHECK(Compatible(Sampled(14, 2560, 1024), Color(14, 2560, 1440)));
    CHECK(Compatible(Sampled(14, 2560, 256), Color(14, 2560, 1440)));
    // Same dimensions, same tile: the existing view path.
    CHECK(Compatible(Sampled(14, 2560, 1440), Color(14, 2560, 1440)));
    // Same tile but a different row pitch is a different surface: the alias copy would not be
    // the T# texel grid. Reject even when the tile matches.
    CHECK(!Compatible(Sampled(14, 1024, 1024), Color(14, 2560, 1440)));

    // ---- POW2PAD: only a mismatch when it actually changes the layout --------------------
    // 1024x1024 pitch/height are already powers of two. ComputeSurfaceLayout's BitCeil on
    // every mip is a no-op, so a pow2pad T# is the same surface as the 1024x1024 target.
    CHECK(Pow2PadIsNoOp(Sampled(14, 1024, 1024, /*pow2=*/true)));
    CHECK(Compatible(Sampled(14, 1024, 1024, /*pow2=*/true), Color(14, 1024, 1024)));
    // The unpadded form still matches too.
    CHECK(Compatible(Sampled(14, 1024, 1024, false), Color(14, 1024, 1024)));
    // 2560 and 1440 are not powers of two: POW2PAD really pads (BitCeil -> 4096 x 2048) and
    // the layout is no longer the 2560x1440 target's. Reject.
    CHECK(!Pow2PadIsNoOp(Sampled(14, 2560, 1440, /*pow2=*/true)));
    CHECK(!Compatible(Sampled(14, 2560, 1440, /*pow2=*/true), Color(14, 2560, 1440)));
    // One padded dimension is enough: pitch 1000 -> 1024, height 768 -> 1024.
    CHECK(!Compatible(Sampled(14, 1000, 1024, /*pow2=*/true), Color(14, 1000, 1024)));
    CHECK(!Compatible(Sampled(14, 1024, 768, /*pow2=*/true), Color(14, 1024, 768)));
    // POW2PAD also pads the array slice count (layout_layers = BitCeil(layers)); when that
    // padding changes the count (3 -> 4) the layout differs and the T# must not alias.
    CHECK(!Pow2PadIsNoOp(Sampled(14, 1024, 1024, true, false, 0, false, /*layers=*/4, /*logical=*/3)));
    CHECK(!Compatible(Sampled(14, 1024, 1024, true, false, 0, false, 4, 3), Color(14, 1024, 1024)));
    // With a power-of-two layer count the padding is a no-op again.
    CHECK(Pow2PadIsNoOp(Sampled(14, 1024, 1024, true, false, 0, false, 2, 2)));
    // A pow2pad flag never turns a tile/pitch mismatch into a match.
    CHECK(!Compatible(Sampled(13, 1024, 1024, /*pow2=*/true), Color(14, 1024, 1024)));
    CHECK(!Compatible(Sampled(14, 512, 512, /*pow2=*/true), Color(14, 1024, 1024)));

    // ---- Neo alternate tile / bank swizzle: both sides carry real values -----------------
    // A matching alt-tile target and its T# view (same alt bit, same address-derived bank
    // swizzle) are accepted, including the different-size sub-region case.
    CHECK(Compatible(Sampled(14, 2560, 1440, false, /*alt=*/true, /*bank=*/5), Color(14, 2560, 1440, true, 5)));
    CHECK(Compatible(Sampled(14, 2560, 1024, false, true, 5), Color(14, 2560, 1440, true, 5)));
    // Tile mode alone is not enough: a base-PS4 (alt=false, bank=0) target does NOT match an
    // alt-tile T#, and two alt-tile surfaces with different bank swizzles differ.
    CHECK(!Compatible(Sampled(14, 2560, 1440, false, true, 0), Color(14, 2560, 1440, false, 0)));
    CHECK(!Compatible(Sampled(14, 2560, 1440, false, true, 5), Color(14, 2560, 1440, false, 0)));
    CHECK(!Compatible(Sampled(14, 2560, 1440, false, true, 5), Color(14, 2560, 1440, true, 0)));
    CHECK(!Compatible(Sampled(14, 2560, 1440, false, false, 0), Color(14, 2560, 1440, true, 5)));
    CHECK(!Compatible(Sampled(14, 2560, 1440, false, true, 5), Color(14, 2560, 1440, true, 7)));

    // ---- tile / block families and odd values --------------------------------------------
    CHECK(!Compatible(Sampled(8, 2560, 1440), Color(14, 2560, 1440)));
    CHECK(!Compatible(Sampled(31, 2560, 1440), Color(14, 2560, 1440)));
    CHECK(!Compatible(Sampled(99, 2560, 1440), Color(14, 2560, 1440)));
    CHECK(Compatible(Sampled(31, 2560, 1440), Color(31, 2560, 1440)));
    CHECK(Compatible(Sampled(8, 2560, 1440), Color(8, 2560, 1440)));
    CHECK(!Compatible(Sampled(13, 2560, 1440), Color(14, 2560, 1440)));
    CHECK(!Compatible(Sampled(14, 2560, 1440), Color(10, 2560, 1440)));
    // Block-coded samples never take the Color path (the compressed guard in GetTextureImpl),
    // but the helper still refuses a block/linear mismatch by itself. (A Color target is never
    // block coded, so only the mismatch direction is a reachable check.)
    CHECK(!Compatible(Sampled(14, 2560, 1440, false, false, 0, /*block=*/true), Color(14, 2560, 1440)));

    // ---- W3140: depth-as-color layout compatibility ---------------------------------------
    // 2607 red blocks: a sampled 1024x1024 RGBA8 T# (tile 13, pitch 1024) at 0xaed70000
    // reused the address of an old Depth32Float 2560x1440 target (tile 0, pitch 2560).
    // Tile and pitch must both match the depth target's actual layout.
    CHECK(!DepthCompatible(Sampled(13, 1024, 1024), Depth(0, 2560, 1440)));
    CHECK(!DepthCompatible(Sampled(13, 1024, 1024), Depth(13, 2560, 1440)));
    // A legitimate view of a sub-region (same tile and row pitch): the smaller extent is
    // checked by DepthHoldsImage, not here. Height (and width, which Layout does not carry)
    // may be smaller than the target; height may even be larger (covered by the caller).
    CHECK(DepthCompatible(Sampled(13, 1024, 1024), Depth(13, 1024, 1440)));
    CHECK(DepthCompatible(Sampled(13, 1024, 512), Depth(13, 1024, 1024)));
    CHECK(DepthCompatible(Sampled(13, 1024, 2048), Depth(13, 1024, 1024)));
    // POW2PAD is only a rejection when it changes the layout: 1024x1024 is already pow2.
    CHECK(Pow2PadIsNoOp(Sampled(13, 1024, 1024, /*pow2=*/true)));
    CHECK(DepthCompatible(Sampled(13, 1024, 1024, /*pow2=*/true), Depth(13, 1024, 1024)));
    // Non-power-of-two pitch/height genuinely pads and no longer matches the depth surface.
    CHECK(!Pow2PadIsNoOp(Sampled(13, 2560, 1440, /*pow2=*/true)));
    CHECK(!DepthCompatible(Sampled(13, 2560, 1440, /*pow2=*/true), Depth(13, 2560, 1440)));
    CHECK(!DepthCompatible(Sampled(13, 1000, 1024, /*pow2=*/true), Depth(13, 1000, 1024)));
    // Depth surfaces are never BCn: a block sample (or a block depth descriptor) is rejected.
    CHECK(!DepthCompatible(Sampled(13, 1024, 1024, false, false, 0, /*block=*/true), Depth(13, 1024, 1024)));
    CHECK(!DepthCompatible(Sampled(13, 1024, 1024), Depth(13, 1024, 1024, /*block=*/true)));
    // alt_tile/bank_swizzle have no reliable depth-side source on DepthTarget::ToSurfaceDesc,
    // so they are deliberately not compared (a Neo depth view must not be rejected for them).
    CHECK(DepthCompatible(Sampled(13, 1024, 1024, false, /*alt=*/true, /*bank=*/5), Depth(13, 1024, 1024)));
    Layout depth_neo = Depth(13, 1024, 1024);
    depth_neo.alt_tile = true;
    depth_neo.bank_swizzle = 7;
    CHECK(DepthCompatible(Sampled(13, 1024, 1024), depth_neo));

    // ---- W3146 G4: the one newest authority must satisfy every condition; no old-entry fallback --
    CHECK(!DepthAuthorityAllowed(/*has_authority=*/false, true, true, true, true, true));
    CHECK(DepthAuthorityAllowed(true, true, true, true, true, true));
    CHECK(!DepthAuthorityAllowed(true, /*layout_ok=*/false, true, true, true, true));
    CHECK(!DepthAuthorityAllowed(true, true, /*bytes_ok=*/false, true, true, true));
    CHECK(!DepthAuthorityAllowed(true, true, true, /*extent_ok=*/false, true, true));
    CHECK(!DepthAuthorityAllowed(true, true, true, true, /*samples_ok=*/false, true));
    CHECK(!DepthAuthorityAllowed(true, true, true, true, true, /*purpose_ok=*/false));

    // ---- W3148 G5: a newer any-Color supersedes an older compatible candidate only when it is
    // not aliasable (layout/format/bytes/sample). Newer-smaller prefix target = compatible. ----
    CHECK(!ColorAliasSuperseded(/*has_selected=*/false, 10, true, true, 12, true));
    CHECK(!ColorAliasSuperseded(true, 10, /*selected_compatible=*/false, true, 12, true));
    CHECK(!ColorAliasSuperseded(true, 10, true, /*has_any_newest=*/false, 0, false));
    CHECK(!ColorAliasSuperseded(true, 10, true, true, /*any_newest_order=*/10, false));
    CHECK(!ColorAliasSuperseded(true, 10, true, true, /*any_newest_order=*/9, false));
    CHECK(!ColorAliasSuperseded(true, 10, true, true, 12, /*newest_compatible=*/true)); // prefix/newer smaller
    CHECK(ColorAliasSuperseded(true, 10, true, true, 12, /*newest_compatible=*/false)); // layout/format mismatch
    CHECK(!ColorAliasSuperseded(true, 10, true, true, 0, false));

    // ---- W3232 H1: a newer Depth write at the sampled T#'s address supersedes an older Color
    // alias candidate. Depth can never own a sampled Color image; no layout filter is applied. ----
    CHECK(!NewerDepthSupersedesColorAlias(/*has_selected=*/false, 10, true, 12));
    CHECK(!NewerDepthSupersedesColorAlias(true, 10, /*has_any_depth=*/false, 0));
    CHECK(NewerDepthSupersedesColorAlias(true, 10, true, /*any_depth_order=*/12));
    CHECK(!NewerDepthSupersedesColorAlias(true, 10, true, /*any_depth_order=*/10)); // same write: still the Color
    CHECK(!NewerDepthSupersedesColorAlias(true, 10, true, 9));                     // older Depth
    CHECK(NewerDepthSupersedesColorAlias(true, /*selected_order=*/0, true, 1));    // a never-written Color
    // The GetTextureImpl decision is the existing Color rule OR the new Depth rule.
    CHECK(ColorAliasSuperseded(true, 10, true, /*has_any_newest=*/false, 0, false) ||
          NewerDepthSupersedesColorAlias(true, 10, true, 12)); // newer Depth only -> rejected
    CHECK(!(ColorAliasSuperseded(true, 10, true, true, 12, true) ||
            NewerDepthSupersedesColorAlias(true, 10, true, 9))); // newer compatible Color, older Depth -> kept

    // ---- W3232 H2: any newer Color invalidates a Depth authority for ColorRead, StencilRead and
    // TrueDepth. No bpp/extent/sample filter: a smaller or other-format Color still blocks. ----
    CHECK(DepthColorAllows(/*depth_order=*/10, /*has_any_color=*/false, 0));
    CHECK(DepthColorAllows(10, true, /*any_color_order=*/9));
    CHECK(DepthColorAllows(10, true, /*any_color_order=*/10)); // equal: the Depth still owns
    CHECK(!DepthColorAllows(10, true, /*any_color_order=*/11));
    CHECK(!DepthColorAllows(/*depth_order=*/0, true, 1));       // even a tiny/other-format Color is newer
    // StencilRead uses the same helper with the newest any-Color: a smaller extent or another
    // texel size is still an owner and must not be filtered out.
    CHECK(!DepthColorAllows(/*depth_order=*/20, true, /*newer other-bpp/smaller Color=*/21));
    CHECK(DepthColorAllows(20, true, /*older Color=*/19));
    // The authority approval is conjunctive: a newer Color's false color_allows rejects the read.
    CHECK(!DepthAuthorityAllowed(true, true, true, true, true, DepthColorAllows(10, true, 11)));
    CHECK(DepthAuthorityAllowed(true, true, true, true, true, DepthColorAllows(10, true, 9)));
    CHECK(!DepthAuthorityAllowed(true, true, true, true, true, DepthColorAllows(10, true, 11)));

    if (failures) {
        std::printf("gnm_texalias_test: %d FAILED\n", failures);
        return 1;
    }
    std::printf("gnm_texalias_test: %d checks, all passed\n", checks);
    return 0;
}
