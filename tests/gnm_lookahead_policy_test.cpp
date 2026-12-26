// Host-only test of the production pass-lookahead environment policy (W3117).
//
// Build: clang++ -std=c++17 -O2 -Wall -Wextra tests/gnm_lookahead_policy_test.cpp -o lookahead_policy_test
#include "../pkg/runtime/modules/libSceGnmDriver/ps4_gnm_lookahead_policy.h"

#include <cstdio>

using ps4gnm::PassLookaheadEnabledByEnv;

static int failures = 0;
#define CHECK(expr) do { if (!(expr)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)

int main() {
    // Default: neither variable set -> pass lookahead is OFF (W3117 mitigation).
    CHECK(!PassLookaheadEnabledByEnv(nullptr, nullptr));

    // PASS_LOOKAHEAD only: explicit truthy values opt in; absent/empty/exactly "0" stay off.
    CHECK(!PassLookaheadEnabledByEnv("", nullptr));
    CHECK(!PassLookaheadEnabledByEnv("0", nullptr));
    CHECK(PassLookaheadEnabledByEnv("1", nullptr));
    CHECK(PassLookaheadEnabledByEnv("true", nullptr));
    CHECK(PassLookaheadEnabledByEnv("yes", nullptr));
    CHECK(PassLookaheadEnabledByEnv("00", nullptr)); // policy: any non-empty value other than "0"

    // NO_PASS_LOOKAHEAD is a presence-only kill switch, even if it is set to "0" or empty.
    CHECK(!PassLookaheadEnabledByEnv("1", "1"));
    CHECK(!PassLookaheadEnabledByEnv("1", "0"));
    CHECK(!PassLookaheadEnabledByEnv("1", ""));
    CHECK(!PassLookaheadEnabledByEnv(nullptr, "1"));
    CHECK(!PassLookaheadEnabledByEnv("0", "0"));

    // Repeated calls are deterministic (the draw path caches one static bool per process,
    // so the policy itself must not carry state).
    for (int i = 0; i < 4; ++i) {
        CHECK(!PassLookaheadEnabledByEnv(nullptr, nullptr));
        CHECK(PassLookaheadEnabledByEnv("1", nullptr));
        CHECK(!PassLookaheadEnabledByEnv("1", "1"));
    }

    if (failures) {
        std::printf("%d FAILURE(S)\n", failures);
        return 1;
    }
    std::printf("ALL PASS: default off, PASS_LOOKAHEAD opt-in, NO_PASS_LOOKAHEAD wins\n");
    return 0;
}
