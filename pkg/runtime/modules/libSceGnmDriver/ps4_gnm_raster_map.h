// SPDX-License-Identifier: GPL-2.0-or-later
//
// Pure GCN -> Metal cull/winding mapping helpers. Kept separate from the ObjC++ resource
// decoder so the mapping can be checked by a host C++ test without Metal.
#pragma once

#include <stdint.h>

namespace ps4gnm {

// Values of MTLCullMode and MTLWinding (Metal headers). The ObjC++ decoder asserts these
// against the framework enums where it includes them; a host test checks the numeric contract.
enum : uint32_t {
    kMetalCullNone = 0,
    kMetalCullFront = 1,
    kMetalCullBack = 2,
};
enum : uint32_t {
    kMetalWindingClockwise = 0,
    kMetalWindingCounterClockwise = 1,
};

// PA_SU_SC_MODE_CNTL.CULL_FRONT is bit 0, CULL_BACK is bit 1 (AmdGpu::PolygonControl::
// CullingMode = cull_front | cull_back << 1). Metal uses the same names and ordering.
// CullMode::FrontAndBack (3) is handled by RasterState::cull_front_and_back, which skips the
// draw because Metal has no such cull mode.
constexpr uint32_t MetalCullModeFromGuest(uint32_t cull_front_back) {
    return cull_front_back == 1 ? kMetalCullFront : cull_front_back == 2 ? kMetalCullBack : kMetalCullNone;
}

// PA_SU_SC_MODE_CNTL.FACE: 0 = counter-clockwise front, 1 = clockwise front.
//
// GCN's FACE is the winding after the viewport transform in guest framebuffer coordinates.
// Metal also decides front-facing after the viewport transform, in framebuffer coordinates.
// The viewport below maps guest x_w/y_w exactly: for the usual guest yscale > 0 it uses a
// negative MTLViewport height. That negative height is what makes y_w = yscale*y_ndc+yoffset;
// it is not a mirror of a correct image, so it must NOT invert the guest's FACE bit.
// (The old viewport loop inverted MTLWinding for every yscale > 0, which culled guest front
// faces whenever cull_back was set.)
constexpr uint32_t MetalWindingFromGuest(bool front_face_clockwise) {
    return front_face_clockwise ? kMetalWindingClockwise : kMetalWindingCounterClockwise;
}

} // namespace ps4gnm
