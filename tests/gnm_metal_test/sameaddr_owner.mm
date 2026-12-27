// SPDX-License-Identifier: GPL-2.0-or-later
// Native Metal regressions for W3232 H1/H2 at one guest address: a newer Depth write must stop
// an older Color alias, and any newer Color must invalidate a depth-as-color / stencil /
// true-depth authority. A depth write-order stamp after a successfully encoded storage ->
// stencil copy keeps that legitimate path fresh.
#import <Metal/Metal.h>
#include "ps4_gnm_resources.h"
#include "ps4_hitch.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <vector>

extern "C" int32_t sceKernelIsNeoMode(void) { return 1; }
static std::atomic<uint64_t> hitch_ns[PS4_HITCH_KINDS];
extern "C" void ps4_gnm_hitch_note_upload(double) {}
extern "C" uint64_t ps4_hitch_now_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
extern "C" void ps4_hitch_add_ns(int kind, uint64_t ns) { hitch_ns[kind].fetch_add(ns); }
extern "C" uint64_t ps4_hitch_take_ns(int kind) { return hitch_ns[kind].exchange(0); }

static void Check(bool ok, const char* message) {
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", message);
        exit(1);
    }
}

using namespace ps4gnm;

static ColorTarget ColorAt(uint64_t address, uint32_t width, uint32_t height, uint32_t bpp,
                           DataFormat dfmt, NumberFormat nfmt, uint32_t mtl_format) {
    ColorTarget c;
    c.bound = c.enabled = true;
    c.address = address;
    c.pitch = width;
    c.height = height;
    c.slice_bytes = width * height * (bpp / 8);
    c.num_slices = 1;
    c.bpp = bpp;
    c.dfmt = dfmt;
    c.nfmt = nfmt;
    c.mtl_format = mtl_format;
    return c;
}

static ColorTarget Rgba8(uint64_t address, uint32_t size) {
    return ColorAt(address, size, size, 32, DataFormat::Format8_8_8_8, NumberFormat::Unorm,
                   (uint32_t)MTLPixelFormatRGBA8Unorm);
}

static ColorTarget Rgba16f(uint64_t address, uint32_t size) {
    return ColorAt(address, size, size, 64, DataFormat::Format16_16_16_16, NumberFormat::Float,
                   (uint32_t)MTLPixelFormatRGBA16Float);
}

static DepthTarget Depth32(uint64_t address, uint32_t size) {
    DepthTarget d;
    d.bound = true;
    d.z_format = ZFormat::Z32Float;
    d.z_read_address = d.z_write_address = address;
    d.pitch = d.height = size;
    d.slice_bytes = size * size * 4;
    d.bpp = 32;
    d.mtl_format = (uint32_t)MTLPixelFormatDepth32Float;
    return d;
}

static ImageDesc Sample(uint64_t address, uint32_t size, TileMode tile, DataFormat dfmt,
                        NumberFormat nfmt) {
    ImageDesc img;
    img.valid = true;
    img.address = address;
    img.width = img.height = img.pitch = size;
    img.depth = img.num_levels = img.num_layers = img.layout_layers = img.num_samples = 1;
    img.type = ImageType::Color2D;
    img.mtl_texture_type = (uint32_t)MTLTextureType2D;
    img.tile_mode = tile;
    img.dfmt = dfmt;
    img.nfmt = nfmt;
    img.pixel = GetPixelFormat(dfmt, nfmt);
    return img;
}

static ImageDesc TrueDepth(uint64_t address, uint32_t size, TileMode tile) {
    ImageDesc img = Sample(address, size, tile, DataFormat::Format32,
                           NumberFormat::Float);
    img.raw_dfmt = (uint32_t)DataFormat::Format32;
    img.raw_nfmt = (uint32_t)NumberFormat::Float;
    return img;
}

static ps4gnm_texalias::Layout SampledLayout(const ImageDesc& img) {
    const SurfaceDesc sd = img.ToSurfaceDesc();
    return {(uint32_t)sd.tile_mode, sd.pitch, sd.height, sd.depth, sd.bank_swizzle, sd.alt_tile,
            sd.is_pow2, sd.is_block, sd.layers, img.num_layers};
}

int main() {
    @autoreleasepool {
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (!device) {
            fprintf(stderr, "Metal device unavailable\n");
            return 77;
        }
        id<MTLCommandQueue> queue = [device newCommandQueue];

        // ---- H1: a newer Depth at A stops an older Color target from being sampled as a T# ----
        {
            std::vector<uint8_t> memory(1 << 20);
            TextureCache cache(device, queue, memory.data(), memory.size());
            const uint64_t A = 0x40000;
            ColorTarget color = Rgba8(A, 64);
            id<MTLTexture> ctex = cache.GetColorTarget(color, false);
            Check(ctex != nil, "H1: Color target at A missing");
            ImageDesc read = Sample(A, 64, color.tile_mode, color.dfmt, color.nfmt);
            id<MTLTexture> before = cache.GetTexture(read);
            Check(before == ctex || before.parentTexture == ctex,
                  "H1 baseline: the sampled T# reads the Color target at A");
            DepthTarget depth = Depth32(A, 64);
            Check(cache.GetDepthTarget(depth) != nil, "H1: newer Depth at A missing");
            // The layout mismatch also makes DepthHoldsImage false without H1; the H1 regression is
            // the stale Color alias checks below (FindColorTargetForImage / GetTexture / storage).
            Check(!cache.DepthHoldsImage(read), "H1: the newer Depth makes the depth-as-color authority stale");
            Check(cache.FindColorTargetForImage(A, 64, 64, read.pixel.mtl_format, SampledLayout(read), 1) == nil,
                  "H1: FindColorTargetForImage returned the old Color target through a newer Depth");
            id<MTLTexture> after = cache.GetTexture(read);
            Check(after != nil && after != ctex && after.parentTexture != ctex,
                  "H1: GetTexture returned the old Color target although a newer Depth owns A");
            id<MTLTexture> storage = cache.GetStorageTexture(read);
            Check(storage != nil && storage != ctex,
                  "H1: GetStorageTexture reused the old Color target although a newer Depth owns A");
        }

        // ---- H2 ColorRead + TrueDepth: a newer 8-byte and a smaller Color both supersede depth ----
        {
            std::vector<uint8_t> memory(1 << 20);
            TextureCache cache(device, queue, memory.data(), memory.size());
            const uint64_t A = 0x50000;
            DepthTarget depth = Depth32(A, 64);
            id<MTLTexture> dtex = cache.GetDepthTarget(depth);
            Check(dtex != nil, "H2: Depth target at A missing");
            ImageDesc read = Sample(A, 64, depth.tile_mode, DataFormat::Format8_8_8_8, NumberFormat::Unorm);
            ImageDesc true_depth = TrueDepth(A, 64, depth.tile_mode);
            Check(cache.DepthHoldsImage(read), "H2 baseline: depth-as-color is accepted");
            Check(cache.FindDepthTargetForDepthImage(A, true_depth) != nil, "H2 baseline: true-depth is accepted");
            // RGBA16F = 8 bytes per texel; the old Color freshness filter ignored it (4-byte only).
            ColorTarget wide = Rgba16f(A, 64);
            Check(cache.GetColorTarget(wide, false) != nil, "H2: newer RGBA16F Color target at A missing");
            Check(!cache.DepthHoldsImage(read), "H2 ColorRead: a newer 8-byte Color did not supersede the Depth");
            Check(cache.FindDepthTargetForColorImage(read) == nil,
                  "H2 ColorRead finder returned the old Depth after a newer 8-byte Color");
            Check(cache.FindDepthTargetForDepthImage(A, true_depth) == nil,
                  "H2 TrueDepth finder returned the old Depth after a newer 8-byte Color");
            // Smaller extent, same-bpp Color: the old extent filter ignored it too.
            ColorTarget small = Rgba8(A, 32);
            Check(cache.GetColorTarget(small, false) != nil, "H2: newer 32x32 Color target at A missing");
            Check(!cache.DepthHoldsImage(read), "H2 ColorRead: a newer smaller Color did not supersede the Depth");
            Check(cache.FindDepthTargetForDepthImage(A, true_depth) == nil,
                  "H2 TrueDepth: a newer smaller Color did not supersede the Depth");
        }

        // ---- R32F storage -> depth sync (SyncR32fToDepth): the source Color is newer than the
        // depth target until the copy succeeds; the post-copy write-order stamp restores all reads. ----
        {
            std::vector<uint8_t> memory(1 << 20);
            TextureCache cache(device, queue, memory.data(), memory.size());
            const uint64_t A = 0x58000;
            DepthTarget depth = Depth32(A, 64);
            id<MTLTexture> dtex = cache.GetDepthTarget(depth);
            Check(dtex != nil, "R32F sync: Depth target at A missing");
            ImageDesc read = Sample(A, 64, depth.tile_mode, DataFormat::Format8_8_8_8, NumberFormat::Unorm);
            ImageDesc true_depth = TrueDepth(A, 64, depth.tile_mode);
            Check(cache.DepthHoldsImage(read), "R32F sync baseline: depth-as-color is accepted");
            Check(cache.FindDepthTargetForDepthImage(A, true_depth) != nil,
                  "R32F sync baseline: true-depth is accepted");
            ImageDesc storage = Sample(A, 64, TileMode::DisplayLinearAligned, DataFormat::Format32, NumberFormat::Float);
            id<MTLTexture> r32f = cache.GetStorageTexture(storage);
            Check(r32f != nil && r32f.pixelFormat == MTLPixelFormatR32Float,
                  "R32F sync: R32F storage image at A missing");
            Check(!cache.DepthHoldsImage(read),
                  "R32F sync: the newer R32F Color supersedes the Depth before the copy stamp");
            Check(cache.FindDepthTargetForDepthImage(A, true_depth) == nil,
                  "R32F sync: true-depth lookup returned the old Depth before the copy stamp");
            // SyncR32fToDepth stamps the Depth entry after its FullscreenPass is encoded successfully.
            cache.NoteDepthTargetWritten(dtex);
            Check(cache.DepthHoldsImage(read), "R32F sync: the post-copy stamp restores depth-as-color");
            Check(cache.FindDepthTargetForColorImage(read) != nil,
                  "R32F sync: the post-copy stamp restores the color finder");
            Check(cache.FindDepthTargetForDepthImage(A, true_depth) != nil,
                  "R32F sync: the post-copy stamp restores the true-depth finder");
        }

        // ---- H2 StencilRead: different bpp / smaller Color supersedes; a post-copy stamp restores ----
        {
            std::vector<uint8_t> memory(1 << 20);
            TextureCache cache(device, queue, memory.data(), memory.size());
            const uint64_t Z = 0x40000, S = 0x60000;
            DepthTarget depth = Depth32(Z, 64);
            Check(cache.GetDepthTarget(depth) != nil, "H2 stencil: Depth target at Z missing");
            ImageDesc plane = Sample(S, 64, depth.tile_mode, DataFormat::Format8, NumberFormat::Uint);
            Check(cache.StencilHoldsImage(plane, Z), "H2 baseline: the 8-bit stencil plane is accepted");
            // RGBA8 is 4 bytes per texel; the old filter only counted 1-byte Colors.
            ColorTarget rgba = Rgba8(S, 64);
            Check(cache.GetColorTarget(rgba, false) != nil, "H2 stencil: newer RGBA8 Color at S missing");
            Check(!cache.StencilHoldsImage(plane, Z),
                  "H2 StencilRead: a newer 4-byte Color did not supersede the stencil authority");
            Check(cache.GetDepthTarget(depth) != nil && cache.StencilHoldsImage(plane, Z),
                  "H2 stencil: rewriting the depth restores the authority");
            // A newer Color smaller than the 64x64 stencil plane: the old extent filter ignored it.
            ColorTarget small = Rgba8(S, 32);
            Check(cache.GetColorTarget(small, false) != nil, "H2 stencil: newer 32x32 Color at S missing");
            Check(!cache.StencilHoldsImage(plane, Z),
                  "H2 StencilRead: a newer smaller Color did not supersede the stencil authority");
            Check(cache.FindDepthTargetForStencilImage(plane, Z) == nil,
                  "H2 stencil finder returned the old Depth after a newer smaller Color");
            // SyncStorageToStencil stamps the Depth entry after its copy is encoded; that is what
            // keeps a freshly copied stencil readable while the storage Color is still newer.
            id<MTLTexture> synced = cache.FindDepthTarget(Z, 1);
            Check(synced != nil, "H2 stencil: the 1x Depth target to stamp missing");
            cache.NoteDepthTargetWritten(synced);
            Check(cache.StencilHoldsImage(plane, Z),
                  "H2 stencil: the post-copy depth write-order stamp keeps the copied stencil fresh");
            Check(cache.FindDepthTargetForStencilImage(plane, Z) != nil,
                  "H2 stencil finder did not accept the stamped Depth");
        }

        puts("W3232 H1/H2 same-address owner regressions passed");
    }
    return 0;
}
