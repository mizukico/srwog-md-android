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

    // W3183 B3 model: normal Present and SkipPresent have the same two stages as the renderer.
    // Stage 1 is the GfxSubmit marker on the CP/watchdog thread. Normal Present's marker calls
    // on_reached and only DEFERS its run to the encoder FIFO; it has not taken a sequence number
    // yet. SkipPresent's marker must do the same: a manual begin() at the marker hid the async
    // bug that let a skip overtake an earlier normal Present that was still queued.
    //
    // Stage 2 is the encoder job, under the encoder's serialization: normal Present takes its
    // sequence at PresentImpl and normally publishes CompleteFlip later (AfterGpu); a skipped
    // flip takes its sequence and publishes CompleteFlip in the same job. Enqueued normal jobs
    // always run before a later skip job because they share the single encoder FIFO.
    {
        struct FlipOrder {
            struct Job {
                std::string name;
                bool skip;
                bool gpu_pending;
            };
            bool async = true;
            uint64_t next = 0, done = 0;
            std::map<uint64_t, std::string> ready;
            std::map<std::string, uint64_t> gpu_pending;
            std::vector<std::string> order, reached;
            std::vector<Job> encoder;
            size_t worker_pos = 0;

            void complete(uint64_t seq, const std::string& name) {
                ready[seq] = name;
                while (ready.count(done)) {
                    order.push_back(ready[done]);
                    ready.erase(done);
                    ++done;
                }
            }
            void run_job(const Job& j) {
                const uint64_t seq = next++; // PresentImpl / SkipPresent's encoder job only
                if (j.skip || !j.gpu_pending) complete(seq, j.name);
                else gpu_pending[j.name] = seq;
            }
            // GfxSubmit marker for a normal Present: reached now; run deferred in async mode.
            void normal_marker(const std::string& name) {
                reached.push_back(name);
                if (async) encoder.push_back(Job{name, false, true});
                else run_job(Job{name, false, true});
            }
            // GfxSubmit marker for a skipped Present: reached now; only the encoder job takes a
            // sequence and calls CompleteFlip. No g_flip_next++ here.
            void skip_marker(const std::string& name) {
                reached.push_back(name);
                if (async) encoder.push_back(Job{name, true, false});
                else run_job(Job{name, true, false});
            }
            bool worker_step() {
                if (worker_pos >= encoder.size()) return false;
                run_job(encoder[worker_pos++]);
                return true;
            }
            void gpu_finish(const std::string& name) {
                auto it = gpu_pending.find(name);
                if (it == gpu_pending.end()) return;
                const uint64_t seq = it->second;
                gpu_pending.erase(it);
                complete(seq, name);
            }
        };

        // The reported B3 race: normal Present is already in the encoder FIFO, but the worker
        // has not run it (and therefore has not taken g_flip_next) when the skip reaches its
        // marker. Neither marker may assign a sequence on the CP thread.
        FlipOrder f;
        f.normal_marker("normal0");
        CHECK(f.next == 0);
        CHECK(f.order.empty());
        f.skip_marker("skip1");
        CHECK(f.reached == std::vector<std::string>({"normal0", "skip1"}));
        CHECK(f.next == 0); // skip did not overtake the queued normal Present
        CHECK(f.order.empty());
        CHECK(f.worker_step()); // encoder runs normal0, reserves seq 0; GPU completion pending
        CHECK(f.next == 1);
        CHECK(f.order.empty());
        CHECK(f.worker_step()); // encoder runs skip1, reserves seq 1 and publishes CompleteFlip
        CHECK(f.next == 2);
        CHECK(f.order.empty()); // skip1's completion waits for normal0
        f.gpu_finish("normal0");
        CHECK(f.order == std::vector<std::string>({"normal0", "skip1"}));

        // normal -> skip -> normal: queued before the worker runs, with the GPU completions
        // arriving out of order. Sequences are assigned in encoder FIFO order and flips still
        // finish normal0 -> skip1 -> normal2.
        FlipOrder f2;
        f2.normal_marker("normal0");
        f2.skip_marker("skip1");
        f2.normal_marker("normal2");
        CHECK(f2.next == 0);
        CHECK(f2.worker_step() && f2.next == 1);
        CHECK(f2.worker_step() && f2.next == 2);
        CHECK(f2.worker_step() && f2.next == 3);
        CHECK(f2.order.empty());
        f2.gpu_finish("normal2");
        CHECK(f2.order.empty());
        f2.gpu_finish("normal0");
        CHECK(f2.order == std::vector<std::string>({"normal0", "skip1", "normal2"}));

        // PS4_GNM_SYNC_ENCODE / inline mode: both markers run in order on the CP thread under
        // the same encoder lock. A skipped flip still waits for the earlier normal completion.
        FlipOrder fi;
        fi.async = false;
        fi.normal_marker("inline-normal0");
        CHECK(fi.next == 1);
        fi.skip_marker("inline-skip1");
        CHECK(fi.next == 2);
        CHECK(fi.order.empty());
        fi.gpu_finish("inline-normal0");
        CHECK(fi.order == std::vector<std::string>({"inline-normal0", "inline-skip1"}));

        // No earlier normal flip: a skipped flip may complete its own sequence immediately.
        FlipOrder fs;
        fs.skip_marker("only-skip0");
        CHECK(fs.worker_step());
        CHECK(fs.next == 1);
        CHECK(fs.order == std::vector<std::string>({"only-skip0"}));
    }

    if (failures) {
        std::printf("gnm_render_skip_test: %d checks, %d FAILED\n", checks, failures);
        return 1;
    }
    std::printf("gnm_render_skip_test: %d checks, all passed\n", checks);
    return 0;
}
