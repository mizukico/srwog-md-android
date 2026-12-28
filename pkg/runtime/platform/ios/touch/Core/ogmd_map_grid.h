// SPDX-License-Identifier: GPL-2.0-or-later
//
// W3227: pure map-grid geometry for the engine-state ("normalized") map
// direct-touch path.  No guest memory access and no platform dependency, so
// the host tests can pin every formula.
//
// The formulas mirror the PS4 CUSA04712 01.01 AOT implementations:
//
//   _fn_0x35c500 (reached through R+0x68 / _fn_0x314ab0): grid -> world x/z
//       world_x = origin_x + gx + 0.5
//       world_z = origin_z + gy - height + 0.5
//     (the world y elevation is returned by the game's height query and is
//      deliberately not modelled here)
//
//   _fn_0x35c430 (reached through R+0x60 / _fn_0x314a60): world -> grid
//       gx = (int)(world_x - origin_x)
//       gy = (int)(world_z - origin_z + height)
//     and then clamps gx/gy to [min_x..max_x] / [min_y..max_y]
//     (H+0x310/+0x314/+0x318/+0x31C, the visible-cell rectangle).
//
// H is the map geometry object: width +0xE8, height +0xEC, the visible
// rectangle +0x310..+0x31C and origin x/z +0x320/+0x324.
#ifndef OGMD_MAP_GRID_H
#define OGMD_MAP_GRID_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Guard against a bogus guest object being treated as a map: the PS3 map
// tables span 24x24 .. 41x50 cells; 256 is comfortably above every retail
// map and keeps all arithmetic trivially in range.
enum { OGMD_MAP_GRID_MAX_DIM = 256 };

typedef struct OgmdMapGeometry {
    int32_t width;   // H+0xE8
    int32_t height;  // H+0xEC
    int32_t min_x;   // H+0x310 visible rectangle, inclusive
    int32_t min_y;   // H+0x314
    int32_t max_x;   // H+0x318
    int32_t max_y;   // H+0x31C
    float origin_x;  // H+0x320
    float origin_z;  // H+0x324
} OgmdMapGeometry;

typedef struct OgmdMapCell {
    int32_t x;
    int32_t y;
} OgmdMapCell;

// True when width/height are sane and the visible rectangle is non-empty and
// lies inside the grid.
bool ogmd_map_geometry_valid(const OgmdMapGeometry *geometry);
bool ogmd_map_cell_in_grid(const OgmdMapGeometry *geometry, int32_t x, int32_t y);
bool ogmd_map_cell_in_view(const OgmdMapGeometry *geometry, int32_t x, int32_t y);

// Exact _fn_0x35c500 x/z formula.  The caller adds the height/elevation if it
// needs a full world point.
void ogmd_map_cell_centre_xz(const OgmdMapGeometry *geometry, int32_t x, int32_t y, float *world_x,
                             float *world_z);

// _fn_0x35c430 before/after its visible-rectangle clamp.  Both return false
// when the argument or geometry is not finite/valid.  The raw variant lets a
// caller reject a tap outside the map instead of silently clamping it onto an
// edge cell.
bool ogmd_map_raw_cell_from_world(const OgmdMapGeometry *geometry, float world_x, float world_z,
                                  OgmdMapCell *out);
bool ogmd_map_view_cell_from_world(const OgmdMapGeometry *geometry, float world_x, float world_z,
                                   OgmdMapCell *out);

// True when the four-byte float words are finite (not NaN/Inf).
bool ogmd_map_floats_finite(const float *values, int count);

// W3272: finite, non-zero, and non-singular 4x4.  The old x/z 2x2 determinant
// belonged to the W3227 column-major cache-slot guess and is not valid for the
// real row-major/row-vector camera VP (C+0x1d0).  Raycast still rejects a
// singular ground-plane solve.
bool ogmd_map_view_proj_plausible(const float vp[16]);

// Ground-plane ray cast used by the legacy direct-touch resolver, extracted so
// both paths share one implementation.  (gx, gy) are content-normalised
// coordinates (0..1, top-left origin); plane_y is the world-space height of
// the ground plane.  On success writes world x/z and returns true.
bool ogmd_map_raycast_content(const float vp[16], float gx, float gy, float plane_y, float *world_x,
                              float *world_z);

// W3260: same ray cast, also returning the clip-space w (view depth proxy) of
// the hit so a height-field search can keep the nearest surface.  w is finite
// and positive (nearer surfaces have smaller w for the game's perspective VP).
bool ogmd_map_raycast_content_w(const float vp[16], float gx, float gy, float plane_y,
                                float *world_x, float *world_z, float *clip_w);

// W3260: project a world point through the same column-major VP.
// (gx, gy) are content-normalised, top-left origin, like the tap coordinates.
bool ogmd_map_project_content(const float vp[16], float world_x, float world_y, float world_z,
                              float *gx, float *gy, float *clip_w);

#ifdef __cplusplus
}
#endif

#endif // OGMD_MAP_GRID_H
