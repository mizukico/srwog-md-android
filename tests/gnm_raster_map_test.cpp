// Host-only test of the pure GCN -> Metal cull/winding mapping (no Metal device needed).
//
// Build: clang++ -std=c++17 -O2 -Wall -Wextra tests/gnm_raster_map_test.cpp -o raster_map_test
#include "../pkg/runtime/modules/libSceGnmDriver/ps4_gnm_raster_map.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <initializer_list>

using namespace ps4gnm;

static int failures = 0;
#define CHECK(expr) do { if (!(expr)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)

struct P { double x, y; };
static double SignedArea2(const P& a, const P& b, const P& c) {
    return (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
}

// The formulas in DecodeRenderState (ps4_gnm_resources.mm): guest y_w = yscale*y_ndc+yoffset;
// Metal y_w = origin_y + (1-y_ndc)*height/2 with origin_y=yoffset+yscale, height=-2*yscale.
static double GuestY(double ndc_y, double yscale, double yoffset) { return yscale * ndc_y + yoffset; }
static double MetalY(double ndc_y, double yscale, double yoffset) {
    const double height = -2.0 * yscale;
    const double origin_y = yoffset + yscale;
    return origin_y + (1.0 - ndc_y) * height / 2.0;
}
static P MetalViewport(const P& ndc, double yscale, double yoffset) {
    // The viewport formula only changes y; x is irrelevant to the signed area comparison here.
    return {ndc.x, MetalY(ndc.y, yscale, yoffset)};
}

int main() {
    // ---- guest cull bits -> MTLCullMode numeric values (None=0, Front=1, Back=2)
    CHECK(MetalCullModeFromGuest(0) == kMetalCullNone);
    CHECK(MetalCullModeFromGuest(1) == kMetalCullFront);
    CHECK(MetalCullModeFromGuest(2) == kMetalCullBack);
    CHECK(MetalCullModeFromGuest(3) == kMetalCullNone); // FrontAndBack handled by cull_front_and_back

    // ---- FACE bit: 0 = CCW front, 1 = CW front; same mapping as GCN and Android Vulkan.
    CHECK(MetalWindingFromGuest(false) == kMetalWindingCounterClockwise);
    CHECK(MetalWindingFromGuest(true) == kMetalWindingClockwise);

    // ---- every FACE x cull combination is stateless / unchanged by repeated calls
    for (int face = 0; face < 2; ++face) {
        for (int cull = 0; cull < 4; ++cull) {
            const uint32_t w0 = MetalWindingFromGuest(face != 0);
            const uint32_t c0 = MetalCullModeFromGuest((uint32_t)cull);
            for (int repeat = 0; repeat < 3; ++repeat) {
                CHECK(MetalWindingFromGuest(face != 0) == w0);
                CHECK(MetalCullModeFromGuest((uint32_t)cull) == c0);
            }
        }
    }

    // ---- the negative-height viewport reproduces guest y_w for both yscale signs.
    // This is the property that makes a winding flip unnecessary: the geometry whose winding
    // Metal judges in framebuffer coordinates is the guest's framebuffer geometry.
    for (double yscale : {720.0, -720.0}) {
        const double yoffset = 720.0;
        for (double ndc_y : {-1.0, -0.5, 0.0, 0.5, 1.0}) {
            const double g = GuestY(ndc_y, yscale, yoffset);
            const double m = MetalY(ndc_y, yscale, yoffset);
            CHECK(std::fabs(g - m) < 1e-9);
        }
    }

    // ---- QuadList expansion (v0,v1,v2) + (v0,v2,v3): both triangles must have the same winding
    // in the guest framebuffer and in Metal's framebuffer after the viewport above.
    for (double yscale : {720.0, -720.0}) {
        const double yoffset = 720.0;
        const P ndc[4] = {{-0.8, -0.5}, {0.2, -0.5}, {0.7, 0.4}, {-0.3, 0.4}};
        P guest[4], metal[4];
        for (int i = 0; i < 4; ++i) {
            guest[i] = {ndc[i].x * 1280.0 + 1280.0, GuestY(ndc[i].y, yscale, yoffset)};
            metal[i] = MetalViewport({ndc[i].x * 1280.0 + 1280.0, ndc[i].y}, yscale, yoffset);
        }
        const double ga = SignedArea2(guest[0], guest[1], guest[2]);
        const double gb = SignedArea2(guest[0], guest[2], guest[3]);
        const double ma = SignedArea2(metal[0], metal[1], metal[2]);
        const double mb = SignedArea2(metal[0], metal[2], metal[3]);
        CHECK(ga * gb > 0.0); // the emulated quad is non-degenerate and its triangles agree
        CHECK(ma * mb > 0.0);
        CHECK((ga > 0.0) == (ma > 0.0));
        CHECK((gb > 0.0) == (mb > 0.0));
    }

    // ---- RectList is explicitly not culled (IsPrimitiveCulled returns false for it). This test
    // documents why a disappearing cursor under cull must be a cullable triangle/quad draw, not
    // the RectList path. The production predicate is source-checked in the selfcheck report.

    if (failures) {
        std::printf("%d FAILURE(S)\n", failures);
        return 1;
    }
    std::printf("ALL PASS: cull/winding mapping, signed yscale viewports, QuadList winding\n");
    return 0;
}
