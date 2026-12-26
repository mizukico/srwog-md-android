// SPDX-License-Identifier: GPL-2.0-or-later
//
// iOS touch layer: display-scale viewports and the presented-touch record.
#include "ogmd_viewport.h"

#include <pthread.h>
#include <string.h>

static pthread_mutex_t g_presented_mutex = PTHREAD_MUTEX_INITIALIZER;
static OgmdPresentedTouch g_presented = {{0, 0, 0, 0, 0, 0}, 0};

bool ogmd_viewport_valid(const OgmdPresentedViewport *vp) {
    return vp && vp->width > 0 && vp->height > 0 && vp->left >= 0 && vp->top >= 0 &&
           vp->right > vp->left && vp->bottom > vp->top &&
           vp->right <= vp->width && vp->bottom <= vp->height;
}

bool ogmd_viewport_equal(const OgmdPresentedViewport *a, const OgmdPresentedViewport *b) {
    return a->left == b->left && a->top == b->top && a->right == b->right &&
           a->bottom == b->bottom && a->width == b->width && a->height == b->height;
}

bool ogmd_viewport_unproject(const OgmdPresentedViewport *vp,
                             float nx, float ny, int window_width, int window_height,
                             float *gx, float *gy) {
    if (!ogmd_viewport_valid(vp) || window_width != vp->width || window_height != vp->height)
        return false;
    if (nx != nx || ny != ny) return false; // NaN
    const float x = nx * (float)vp->width;
    const float y = ny * (float)vp->height;
    if (x < (float)vp->left || x >= (float)vp->right ||
        y < (float)vp->top || y >= (float)vp->bottom)
        return false;
    if (gx) *gx = (x - (float)vp->left) / (float)(vp->right - vp->left);
    if (gy) *gy = (y - (float)vp->top) / (float)(vp->bottom - vp->top);
    return true;
}

static void fill_viewport(OgmdPresentedViewport *out, int left, int top, int right, int bottom,
                          int width, int height) {
    out->left = left;
    out->top = top;
    out->right = right;
    out->bottom = bottom;
    out->width = width;
    out->height = height;
}

void ogmd_present_rect_for_scale(int display_scale, bool original_aspect,
                                 int frame_width, int frame_height,
                                 int surface_width, int surface_height,
                                 OgmdPresentedViewport *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (frame_width <= 0 || frame_height <= 0 || surface_width <= 0 || surface_height <= 0)
        return;
    const int sw = surface_width;
    const int sh = surface_height;
    const float frame_aspect = (float)frame_width / (float)frame_height;
    int left = 0, top = 0, right = sw, bottom = sh;

    // Android: frame->original_aspect (ultrawide title/menu frames) always fits.
    if (original_aspect) display_scale = OGMD_SCALE_FIT_16X9;
    switch (display_scale) {
    case OGMD_SCALE_STRETCH:
        break;
    case OGMD_SCALE_SMART: {
        // vk_presenter_android.cpp SmartFitImage.
        const float sx = (float)sw / (float)frame_width;
        const float sy = (float)sh / (float)frame_height;
        const float lo = sx < sy ? sx : sy;
        const float hi = sx > sy ? sx : sy;
        if (hi > lo * (1.0f + OGMD_MAX_STRETCH_DISTORTION)) {
            const float capped = lo * (1.0f + OGMD_MAX_STRETCH_DISTORTION);
            int dst_w, dst_h;
            if (sx > sy) {
                dst_w = (int)((float)frame_width * capped);
                dst_h = sh;
            } else {
                dst_w = sw;
                dst_h = (int)((float)frame_height * capped);
            }
            if (dst_w < 1) dst_w = 1;
            if (dst_h < 1) dst_h = 1;
            if (dst_w > sw) dst_w = sw;
            if (dst_h > sh) dst_h = sh;
            left = (sw - dst_w) / 2;
            top = (sh - dst_h) / 2;
            right = left + dst_w;
            bottom = top + dst_h;
        }
        break;
    }
    case OGMD_SCALE_FIT_16X9:
    default: {
        // vk_presenter_android.cpp FitImage.
        int dst_w = sw, dst_h = sh;
        if (frame_aspect > (float)sw / (float)sh) {
            dst_h = (int)((float)sw / frame_aspect);
        } else {
            dst_w = (int)((float)sh * frame_aspect);
        }
        if (dst_w < 1) dst_w = 1;
        if (dst_h < 1) dst_h = 1;
        if (dst_w > sw) dst_w = sw;
        if (dst_h > sh) dst_h = sh;
        left = (sw - dst_w) / 2;
        top = (sh - dst_h) / 2;
        right = left + dst_w;
        bottom = top + dst_h;
        break;
    }
    }
    fill_viewport(out, left, top, right, bottom, sw, sh);
}

OgmdRect ogmd_touch_sample_viewport(int display_scale, int width, int height) {
    // TouchTarget.viewport(W, H, scale) in TouchTarget.java.
    OgmdRect r = {0, 0, width, height};
    if (display_scale == OGMD_SCALE_STRETCH) return r;
    const float cap = display_scale == OGMD_SCALE_SMART ? 1.12f : 1.0f;
    int w = (int)((float)height * (16.0f / 9.0f) * cap);
    int h = (int)((float)width * (9.0f / 16.0f) * cap);
    if (w > width) w = width;
    if (h > height) h = height;
    r.x = (width - w) / 2;
    r.y = (height - h) / 2;
    r.w = w;
    r.h = h;
    return r;
}

void ogmd_viewport_publish(const OgmdPresentedViewport *vp) {
    if (!vp) return;
    pthread_mutex_lock(&g_presented_mutex);
    if (!ogmd_viewport_equal(&g_presented.viewport, vp)) {
        g_presented.viewport = *vp;
        g_presented.revision++;
    }
    pthread_mutex_unlock(&g_presented_mutex);
}

void ogmd_viewport_invalidate(void) {
    OgmdPresentedViewport empty;
    memset(&empty, 0, sizeof(empty));
    ogmd_viewport_publish(&empty);
}

OgmdPresentedTouch ogmd_viewport_read(void) {
    OgmdPresentedTouch out;
    pthread_mutex_lock(&g_presented_mutex);
    out = g_presented;
    pthread_mutex_unlock(&g_presented_mutex);
    return out;
}

bool ogmd_viewport_read_into(OgmdPresentedViewport *vp, uint64_t *revision) {
    OgmdPresentedTouch state = ogmd_viewport_read();
    if (vp) *vp = state.viewport;
    if (revision) *revision = state.revision;
    return ogmd_viewport_valid(&state.viewport);
}
