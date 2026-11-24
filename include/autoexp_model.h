#pragma once
// Auto exposure (eye adaptation) sliders: the maths the DLL (src/tonemap.cpp) and the offline test
// (tools/tonemap_test/autoexp_test.cpp) share. "dsrr shader mod/auto-exposure-sliders.md".
//
// The game's adaptation (shipped DXBC, captured cb values):
//   FRPG_Fil_SampleLumInitial   64x64 R32F <- 9 taps of the 640x360 scene, mean of ln(max(lum, 1e-4)) (c22..c30
//                               offsets, c56.z*c56.w colour scale, logged as 1)
//   (DownScale4x4 x2)           64x64 -> 16x16 -> 4x4
//   FRPG_Fil_SampleLumFinal     1x1  <- exp of the mean of 16 taps: the geometric mean scene luminance L
//   FRPG_Fil_CalcAdaptedLum_PBL 1x1  A = prev + (L - prev) * (1 - 2^(-0.029146 * c54.x)), NaN -> 0.25
//                               c54 = (adaptSpeed, minAdaptedLum, maxAdaptedLum, grayKeyValue) of the ToneMapBank
//                               (blended between rows on area changes); only c54.x is read. No frame time: the
//                               rate is per frame (1 - 0.98^adaptSpeed; 60 fps cap). One rate for both directions.
//   FRPG_Fil_HDR_PBL_ColAdj     E = c54.x / (clamp(A, c56.z, c56.w) + 1e-4)
//                               c54.x = grayKeyValue (key), c56.z = minAdaptedLum, c56.w = maxAdaptedLum
//
// dsr_tonemap.ini [AutoExposure] (live, re-read every 120 presents):
//   Enabled=1     ; 0 = ignore the keys below (bypass for A/B); neutral either way at the defaults
//   Lock=0        ; 1 = freeze the adapted luminance where it is (adapt pass c54.x = 0: A = prev exactly)
//   AdaptSpeed=1  ; x the area's adaptSpeed (adapt pass c54.x), 0.05..10
//   MinEV=0       ; stops on the darkest exposure the game may use (reached in bright scenes, at maxAdaptedLum)
//   MaxEV=0       ; stops on the brightest exposure the game may use (reached in dark scenes, at minAdaptedLum)
//                 ; both -4..+4, + = brighter picture at that limit; widen the range with MinEV < 0, MaxEV > 0.
// MinEV / MaxEV move the ColAdj clamp so that E at the limit changes by exactly 2^EV (the shader's + 1e-4 is
// accounted for): bound' = (bound + 1e-4) * 2^-EV - 1e-4. Inside the window nothing changes.
// A key slider is not provided: E scales linearly with c54.x, so it would be exactly ExposureEV (which already
// rewrites c54.x on the same draw, and nothing else reads the ColAdj key).

#include <algorithm>
#include <cmath>

namespace autoexp
{
constexpr float kEps = 1e-4f;          // ColAdj: E = key / (clamp(A, min, max) + 1e-4)
constexpr float kRateK = 0.029146f;    // CalcAdaptedLum_PBL: blend = 1 - 2^(-kRateK * c54.x)

struct Settings
{
    bool enabled = true;
    bool lock = false;
    float speed = 1.0f; // AdaptSpeed
    float minEV = 0.0f;
    float maxEV = 0.0f;
};

inline bool operator==(const Settings& a, const Settings& b)
{
    return a.enabled == b.enabled && a.lock == b.lock && a.speed == b.speed && a.minEV == b.minEV &&
           a.maxEV == b.maxEV;
}

// The adapt pass needs a cb0 rewrite.
inline bool AdaptActive(const Settings& s) { return s.enabled && (s.lock || s.speed != 1.0f); }
// The ColAdj clamp (and the Mode=1 bright pass copy of it) needs a rewrite.
inline bool ClampActive(const Settings& s) { return s.enabled && (s.minEV != 0.0f || s.maxEV != 0.0f); }
inline bool AnyActive(const Settings& s) { return AdaptActive(s) || ClampActive(s); }

// Adapt pass c54.x for the game's adaptSpeed.
inline float SpeedTerm(const Settings& s, float gameSpeed)
{
    if (!AdaptActive(s))
        return gameSpeed;
    return s.lock ? 0.0f : gameSpeed * s.speed;
}

// Share of the gap closed per frame for an adapt-pass c54.x.
inline float BlendPerFrame(float term) { return 1.0f - std::exp2(-kRateK * term); }

// Frames until half of a step is adapted (inf when locked).
inline float HalfLifeFrames(float term)
{
    return term > 0.0f ? 1.0f / (kRateK * term) : INFINITY;
}

// One clamp bound moved so that key / (bound' + eps) = 2^ev * key / (bound + eps).
inline float MoveBound(float bound, float ev)
{
    if (ev == 0.0f)
        return bound;
    return std::max((bound + kEps) * std::exp2(-ev) - kEps, 0.0f);
}

struct Clamp
{
    float minLum, maxLum;
    bool collapsed; // the limits crossed: min' was pulled down to max' (fixed exposure at the MinEV limit)
};

// The ColAdj clamp for the game's (min, max) = (c56.z, c56.w).
inline Clamp MoveClamp(const Settings& s, float gameMin, float gameMax)
{
    if (!ClampActive(s))
        return { gameMin, gameMax, false };
    Clamp c{ MoveBound(gameMin, s.maxEV), MoveBound(gameMax, s.minEV), false };
    if (c.minLum > c.maxLum)
    {
        c.minLum = c.maxLum;
        c.collapsed = true;
    }
    return c;
}

// ColAdj's exposure for an adapted value (CPU model of the shader).
inline float Exposure(float key, float adapted, float minLum, float maxLum)
{
    return key / (std::min(std::max(adapted, minLum), maxLum) + kEps);
}
} // namespace autoexp
