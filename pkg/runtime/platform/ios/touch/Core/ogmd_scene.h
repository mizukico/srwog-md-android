// SPDX-License-Identifier: GPL-2.0-or-later
//
// iOS port of the Android M6 calibrated scene classifier
// (android/native/m1c_host.cpp:742-799, CUSA04712 01.01).
//
// Android runs the state machine in its Vulkan present path and reads
// per-flip counters from vk_rasterizer_android.cpp.  The iOS runtime is the
// GNM/Metal backend, so ps4_gnm_draw.mm fills the same five inputs at its flip
// (ps4draw::Present): draws, depth-write draws, MRT>1 draws, the three battle
// pixel shaders and "a video decoder decoded recently".  The thresholds, the
// candidate hysteresis and the number of frames each transition needs are the
// Android values unchanged.  This file is pure C so the state machine is
// host-tested without the renderer (Tests/test_touch_core.c).
#ifndef OGMD_SCENE_H
#define OGMD_SCENE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Calibrated constants (android/native/m1c_host.cpp:742-780).
enum {
    OGMD_SCENE_DRAW_FLOOR = 45,           // fewer draws than this is not gameplay
    OGMD_SCENE_ENTER_DEPTH = 28,          // dd >= 28 ...
    OGMD_SCENE_ENTER_MRT = 28,            // ... and md >= 28 ...
    OGMD_SCENE_ENTER_BPS = 4,             // ... and (bps >= 4 ...
    OGMD_SCENE_ENTER_DEPTH_ALONE = 55,    //        or dd >= 55 ...
    OGMD_SCENE_ENTER_DRAWS = 460,         //        or draws >= 460)
    OGMD_SCENE_STAY_DEPTH = 20,
    OGMD_SCENE_STAY_MRT = 20,
    OGMD_SCENE_STAY_BPS = 2,
    OGMD_SCENE_STAY_DEPTH_ALONE = 42,
    OGMD_SCENE_STAY_DRAWS = 360,
    OGMD_SCENE_NEED_VDEC_OFF = 5,         // vdec -> 0: 5 flips
    OGMD_SCENE_NEED_TO_HIDDEN = 30,       // 0 without vdec: 30
    OGMD_SCENE_NEED_FROM_HIDDEN = 8,      // 0 -> nonzero: 8
    OGMD_SCENE_NEED_TO_BATTLE = 6,        // -> 2: 6
    OGMD_SCENE_NEED_TO_MAP = 14           // 2 -> 1: 14
};

// One flip's worth of metrics.  The three per-flip counters are exchanged
// (reset) at every flip by the caller; total_draws is cumulative and the
// classifier takes its delta like Android's g_draw_packets.
typedef struct OgmdSceneMetrics {
    uint64_t total_draws;
    uint32_t depth_draws;
    uint32_t mrt_draws;
    uint32_t battle_ps_draws;
    bool vdec_active;
} OgmdSceneMetrics;

typedef struct OgmdSceneClassifier {
    int state;             // 0 hidden/title/movie, 1 map/menu, 2 3D battle
    uint64_t prev_draws;   // total_draws on the previous flip
    int candidate_state;
    int candidate_frames;
    uint64_t flips;
    uint32_t last_draws;
    uint32_t last_depth_draws;
    uint32_t last_mrt_draws;
    uint32_t last_battle_ps_draws;
    bool last_vdec;
} OgmdSceneClassifier;

void ogmd_scene_init(OgmdSceneClassifier *c);

// Step the state machine with one flip.  Returns the current state and sets
// *changed when a transition was committed on this flip.
int ogmd_scene_flip(OgmdSceneClassifier *c, const OgmdSceneMetrics *m, bool *changed);

// "Video decoder is active": true for 1200 ms after the last decoded picture,
// the same window as ps4_h264_is_video_active() on Android.
bool ogmd_scene_vdec_active(int64_t now_ms, int64_t last_decoded_ms);
enum { OGMD_SCENE_VDEC_WINDOW_MS = 1200 };

#ifdef __cplusplus
}
#endif

#endif // OGMD_SCENE_H
