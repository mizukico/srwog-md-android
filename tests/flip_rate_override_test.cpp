// SPDX-License-Identifier: GPL-2.0-or-later
// Host test for the W3179/W3180 runtime guest-flip-rate override policy.
#include "../pkg/runtime/modules/libSceVideoOut/ps4_flip_rate_override.h"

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

    if (failures) {
        std::printf("flip_rate_override_test: %d checks, %d FAILED\n", checks, failures);
        return 1;
    }
    std::printf("flip_rate_override_test: %d checks, all passed\n", checks);
    return 0;
}
