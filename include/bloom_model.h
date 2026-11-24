#pragma once
// CPU model of the [Bloom] settings (dsr_tonemap.ini): which draws are touched, the constant-buffer values written,
// and the ToneMap row lookup that turns the area's vanilla DSR bloom fields into PTDE's for Mode=1.
// src/tonemap.cpp binds what this decides; tools/tonemap_test/bloom_test checks it (CPU and, through the shipped
// programs, on the GPU). Header-only, no D3D. See "dsrr shader mod/bloom-menu.md".
//
// Where the ToneMapBank bloom fields reach the GPU (captured, bloom-ptde-vs-dsr.md section 2):
//   bright pass cb0  c11 = (bloomBegin/100, bloomMul/100*m, 0, 0)
//                    c71 = (bloomBeginFar/100, bloomMulFar/100*m, bloomNearDist, bloomFarDist)
//   ColAdj cb0       c56.x = bloomMul/100*m, c71 = as above, c54.x = grayKeyValue, c56.zw = min/maxAdaptedLum
//   m = m_dbgBloomStrengthMultiplier (0.16).
//
// Mode 0 "DSR default": the game's programs on the game's values (the installed DrawParams carry DSR's own bloom
//   fields, drawparam_compare/staging_bloom_vanilla). Neutral sliders touch nothing. Sliders rewrite cb0 registers
//   of the game's own programs: ThresholdBias -> bright c11.x / c71.x, Strength x Near/FarStrength -> ColAdj c56.x /
//   c71.y; Radius -> the bloom blur refit (bloomblur.hlsl) at k = Radius.
// Mode 1 "PTDE": the PTDE-style passes (bright.hlsl, bloomblur.hlsl, coladj.hlsl PTDE_BLOOM, unchanged bytecode).
//   They read the bloom fields from cb0, so cb0 gets PTDE's values for the current row: the row is looked up from
//   the values in cb0 (kBloomRows, generated from both DrawParam sets). With the PTDE DrawParams still installed the
//   lookup says "identity" and cb0 is left alone (bit-identical to the build before this one).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace bloommodel
{
struct BloomRow
{
    float key[9];   // begin, beginFar, mul, mulFar, nearDist, farDist (param units), grayKey, minLum, maxLum
    float ptde[6];  // PTDE's six bloom fields for that row (param units)
    uint8_t set;    // 1 = vanilla-bloom DrawParams, 2 = ptde-bloom DrawParams, 3 = both
    uint16_t file;  // index into kBloomRowFiles
    uint16_t row;   // ToneMapBank row id
    uint8_t used;   // a map part uses the row (wins over an unused row with the same key)
};
#include "bloom_rows.inc"
constexpr int kRowCount = static_cast<int>(sizeof(kBloomRows) / sizeof(kBloomRows[0]));

// dsr_tonemap.ini [Bloom] values after clamping. Defaults = neutral.
struct Settings
{
    int mode = 0;                                   // 0 DSR default, 1 PTDE
    float strength = 1.0f, nearStrength = 1.0f, farStrength = 1.0f;
    float bias = 0.0f;                              // ThresholdBias
    float radius = 1.0f;
    float refW = 1024.0f, refH = 720.0f;            // Mode 1 only
};

constexpr float kMaxVanillaThreshold = 0.99f; // the vanilla bright pass divides by 1 - T

// Mode 0 draws that need a substitution. All false = the game's own bloom, untouched.
inline bool Mode0Bright(const Settings& s) { return s.mode == 0 && s.bias != 0.0f; }
inline bool Mode0Composite(const Settings& s)
{
    return s.mode == 0 && (s.strength * s.nearStrength != 1.0f || s.strength * s.farStrength != 1.0f);
}
// Blur width factor per axis; 1 (within 1%) keeps the game's program.
inline void BlurScale(const Settings& s, unsigned w, unsigned h, float& kx, float& ky)
{
    if (s.mode == 1)
    {
        kx = s.radius * static_cast<float>(w) / (s.refW / 8.0f);
        ky = s.radius * static_cast<float>(h) / (s.refH / 8.0f);
    }
    else
        kx = ky = s.radius;
}
inline bool BlurIsIdentity(float kx, float ky) { return std::abs(kx - 1.0f) < 0.01f && std::abs(ky - 1.0f) < 0.01f; }
inline bool Mode0Blur(const Settings& s) { return s.mode == 0 && std::abs(s.radius - 1.0f) >= 0.01f; }
// The bloom-chain trace (finds the bright / blur draws the ColAdj bloom comes from) is needed for these.
inline bool NeedsTrace(const Settings& s) { return s.mode == 1 || Mode0Bright(s) || Mode0Blur(s); }
inline bool AnyActive(const Settings& s) { return s.mode == 1 || Mode0Bright(s) || Mode0Composite(s) || Mode0Blur(s); }

// ---- row lookup ---------------------------------------------------------------------------------------------------
struct Sig
{
    float v[9]{};
    bool hasBegin = false; // dim 0 comes from the bright pass of the same frame
};

inline float EngineMulOr(float m) { return std::isfinite(m) && m > 0.0f ? m : 0.16f; }

// From the ColAdj cb0 (c54, c56, c71) and, when the bright pass of the same frame was seen, its c11.
inline Sig SigFromCb(const float* brightC11, const float* c54, const float* c56, const float* c71, float engineMul)
{
    const float k = EngineMulOr(engineMul) / 100.0f;
    Sig s;
    s.hasBegin = brightC11 != nullptr;
    s.v[0] = brightC11 ? brightC11[0] * 100.0f : 0.0f;
    s.v[1] = c71[0] * 100.0f;
    s.v[2] = c56[0] / k;
    s.v[3] = c71[1] / k;
    s.v[4] = c71[2];
    s.v[5] = c71[3];
    s.v[6] = c54[0];
    s.v[7] = c56[2];
    s.v[8] = c56[3];
    return s;
}

inline float Tol(int d, float a)
{
    if (d < 4)
        return 0.02f; // whole percent fields (cb rounding of v/100 and v/100*m is ~1e-5 of a unit)
    if (d < 6)
        return 1e-3f * std::max(1.0f, std::abs(a));
    return 1e-6f + 1e-4f * std::abs(a);
}

inline bool Matches(const Sig& s, const float* key, int dims)
{
    for (int d = s.hasBegin ? 0 : 1; d < dims; ++d)
        if (std::abs(s.v[d] - key[d]) > Tol(d, key[d]))
            return false;
    return true;
}

enum class How : uint8_t
{
    None,    // unknown row, nothing to hold: Mode 1 falls back to the vanilla chain this frame
    Exact,   // the values of one table row
    Tracked, // between two rows (the engine blends ToneMap rows over area transitions): lerped like the engine
    Held,    // changing, but not along a line to any row: last result kept
};

struct Resolved
{
    How how = How::None;
    float p[6]{};      // PTDE bloom fields (param units)
    int entry = -1;    // kBloomRows index (Exact / Tracked target)
    uint8_t set = 0;   // set of the matched entry (Exact)
    bool valid() const { return how != How::None; }
};

// Same values as cb0 already holds (the PTDE DrawParams are installed): nothing to rewrite.
inline bool IsIdentity(const Resolved& r, const Sig& s)
{
    for (int d = s.hasBegin ? 0 : 1; d < 6; ++d)
        if (std::abs(r.p[d] - s.v[d]) > Tol(d, r.p[d]))
            return false;
    return true;
}

class Resolver
{
public:
    // Call once per ColAdj draw. Same input as last time: same result, no search.
    Resolved Update(const Sig& s)
    {
        if (have_ && Same(s, prev_))
            return res_;
        Resolved r = ExactLookup(s);
        if (!r.valid() && have_ && res_.valid())
            r = Track(s);
        if (!r.valid() && have_ && res_.valid())
        {
            r = res_;
            r.how = How::Held;
        }
        if (r.how == How::Exact)
        {
            lastFile_ = kBloomRows[r.entry].file;
            if (r.set == 1 || r.set == 2)
                setHint_ = r.set; // which DrawParam set is installed (a row whose values differ between the sets)
        }
        prev_ = s;
        have_ = true;
        if (r.valid())
            res_ = r;
        return r;
    }
    void Reset() { have_ = false; res_ = Resolved{}; lastFile_ = -1; setHint_ = 0; }

    // Best exact match: all nine dims, else the six bloom dims if every candidate agrees on the PTDE values.
    // Several rows can match within the tolerance (a10 rows 3 / 4 differ only by one float ulp of grayKeyValue):
    // bit-equal grayKey / min / max first, then the previous result, a row of the DrawParam set seen installed, a
    // used row, a row of the same file, then the closest values.
    Resolved ExactLookup(const Sig& s) const
    {
        for (int dims : { 9, 6 })
        {
            int best = -1, bestScore = -1;
            double bestDist = 0.0;
            bool agree = true;
            for (int i = 0; i < kRowCount; ++i)
            {
                if (!Matches(s, kBloomRows[i].key, dims))
                    continue;
                if (best >= 0 && std::memcmp(kBloomRows[i].ptde, kBloomRows[best].ptde, sizeof(float) * 6) != 0)
                    agree = false;
                // grayKey / min / max reach cb0 as copies of the param floats: bit-equal ones beat everything
                const bool bitExtras = dims == 9 && std::memcmp(s.v + 6, kBloomRows[i].key + 6, 3 * sizeof(float)) == 0;
                const int score = Score(i) + (bitExtras ? 16 : 0);
                const double dist = Distance(s, kBloomRows[i].key, dims);
                if (score > bestScore || (score == bestScore && dist < bestDist))
                {
                    best = i;
                    bestScore = score;
                    bestDist = dist;
                }
            }
            if (best >= 0 && (dims == 9 || agree))
            {
                Resolved r;
                r.how = How::Exact;
                r.entry = best;
                r.set = kBloomRows[best].set;
                std::memcpy(r.p, kBloomRows[best].ptde, sizeof(r.p));
                return r;
            }
        }
        return {};
    }

private:
    static bool Same(const Sig& a, const Sig& b)
    {
        return a.hasBegin == b.hasBegin && std::memcmp(a.v, b.v, sizeof(a.v)) == 0;
    }
    int Score(int i) const
    {
        const auto& e = kBloomRows[i];
        const bool sticky = have_ && res_.entry >= 0 &&
                            std::memcmp(kBloomRows[res_.entry].ptde, e.ptde, sizeof(e.ptde)) == 0 &&
                            kBloomRows[res_.entry].file == e.file && kBloomRows[res_.entry].row == e.row;
        return (sticky ? 8 : 0) + (setHint_ && (e.set & setHint_) ? 4 : 0) + (e.used ? 2 : 0) +
               (e.file == lastFile_ ? 1 : 0);
    }
    static double Distance(const Sig& s, const float* key, int dims)
    {
        double d = 0.0;
        for (int k = s.hasBegin ? 0 : 1; k < dims; ++k)
            d += std::abs(static_cast<double>(s.v[k]) - key[k]) / Tol(k, key[k]);
        return d;
    }
    // The engine moves every field from where it is toward the target row by the same fraction, so
    // s - prev = r * (target - prev) with one r in (0, 1]. The PTDE values move by the same r (lerp is affine).
    Resolved Track(const Sig& s) const
    {
        const int d0 = s.hasBegin && prev_.hasBegin ? 0 : 1;
        int best = -1, bestScore = -1;
        double bestR = 0.0;
        for (int i = 0; i < kRowCount; ++i)
        {
            const float* t = kBloomRows[i].key;
            // r from the dim that moves most (relative to its tolerance)
            int dm = -1;
            double mag = 0.0;
            for (int d = d0; d < 9; ++d)
            {
                const double span = (static_cast<double>(t[d]) - prev_.v[d]) / Tol(d, t[d]);
                if (std::abs(span) > mag)
                {
                    mag = std::abs(span);
                    dm = d;
                }
            }
            if (dm < 0 || mag < 4.0)
                continue; // target = where we already are (or within noise of it)
            const double r = (static_cast<double>(s.v[dm]) - prev_.v[dm]) / (static_cast<double>(t[dm]) - prev_.v[dm]);
            if (!(r > 0.0 && r <= 1.0 + 1e-3))
                continue;
            bool ok = true;
            for (int d = d0; d < 9 && ok; ++d)
            {
                const double want = prev_.v[d] + r * (static_cast<double>(t[d]) - prev_.v[d]);
                ok = std::abs(want - s.v[d]) <= Tol(d, t[d]);
            }
            if (!ok)
                continue;
            const int score = Score(i);
            if (score > bestScore || (score == bestScore && r > bestR))
            {
                best = i;
                bestScore = score;
                bestR = r;
            }
        }
        if (best < 0)
            return {};
        Resolved r;
        r.how = How::Tracked;
        r.entry = best;
        r.set = kBloomRows[best].set;
        const float rr = static_cast<float>(std::min(bestR, 1.0));
        for (int d = 0; d < 6; ++d)
            r.p[d] = res_.p[d] + rr * (kBloomRows[best].ptde[d] - res_.p[d]);
        return r;
    }

    Sig prev_;
    Resolved res_;
    bool have_ = false;
    int lastFile_ = -1;
    uint8_t setHint_ = 0;
};

// ---- cb0 rewrites --------------------------------------------------------------------------------------------------
// Engine constants from param values (the engine's own float order is not known: these may differ by 1 ulp).
inline float BeginToCb(float v) { return v / 100.0f; }
inline float MulToCb(float v, float engineMul) { return v / 100.0f * EngineMulOr(engineMul); }

inline float ClampVanillaThreshold(float t) { return std::min(std::max(t, 0.0f), kMaxVanillaThreshold); }

struct BrightPatch
{
    bool any = false;
    float c11[4]{}, c71[4]{};
};

// Bright pass cb0. Mode 0: ThresholdBias on the game's program. Mode 1: PTDE values of the row (`map`, when not the
// identity). Inputs are the game's c11 / c71.
inline BrightPatch MakeBrightPatch(const Settings& s, const float* c11, const float* c71, const Resolved* map,
                                   bool identity, float engineMul)
{
    BrightPatch p;
    std::memcpy(p.c11, c11, 16);
    std::memcpy(p.c71, c71, 16);
    if (s.mode == 0 && s.bias != 0.0f)
    {
        p.c11[0] = ClampVanillaThreshold(c11[0] + s.bias);
        p.c71[0] = ClampVanillaThreshold(c71[0] + s.bias);
        p.any = true;
    }
    else if (s.mode == 1 && map && map->valid() && !identity)
    {
        p.c11[0] = BeginToCb(map->p[0]);
        p.c11[1] = MulToCb(map->p[2], engineMul);
        p.c71[0] = BeginToCb(map->p[1]);
        p.c71[1] = MulToCb(map->p[3], engineMul);
        p.c71[2] = map->p[4];
        p.c71[3] = map->p[5];
        p.any = true;
    }
    return p;
}

struct ColAdjPatch
{
    bool any = false;
    float c56[4]{}, c71[4]{};
};

// ColAdj cb0 bloom weights. Mode 0: Strength x Near/FarStrength on the game's weights. Mode 1 with the display-space
// composite: the row's PTDE weights (when not the identity) x Near/FarStrength; Strength stays in the composite's b1
// scale (Strength / m), as before. Mode 1 vanilla-fallback frames: untouched.
inline ColAdjPatch MakeColAdjPatch(const Settings& s, const float* c56, const float* c71, bool displayBloom,
                                   const Resolved* map, bool identity, float engineMul)
{
    ColAdjPatch p;
    std::memcpy(p.c56, c56, 16);
    std::memcpy(p.c71, c71, 16);
    float nearMul = 1.0f, farMul = 1.0f;
    if (s.mode == 0)
    {
        nearMul = s.strength * s.nearStrength;
        farMul = s.strength * s.farStrength;
    }
    else if (displayBloom)
    {
        nearMul = s.nearStrength;
        farMul = s.farStrength;
        if (map && map->valid() && !identity)
        {
            p.c56[0] = MulToCb(map->p[2], engineMul);
            p.c71[0] = BeginToCb(map->p[1]);
            p.c71[1] = MulToCb(map->p[3], engineMul);
            p.c71[2] = map->p[4];
            p.c71[3] = map->p[5];
            p.any = true;
        }
    }
    else
        return p;
    if (nearMul != 1.0f)
    {
        p.c56[0] *= nearMul;
        p.any = true;
    }
    if (farMul != 1.0f)
    {
        p.c71[1] *= farMul;
        p.any = true;
    }
    return p;
}
} // namespace bloommodel
