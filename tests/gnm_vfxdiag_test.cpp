// Host-only test of the W3228 first-hit witness ledger and log formatters.
// Pure C++17: no Metal, no Objective-C++, no game data.  Build:
//   clang++ -std=c++17 -O2 -Wall -Wextra -Werror tests/gnm_vfxdiag_test.cpp -o vfxdiag_test
#ifdef _WIN32
#define _CRT_SECURE_NO_WARNINGS 1 // the MSVC CRT deprecates getenv/_putenv_s for the host build only
#endif
#include "../pkg/runtime/modules/libSceGnmDriver/ps4_gnm_vfxdiag.h"

#include <cstdio>
#include <cstring>

using namespace ps4gnm_vfxdiag;

static int failures = 0;
static int checks = 0;
#define CHECK(expr) do { ++checks; if (!(expr)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)

static void SetEnv(const char* value) {
#ifdef _WIN32
    _putenv_s("PS4_GNM_VFXDIAG", value ? value : "");
#else
    if (value) setenv("PS4_GNM_VFXDIAG", value, 1);
    else unsetenv("PS4_GNM_VFXDIAG");
#endif
}

static bool Contains(const char* haystack, const char* needle) { return std::strstr(haystack, needle) != nullptr; }

int main() {
    // ---- Environment switch: default ON, only exact "0" disables -------------------------
    SetEnv(nullptr);
    CHECK(EnvEnabled());
    SetEnv("1");
    CHECK(EnvEnabled());
    SetEnv("");
    CHECK(EnvEnabled());
    SetEnv("0");
    CHECK(!EnvEnabled());
    SetEnv("off");
    CHECK(EnvEnabled());
    SetEnv("00");
    CHECK(EnvEnabled());
    SetEnv(nullptr);
    CHECK(EnvEnabled());

    // ---- Ledger: first hit per (kind, address, a, b); duplicates only count ---------------
    {
        Ledger l;
        CHECK(l.Count(ColorView) == 0);
        CHECK(l.Admit(ColorView, 0x1000, 11, 22));
        CHECK(!l.Admit(ColorView, 0x1000, 11, 22));
        CHECK(l.Count(ColorView) == 2);
        CHECK(l.Admitted(ColorView) == 1);
        CHECK(l.Suppressed(ColorView) == 0);
        // A different address, signature or kind is a new key.
        CHECK(l.Admit(ColorView, 0x2000, 11, 22));
        CHECK(l.Admit(ColorView, 0x1000, 12, 22));
        CHECK(l.Admit(ColorView, 0x1000, 11, 23));
        CHECK(l.Admit(ColorCopy, 0x1000, 11, 22));
        CHECK(l.Admit(DepthCompanion, 0x1000, 11, 22));
        CHECK(l.Count(ColorView) == 5);
        CHECK(l.Admitted(ColorView) == 4);
        CHECK(l.Admitted(ColorCopy) == 1);
        CHECK(l.Admitted(DepthCompanion) == 1);
    }

    // ---- Ledger: a hard per-kind cap; later new keys are counted as suppressed -----------
    {
        uint32_t caps[KindCount];
        for (uint32_t i = 0; i < KindCount; ++i) caps[i] = 1;
        Ledger l(caps);
        CHECK(l.Admit(MipChain, 0x10, 1, 1));
        CHECK(!l.Admit(MipChain, 0x20, 1, 1)); // new key, cap reached
        CHECK(!l.Admit(MipChain, 0x20, 1, 1)); // duplicate: not suppressed again
        CHECK(l.Count(MipChain) == 3);
        CHECK(l.Admitted(MipChain) == 1);
        CHECK(l.Suppressed(MipChain) == 1);
        CHECK(l.Admit(BlindLookup, 0x10, 1, 1)); // the cap is per kind
        CHECK(l.Suppressed(BlindLookup) == 0);
        CHECK(!l.Admit(KindCount, 0x30, 1, 1)); // out-of-range kind is ignored
    }

    // ---- Exact [gnm-vfx] color line with draw-site context -------------------------------
    {
        ColorAliasInfo c;
        c.address = 0x123456780000ull;
        c.mode = 1; // copy
        c.width = 1024;
        c.height = 512;
        c.depth = 1;
        c.layers = 1;
        c.samples = 1;
        c.levels = 5;
        c.base_level = 0;
        c.view_levels = 2;
        c.dfmt = 35;
        c.nfmt = 0;
        c.tile = 13;
        c.pitch = 1024;
        c.pow2 = 0;
        c.alt = 0;
        c.bank = 0;
        c.bytes = 2097152;
        c.target_width = 1024;
        c.target_height = 1024;
        c.target_mtl_format = 80;
        c.target_tile = 13;
        c.target_pitch = 1024;
        c.target_samples = 1;
        c.target_bytes = 4194304;
        c.target_order = 17;
        c.target_gen = 3;
        c.entries = 2;
        c.age_ms = 42;
        Site s;
        s.present = 1203;
        s.submit = 455;
        s.active = 1;
        s.stage = 1; // PS
        s.shader = 0xabc;
        s.vs = 0x111;
        s.ps = 0x222;
        s.rt0 = 0x333;
        s.rt_w = 2560;
        s.rt_h = 1440;
        s.vp_x = 0;
        s.vp_y = 1440;
        s.vp_w = 2560;
        s.vp_h = -1440;
        s.sc_x = 0;
        s.sc_y = 0;
        s.sc_w = 2560;
        s.sc_h = 1440;
        char line[1024];
        int n = FormatColorAlias(line, sizeof line, c, s);
        CHECK(n > 0);
        CHECK(n == (int)std::strlen(line));
        const char* expected =
            "[gnm-vfx] color mode=copy addr=0x123456780000 t#=1024x512 f=35/0 tile=13 pitch=1024 "
            "pow2=0 alt=0 bank=0 s=1 levels=5 lvl=0+2 bytes=2097152 target=1024x1024 mtl=80 tile=13 "
            "pitch=1024 s=1 bytes=4194304 order=17 gen=3 entries=2 age_ms=42 present=1203 submit=455 "
            "stage=PS shader=0xabc vs=0x111 ps=0x222 rt0=0x333 2560x1440 vp=0,1440,2560x-1440 "
            "sc=0,0,2560x1440";
        if (std::strcmp(line, expected) != 0) {
            std::printf("unexpected color line:\n  got: %s\n  exp: %s\n", line, expected);
            ++failures;
        }
        ++checks;

        // An inactive site prints present/submit and site=none, never zeroed fake geometry.
        Site none;
        none.present = 9;
        none.submit = 4;
        n = FormatColorAlias(line, sizeof line, c, none);
        CHECK(n > 0);
        CHECK(Contains(line, " present=9 submit=4 site=none"));
        CHECK(!Contains(line, "stage="));

        // The other modes use their own names.
        c.mode = 2;
        FormatColorAlias(line, sizeof line, c, none);
        CHECK(Contains(line, " mode=copy+prefix "));
        c.mode = 3;
        FormatColorAlias(line, sizeof line, c, none);
        CHECK(Contains(line, " mode=volume "));
    }

    // ---- Non-color witness formatting ----------------------------------------------------
    {
        Site s;
        s.present = 12;
        s.submit = 3;
        s.active = 1;
        s.stage = 1;
        s.shader = 0x777;
        s.rt0 = 0x888;
        s.rt_w = 2560;
        s.rt_h = 1440;
        s.vp_w = 2560;
        s.vp_h = 1440;
        s.sc_w = 2560;
        s.sc_h = 1440;
        char line[1024];
        int n = FormatNote(line, sizeof line, DepthCompanion, 0xabc000,
                           "t#=512x512 f=35/0 tile=13 pitch=512 depth=512x512 mtlfmt=260 s=1", s);
        CHECK(n > 0);
        CHECK(Contains(line, "[gnm-vfx] depth-companion addr=0xabc000 t#=512x512"));
        CHECK(Contains(line, "stage=PS shader=0x777 vs=0x0 ps=0x0 rt0=0x888 2560x1440"));
        n = FormatNote(line, sizeof line, MipChain, 0xdef000, "levels=5 volume=0", s);
        CHECK(n > 0);
        CHECK(Contains(line, "[gnm-vfx] mip-chain addr=0xdef000 levels=5 volume=0"));
        n = FormatNote(line, sizeof line, BlindLookup, 0x123000, "site=eqaa-source target=256x256 mtl=80", s);
        CHECK(n > 0);
        CHECK(Contains(line, "[gnm-vfx] blind addr=0x123000 site=eqaa-source"));
        n = FormatNote(line, sizeof line, BufferHazard, 0x1000,
                       "buffer=vbo size=64 hit=0x2000+64 epoch=3 present=7 submit=2", Site{});
        CHECK(n > 0);
        CHECK(Contains(line, " present=0 submit=0 site=none"));
    }

    // ---- Periodic summary (lifetime occurrences, suppressed total) -----------------------
    {
        Ledger l;
        CHECK(l.Admit(ColorView, 0x1, 0, 0));
        CHECK(!l.Admit(ColorView, 0x1, 0, 0));
        CHECK(l.Admit(ColorCopy, 0x2, 0, 0));
        CHECK(l.Admit(DepthCompanion, 0x3, 0, 0));
        CHECK(!l.Admit(DepthCompanion, 0x3, 0, 0));
        CHECK(l.Admit(BlindLookup, 0x4, 0, 0));
        char line[1024];
        int n = FormatSummary(line, sizeof line, l, 77);
        CHECK(n > 0);
        const char* expected =
            "[gnm-vfx] summary present=77 color-view=2 color-copy=1 color-prefix=0 color-volume=0 "
            "depth-companion=2 stencil-plane=0 mip-chain=0 storage-reuse=0 blind=1 buffer-hazard=0 "
            "suppressed=0";
        if (std::strcmp(line, expected) != 0) {
            std::printf("unexpected summary line:\n  got: %s\n  exp: %s\n", line, expected);
            ++failures;
        }
        ++checks;
    }

    std::printf("gnm_vfxdiag_test: %d checks, %s\n", checks, failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
