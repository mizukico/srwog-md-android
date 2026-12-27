// SPDX-License-Identifier: GPL-2.0-or-later
//
// Layout compatibility between a sampled T# image and a cached GPU-owned color target at the
// same guest address.
//
// GetTextureImpl lets a sampled T# read the contents of a Color target cached at its address
// (as a same-size view, or as a copy of the overlapping top-left region when the sizes
// differ). That is only the same surface when the T# describes the target's layout. The
// guest address is also reused for unrelated textures over time: SRW OG's battle sprite
// atlas is a 1024x1024 Thin-tiled (tile 13) sample at 0xaed70000 while an older display-tiled
// (tile 14) 2560x1440 Color target at that address still sits in the cache (nothing evicts
// GPU-owned entries). The old checks compared only bytes per element, samples and the byte
// size, so the larger target "covered" the T# and an alias copy of its top-left corner was
// sampled instead of the CPU-uploaded sprite atlas.
#ifndef PS4_GNM_TEXALIAS_H
#define PS4_GNM_TEXALIAS_H

#include <stdint.h>

namespace ps4gnm_texalias {

// The layout fields of a T# / Color surface that have to agree before one may alias the other.
// Dimensions (width/height of the visible region) are deliberately not here: they decide
// between a view and an alias copy and are compared by the caller. `bpp` and the sample count
// are compared separately by the caller too.
struct Layout {
    uint32_t tile_mode = 0;    // GNM tile mode index (TileMode value)
    uint32_t pitch = 0;        // elements (texels, or 4x4 blocks) per row
    uint32_t height = 0;       // elements per column, as described (before any power-of-two pad)
    uint32_t depth = 1;        // elements per slice (3D), 1 otherwise
    uint32_t bank_swizzle = 0; // Neo bank swizzle (derived from the base address bits)
    bool alt_tile = false;     // Neo alternate macro tile mode (CB_COLOR_INFO bit 31 / T# alt bit)
    bool is_pow2 = false;      // T#.POW2PAD; only a mismatch when it actually changes the layout
    bool is_block = false;     // BCn (4x4 block elements)
    uint32_t layers = 1;       // layout slice count (after POW2PAD padding, if any)
    uint32_t logical_layers = 1; // slice count the image actually has
};

// POW2PAD makes ComputeSurfaceLayout round every mip level's pitch, height and depth up to a
// power of two (and ImageDesc::ToSurfaceDesc pads layout_layers). When those values already
// are powers of two, rounding is a no-op and the padded layout is identical to the unpadded
// one: a pow2pad T# may then view the same Color target (e.g. 1024x1024 pitch/height, one
// layer, level 0, tile 14). Only when POW2PAD changes the layout is the T# another surface.
static inline bool Pow2PadIsNoOp(const Layout& l) {
    const auto pow2 = [](uint32_t v) { return v != 0 && (v & (v - 1)) == 0; };
    return pow2(l.pitch) && pow2(l.height) && pow2(l.depth) && l.layers == l.logical_layers;
}

// True when the sampled image may read a cached Color target's texels at the same address.
//
// tile_mode is the primary discriminator: a Thin-tiled CPU texture that reused the address of
// a display-tiled render target is a different surface. pitch has to match as well: the
// different-size path copies the target's top-left w x h texels, which are the T#'s texel
// grid only when its rows use the target's row stride (this is also what the existing
// "prefix" surface merge already requires). alt_tile and bank_swizzle describe the Neo
// macro-tile addressing and are carried by both sides (the Color side derives them from
// CB_COLOR_INFO bit 31 and the same base-address bits a T# uses). POW2PAD and block coding
// change the element layout; block-coded images never take the Color path (compressed guard).
static inline bool Compatible(const Layout& sampled, const Layout& color) {
    if (sampled.tile_mode != color.tile_mode) return false;
    if (sampled.pitch != color.pitch) return false;
    if (sampled.is_block != color.is_block) return false;
    if (sampled.is_pow2 && !Pow2PadIsNoOp(sampled)) return false;
    if (sampled.alt_tile != color.alt_tile) return false;
    if (sampled.bank_swizzle != color.bank_swizzle) return false;
    return true;
}

// True when a sampled T# may read a cached Depth target (or its stencil plane) at the same
// guest address. The old DepthHoldsImage/StencilHoldsImage checks only compared bytes/extent
// and write order, so a stale Depth32Float target at 0xaed70000 (2560x1440, pitch 2560) was
// treated as a 1024x1024 RGBA8 Thin-tiled sprite atlas (tile 13, pitch 1024) that reused that
// address. The resulting R32Float depth companion sampled as color is the red-block bug.
//
// Only fields with a reliable source on BOTH sides are compared:
//   - tile_mode: T#'s tile index and DepthTarget.tile_mode use the same GB_TILE_MODEn namespace;
//   - pitch: the row stride; a smaller T# sub-region of the same rows still has the same pitch;
//   - is_block: a depth surface is never BCn; the caller's compressed/texel-size guards remain;
//   - is_pow2 on the sampled side: only reject when Pow2PadIsNoOp is false (W3126 rule).
// alt_tile/bank_swizzle are deliberately NOT compared: DepthTarget::ToSurfaceDesc() has no
// reliable Neon depth-side alt/bank source (both stay at their zero defaults), so comparing
// them would reject a legitimate Neo depth view. Height and width are not compared either;
// the caller's existing extent/coverage rule decides which regions are allowed.
static inline bool DepthCompatible(const Layout& sampled, const Layout& depth) {
    if (sampled.tile_mode != depth.tile_mode) return false;
    if (sampled.pitch != depth.pitch) return false;
    if (sampled.is_block || depth.is_block) return false;
    if (sampled.is_pow2 && !Pow2PadIsNoOp(sampled)) return false;
    return true;
}

// G4 (W3143): selection rule for the depth lookups that filter by layout. `filtered` is the
// newest layout-compatible covering depth, `covering` the newest covering depth under
// bytes/extent alone (no layout filter; samples preference stays with the caller). If the
// newest covering depth is newer than the filtered choice and its layout is incompatible, the
// old compatible entry must not be used: the guest address was last written by a surface of a
// different layout. A newer compatible entry is harmless even when its sample count differs.
static inline bool DepthSelectionAllowed(bool has_filtered, uint64_t filtered_order,
                                         bool has_covering, uint64_t covering_order,
                                         bool covering_layout_ok) {
    if (!has_filtered) return false;
    if (has_covering && covering_order > filtered_order && !covering_layout_ok) return false;
    return true;
}

} // namespace ps4gnm_texalias

#endif // PS4_GNM_TEXALIAS_H
