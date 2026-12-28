// SPDX-License-Identifier: GPL-2.0-or-later
//
// W3227: pure map-grid geometry.  See ogmd_map_grid.h for the AOT anchors.
#include "ogmd_map_grid.h"

#include <math.h>
#include <stddef.h>

bool ogmd_map_floats_finite(const float *values, int count) {
    if (values == NULL || count <= 0) return false;
    for (int i = 0; i < count; ++i)
        if (!isfinite(values[i])) return false;
    return true;
}

bool ogmd_map_geometry_valid(const OgmdMapGeometry *g) {
    if (g == NULL) return false;
    if (g->width < 1 || g->height < 1 || g->width > OGMD_MAP_GRID_MAX_DIM ||
        g->height > OGMD_MAP_GRID_MAX_DIM)
        return false;
    if (g->min_x < 0 || g->min_y < 0 || g->max_x < g->min_x || g->max_y < g->min_y ||
        g->max_x >= g->width || g->max_y >= g->height)
        return false;
    if (!isfinite(g->origin_x) || !isfinite(g->origin_z)) return false;
    // The engine stores these as float32 cell origins; reject absurd values
    // so a mis-resolved pointer can never turn into a ray-plane intersection.
    if (fabsf(g->origin_x) > 65536.0f || fabsf(g->origin_z) > 65536.0f) return false;
    return true;
}

bool ogmd_map_cell_in_grid(const OgmdMapGeometry *g, int32_t x, int32_t y) {
    if (g == NULL || g->width < 1 || g->height < 1) return false;
    return x >= 0 && x < g->width && y >= 0 && y < g->height;
}

bool ogmd_map_cell_in_view(const OgmdMapGeometry *g, int32_t x, int32_t y) {
    if (g == NULL) return false;
    return x >= g->min_x && x <= g->max_x && y >= g->min_y && y <= g->max_y;
}

void ogmd_map_cell_centre_xz(const OgmdMapGeometry *g, int32_t x, int32_t y, float *world_x,
                             float *world_z) {
    if (world_x != NULL) *world_x = g->origin_x + (float)x + 0.5f;
    if (world_z != NULL) *world_z = g->origin_z + (float)y - (float)g->height + 0.5f;
}

// Same truncation as x86 VCVTTSS2SI / C float->int conversion for values in
// range.  Kept in a helper so both variants agree on negative inputs.
static int32_t trunc_cell(float v) {
    if (!isfinite(v)) return INT32_MIN;
    if (v >= 2147483520.0f) return INT32_MAX;
    if (v <= -2147483520.0f) return INT32_MIN;
    return (int32_t)v;
}

bool ogmd_map_raw_cell_from_world(const OgmdMapGeometry *g, float world_x, float world_z,
                                  OgmdMapCell *out) {
    if (out == NULL || !ogmd_map_geometry_valid(g)) return false;
    if (!isfinite(world_x) || !isfinite(world_z)) return false;
    const int32_t x = trunc_cell(world_x - g->origin_x);
    const int32_t y = trunc_cell(world_z - g->origin_z + (float)g->height);
    if (x == INT32_MIN || y == INT32_MIN) return false;
    out->x = x;
    out->y = y;
    return true;
}

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

bool ogmd_map_view_cell_from_world(const OgmdMapGeometry *g, float world_x, float world_z,
                                   OgmdMapCell *out) {
    OgmdMapCell raw;
    if (!ogmd_map_raw_cell_from_world(g, world_x, world_z, &raw)) return false;
    out->x = clamp_i32(raw.x, g->min_x, g->max_x);
    out->y = clamp_i32(raw.y, g->min_y, g->max_y);
    return true;
}

bool ogmd_map_view_proj_plausible(const float vp[16]) {
    if (vp == NULL || !ogmd_map_floats_finite(vp, 16)) return false;
    // W3272: generic 4x4 non-singularity.  The old vp[0]*vp[9]-vp[1]*vp[8]
    // test belonged to the W3227 column-major cache-slot guess.  The real
    // camera VP is row-major/row-vector (C+0x1d0); the ground-plane solve
    // below still has its own x/z determinant and range checks.
    double a[4][4];
    double scale = 0.0;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            const double v = fabs((double)vp[r * 4 + c]);
            if (v > scale) scale = v;
        }
    }
    if (!(scale > 0.0) || !isfinite(scale)) return false;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) a[r][c] = (double)vp[r * 4 + c] / scale;
    double det = 1.0;
    for (int i = 0; i < 4; ++i) {
        int pivot = i;
        double best = fabs(a[i][i]);
        for (int r = i + 1; r < 4; ++r) {
            const double v = fabs(a[r][i]);
            if (v > best) {
                best = v;
                pivot = r;
            }
        }
        if (!(best > 1e-9)) return false;
        if (pivot != i) {
            for (int c = i; c < 4; ++c) {
                const double t = a[i][c];
                a[i][c] = a[pivot][c];
                a[pivot][c] = t;
            }
            det = -det;
        }
        det *= a[i][i];
        if (det == 0.0 || !isfinite(det)) return false;
        for (int r = i + 1; r < 4; ++r) {
            const double f = a[r][i] / a[i][i];
            for (int c = i + 1; c < 4; ++c) a[r][c] -= f * a[i][c];
        }
    }
    return isfinite(det) && fabs(det) > 1e-12;
}

bool ogmd_map_raycast_content_w(const float vp[16], float gx, float gy, float plane_y,
                                float *world_x, float *world_z, float *clip_w) {
    if (world_x == NULL || world_z == NULL || vp == NULL) return false;
    if (!isfinite(gx) || !isfinite(gy) || !isfinite(plane_y)) return false;
    if (!ogmd_map_floats_finite(vp, 16)) return false;

    const float ndc_x = gx * 2.0f - 1.0f;
    const float ndc_y = 1.0f - gy * 2.0f;

    // Column-major VP: clip = col0*wx + col1*cy + col2*wz + col3.  This is the
    // same plane solve the legacy direct-touch resolver used for years, with
    // its fixed |w|<=256 bound left to the caller (map dimensions vary).
    const float a00 = vp[0] - ndc_x * vp[3];
    const float a01 = vp[8] - ndc_x * vp[11];
    const float b0 = ndc_x * (vp[7] * plane_y + vp[15]) - (vp[4] * plane_y + vp[12]);

    const float a10 = vp[1] - ndc_y * vp[3];
    const float a11 = vp[9] - ndc_y * vp[11];
    const float b1 = ndc_y * (vp[7] * plane_y + vp[15]) - (vp[5] * plane_y + vp[13]);

    const float det = a00 * a11 - a01 * a10;
    if (!isfinite(det) || fabsf(det) < 1e-4f) return false;

    const float wx = (b0 * a11 - a01 * b1) / det;
    const float wz = (a00 * b1 - b0 * a10) / det;
    const float cw = vp[3] * wx + vp[7] * plane_y + vp[11] * wz + vp[15];
    if (!isfinite(wx) || !isfinite(wz) || !isfinite(cw) || cw <= 1e-3f) return false;
    if (fabsf(wx) > 100000.0f || fabsf(wz) > 100000.0f) return false;
    *world_x = wx;
    *world_z = wz;
    if (clip_w != NULL) *clip_w = cw;
    return true;
}

bool ogmd_map_raycast_content(const float vp[16], float gx, float gy, float plane_y,
                              float *world_x, float *world_z) {
    return ogmd_map_raycast_content_w(vp, gx, gy, plane_y, world_x, world_z, NULL);
}

bool ogmd_map_project_content(const float vp[16], float world_x, float world_y, float world_z,
                              float *gx, float *gy, float *clip_w) {
    if (vp == NULL || gx == NULL || gy == NULL) return false;
    if (!isfinite(world_x) || !isfinite(world_y) || !isfinite(world_z)) return false;
    if (!ogmd_map_floats_finite(vp, 16)) return false;
    // Column-major: clip = col0*wx + col1*wy + col2*wz + col3.
    const float cx = vp[0] * world_x + vp[4] * world_y + vp[8] * world_z + vp[12];
    const float cy = vp[1] * world_x + vp[5] * world_y + vp[9] * world_z + vp[13];
    const float cw = vp[3] * world_x + vp[7] * world_y + vp[11] * world_z + vp[15];
    if (!isfinite(cx) || !isfinite(cy) || !isfinite(cw) || cw <= 1e-3f) return false;
    const float nx = cx / cw;
    const float ny = cy / cw;
    if (nx < -8.0f || nx > 8.0f || ny < -8.0f || ny > 8.0f) return false;
    *gx = (nx + 1.0f) * 0.5f;
    *gy = (1.0f - ny) * 0.5f;
    if (clip_w != NULL) *clip_w = cw;
    return true;
}
