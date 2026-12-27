// SPDX-License-Identifier: GPL-2.0-or-later
// Host test for the W3172 render-skip POC policy (default off, alternation, dependency guards).
#include "../pkg/runtime/modules/libSceGnmDriver/ps4_gnm_render_skip.h"

#include <cstdio>
#include <map>
#include <string>
#include <vector>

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
    CHECK(!ps4_gnm_render_skip_env_enabled(nullptr));
    CHECK(!ps4_gnm_render_skip_env_enabled(""));
    CHECK(!ps4_gnm_render_skip_env_enabled("0"));
    CHECK(!ps4_gnm_render_skip_env_enabled("on"));
    CHECK(!ps4_gnm_render_skip_env_enabled("true"));
    CHECK(!ps4_gnm_render_skip_env_enabled("off"));
    CHECK(!ps4_gnm_render_skip_env_enabled("false"));
    CHECK(!ps4_gnm_render_skip_env_enabled("01"));
    CHECK(!ps4_gnm_render_skip_env_enabled("00"));
    CHECK(!ps4_gnm_render_skip_env_enabled("2"));
    CHECK(!ps4_gnm_render_skip_env_enabled("0 "));
    CHECK(!ps4_gnm_render_skip_env_enabled(" 1"));
    CHECK(!ps4_gnm_render_skip_env_enabled("1 "));

    // B2 model: a suspended active stream keeps ITS skip flag. A newer submit queued while it
    // is suspended (or later) has its own flag; it must not leak into the old stream's draws.
    {
        struct Stream {
            bool active = false, skip_draws = false, waiting = false;
            bool pending = false, pending_skip = false;
            void submit(bool skip) {
                if (active || pending) {
                    pending = true;
                    pending_skip = skip;
                } else {
                    active = true;
                    skip_draws = skip;
                    waiting = false;
                }
            }
            bool draw_skips() const { return active && skip_draws; }
            void suspend() { waiting = true; }
            void resume_ready() { waiting = false; }
            void finish() {
                active = false;
                skip_draws = false;
                waiting = false;
                if (pending) {
                    pending = false;
                    active = true;
                    skip_draws = pending_skip;
                    waiting = false;
                }
            }
        } stream;
        stream.submit(false);
        stream.suspend();
        stream.submit(true); // new skip frame queued while old non-skip stream waits
        stream.resume_ready();
        CHECK(stream.active && !stream.waiting && !stream.draw_skips());
        stream.finish();
        CHECK(stream.active && stream.draw_skips()); // the new frame gets its own skip
        stream.suspend();
        stream.resume_ready();
        CHECK(stream.draw_skips()); // watchdog resume keeps the same stream's flag

        Stream stream2;
        stream2.submit(true); // old skipped stream
        stream2.suspend();
        stream2.submit(false); // newer full-render frame queued
        stream2.resume_ready();
        CHECK(stream2.draw_skips());
        stream2.finish();
        CHECK(stream2.active && !stream2.draw_skips());
    }

    // B3 model: skipped flips go through the same CompleteFlip sequence as normal presents.
    // A skip that is ready first must wait for an earlier normal flip; normal->skip->normal
    // completes in submission order regardless of which callbacks become ready first.
    {
        struct FlipOrder {
            uint64_t next = 0, done = 0;
            std::map<uint64_t, std::string> ready;
            std::vector<std::string> order;
            uint64_t begin() { return next++; }
            void complete(uint64_t seq, const char* name) {
                ready[seq] = name;
                while (ready.count(done)) {
                    order.push_back(ready[done]);
                    ready.erase(done);
                    ++done;
                }
            }
        } flips;
        const uint64_t normal0 = flips.begin();
        const uint64_t skip1 = flips.begin();
        flips.complete(skip1, "skip1");
        CHECK(flips.order.empty()); // skip must not overtake normal0
        flips.complete(normal0, "normal0");
        CHECK(flips.order == std::vector<std::string>({"normal0", "skip1"}));

        FlipOrder flips2;
        const uint64_t n0 = flips2.begin();
        const uint64_t s1 = flips2.begin();
        const uint64_t n2 = flips2.begin();
        flips2.complete(n2, "normal2");
        flips2.complete(s1, "skip1");
        CHECK(flips2.order.empty()); // neither can overtake n0
        flips2.complete(n0, "normal0");
        CHECK(flips2.order == std::vector<std::string>({"normal0", "skip1", "normal2"}));
    }

    if (failures) {
        std::printf("gnm_render_skip_test: %d checks, %d FAILED\n", checks, failures);
        return 1;
    }
    std::printf("gnm_render_skip_test: %d checks, all passed\n", checks);
    return 0;
}
