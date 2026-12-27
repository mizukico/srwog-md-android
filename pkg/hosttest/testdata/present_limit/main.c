// SPDX-License-Identifier: GPL-2.0-or-later
//
// Deterministic host test of the presentation-only FPS cap (W3131, ps4_present_limit.h).
// No threads, GPU or real clock: frames arrive at a fixed input rate, the display has a fixed
// refresh grid, and an admitted frame reaches the next refresh at or after commit (0.7 ms).
// Run by pkg/hosttest/present_limit_test.go; the same file also builds on Windows with clang.
#include "../../../runtime/modules/libSceVideoOut/ps4_present_limit.h"

#include <math.h>
#include <stdio.h>

static int fails;
#define CHECK(cond, ...)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            ++fails;                                                                               \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                            \
            printf(__VA_ARGS__);                                                                   \
            printf("\n");                                                                          \
        }                                                                                          \
    } while (0)

static void test_parse_and_set(void) {
    CHECK(ps4_present_limit_valid(0) && ps4_present_limit_valid(30) && ps4_present_limit_valid(60),
          "only 0/30/60 are valid");
    CHECK(!ps4_present_limit_valid(45) && !ps4_present_limit_valid(15) && !ps4_present_limit_valid(-30) &&
              !ps4_present_limit_valid(120),
          "45 and other values must be rejected");
    CHECK(ps4_present_limit_parse("0") == 0, "parse 0");
    CHECK(ps4_present_limit_parse("30") == 30, "parse 30");
    CHECK(ps4_present_limit_parse("60") == 60, "parse 60");
    CHECK(ps4_present_limit_parse("45") == -1, "45 is not a limit");
    CHECK(ps4_present_limit_parse("") == -1 && ps4_present_limit_parse(NULL) == -1, "empty is invalid");
    CHECK(ps4_present_limit_parse("30x") == -1 && ps4_present_limit_parse("-1") == -1 &&
              ps4_present_limit_parse("120") == -1,
          "garbage/out of range is invalid");
    CHECK(ps4_present_limit_period_ns(30) == 33333333ull, "30 fps period");
    CHECK(ps4_present_limit_period_ns(60) == 16666666ull, "60 fps period");

    ps4_present_limit p;
    ps4_present_limit_init(&p, 45);
    CHECK(p.fps == 0 && !p.has_next, "invalid init falls back to off");
    ps4_present_limit_init(&p, 30);
    const uint64_t t = 9000000000ull;
    CHECK(ps4_present_limit_admit(&p, t), "30: first frame");
    CHECK(!ps4_present_limit_admit(&p, t), "30: a second frame at the same time is dropped");
    CHECK(ps4_present_limit_set(&p, 45) == -1 && p.fps == 30, "invalid set rejects and keeps 30");
    CHECK(ps4_present_limit_set(&p, 60) == 0 && p.fps == 60 && !p.has_next, "change 30 -> 60 starts fresh");
    CHECK(ps4_present_limit_admit(&p, t), "60: a fresh grid admits the next frame at once");
    CHECK(ps4_present_limit_set(&p, 0) == 0 && p.fps == 0, "set off");
    for (int i = 0; i < 5; ++i) CHECK(ps4_present_limit_admit(&p, t + (uint64_t)i), "off admits all");
}

static void test_no_catch_up(void) {
    ps4_present_limit p;
    ps4_present_limit_init(&p, 30);
    const uint64_t t0 = 2000000000ull;
    CHECK(ps4_present_limit_admit(&p, t0), "first admitted");
    for (int i = 0; i < 1000; ++i) {
        CHECK(!ps4_present_limit_admit(&p, t0 + 1 * 1000000ull + (uint64_t)i * 10000ull),
              "steady frames before 33.33 ms are dropped (i=%d)", i);
    }
    // A stall of five seconds is not paid back in a burst: exactly one frame is admitted at the
    // late time, then the next full period must pass.
    const uint64_t late = t0 + 5ull * 1000000000ull;
    CHECK(ps4_present_limit_admit(&p, late), "first frame after a long stall");
    for (int i = 0; i < 10; ++i) CHECK(!ps4_present_limit_admit(&p, late), "no catch-up burst (i=%d)", i);
    CHECK(!ps4_present_limit_admit(&p, late + ps4_present_limit_period_ns(30) - PS4_PRESENT_LIMIT_SLACK_NS - 1),
          "one nanosecond before the slack window: dropped");
    CHECK(ps4_present_limit_admit(&p, late + ps4_present_limit_period_ns(30) - PS4_PRESENT_LIMIT_SLACK_NS),
          "at the slack edge: admitted");
    // Admission within the slack keeps the old 33.333 ms grid rather than shortening it.
    CHECK(p.next_ns == late + 2 * ps4_present_limit_period_ns(30), "grid kept: next=%llu",
          (unsigned long long)p.next_ns);
}

typedef struct {
    double shown_fps;
    double min_interval_ms;
    double max_interval_ms;
    int admitted, dropped, duplicate_slots, arrivals;
} SimResult;

// Frames arrive at input_hz; the limiter admits/drops each at its arrival time. An admitted
// frame is committed kEncodeS later and appears at the first fixed-refresh grid point at or
// after that commit. Calls with duplicate refresh slots are collapsed (display can only show
// one frame per refresh; the limiter itself should not create duplicates when on).
static SimResult simulate(double hz, double input_hz, int limit) {
    const double refresh = 1.0 / hz, phase = 0.37 / hz; // arbitrary sub-refresh phase
    const double encode_s = 0.0007, start = 0.113;
    const double t0 = 3.0, t1 = 13.0;
    const int n = (int)((t1 + 2.0 - start) * input_hz);
    ps4_present_limit p;
    ps4_present_limit_init(&p, limit);
    SimResult r = {0};
    r.arrivals = n;
    long last_slot = -1;
    int shown_window = 0;
    double min_ms = 1e9, max_ms = 0;
    for (int i = 0; i < n; ++i) {
        const double arrival = start + (double)i / input_hz;
        const uint64_t now_ns = (uint64_t)llround(arrival * 1e9);
        if (!ps4_present_limit_admit(&p, now_ns)) {
            ++r.dropped;
            continue;
        }
        ++r.admitted;
        const double ready = arrival + encode_s;
        const long slot = (long)llround(ceil((ready - phase) / refresh - 1e-9));
        if (slot < last_slot) {
            CHECK(false, "shown refresh went backwards (slot %ld < %ld)", slot, last_slot);
            continue;
        }
        if (slot == last_slot) {
            ++r.duplicate_slots;
            continue;
        }
        const double shown = phase + (double)slot * refresh;
        if (last_slot >= 0) {
            const double ms = (double)(slot - last_slot) * refresh * 1000.0;
            if (shown >= t0 && shown < t1) {
                if (ms < min_ms) min_ms = ms;
                if (ms > max_ms) max_ms = ms;
            }
        }
        if (shown >= t0 && shown < t1) ++shown_window;
        last_slot = slot;
    }
    r.shown_fps = shown_window / (t1 - t0);
    r.min_interval_ms = min_ms;
    r.max_interval_ms = max_ms;
    return r;
}

static void test_rates(void) {
    static const struct {
        double hz, input_hz;
        int limit;
    } cases[] = {
        {60, 60, 0},  {60, 60, 60},  {60, 60, 30},  {60, 30, 0},  {60, 30, 60},  {60, 30, 30},
        {60, 120, 0}, {60, 120, 60}, {60, 120, 30}, {120, 60, 0}, {120, 60, 60}, {120, 60, 30},
        {120, 120, 0}, {120, 120, 60}, {120, 120, 30}, {120, 30, 0}, {120, 30, 60}, {120, 30, 30},
        {60, 20, 0}, {60, 20, 60}, {60, 20, 30}, {120, 20, 0}, {120, 20, 60}, {120, 20, 30},
    };
    for (size_t k = 0; k < sizeof cases / sizeof cases[0]; ++k) {
        const double hz = cases[k].hz, input = cases[k].input_hz;
        const int limit = cases[k].limit;
        const double on_screen = hz < input ? hz : input;
        const double expected = limit && limit < on_screen ? limit : on_screen;
        const SimResult r = simulate(hz, input, limit);
        CHECK(r.admitted + r.dropped == r.arrivals, "%gHz in %g / cap %d: all frames accounted", hz, input, limit);
        CHECK(fabs(r.shown_fps - expected) <= 0.25, "%gHz in %g / cap %d: shown %.2f fps, want %.2f",
              hz, input, limit, r.shown_fps, expected);
        if (limit == 0) {
            CHECK(r.dropped == 0, "%gHz in %g / off: off must not drop (%d)", hz, input, r.dropped);
        } else {
            CHECK(r.duplicate_slots == 0, "%gHz in %g / cap %d: %d duplicate refresh slots", hz, input, limit,
                  r.duplicate_slots);
            CHECK(r.min_interval_ms >= 1000.0 / limit - 1.5, "%gHz in %g / cap %d: min interval %.3f ms < cap period",
                  hz, input, limit, r.min_interval_ms);
            CHECK(r.max_interval_ms <= 1000.0 / expected + 2.0,
                  "%gHz in %g / cap %d: max interval %.3f ms, expected spacing %.3f ms",
                  hz, input, limit, r.max_interval_ms, 1000.0 / expected);
        }
        printf("rate: display %3.0f Hz, input %3.0f fps, cap %2d -> shown %6.2f fps (want %6.2f), "
               "interval %.2f..%.2f ms, admitted %d, limit-dropped %d, duplicate slots %d\n",
               hz, input, limit, r.shown_fps, expected, r.min_interval_ms, r.max_interval_ms, r.admitted,
               r.dropped, r.duplicate_slots);
    }
}

// Bounded, non-blocking queue model of the presenter loop: between display refreshes the
// non-blocking producer fills at most 3 slots and then at most 3 held textures; further frames
// are counted as producer-side drops (as GNM's note_held_drop) and never wait. At each refresh
// the presenter drains what is pending, calling the limiter for every frame: it presents at
// most one (the cap is at least a refresh period) and drops the rest. This is the same order
// relationship as presenter_main / try_acquire_frame / hold_texture, without spelling out the
// Metal thread mechanics. The assertions are capacity bounds and "producer was never blocked".
static void test_queue_bounded(void) {
    static const struct {
        double hz, input_hz;
        int limit;
    } cases[] = {{60, 120, 30}, {120, 120, 30}, {60, 60, 30}, {60, 120, 0}, {120, 120, 60}};
    for (size_t k = 0; k < sizeof cases / sizeof cases[0]; ++k) {
        const double hz = cases[k].hz, input = cases[k].input_hz;
        const double refresh = 1.0 / hz, start = 0.113, end = 13.0;
        ps4_present_limit p;
        ps4_present_limit_init(&p, cases[k].limit);
        int pending = 0, held = 0, max_pending = 0, max_held = 0;
        int arrivals = 0, admitted = 0, limit_dropped = 0, producer_dropped = 0, shown = 0;
        double tick = start + 0.37 * refresh;
        int next_i = 0;
        while (start + (double)next_i / input < end) {
            const double a = start + (double)next_i / input;
            // drain every refresh tick at or before this arrival
            while (tick <= a) {
                while (pending > 0 || held > 0) {
                    if (pending > 0) --pending;
                    else --held;
                    if (ps4_present_limit_admit(&p, (uint64_t)llround(tick * 1e9))) {
                        ++admitted;
                        ++shown; // at this refresh; the next admitted frame needs a later tick
                    } else {
                        ++limit_dropped;
                    }
                }
                tick += refresh;
            }
            ++arrivals;
            if (pending < 3) ++pending;
            else if (held < 3) ++held;
            else ++producer_dropped; // note_held_drop: skipped, not blocked
            if (pending > max_pending) max_pending = pending;
            if (held > max_held) max_held = held;
            ++next_i;
        }
        CHECK(arrivals == next_i, "bounded queue saw every producer frame (%d/%d)", arrivals, next_i);
        CHECK(max_pending <= 3 && max_held <= 3, "bounded queue max pending=%d held=%d", max_pending, max_held);
        CHECK(arrivals == admitted + limit_dropped + producer_dropped + pending + held,
              "bounded queue accounted: %d = %d admitted + %d limit + %d producer drops + %d pending + %d held",
              arrivals, admitted, limit_dropped, producer_dropped, pending, held);
        const double fps = shown / (end - start);
        if (cases[k].limit) CHECK(fps <= cases[k].limit + 0.25, "bounded queue %gHz in %g cap %d: %.2f fps",
                                  hz, input, cases[k].limit, fps);
        printf("queue: display %3.0f Hz, input %3.0f fps, cap %2d -> max pending %d, max held %d, "
               "limit-dropped %d, producer-dropped %d, shown %.2f fps, producer never waited\n",
               hz, input, cases[k].limit, max_pending, max_held, limit_dropped, producer_dropped, fps);
    }
}

int main(void) {
    test_parse_and_set();
    test_no_catch_up();
    test_rates();
    test_queue_bounded();
    if (fails) {
        printf("%d FAILURE(S)\n", fails);
        return 1;
    }
    printf("ALL PASS: present limit 0/30/60, 60/120 Hz displays, input 20/30/60/120 fps, no catch-up, bounded queue\n");
    return 0;
}
