// SPDX-License-Identifier: GPL-2.0-or-later
//
// W3228: first-hit witness lines for the lower-left unit-window "same-address reuse" report.
//
// The existing layout-reject messages only cover a sampled T# that was REFUSED.  A sampled T#
// that is accepted as a view/copy of an older GPU Color target with the same tile/pitch is
// silent, and so are depth companions, render-target mip chains and storage reuse.  This header
// is the pure part of a default-on, bounded witness ledger: it decides whether a (kind, address,
// signature) is logged for the first time and formats the line.  The runtime calls it from
// ps4_gnm_resources.mm and ps4_gnm_draw.mm.
//
// It is observation only: nothing here changes a lookup, a returned texture, a cache entry or
// a guest memory byte.  PS4_GNM_VFXDIAG=0 (exact "0") disables the witnesses; unset keeps the
// default-on behaviour, so ordinary play records the first hits without any user action.
//
// Header-only on purpose: host tests compile it without Metal or Objective-C++.
#ifndef PS4_GNM_VFXDIAG_H
#define PS4_GNM_VFXDIAG_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <unordered_set>

namespace ps4gnm_vfxdiag {

// Exact "0" is the only disable value (the same convention as the other GNM env switches).
inline bool EnvEnabled() {
    const char* v = getenv("PS4_GNM_VFXDIAG");
    return !(v && v[0] == '0' && v[1] == '\0');
}

enum Kind : uint32_t {
    ColorView = 0,     // sampled T# viewed directly as a same-size Color target
    ColorCopy,         // sampled T# copied from an overlapping (smaller/sub-region) Color target
    ColorPrefix,       // copy plus a newer, same-layout prefix surface merged into it
    ColorVolume,       // sampled 3D T# served by PrepareVolume's layered->volume copy
    DepthCompanion,    // depth/stencil target read as a color image (DepthTargetAsColor)
    StencilPlane,      // stencil plane of a depth target read through an X32_Stencil8 view
    MipChain,          // sampled mip chain assembled from per-level render targets
    StorageReuse,      // storage T# reusing an existing GPU-owned Color target
    BlindLookup,       // layout-blind FindColorTarget/FindDepthTarget/FindDepthSibling/... hit
    BufferHazard,      // vertex/index buffer range overlaps a pending GPU write
    KindCount
};

inline const char* KindName(uint32_t k) {
    switch (k) {
    case ColorView: return "color-view";
    case ColorCopy: return "color-copy";
    case ColorPrefix: return "color-prefix";
    case ColorVolume: return "color-volume";
    case DepthCompanion: return "depth-companion";
    case StencilPlane: return "stencil-plane";
    case MipChain: return "mip-chain";
    case StorageReuse: return "storage-reuse";
    case BlindLookup: return "blind";
    case BufferHazard: return "buffer-hazard";
    default: return "?";
    }
}

// The sampled Color path chosen by GetTextureImpl.  Kept separate from Kind so a witness line
// can say which path produced it (view vs copy vs copy+prefix vs volume).
inline const char* AliasModeName(uint32_t mode) {
    switch (mode) {
    case 0: return "view";
    case 1: return "copy";
    case 2: return "copy+prefix";
    case 3: return "volume";
    default: return "?";
    }
}

// Per-kind first-hit budgets.  Each distinct (kind, address, a, b) is printed at most once per
// process; duplicates only bump the counters.  The caps are deliberately small: a typical play
// session prints tens of lines, while a pathological address churn still has a hard ceiling.
// Total caps: 256+128+64+16+64+16+64+32+64+32 = 736 witness lines per process.
inline const uint32_t* DefaultCaps() {
    static const uint32_t caps[KindCount] = {
        256, // ColorView
        128, // ColorCopy
        64,  // ColorPrefix
        16,  // ColorVolume
        64,  // DepthCompanion
        16,  // StencilPlane
        64,  // MipChain
        32,  // StorageReuse
        64,  // BlindLookup
        32,  // BufferHazard
    };
    return caps;
}

// Thread-local description of the draw whose BindStage is running.  GetTextureImpl runs on the
// same (encoder) thread inside BindStage, so a witness line printed there can carry the draw's
// stage/shader/RT/viewport without asking the cache about renderer state.  active == 0 means the
// lookup happened outside a draw (e.g. a prepare pass or a test): the line still prints, with
// site=none.
struct Site {
    uint64_t present = 0, submit = 0;
    uint64_t vs = 0, ps = 0, shader = 0, rt0 = 0;
    uint32_t rt_w = 0, rt_h = 0;
    double vp_x = 0, vp_y = 0, vp_w = 0, vp_h = 0;
    int32_t sc_x = 0, sc_y = 0;
    uint32_t sc_w = 0, sc_h = 0;
    uint32_t active = 0;
    uint32_t stage = 0; // 0 VS, 1 PS, 2 CS (GnmStage values)
};

inline Site& ThreadSite() {
    static thread_local Site s;
    return s;
}

inline const char* StageName(uint32_t stage) {
    switch (stage) {
    case 0: return "VS";
    case 1: return "PS";
    case 2: return "CS";
    default: return "?";
    }
}

// Clears and activates the thread-local site for one draw; deactivates on every return path.
struct SiteScope {
    SiteScope() {
        Site& s = ThreadSite();
        s = Site{};
        s.active = 1;
    }
    ~SiteScope() { ThreadSite().active = 0; }
    SiteScope(const SiteScope&) = delete;
    SiteScope& operator=(const SiteScope&) = delete;
};

inline int AppendSite(char* out, size_t n, int used, const Site& s) {
    if (used < 0 || (size_t)used >= n) return used;
    if (!s.active)
        return used + snprintf(out + used, n - used, " present=%llu submit=%llu site=none",
                               (unsigned long long)s.present, (unsigned long long)s.submit);
    return used + snprintf(out + used, n - used,
                           " present=%llu submit=%llu stage=%s shader=0x%llx vs=0x%llx ps=0x%llx "
                           "rt0=0x%llx %ux%u vp=%.0f,%.0f,%.0fx%.0f sc=%d,%d,%ux%u",
                           (unsigned long long)s.present, (unsigned long long)s.submit, StageName(s.stage),
                           (unsigned long long)s.shader, (unsigned long long)s.vs, (unsigned long long)s.ps,
                           (unsigned long long)s.rt0, s.rt_w, s.rt_h, s.vp_x, s.vp_y, s.vp_w, s.vp_h,
                           s.sc_x, s.sc_y, s.sc_w, s.sc_h);
}

// A line for the non-color witness kinds.  `what` is a short caller-built field list, for example
// "t#=512x512 f=35/0 tile=13 pitch=512 depth=1024x1024 mtlfmt=260 s=1".  It is deliberately a
// plain string: the fields a caller can supply differ by path, while the [gnm-vfx] prefix and
// the site suffix stay uniform for log grepping.
inline int FormatNote(char* out, size_t n, Kind kind, uint64_t address, const char* what, const Site& s) {
    if (!out || !n) return 0;
    int used = snprintf(out, n, "[gnm-vfx] %s addr=0x%llx %s", KindName(kind), (unsigned long long)address,
                        what ? what : "");
    return AppendSite(out, n, used, s);
}

struct ColorAliasInfo {
    uint64_t address = 0;
    uint32_t mode = 0; // AliasModeName: view / copy / copy+prefix / volume
    uint32_t width = 0, height = 0, depth = 1, layers = 1, samples = 1;
    uint32_t levels = 1, base_level = 0, view_levels = 1;
    uint32_t dfmt = 0, nfmt = 0, tile = 0, pitch = 0, pow2 = 0, alt = 0, bank = 0;
    uint64_t bytes = 0;
    uint32_t target_width = 0, target_height = 0, target_mtl_format = 0, target_tile = 0;
    uint32_t target_pitch = 0, target_samples = 1;
    uint64_t target_bytes = 0, target_order = 0, target_gen = 0, age_ms = 0;
    uint32_t entries = 0;
};

// One line per newly admitted accepted Color alias.  `order` is the cache's write_order of the
// target (monotonic), `gen` its generation, `entries` the number of cached entries at the
// address, `age_ms` how long since the target was last looked up before this lookup.  These
// fields make an "is this an old GPU target owning CPU-written bytes?" judgement possible from
// the log alone; they are observations, not a verdict.
inline int FormatColorAlias(char* out, size_t n, const ColorAliasInfo& c, const Site& s) {
    if (!out || !n) return 0;
    int used = snprintf(
        out, n,
        "[gnm-vfx] color mode=%s addr=0x%llx t#=%ux%u f=%u/%u tile=%u pitch=%u pow2=%u alt=%u bank=%u "
        "s=%u levels=%u lvl=%u+%u bytes=%llu target=%ux%u mtl=%u tile=%u pitch=%u s=%u bytes=%llu "
        "order=%llu gen=%llu entries=%u age_ms=%llu",
        AliasModeName(c.mode), (unsigned long long)c.address, c.width, c.height, c.dfmt, c.nfmt, c.tile,
        c.pitch, c.pow2, c.alt, c.bank, c.samples, c.levels, c.base_level, c.view_levels,
        (unsigned long long)c.bytes, c.target_width, c.target_height, c.target_mtl_format, c.target_tile,
        c.target_pitch, c.target_samples, (unsigned long long)c.target_bytes,
        (unsigned long long)c.target_order, (unsigned long long)c.target_gen, c.entries,
        (unsigned long long)c.age_ms);
    return AppendSite(out, n, used, s);
}

struct Key {
    uint64_t address = 0, a = 0, b = 0;
    bool operator==(const Key& o) const { return address == o.address && a == o.a && b == o.b; }
};

struct KeyHash {
    size_t operator()(const Key& k) const {
        uint64_t v = k.address * 0x9e3779b97f4a7c15ull;
        v ^= (k.a + 0x9e3779b97f4a7c15ull + (v << 6) + (v >> 2));
        v ^= (k.b + 0x9e3779b97f4a7c15ull + (v << 6) + (v >> 2));
        return (size_t)(v ^ (v >> 31));
    }
};

// Bounded first-hit ledger.  Thread-safe; runtime calls it under the cache mutex, the periodic
// summary reads only the atomics (never takes the set mutex), so there is no lock-order cycle.
class Ledger {
public:
    explicit Ledger(const uint32_t* caps = nullptr) {
        const uint32_t* c = caps ? caps : DefaultCaps();
        for (uint32_t i = 0; i < KindCount; ++i) caps_[i] = c[i];
    }

    // Records an occurrence and returns true only for a new key below the kind's cap.
    bool Admit(Kind kind, uint64_t address, uint64_t a = 0, uint64_t b = 0) {
        if (kind >= KindCount) return false;
        counts_[kind].fetch_add(1, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lk(mu_);
        const bool inserted = seen_[kind].insert(Key{address, a, b}).second;
        if (!inserted) return false;
        if (seen_[kind].size() > caps_[kind]) {
            suppressed_[kind].fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        admitted_[kind].fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    uint64_t Count(Kind kind) const { return kind < KindCount ? counts_[kind].load(std::memory_order_relaxed) : 0; }
    uint64_t Admitted(Kind kind) const {
        return kind < KindCount ? admitted_[kind].load(std::memory_order_relaxed) : 0;
    }
    uint64_t Suppressed(Kind kind) const {
        return kind < KindCount ? suppressed_[kind].load(std::memory_order_relaxed) : 0;
    }
    uint32_t Cap(Kind kind) const { return kind < KindCount ? caps_[kind] : 0; }

private:
    mutable std::mutex mu_;
    std::unordered_set<Key, KeyHash> seen_[KindCount];
    std::atomic<uint64_t> counts_[KindCount]{};
    std::atomic<uint64_t> admitted_[KindCount]{};
    std::atomic<uint64_t> suppressed_[KindCount]{};
    uint32_t caps_[KindCount]{};
};

// Periodically printed one-liner (the caller limits its frequency; values are lifetime totals).
inline int FormatSummary(char* out, size_t n, const Ledger& l, uint64_t present) {
    if (!out || !n) return 0;
    uint64_t suppressed = 0;
    for (uint32_t k = 0; k < KindCount; ++k) suppressed += l.Suppressed((Kind)k);
    return snprintf(
        out, n,
        "[gnm-vfx] summary present=%llu color-view=%llu color-copy=%llu color-prefix=%llu color-volume=%llu "
        "depth-companion=%llu stencil-plane=%llu mip-chain=%llu storage-reuse=%llu blind=%llu "
        "buffer-hazard=%llu suppressed=%llu",
        (unsigned long long)present, (unsigned long long)l.Count(ColorView),
        (unsigned long long)l.Count(ColorCopy), (unsigned long long)l.Count(ColorPrefix),
        (unsigned long long)l.Count(ColorVolume), (unsigned long long)l.Count(DepthCompanion),
        (unsigned long long)l.Count(StencilPlane), (unsigned long long)l.Count(MipChain),
        (unsigned long long)l.Count(StorageReuse), (unsigned long long)l.Count(BlindLookup),
        (unsigned long long)l.Count(BufferHazard), (unsigned long long)suppressed);
}

// Implemented in ps4_gnm_resources.mm (one process-wide ledger shared with draw.mm).  Only the
// runtime translation units need this symbol; the host test constructs its own Ledger.
Ledger& GlobalLedger();

} // namespace ps4gnm_vfxdiag

#endif // PS4_GNM_VFXDIAG_H
