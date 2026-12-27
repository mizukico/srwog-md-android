// SPDX-License-Identifier: GPL-2.0-or-later
// Host test for the W3172 render-skip POC policy (default off, alternation, dependency guards).
#include "../pkg/runtime/modules/libSceGnmDriver/ps4_gnm_render_skip.h"

#include <cstdio>

static int checks = 0;
static int failures = 0;
#define CHECK(cond) do { ++checks; if (!(cond)) { ++failures; std::printf("FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

int main() {
    using P = ps4_gnm_render_skip_poc;
    P p;
    ps4_gnm_render_skip_init(&p, false, false);
    CHECK(!p.enabled && !p.have_rendered && !p.skip_next);
    CHECK(!ps4_gnm_render_skip_wants_skip(&p, false, false, false, true)); // default off

    // Enabled: first frame must render; then alternate skip/render.
    ps4_gnm_render_skip_init(&p, true, false);
    CHECK(!ps4_gnm_render_skip_wants_skip(&p, false, false, false, true)); // no previous frame
    ps4_gnm_render_skip_note_rendered(&p);
    CHECK(ps4_gnm_render_skip_wants_skip(&p, false, false, false, true));
    ps4_gnm_render_skip_note_skipped(&p);
    CHECK(!ps4_gnm_render_skip_wants_skip(&p, false, false, false, true)); // alternate render
    ps4_gnm_render_skip_note_rendered(&p);
    CHECK(ps4_gnm_render_skip_wants_skip(&p, false, false, false, true));

    // Dependency/diagnostic guards.
    CHECK(!ps4_gnm_render_skip_wants_skip(&p, /*diag=*/true, false, false, true));
    CHECK(!ps4_gnm_render_skip_wants_skip(&p, false, /*compute=*/true, false, true));
    CHECK(!ps4_gnm_render_skip_wants_skip(&p, false, false, /*dma=*/true, true));
    CHECK(!ps4_gnm_render_skip_wants_skip(&p, false, false, false, /*draw=*/false));

    // ALLOW_COMPUTE only relaxes that guard; dma/diag/no-draw still force a render.
    ps4_gnm_render_skip_init(&p, true, true);
    ps4_gnm_render_skip_note_rendered(&p);
    CHECK(ps4_gnm_render_skip_wants_skip(&p, false, true, false, true));
    CHECK(!ps4_gnm_render_skip_wants_skip(&p, true, true, false, true));
    CHECK(!ps4_gnm_render_skip_wants_skip(&p, false, true, true, true));
    CHECK(!ps4_gnm_render_skip_wants_skip(&p, false, true, false, false));

    // A refused attempt followed by a rendered frame is retried on the next frame.
    ps4_gnm_render_skip_init(&p, true, false);
    ps4_gnm_render_skip_note_rendered(&p);
    CHECK(!ps4_gnm_render_skip_wants_skip(&p, false, true, false, true));
    ps4_gnm_render_skip_note_rendered(&p);
    CHECK(ps4_gnm_render_skip_wants_skip(&p, false, false, false, true));
    ps4_gnm_render_skip_note_skipped(&p);
    CHECK(!ps4_gnm_render_skip_wants_skip(&p, false, false, false, true));

    CHECK(ps4_gnm_render_skip_env_enabled("1"));
    CHECK(ps4_gnm_render_skip_env_enabled("on"));
    CHECK(!ps4_gnm_render_skip_env_enabled(nullptr));
    CHECK(!ps4_gnm_render_skip_env_enabled(""));
    CHECK(!ps4_gnm_render_skip_env_enabled("0"));

    if (failures) {
        std::printf("gnm_render_skip_test: %d checks, %d FAILED\n", checks, failures);
        return 1;
    }
    std::printf("gnm_render_skip_test: %d checks, all passed\n", checks);
    return 0;
}
