// SPDX-License-Identifier: GPL-2.0-or-later
// Host test for the W3179/W3180 runtime guest-flip-rate override policy.
#include "../pkg/runtime/modules/libSceVideoOut/ps4_flip_rate_override.h"
#include "../pkg/runtime/modules/libSceVideoOut/ps4_present_limit.h"

#include <cstdio>

static int checks = 0, failures = 0;
#define CHECK(cond) do { ++checks; if (!(cond)) { ++failures; std::printf("FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

int main() {
    CHECK(ps4_flip_rate_override_parse("0") == 0);
    CHECK(ps4_flip_rate_override_parse("1") == 1);
    CHECK(ps4_flip_rate_override_parse("2") == 2);
    CHECK(ps4_flip_rate_override_parse(nullptr) == PS4_FLIP_RATE_NO_OVERRIDE);
    CHECK(ps4_flip_rate_override_parse("") == PS4_FLIP_RATE_NO_OVERRIDE);
    CHECK(ps4_flip_rate_override_parse("3") == PS4_FLIP_RATE_NO_OVERRIDE);
    CHECK(ps4_flip_rate_override_parse("-1") == PS4_FLIP_RATE_NO_OVERRIDE);
    CHECK(ps4_flip_rate_override_parse("01") == PS4_FLIP_RATE_NO_OVERRIDE);
    CHECK(ps4_flip_rate_override_parse("2x") == PS4_FLIP_RATE_NO_OVERRIDE);
    CHECK(ps4_flip_rate_override_parse("on") == PS4_FLIP_RATE_NO_OVERRIDE);
    CHECK(ps4_flip_rate_override_parse(" 1") == PS4_FLIP_RATE_NO_OVERRIDE);
    CHECK(ps4_flip_rate_override_parse("1 ") == PS4_FLIP_RATE_NO_OVERRIDE);

    // Default/no override follows the guest value.
    CHECK(ps4_flip_rate_effective(0, PS4_FLIP_RATE_NO_OVERRIDE) == 0);
    CHECK(ps4_flip_rate_effective(2, PS4_FLIP_RATE_NO_OVERRIDE) == 2);
    // Override wins, including 0 (force 60Hz) and when the guest later stores 0.
    CHECK(ps4_flip_rate_effective(0, 1) == 1);
    CHECK(ps4_flip_rate_effective(0, 2) == 2);
    CHECK(ps4_flip_rate_effective(2, 0) == 0);
    int guest = 1;
    const int override_rate = 1;
    guest = 0; // sceVideoOutSetFlipRate(0) while the override is active
    CHECK(ps4_flip_rate_effective(guest, override_rate) == 1);
    // Invalid override values are ignored and fall back to the guest value.
    CHECK(ps4_flip_rate_effective(0, 3) == 0);
    CHECK(ps4_flip_rate_effective(2, -2) == 2);

    // W3203: wheel / persisted "moon_present_limit_fps" -> flip-rate override mapping.
    CHECK(ps4_runtime_limit_valid(0) && ps4_runtime_limit_valid(30) && ps4_runtime_limit_valid(60));
    CHECK(!ps4_runtime_limit_valid(20) && !ps4_runtime_limit_valid(45) &&
          !ps4_runtime_limit_valid(-1) && !ps4_runtime_limit_valid(120));
    CHECK(ps4_runtime_limit_override_for_fps(0) == PS4_FLIP_RATE_NO_OVERRIDE);
    CHECK(ps4_runtime_limit_override_for_fps(60) == 0);
    CHECK(ps4_runtime_limit_override_for_fps(30) == 1);
    CHECK(ps4_runtime_limit_override_for_fps(45) == PS4_FLIP_RATE_NO_OVERRIDE);
    CHECK(ps4_runtime_limit_override_for_fps(20) == PS4_FLIP_RATE_NO_OVERRIDE);
    CHECK(ps4_runtime_limit_fps_for_override(0) == 60);
    CHECK(ps4_runtime_limit_fps_for_override(1) == 30);
    CHECK(ps4_runtime_limit_fps_for_override(PS4_FLIP_RATE_NO_OVERRIDE) == 0);
    CHECK(ps4_runtime_limit_fps_for_override(2) == 0); // diagnostic 20 Hz degrades to "original"
    CHECK(ps4_runtime_limit_fps_for_override(-2) == 0);
    CHECK(ps4_runtime_limit_fps_for_override(3) == 0);
    // Round trip every persisted/UI value.
    const int fps_values[] = {0, 30, 60};
    for (int fps : fps_values) {
        const int override_rate = ps4_runtime_limit_override_for_fps(fps);
        CHECK(ps4_runtime_limit_fps_for_override(override_rate) == fps);
    }
    // Original keeps the guest rate; 60 forces 60Hz even if the guest asks 30Hz.
    CHECK(ps4_flip_rate_effective(0, ps4_runtime_limit_override_for_fps(0)) == 0);
    CHECK(ps4_flip_rate_effective(1, ps4_runtime_limit_override_for_fps(20)) == 1);
    CHECK(ps4_flip_rate_effective(0, ps4_runtime_limit_override_for_fps(60)) == 0);
    CHECK(ps4_flip_rate_effective(1, ps4_runtime_limit_override_for_fps(60)) == 0);
    CHECK(ps4_flip_rate_effective(0, ps4_runtime_limit_override_for_fps(30)) == 1);
    CHECK(ps4_flip_rate_effective(2, ps4_runtime_limit_override_for_fps(30)) == 1);
    // Full table: original follows guest 0/1/2; 60 always forces 0; 30 always forces 1.
    const int guest_rates[] = {0, 1, 2};
    for (int guest : guest_rates) {
        CHECK(ps4_flip_rate_effective(guest, ps4_runtime_limit_override_for_fps(0)) == guest);
        CHECK(ps4_flip_rate_effective(guest, ps4_runtime_limit_override_for_fps(60)) == 0);
        CHECK(ps4_flip_rate_effective(guest, ps4_runtime_limit_override_for_fps(30)) == 1);
    }

    // W3203: startup precedence (valid diagnostic env wins; no env uses persisted fps).
    bool env_used = true;
    CHECK(ps4_runtime_limit_resolve_override(60, PS4_FLIP_RATE_NO_OVERRIDE, &env_used) == 0 && !env_used);
    CHECK(ps4_runtime_limit_resolve_override(30, PS4_FLIP_RATE_NO_OVERRIDE, &env_used) == 1 && !env_used);
    CHECK(ps4_runtime_limit_resolve_override(0, PS4_FLIP_RATE_NO_OVERRIDE, &env_used) ==
          PS4_FLIP_RATE_NO_OVERRIDE && !env_used);
    CHECK(ps4_runtime_limit_resolve_override(0, 0, &env_used) == 0 && env_used);
    CHECK(ps4_runtime_limit_resolve_override(0, 1, &env_used) == 1 && env_used);
    CHECK(ps4_runtime_limit_resolve_override(60, 2, &env_used) == 2 && env_used);
    CHECK(ps4_runtime_limit_resolve_override(30, 3, &env_used) == 1 && !env_used);
    CHECK(ps4_runtime_limit_resolve_override(30, -2, nullptr) == 1);
    CHECK(ps4_runtime_limit_resolve_override(45, PS4_FLIP_RATE_NO_OVERRIDE, nullptr) ==
          PS4_FLIP_RATE_NO_OVERRIDE);
    // After a wheel setter supersedes the env/default mapping, the new value alone decides.
    int wheel_override = ps4_runtime_limit_override_for_fps(30);
    CHECK(ps4_runtime_limit_fps_for_override(wheel_override) == 30);
    wheel_override = ps4_runtime_limit_override_for_fps(0);
    CHECK(wheel_override == PS4_FLIP_RATE_NO_OVERRIDE);

    // W3203: the legacy presentation-only policy may remain as an internal historical module,
    // but its default (0 = off) must admit every frame, and 30 must map to ONE flip-rate
    // override (not a second presentation cap composed with it).
    ps4_present_limit legacy;
    ps4_present_limit_init(&legacy, 0);
    bool legacy_default_admits_all = true;
    for (int i = 0; i < 120; ++i) {
        if (!ps4_present_limit_admit(&legacy, 1000000ull + (uint64_t)i * 16666666ull)) {
            legacy_default_admits_all = false;
            break;
        }
    }
    CHECK(legacy_default_admits_all);
    CHECK(ps4_runtime_limit_override_for_fps(30) == 1);
    CHECK(ps4_runtime_limit_fps_for_override(1) == 30); // exactly 30, never 15

    if (failures) {
        std::printf("flip_rate_override_test: %d checks, %d FAILED\n", checks, failures);
        return 1;
    }
    std::printf("flip_rate_override_test: %d checks, all passed\n", checks);
    return 0;
}
