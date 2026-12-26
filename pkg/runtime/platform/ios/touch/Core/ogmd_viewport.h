// SPDX-License-Identifier: GPL-2.0-or-later
//
// iOS touch layer: display-scale viewports and the presented-touch record.
//
// The Android build keeps this state in shadps4_vk/include/ps4rt_display_scale.h
// (display scale + PresentedTouchViewport/Publish/Read).  The iOS presenter is a
// different backend, so the same small state machine lives here as plain C.  The
// presenter publishes the exact integer destination rectangle of every presented
// game frame; the touch layer never guesses the blit from the screen size.
#ifndef OGMD_VIEWPORT_H
#define OGMD_VIEWPORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Same integer values as Ps4RtGraphics::DisplayScale on Android.
enum {
    OGMD_SCALE_STRETCH = 0,
    OGMD_SCALE_SMART = 1,
    OGMD_SCALE_FIT_16X9 = 2,
    OGMD_SCALE_COUNT = 3
};

// Same cap as Ps4RtGraphics::MaxStretchDistortion (12%).
#define OGMD_MAX_STRETCH_DISTORTION 0.12f

// Geometry of the last successful game-frame presentation, in drawable pixels.
// Mirrors Ps4RtGraphics::PresentedTouchViewport field for field.
typedef struct OgmdPresentedViewport {
    int left;
    int top;
    int right;
    int bottom;
    int width;
    int height;
} OgmdPresentedViewport;

typedef struct OgmdPresentedTouch {
    OgmdPresentedViewport viewport;
    uint64_t revision;
} OgmdPresentedTouch;

typedef struct OgmdRect {
    int x;
    int y;
    int w;
    int h;
} OgmdRect;

bool ogmd_viewport_valid(const OgmdPresentedViewport *vp);
bool ogmd_viewport_equal(const OgmdPresentedViewport *a, const OgmdPresentedViewport *b);

// Mirrors PresentedTouchViewport::Unproject.  nx, ny are normalised to the
// whole presentation surface with (0,0) at the top-left.  The call fails when
// the window size is not the published surface size or the point is outside
// the actual game image rectangle.  gx, gy are normalised to the game image.
bool ogmd_viewport_unproject(const OgmdPresentedViewport *vp,
                             float nx, float ny, int window_width, int window_height,
                             float *gx, float *gy);

// Integer blit destination for one presented frame.  This is the three-mode
// dispatch of vk_presenter_android.cpp (FitImage / SmartFitImage / full stretch),
// including frame->original_aspect forcing Fit.  Width/height of `out` are the
// surface dimensions.  The iOS presenter may call this to compute the rectangle
// it will actually blit, then publish that same rectangle.
void ogmd_present_rect_for_scale(int display_scale, bool original_aspect,
                                 int frame_width, int frame_height,
                                 int surface_width, int surface_height,
                                 OgmdPresentedViewport *out);

// TouchTarget.viewport(width, height, scale) from the Android host: the rectangle
// of the full-window sample that the pixel classifier treats as game content.
// In FIT mode this is the 16:9 rect; in SMART mode the 16:9 rect stretched by at
// most 1.12; in STRETCH it is the whole sample.
OgmdRect ogmd_touch_sample_viewport(int display_scale, int width, int height);

// Process-wide "last presented game frame".  Published by the presenter thread
// after a successful present, invalidated on title/movie frames, background,
// surface loss and present failure.  revision changes only when the geometry
// changes; readers take one coherent snapshot.
void ogmd_viewport_publish(const OgmdPresentedViewport *vp);
void ogmd_viewport_invalidate(void);
OgmdPresentedTouch ogmd_viewport_read(void);

// Convenience callback shaped for OgmdTouchHost.read_presented.
bool ogmd_viewport_read_into(OgmdPresentedViewport *vp, uint64_t *revision);

// ---- whole-surface classifier sample ---------------------------------------
// The iOS frame sampler returns a 384x216 RGBA8 sample of the whole presented
// surface: the display-scale rectangle plus its black letterbox bars.  The
// pixel classifier (ogmd_touch_target.c, the Android TouchTarget.java layout)
// expects a 384x216 sample of the game content alone.  These helpers derive
// that content sample from the published drawable-pixel viewport, so the
// classifier viewport is the rectangle the presenter really blitted.

// Content rectangle of the game picture inside a sample_w x sample_h sample
// of the whole presented surface.  Fractional sample pixels.
bool ogmd_touch_sample_content(const OgmdPresentedViewport *vp, int sample_w, int sample_h,
                               float *x, float *y, float *w, float *h);

// Resample the content rectangle out of a whole-surface RGBA8 sample into a
// content-only RGBA8 sample (dst_w x dst_h, row-major, top-left first) with
// bilinear filtering.  Returns false for invalid arguments.
bool ogmd_touch_sample_extract_content(const uint8_t *src, int src_w, int src_h,
                                       const OgmdPresentedViewport *vp,
                                       uint8_t *dst, int dst_w, int dst_h);

// Tile of a touch point normalized to the whole presented surface (nx, ny in
// [0,1), origin top-left) in the content sample above (0..dst_w-1,
// 0..dst_h-1).  False for a point in the letterbox bars or outside a valid
// presented viewport.
bool ogmd_touch_sample_tile(const OgmdPresentedViewport *vp, float nx, float ny,
                            int dst_w, int dst_h, int *tile_x, int *tile_y);

#ifdef __cplusplus
}
#endif

#endif // OGMD_VIEWPORT_H
