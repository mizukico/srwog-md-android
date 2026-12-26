// SPDX-License-Identifier: GPL-2.0-or-later
//
// iOS port of the Android M6 calibrated scene classifier.  See ogmd_scene.h.
#include "ogmd_scene.h"

#include <string.h>

void ogmd_scene_init(OgmdSceneClassifier *c) {
    if (!c) return;
    memset(c, 0, sizeof(*c));
}

bool ogmd_scene_vdec_active(int64_t now_ms, int64_t last_decoded_ms) {
    if (last_decoded_ms <= 0) return false;
    return (now_ms - last_decoded_ms) < OGMD_SCENE_VDEC_WINDOW_MS;
}

int ogmd_scene_flip(OgmdSceneClassifier *c, const OgmdSceneMetrics *m, bool *changed) {
    if (changed) *changed = false;
    if (!c || !m) return c ? c->state : 0;

    const uint64_t frame_draws =
        (m->total_draws >= c->prev_draws) ? (m->total_draws - c->prev_draws) : 0;
    c->prev_draws = m->total_draws;
    c->flips++;
    c->last_draws = (uint32_t)(frame_draws > 0xffffffffu ? 0xffffffffu : frame_draws);
    c->last_depth_draws = m->depth_draws;
    c->last_mrt_draws = m->mrt_draws;
    c->last_battle_ps_draws = m->battle_ps_draws;
    c->last_vdec = m->vdec_active ? 1 : 0;

    const bool vdec = m->vdec_active;
    const int cur = c->state;
    const bool battle_enter =
        m->depth_draws >= OGMD_SCENE_ENTER_DEPTH &&
        m->mrt_draws >= OGMD_SCENE_ENTER_MRT &&
        (m->battle_ps_draws >= OGMD_SCENE_ENTER_BPS ||
         m->depth_draws >= OGMD_SCENE_ENTER_DEPTH_ALONE || frame_draws >= OGMD_SCENE_ENTER_DRAWS);
    const bool battle_stay =
        m->depth_draws >= OGMD_SCENE_STAY_DEPTH && m->mrt_draws >= OGMD_SCENE_STAY_MRT &&
        (m->battle_ps_draws >= OGMD_SCENE_STAY_BPS ||
         m->depth_draws >= OGMD_SCENE_STAY_DEPTH_ALONE || frame_draws >= OGMD_SCENE_STAY_DRAWS);

    int raw;
    if (vdec || frame_draws < OGMD_SCENE_DRAW_FLOOR) {
        raw = 0;
    } else if (cur == 2) {
        raw = battle_stay ? 2 : 1;
    } else {
        raw = battle_enter ? 2 : 1;
    }

    if (raw == cur) {
        c->candidate_frames = 0;
    } else if (raw == c->candidate_state) {
        c->candidate_frames++;
        const int need = (raw == 0 && vdec) ? OGMD_SCENE_NEED_VDEC_OFF
                         : (raw == 0)        ? OGMD_SCENE_NEED_TO_HIDDEN
                         : (cur == 0)        ? OGMD_SCENE_NEED_FROM_HIDDEN
                         : (raw == 2)        ? OGMD_SCENE_NEED_TO_BATTLE
                                             : OGMD_SCENE_NEED_TO_MAP;
        if (c->candidate_frames >= need) {
            c->state = raw;
            c->candidate_frames = 0;
            if (changed) *changed = true;
        }
    } else {
        c->candidate_state = raw;
        c->candidate_frames = 1;
    }
    return c->state;
}
