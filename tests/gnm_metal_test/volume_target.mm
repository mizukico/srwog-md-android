// SPDX-License-Identifier: GPL-2.0-or-later
// Native Metal regression: a volume rendered layer by layer (CB_COLOR_VIEW slices, a 2D array
// here) and sampled with a 3D T# reads the layers as its depth slices. Hogwarts Legacy renders
// its 32x32x32 tonemapping table that way.
#import <Metal/Metal.h>
#include "ps4_gnm_buffer_fill.h"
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

static void Clear(id<MTLCommandQueue> queue, id<MTLTexture> t, uint32_t slice, uint8_t red) {
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = t;
    pass.colorAttachments[0].slice = slice;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(red / 255.0, 0, 0, 1);
    [[cb renderCommandEncoderWithDescriptor:pass] endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
}

int main() {
    @autoreleasepool {
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (!device) {
            fprintf(stderr, "Metal device unavailable\n");
            return 77;
        }
        id<MTLCommandQueue> queue = [device newCommandQueue];
        std::vector<uint8_t> memory(1 << 20);
        TextureCache cache(device, queue, memory.data(), memory.size());

        ColorTarget target;
        target.bound = target.enabled = true;
        target.address = 65536;
        target.pitch = 32;
        target.height = 16;
        target.num_slices = 4;
        target.bpp = 32;
        target.dfmt = DataFormat::Format8_8_8_8;
        target.nfmt = NumberFormat::Unorm;
        target.mtl_format = MTLPixelFormatRGBA8Unorm;

        ImageDesc image;
        image.valid = true;
        image.address = target.address;
        image.width = 32;
        image.height = 16;
        image.depth = 4;
        image.pitch = 32;
        image.num_levels = 1;
        image.num_layers = 1;
        image.type = ImageType::Color3D;
        image.tile_mode = TileMode::DisplayLinearAligned;
        image.dfmt = target.dfmt;
        image.nfmt = target.nfmt;
        image.pixel = GetPixelFormat(image.dfmt, image.nfmt);
        image.mtl_texture_type = MTLTextureType3D;

        for (int round = 0; round < 2; ++round) {
            id<MTLTexture> layers = cache.GetColorTarget(target, false);
            Check(layers != nil && layers.arrayLength == 4, "layered target missing");
            for (uint32_t z = 0; z < 4; ++z) Clear(queue, layers, z, (uint8_t)(10 + 60 * z + 5 * round));
            cache.PrepareVolume(image);
            id<MTLTexture> t = cache.GetTexture(image);
            Check(t != nil && t.textureType == MTLTextureType3D && t.depth == 4, "volume missing");
            id<MTLBuffer> out = [device newBufferWithLength:32 * 16 * 4 * 4 options:MTLResourceStorageModeShared];
            id<MTLCommandBuffer> cb = [queue commandBuffer];
            id<MTLBlitCommandEncoder> bl = [cb blitCommandEncoder];
            [bl copyFromTexture:t sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                     sourceSize:MTLSizeMake(32, 16, 4) toBuffer:out destinationOffset:0
         destinationBytesPerRow:32 * 4 destinationBytesPerImage:32 * 16 * 4];
            [bl endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            const uint8_t* px = (const uint8_t*)out.contents;
            for (uint32_t z = 0; z < 4; ++z)
                Check(px[z * 32 * 16 * 4 + (3 * 32 + 5) * 4] == 10 + 60 * z + 5 * round,
                      "a depth slice did not read its layer's current contents");
        }

        // The volume stored to (as a 3D storage image) and then drawn to layer by layer: the layers
        // start with what was stored.
        id<MTLTexture> stored = cache.GetStorageTexture(image);
        Check(stored != nil && stored.textureType == MTLTextureType3D, "volume storage missing");
        std::vector<uint8_t> slices(32 * 16 * 4 * 4);
        for (uint32_t z = 0; z < 4; ++z) memset(&slices[z * 32 * 16 * 4], 11 + 20 * z, 32 * 16 * 4);
        id<MTLBuffer> in = [device newBufferWithBytes:slices.data() length:slices.size() options:MTLResourceStorageModeShared];
        id<MTLCommandBuffer> fill = [queue commandBuffer];
        id<MTLBlitCommandEncoder> fb = [fill blitCommandEncoder];
        [fb copyFromBuffer:in sourceOffset:0 sourceBytesPerRow:32 * 4 sourceBytesPerImage:32 * 16 * 4
                sourceSize:MTLSizeMake(32, 16, 4) toTexture:stored destinationSlice:0 destinationLevel:0
         destinationOrigin:MTLOriginMake(0, 0, 0)];
        [fb endEncoding];
        [fill commit];
        id<MTLTexture> drawn = cache.GetColorTarget(target, false);
        id<MTLBuffer> back = [device newBufferWithLength:32 * 16 * 4 options:MTLResourceStorageModeShared];
        for (uint32_t z = 0; z < 4; ++z) {
            id<MTLCommandBuffer> cb = [queue commandBuffer];
            id<MTLBlitCommandEncoder> bl = [cb blitCommandEncoder];
            [bl copyFromTexture:drawn sourceSlice:z sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                     sourceSize:MTLSizeMake(32, 16, 1) toBuffer:back destinationOffset:0
         destinationBytesPerRow:32 * 4 destinationBytesPerImage:32 * 16 * 4];
            [bl endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            Check(((const uint8_t*)back.contents)[100] == 11 + 20 * z, "a layer does not hold the stored slice");
        }

        // The other way round: layers drawn to after the store, then stored to again in part.
        drawn = cache.GetColorTarget(target, false);
        for (uint32_t z = 0; z < 4; ++z) Clear(queue, drawn, z, (uint8_t)(100 + 30 * z));
        cache.PrepareVolumeStorage(image);
        Check(cache.GetStorageTexture(image) == stored, "the volume stored to before");
        for (uint32_t z = 0; z < 4; ++z) {
            id<MTLCommandBuffer> cb = [queue commandBuffer];
            id<MTLBlitCommandEncoder> bl = [cb blitCommandEncoder];
            [bl copyFromTexture:stored sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, z)
                     sourceSize:MTLSizeMake(32, 16, 1) toBuffer:back destinationOffset:0
         destinationBytesPerRow:32 * 4 destinationBytesPerImage:32 * 16 * 4];
            [bl endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            Check(((const uint8_t*)back.contents)[100] == 100 + 30 * z, "a stored volume lost the drawn layer");
        }

        // A cube rendered face by face (6 slices) and sampled with a POW2PAD T#, whose layout has 8:
        // it reads the faces, not guest memory. Hogwarts Legacy's sky capture.
        ColorTarget faces = target;
        faces.address = 131072;
        faces.pitch = faces.height = 32;
        faces.num_slices = 6;
        id<MTLTexture> face_tex = cache.GetColorTarget(faces, false);
        Check(face_tex != nil && face_tex.arrayLength == 6, "cube faces missing");
        ImageDesc cube = image;
        cube.address = faces.address;
        cube.width = cube.height = 32;
        cube.depth = 1;
        cube.num_layers = 6;
        cube.layout_layers = 8;
        cube.pow2pad = true;
        cube.type = ImageType::Cube;
        cube.mtl_texture_type = MTLTextureTypeCube;
        id<MTLTexture> cube_view = cache.GetTexture(cube);
        Check(cube_view != nil && cube_view.parentTexture == face_tex, "a padded cube T# must read the rendered faces");
        // with a second level the padded slices move it: the faces alone are not the image
        cube.num_levels = 2;
        Check(cache.GetTexture(cube).parentTexture != face_tex, "a mip chain is more than its level 0");

        // A color read of memory that is a depth target: only where the texels fit, and not once a
        // color surface there was written. Streamed BC1 textures of Hogwarts Legacy read a stale
        // shadow map (red rocks).
        DepthTarget depth;
        depth.bound = true;
        depth.z_format = ZFormat::Z32Float;
        depth.z_read_address = depth.z_write_address = 262144;
        depth.pitch = 64;
        depth.height = 64;
        depth.slice_bytes = 64 * 64 * 4;
        depth.bpp = 32;
        depth.mtl_format = MTLPixelFormatDepth32Float;
        Check(cache.GetDepthTarget(depth) != nil, "depth target missing");
        ImageDesc read = image;
        read.address = 262144;
        read.width = read.height = read.pitch = 64;
        read.depth = 1;
        read.type = ImageType::Color2D;
        read.mtl_texture_type = MTLTextureType2D;
        // A depth-as-color T# must describe the depth target's own tile mode and pitch.
        read.tile_mode = depth.tile_mode;
        Check(cache.DepthHoldsImage(read), "a 32-bit color read of the depth target");
        ImageDesc read_tile = read;
        read_tile.tile_mode = TileMode::DisplayLinearAligned;
        Check(!cache.DepthHoldsImage(read_tile), "a depth target with another tile mode");
        ImageDesc read_pitch = read;
        read_pitch.pitch = 32;
        Check(!cache.DepthHoldsImage(read_pitch), "a depth target with another row pitch");
        ImageDesc other = read;
        other.width = 128;
        Check(!cache.DepthHoldsImage(other), "an image larger than the depth target");
        other = read;
        other.pixel = GetPixelFormat(DataFormat::FormatBc1, NumberFormat::Unorm);
        Check(other.pixel.compressed && !cache.DepthHoldsImage(other), "a block compressed texture");
        other = read;
        other.pixel = GetPixelFormat(DataFormat::Format8, NumberFormat::Unorm);
        Check(!cache.DepthHoldsImage(other), "a texel of another size");
        ColorTarget later = target;
        later.address = 262144;
        later.pitch = later.height = 64;
        later.num_slices = 1;
        Check(cache.GetColorTarget(later, false) != nil, "color target missing");
        Check(!cache.DepthHoldsImage(read), "a color surface written later");
        Check(cache.FindDepthTargetForColorImage(read) == nil, "color finder must match bool after newer Color");
        Check(cache.GetDepthTarget(depth) != nil && cache.DepthHoldsImage(read), "the depth target written again");

        ImageDesc plane = read;
        plane.address = 327680;
        plane.dfmt = DataFormat::Format8;
        plane.nfmt = NumberFormat::Uint;
        plane.pixel = GetPixelFormat(plane.dfmt, plane.nfmt);
        plane.tile_mode = depth.tile_mode;
        ImageDesc depth_view = read;
        depth_view.raw_dfmt = (uint32_t)DataFormat::Format32;
        depth_view.raw_nfmt = (uint32_t)NumberFormat::Float;
        depth_view.dfmt = DataFormat::Format32;
        depth_view.nfmt = NumberFormat::Float;
        depth_view.pixel = GetPixelFormat(depth_view.dfmt, depth_view.nfmt);
        depth_view.num_samples = 1;

        // G4/G7: W3140 may keep two Depth entries at one address (different tile/pitch). A newer
        // incompatible covering depth must block the older compatible one for color, stencil and
        // true-depth T# lookups; restoring the compatible depth makes the reads valid again.
        DepthTarget depth_b = depth;
        depth_b.tile_mode = TileMode::Depth2DThin128; // only tile differs (pitch stays 64)
        depth_b.pitch = 64;
        Check(cache.GetDepthTarget(depth_b) != nil, "second same-address depth target");
        Check(!cache.DepthHoldsImage(read), "older compatible depth after a newer incompatible depth");
        Check(cache.FindDepthTargetForColorImage(read) == nil, "older color depth target after newer incompatible");
        Check(cache.FindDepthTargetForDepthImage(262144, depth_view) == nil,
              "older true-depth target after newer incompatible");
        Check(!cache.StencilHoldsImage(plane, 262144), "older stencil depth after newer incompatible");
        Check(cache.FindDepthTargetForStencilImage(plane, 262144) == nil, "older stencil target after newer incompatible");
        Check(cache.GetDepthTarget(depth) != nil && cache.DepthHoldsImage(read), "restored depth layout for color");
        Check(cache.FindDepthTargetForDepthImage(262144, depth_view) != nil, "restored true-depth layout");

        // W3146 F1: same-layout E1(s1) -> Color C -> newer E2(s2). E2 is the sole authority;
        // an s1 view must not fall back to E1 before C. A matching s2 view uses E2.
        const uint64_t f1_addr = 0xE0000;
        DepthTarget f1_s1 = depth;
        f1_s1.z_read_address = f1_s1.z_write_address = f1_addr;
        Check(cache.GetDepthTarget(f1_s1) != nil, "F1 old s1 depth");
        ColorTarget f1_color = later;
        f1_color.address = f1_addr;
        f1_color.pitch = f1_color.height = 64;
        f1_color.num_slices = 1;
        Check(cache.GetColorTarget(f1_color, false) != nil, "F1 color C between E1 and E2");
        DepthTarget f1_s2 = f1_s1;
        f1_s2.num_samples = 2;
        Check(cache.GetDepthTarget(f1_s2) != nil, "F1 newer s2 depth");
        ImageDesc f1_read = read;
        f1_read.address = f1_addr;
        f1_read.num_samples = 1;
        Check(!cache.DepthHoldsImage(f1_read), "F1 older s1 depth after newer s2 authority");
        Check(cache.FindDepthTargetForColorImage(f1_read) == nil, "F1 finder returned older exact-sample s1");
        ImageDesc f1_depth = depth_view;
        f1_depth.address = f1_addr;
        f1_depth.num_samples = 1;
        Check(cache.FindDepthTargetForDepthImage(f1_addr, f1_depth) == nil,
              "F1 true-depth finder returned older exact-sample s1");
        ImageDesc f1_read_ms = f1_read;
        f1_read_ms.num_samples = 2;
        Check(cache.DepthHoldsImage(f1_read_ms), "F1 matching s2 view uses the authority");
        id<MTLTexture> f1_e2 = cache.FindDepthTargetForColorImage(f1_read_ms);
        Check(f1_e2 != nil && f1_e2.sampleCount == 2, "F1 matching s2 finder returns authority E2");
        Check(cache.GetDepthTarget(f1_s1) != nil && cache.DepthHoldsImage(f1_read),
              "F1 restored s1 authority for color");
        Check(cache.FindDepthTargetForColorImage(f1_read) != nil, "F1 restored s1 color finder");
        Check(cache.FindDepthTargetForDepthImage(f1_addr, f1_depth) != nil, "F1 restored s1 true-depth finder");

        // W3146 F2a: a newer Depth16Unorm (2 B) at the same address supersedes the older
        // Depth32Float (4 B) authority even though it no longer matches a 4-byte color T#.
        const uint64_t f2_bpp_addr = 0xF0000;
        DepthTarget f2_d32 = depth;
        f2_d32.z_read_address = f2_d32.z_write_address = f2_bpp_addr;
        Check(cache.GetDepthTarget(f2_d32) != nil, "F2 Depth32 baseline");
        ImageDesc f2_read = read;
        f2_read.address = f2_bpp_addr;
        Check(cache.DepthHoldsImage(f2_read), "F2 Depth32 baseline color read");
        ImageDesc f2_depth_view = depth_view;
        f2_depth_view.address = f2_bpp_addr;
        Check(cache.FindDepthTargetForDepthImage(f2_bpp_addr, f2_depth_view) != nil, "F2 Depth32 baseline true-depth");
        DepthTarget f2_d16 = f2_d32;
        f2_d16.z_format = ZFormat::Z16;
        f2_d16.mtl_format = MTLPixelFormatDepth16Unorm;
        f2_d16.bpp = 16;
        f2_d16.slice_bytes = 64 * 64 * 2;
        Check(cache.GetDepthTarget(f2_d16) != nil, "F2 newer Depth16 depth");
        Check(!cache.DepthHoldsImage(f2_read), "F2 newer Depth16 blocked the older Depth32");
        Check(cache.FindDepthTargetForColorImage(f2_read) == nil, "F2 color finder returned older Depth32");
        Check(cache.FindDepthTargetForDepthImage(f2_bpp_addr, f2_depth_view) == nil,
              "F2 true-depth finder returned older Depth32 over Depth16 authority");

        // W3146 F2b: a newer but smaller-extent Depth supersedes older depth for both color and
        // stencil lookups; the older larger target must not be used.
        const uint64_t f2_extent_addr = 0xF8000;
        DepthTarget f2_big = depth;
        f2_big.z_read_address = f2_big.z_write_address = f2_extent_addr;
        Check(cache.GetDepthTarget(f2_big) != nil, "F2 large baseline");
        ImageDesc f2_extent_read = read;
        f2_extent_read.address = f2_extent_addr;
        ImageDesc f2_extent_depth = depth_view;
        f2_extent_depth.address = f2_extent_addr;
        ImageDesc f2_extent_plane = plane;
        f2_extent_plane.address = 0x60000;
        Check(cache.DepthHoldsImage(f2_extent_read) && cache.StencilHoldsImage(f2_extent_plane, f2_extent_addr),
              "F2 large baseline color/stencil");
        Check(cache.FindDepthTargetForDepthImage(f2_extent_addr, f2_extent_depth) != nil,
              "F2 large baseline true-depth");
        DepthTarget f2_small = f2_big;
        f2_small.extent_width = f2_small.extent_height = 32;
        Check(cache.GetDepthTarget(f2_small) != nil, "F2 newer smaller-extent depth");
        Check(!cache.DepthHoldsImage(f2_extent_read), "F2 smaller newer depth blocked older color depth");
        Check(cache.FindDepthTargetForColorImage(f2_extent_read) == nil,
              "F2 color finder returned older larger depth");
        Check(!cache.StencilHoldsImage(f2_extent_plane, f2_extent_addr),
              "F2 smaller newer depth blocked older stencil depth");
        Check(cache.FindDepthTargetForStencilImage(f2_extent_plane, f2_extent_addr) == nil,
              "F2 stencil finder returned older larger depth");
        Check(cache.FindDepthTargetForDepthImage(f2_extent_addr, f2_extent_depth) == nil,
              "F2 true-depth finder returned older larger depth");

        // An image at the stencil address of that depth target: its stencil plane only as an 8-bit
        // image that fits. Hogwarts Legacy reuses the memory for 34x34 blocks of virtual texture
        // pages, which read (stencil, 0, 0, 1) (lilac floor).
        Check(cache.StencilHoldsImage(plane, 262144), "an 8-bit read of the stencil plane");
        ImageDesc plane_tile = plane;
        plane_tile.tile_mode = TileMode::DisplayLinearAligned;
        Check(!cache.StencilHoldsImage(plane_tile, 262144), "a stencil plane with another tile mode");
        ImageDesc plane_pitch = plane;
        plane_pitch.pitch = 32;
        Check(!cache.StencilHoldsImage(plane_pitch, 262144), "a stencil plane with another row pitch");
        Check(!cache.StencilHoldsImage(plane, 131072), "no depth target there");
        other = plane;
        other.width = 128;
        Check(!cache.StencilHoldsImage(other, 262144), "an image larger than the stencil plane");
        other = plane;
        other.dfmt = DataFormat::Format32_32_32_32;
        other.pixel = GetPixelFormat(other.dfmt, other.nfmt);
        Check(!cache.StencilHoldsImage(other, 262144), "a 128-bit image is no stencil plane");
        // W3232 H2: any newer Color supersedes a Depth authority for stencil reads too; the old
        // bpp/extent filter was the stale hole. A 128-bit storage image is a real newer writer.
        Check(cache.GetStorageTexture(other) != nil && !cache.StencilHoldsImage(plane, 262144),
              "a newer 128-bit Color surface supersedes the old stencil plane");
        // The whole-plane R8Uint storage image is what SyncStorageToStencil copies into the
        // stencil. Binding it is a newer Color, so until the copy is encoded the old stencil
        // authority is stale; the successful copy's depth write-order stamp (W3232
        // NoteDepthTargetWritten) is what makes the stencil valid again.
        id<MTLTexture> plane_storage = cache.GetStorageTexture(plane);
        Check(plane_storage != nil && !cache.StencilHoldsImage(plane, 262144),
              "a newer R8Uint storage surface supersedes the old stencil plane until the copy");
        if (id<MTLTexture> synced = cache.FindDepthTarget(262144, 1)) {
            cache.NoteDepthTargetWritten(synced); // what SyncStorageToStencil does after a successful copy
        } else {
            Check(false, "the depth target to stamp after the storage -> stencil copy is missing");
        }
        Check(plane_storage != nil && cache.StencilHoldsImage(plane, 262144),
              "a storage image over the whole plane is copied into the stencil");
        other = plane;
        other.width = other.height = 32; // smaller view keeps the plane's 64-texel row pitch
        Check(cache.StencilHoldsImage(other, 262144), "a smaller read of the plane");
        Check(cache.GetStorageTexture(other) != nil && !cache.StencilHoldsImage(other, 262144),
              "a smaller 8-bit surface written later");
        Check(cache.GetDepthTarget(depth) != nil && cache.StencilHoldsImage(other, 262144),
              "depth and stencil written again");

        // Which dispatches over former CMASK/HTILE memory may be its fast clear: a fill, and no shader
        // that computes something there.
        struct Buf {
            bool is_written, guest;
            uint32_t bytes = 16;
        };
        const auto is_fill = [](std::vector<Buf> b, bool images, bool xor_ = true) {
            return ps4gnm::IsBufferFill(b, images, xor_, [](const Buf& x) { return x.guest; },
                                        [&](uint32_t i) { return b[i].bytes; });
        };
        Check(is_fill({{true, true}, {false, true}}, false), "a fill with its value buffer");
        Check(is_fill({{true, true}, {false, false}, {true, false}}, false), "buffers of the recompiler do not count");
        Check(!is_fill({{true, true}, {true, true}, {false, true}}, false), "two outputs: skinning");
        Check(!is_fill({{true, true}, {false, true}, {false, true}}, false), "two inputs: a sort stage");
        // Silksong's CMASK clear: a 16-byte value and a 4-byte size, no XOR (shadPS4 IsComputeMetaClear)
        Check(is_fill({{false, true, 16}, {false, true, 4}, {true, true, 4096}}, false, false),
              "two constant inputs without XOR: a clear");
        Check(!is_fill({{false, true, 16}, {false, true, 32768}, {true, true, 4096}}, false, false),
              "a large input without XOR: a copy");
        Check(!is_fill({{true, true}}, true), "an image input");
        Check(!is_fill({{false, true}}, false), "no output");
        Check(!is_fill({{true, true, 32768}, {false, true, 32768}}, false), "a copy of HTILE");
        Check(!is_fill({{false, true, 32768}, {true, true, 32768}}, false), "a copy, source first");
        Check(is_fill({{true, true, 1179648}, {false, true, 256}}, false), "a large fill");

        // The stencil plane of a 1920x1080 Z32F S8 target (1920x1088 padded): a byte per sample, not four.
        DepthTarget ds;
        ds.bpp = 32;
        ds.slice_bytes = 1920 * 1088 * 4;
        ds.num_slices = 2;
        Check(ds.StencilBytes() == 0, "no stencil plane");
        ds.stencil_read_address = 0x200000;
        ds.stencil_format = StencilFormat::Stencil8;
        Check(ds.StencilBytes() == 2 * 1920 * 1088, "the stencil plane's size");
        ds.bpp = 16;
        ds.slice_bytes = 1920 * 1088 * 2;
        Check(ds.StencilBytes() == 2 * 1920 * 1088, "with 16-bit depth");

        // A storage image with atomics is made once: MTLTexture.usage does not report ShaderAtomic, and an
        // upgrade at every bind made a new texture per draw (and the draw was skipped).
        ImageDesc atomics{};
        atomics.valid = true;
        atomics.address = 0xc0000;
        atomics.width = atomics.height = atomics.pitch = 64;
        atomics.depth = atomics.num_layers = atomics.layout_layers = atomics.num_levels = atomics.num_samples = 1;
        atomics.type = ImageType::Color2D;
        atomics.tile_mode = TileMode::DisplayLinearAligned;
        atomics.dfmt = DataFormat::Format32;
        atomics.nfmt = NumberFormat::Uint;
        atomics.raw_dfmt = (uint32_t)atomics.dfmt;
        atomics.raw_nfmt = (uint32_t)atomics.nfmt;
        atomics.pixel = GetPixelFormat(atomics.dfmt, atomics.nfmt);
        atomics.mtl_texture_type = MTLTextureType2D;
        id<MTLTexture> first = cache.GetStorageTexture(atomics);
        Check(first != nil && first.pixelFormat == MTLPixelFormatR32Uint, "storage image for atomics");
        cache.EnsureColorTargetUsage(atomics, true);
        Check(cache.GetStorageTexture(atomics) == first, "the storage image is kept");

        // G2/G3: same-size same-format Color target with another tile/pitch must not be reused as
        // a storage image or as a render target after a later layout switch. The 256x256 target
        // is large enough that its initial Metal usage has no ShaderWrite (so the Ensure branch
        // changing it would be observable).
        ColorTarget g2_target;
        g2_target.bound = g2_target.enabled = true;
        g2_target.address = 0x80000;
        g2_target.pitch = g2_target.height = 256;
        g2_target.slice_bytes = 256 * 256 * 4;
        g2_target.num_slices = 1;
        g2_target.bpp = 32;
        g2_target.dfmt = DataFormat::Format8_8_8_8;
        g2_target.nfmt = NumberFormat::Unorm;
        g2_target.mtl_format = MTLPixelFormatRGBA8Unorm;
        g2_target.tile_mode = TileMode::DisplayLinearAligned;
        id<MTLTexture> g2_color = cache.GetColorTarget(g2_target, false);
        Check(g2_color != nil && !(g2_color.usage & MTLTextureUsageShaderWrite), "large color target baseline");
        ImageDesc g2_storage = read;
        g2_storage.address = g2_target.address;
        g2_storage.width = g2_storage.height = g2_storage.pitch = 256;
        g2_storage.depth = 1;
        g2_storage.type = ImageType::Color2D;
        g2_storage.mtl_texture_type = MTLTextureType2D;
        g2_storage.tile_mode = TileMode::Thin2DThin;
        cache.EnsureColorTargetUsage(g2_storage, true);
        Check(!(g2_color.usage & MTLTextureUsageShaderWrite),
              "G2 EnsureColorTargetUsage upgraded a different-layout target");
        id<MTLTexture> g2_stored = cache.GetStorageTexture(g2_storage);
        Check(g2_stored != nil && g2_stored != g2_color,
              "G2 storage target reused a same-size different-layout Color target");
        Check(cache.GetColorTarget(g2_target, false) == g2_color, "G2 original Color target changed");

        // G3 direct: a same-address same-size/format/samples ColorTarget with a different tile
        // must allocate a second entry instead of reusing the old Metal texture under stale surf.
        ColorTarget g3_a = g2_target;
        g3_a.address = 0xD0000;
        g3_a.pitch = g3_a.height = 128;
        g3_a.slice_bytes = 128 * 128 * 4;
        g3_a.tile_mode = TileMode::DisplayLinearAligned;
        id<MTLTexture> g3_a_tex = cache.GetColorTarget(g3_a, false);
        ImageDesc g1_img = read;
        g1_img.address = g3_a.address;
        g1_img.width = g1_img.height = g1_img.pitch = 128;
        g1_img.depth = 1;
        g1_img.num_levels = 1;
        g1_img.last_level = 0;
        g1_img.num_layers = g1_img.layout_layers = 1;
        g1_img.num_samples = 1;
        g1_img.type = ImageType::Color2D;
        g1_img.mtl_texture_type = MTLTextureType2D;
        g1_img.tile_mode = TileMode::DisplayLinearAligned;
        const SurfaceDesc g1_sd = g1_img.ToSurfaceDesc();
        const ps4gnm_texalias::Layout g1_layout{
            (uint32_t)g1_sd.tile_mode, g1_sd.pitch, g1_sd.height, g1_sd.depth, g1_sd.bank_swizzle,
            g1_sd.alt_tile, g1_sd.is_pow2, g1_sd.is_block, g1_sd.layers, g1_img.num_layers};
        Check(cache.FindColorTargetForImage(g1_img.address, 128, 128, g1_img.pixel.mtl_format, g1_layout) == g3_a_tex,
              "G1 layout-filtered Color lookup rejected the exact target");
        Check(cache.FindColorTargetForImage(g1_img.address, 128, 128, (uint32_t)MTLPixelFormatRGBA8Unorm_sRGB,
                                            g1_layout) == g3_a_tex,
              "G1 sRGB/linear twin format must still view the same target");
        Check(cache.FindColorTargetForImage(g1_img.address, 128, 128, (uint32_t)MTLPixelFormatBGRA8Unorm,
                                            g1_layout) == nil,
              "G1 unrelated pixel format must not alias");
        ColorTarget g3_b = g3_a;
        g3_b.tile_mode = TileMode::Thin2DThin;
        id<MTLTexture> g3_b_tex = cache.GetColorTarget(g3_b, false);
        Check(g3_a_tex != nil && g3_b_tex != nil && g3_b_tex != g3_a_tex,
              "G3 ordinary reuse accepted a same-size ColorTarget with another tile");
        // W3148 G5: g3_b is the newer Color at this address and its layout is incompatible with
        // the old layout; the old exact target must no longer be returned.
        Check(cache.FindColorTargetForImage(g1_img.address, 128, 128, g1_img.pixel.mtl_format, g1_layout) == nil,
              "G5 newer incompatible Color did not invalidate the old FindColorTargetForImage target");
        g1_img.tile_mode = TileMode::Thin2DThin;
        const SurfaceDesc g1_sd2 = g1_img.ToSurfaceDesc();
        const ps4gnm_texalias::Layout g1_layout2{
            (uint32_t)g1_sd2.tile_mode, g1_sd2.pitch, g1_sd2.height, g1_sd2.depth, g1_sd2.bank_swizzle,
            g1_sd2.alt_tile, g1_sd2.is_pow2, g1_sd2.is_block, g1_sd2.layers, g1_img.num_layers};
        Check(cache.FindColorTargetForImage(g1_img.address, 128, 128, g1_img.pixel.mtl_format, g1_layout2) == g3_b_tex,
              "G1 layout-filtered Color lookup did not select the matching later tile");
        Check(cache.GetColorTarget(g3_a, false) == g3_a_tex,
              "G3 original ColorTarget lost after the layout switch");
        // Re-writing the compatible old target makes it the newest Color again; G5 then allows it.
        Check(cache.FindColorTargetForImage(g1_img.address, 128, 128, g1_img.pixel.mtl_format, g1_layout) == g3_a_tex,
              "G5 restored compatible Color was not found again");

        // W3148 G5: a newer incompatible Color must not let GetTextureImpl / mipchain lookup /
        // storage reuse fall back to the older compatible Color.
        const uint64_t g5_addr = 0x70000;
        ColorTarget g5_old = g2_target;
        g5_old.address = g5_addr;
        g5_old.pitch = g5_old.height = 128;
        g5_old.slice_bytes = 128 * 128 * 4;
        g5_old.tile_mode = TileMode::DisplayLinearAligned;
        id<MTLTexture> g5_old_tex = cache.GetColorTarget(g5_old, false);
        ImageDesc g5_img = read;
        g5_img.address = g5_addr;
        g5_img.width = g5_img.height = g5_img.pitch = 128;
        g5_img.depth = 1;
        g5_img.num_levels = 1;
        g5_img.last_level = 0;
        g5_img.num_layers = g5_img.layout_layers = 1;
        g5_img.num_samples = 1;
        g5_img.type = ImageType::Color2D;
        g5_img.mtl_texture_type = MTLTextureType2D;
        g5_img.tile_mode = TileMode::DisplayLinearAligned;
        const SurfaceDesc g5_sd = g5_img.ToSurfaceDesc();
        const ps4gnm_texalias::Layout g5_layout{
            (uint32_t)g5_sd.tile_mode, g5_sd.pitch, g5_sd.height, g5_sd.depth, g5_sd.bank_swizzle,
            g5_sd.alt_tile, g5_sd.is_pow2, g5_sd.is_block, g5_sd.layers, g5_img.num_layers};
        Check(g5_old_tex != nil &&
                  cache.FindColorTargetForImage(g5_addr, 128, 128, g5_img.pixel.mtl_format, g5_layout, 1) == g5_old_tex,
              "G5 baseline compatible Color lookup");
        ColorTarget g5_new = g5_old;
        g5_new.tile_mode = TileMode::Thin2DThin;
        id<MTLTexture> g5_new_tex = cache.GetColorTarget(g5_new, false);
        Check(g5_new_tex != nil && g5_new_tex != g5_old_tex, "G5 newer incompatible Color allocation");
        Check(cache.FindColorTargetForImage(g5_addr, 128, 128, g5_img.pixel.mtl_format, g5_layout, 1) == nil,
              "G5 FindColorTargetForImage returned old Color under a newer incompatible owner");
        id<MTLTexture> g5_sampled = cache.GetTexture(g5_img);
        Check(g5_sampled != nil && g5_sampled != g5_old_tex && g5_sampled != g5_new_tex,
              "G5 GetTextureImpl returned an old compatible Color under a newer incompatible owner");
        Check(cache.GetColorTarget(g5_old, false) == g5_old_tex, "G5 restore old Color");
        Check(cache.FindColorTargetForImage(g5_addr, 128, 128, g5_img.pixel.mtl_format, g5_layout, 1) == g5_old_tex,
              "G5 compatible Color lookup after restoring its write order");

        // W3152: the old compatible target may be only the non-covering texel_fits fallback
        // (`!rt -> rt=newest`): 64x64 extent with 128-texel pitch/layout. A newer incompatible
        // owner must supersede that fallback too, not let GetTexture return its old alias/copy.
        const uint64_t g5_fallback_addr = 0x71000;
        ColorTarget g5_fallback_old = g5_old;
        g5_fallback_old.address = g5_fallback_addr;
        g5_fallback_old.extent_width = g5_fallback_old.extent_height = 64;
        g5_fallback_old.pitch = g5_fallback_old.height = 128;
        g5_fallback_old.slice_bytes = 128 * 128 * 4;
        g5_fallback_old.tile_mode = TileMode::DisplayLinearAligned;
        id<MTLTexture> g5_fallback_old_tex = cache.GetColorTarget(g5_fallback_old, false);
        ImageDesc g5_fallback_img = g5_img;
        g5_fallback_img.address = g5_fallback_addr;
        id<MTLTexture> g5_fallback_baseline = cache.GetTexture(g5_fallback_img);
        Check(g5_fallback_old_tex != nil && g5_fallback_baseline != nil,
              "G5 fallback baseline with non-covering old target");
        ColorTarget g5_fallback_new = g5_fallback_old;
        g5_fallback_new.extent_width = g5_fallback_new.extent_height = 128;
        g5_fallback_new.tile_mode = TileMode::Thin2DThin;
        id<MTLTexture> g5_fallback_new_tex = cache.GetColorTarget(g5_fallback_new, false);
        Check(g5_fallback_new_tex != nil && g5_fallback_new_tex != g5_fallback_old_tex,
              "G5 fallback newer incompatible Color");
        id<MTLTexture> g5_fallback_after = cache.GetTexture(g5_fallback_img);
        Check(g5_fallback_after != nil && g5_fallback_after != g5_fallback_baseline &&
                  g5_fallback_after != g5_fallback_old_tex && g5_fallback_after != g5_fallback_new_tex,
              "G5 GetTexture fallback returned old compatible target/alias after newer incompatible Color");
        Check(cache.GetColorTarget(g5_fallback_old, false) == g5_fallback_old_tex,
              "G5 fallback restore old Color");
        id<MTLTexture> g5_fallback_restored = cache.GetTexture(g5_fallback_img);
        Check(g5_fallback_restored != nil && g5_fallback_restored != g5_fallback_after &&
                  g5_fallback_restored != g5_fallback_new_tex,
              "G5 fallback old compatible target did not recover after re-write");

        // Same rule for EnsureColorTargetUsage/GetStorageTexture: a newer incompatible Color
        // (different tile) must not be bypassed to reuse the older compatible storage target.
        const uint64_t g5_store_addr = 0x60000;
        ColorTarget g5_store_old = g2_target;
        g5_store_old.address = g5_store_addr;
        id<MTLTexture> g5_store_old_tex = cache.GetColorTarget(g5_store_old, false);
        Check(g5_store_old_tex != nil && !(g5_store_old_tex.usage & MTLTextureUsageShaderWrite),
              "G5 storage baseline large target");
        ColorTarget g5_store_new = g5_store_old;
        g5_store_new.tile_mode = TileMode::Thin2DThin;
        id<MTLTexture> g5_store_new_tex = cache.GetColorTarget(g5_store_new, false);
        Check(g5_store_new_tex != nil && g5_store_new_tex != g5_store_old_tex,
              "G5 storage newer incompatible Color allocation");
        ImageDesc g5_store_img = g2_storage;
        g5_store_img.address = g5_store_addr;
        g5_store_img.tile_mode = TileMode::DisplayLinearAligned;
        g5_store_img.width = g5_store_img.height = g5_store_img.pitch = 256;
        g5_store_img.depth = 1;
        cache.EnsureColorTargetUsage(g5_store_img, true);
        Check(!(g5_store_old_tex.usage & MTLTextureUsageShaderWrite),
              "G5 EnsureColorTargetUsage upgraded old storage target under newer incompatible Color");
        id<MTLTexture> g5_stored = cache.GetStorageTexture(g5_store_img);
        Check(g5_stored != nil && g5_stored != g5_store_old_tex && g5_stored != g5_store_new_tex,
              "G5 GetStorageTexture reused old storage target under newer incompatible Color");

        // The color target a DCC T# describes: Hogwarts Legacy's minimap (282x282, pitch 384, BGRA8),
        // cleared through its DCC memory and sampled without ever being drawn to.
        const uint32_t dcc_sharp[8] = {0x200c2000, 0x24a00000, 0x70464119, 0x94e00f2e,
                                       0x2fe000,   0x0,        0x1600000,  0x2023bd80};
        ImageDesc dcc_image;
        Check(DecodeImage(dcc_sharp, 8, &dcc_image), "the DCC T# decodes");
        ColorTarget dcc_target;
        Check(DccTargetOfImage(dcc_image, &dcc_target), "a target of the DCC T#");
        Check(dcc_target.address == 0x200c200000 && dcc_target.dcc && dcc_target.dcc_address == 0x2023bd8000 &&
                  dcc_target.pitch == 384 && dcc_target.slice_bytes == 589824 && dcc_target.extent_width == 282 &&
                  dcc_target.extent_height == 282 && dcc_target.mtl_format == MTLPixelFormatBGRA8Unorm_sRGB,
              "the DCC T#'s target");
        uint32_t plain[8];
        memcpy(plain, dcc_sharp, sizeof(plain));
        plain[6] &= ~(1u << 21); // COMPRESSION_EN
        Check(DecodeImage(plain, 8, &dcc_image) && !DccTargetOfImage(dcc_image, &dcc_target), "a T# without DCC");
        // A volume's mip chain stored level by level: Hogwarts Legacy's 32x32x32 cloud noise, one dispatch per
        // level, sampled with all four. Every level is a texture of its own (level 1 is not the corner of level 0).
        std::vector<uint8_t> noise_memory(4 << 20);
        TextureCache noise(device, queue, noise_memory.data(), noise_memory.size());
        const auto volume_sharp = [](uint32_t first, uint32_t last) {
            const uint32_t sharp[8] = {0x10000 >> 8, 10u << 20, 31u | 31u << 14,
                                       0xa2d00facu | first << 12 | last << 16, 31u | 31u << 13, 0, 0, 0};
            ImageDesc d;
            Check(DecodeImage(sharp, 8, &d) && d.valid && d.mtl_texture_type == MTLTextureType3D && d.width == 32 &&
                      d.height == 32 && d.depth == 32 && d.pixel.mtl_format == MTLPixelFormatRGBA8Unorm,
                  "the volume T# decodes");
            return d;
        };
        const ImageDesc whole = volume_sharp(0, 3);
        id<MTLTexture> levels[kMaxMips], found[kMaxMips];
        for (uint32_t m = 0; m < 4; ++m) {
            Check(noise.FindVolumeMips(whole, found) == 0, "an incomplete chain is not used");
            ImageDesc d = volume_sharp(m, m);
            SelectMipLevel(&d);
            levels[m] = noise.GetStorageTexture(d);
            Check(levels[m] && levels[m].width == 32 >> m && levels[m].height == 32 >> m && levels[m].depth == 32 >> m,
                  "a level is stored to a texture of its size");
            for (uint32_t k = 0; k < m; ++k) Check(levels[k] != levels[m], "and of its own");
        }
        uint64_t addrs[kMaxMips];
        Check(noise.FindVolumeMips(whole, found, addrs) == 4, "the chain is found");
        SurfaceLayout noise_layout;
        Check(ComputeSurfaceLayout(whole.ToSurfaceDesc(), &noise_layout), "its layout");
        for (uint32_t m = 0; m < 4; ++m)
            Check(found[m] == levels[m] && addrs[m] == 0x10000 + noise_layout.mips[m].offset, "level by level");
        // another surface over a level: the chain is gone
        ImageDesc flat = atomics;
        flat.address = addrs[1];
        Check(noise.GetStorageTexture(flat) && noise.FindVolumeMips(whole, found) == 0, "a level written over");
        puts("rendered volume regression passed");
    }
    return 0;
}
