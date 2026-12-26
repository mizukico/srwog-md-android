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
// Dimensions are deliberately not here: they decide between a view and an alias copy and are
// compared by the caller. `bpp` and sample count are compared separately by the caller too.
struct Layout {
    uint32_t tile_mode = 0;    // GNM tile mode index (TileMode value)
    uint32_t pitch = 0;        // elements (texels, or 4x4 blocks) per row
    uint32_t bank_swizzle = 0; // Neo bank swizzle of the T#; 0 on base PS4
    bool alt_tile = false;     // Neo alternate macro tile mode
    bool is_pow2 = false;      // T#.POW2PAD
    bool is_block = false;     // BCn (4x4 block elements)
};

// True when the sampled image may read a cached Color target's texels at the same address.
//
// tile_mode is the primary discriminator: a Thin-tiled CPU texture that reused the address of
// a display-tiled render target is a different surface. pitch has to match as well: the
// different-size path copies the target's top-left w x h texels, which are the T#'s texel
// grid only when its rows use the target's row stride (this is also what the existing
// "prefix" surface merge already requires). alt_tile and bank_swizzle change the macro-tile
// addressing on Neo, POW2PAD changes the layout of the levels after the first, and block
// coding changes the elements themselves; all of them are equal for a view of one surface.
static inline bool Compatible(const Layout& sampled, const Layout& color) {
    return sampled.tile_mode == color.tile_mode && sampled.pitch == color.pitch &&
           sampled.bank_swizzle == color.bank_swizzle && sampled.alt_tile == color.alt_tile &&
           sampled.is_pow2 == color.is_pow2 && sampled.is_block == color.is_block;
}

} // namespace ps4gnm_texalias

#endif // PS4_GNM_TEXALIAS_H
