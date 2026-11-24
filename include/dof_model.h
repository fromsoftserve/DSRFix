#pragma once
// CPU model of the depth-of-field adjustments (src/dof.cpp binds them, shaders/dof/*.hlsl compute them on the GPU,
// tools/dof_test checks one against the other). Header-only, no D3D.
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace dofmodel
{
// dsr_dof.ini [Dof] values (after clamping). Defaults = vanilla.
struct Settings
{
    int mode = 0;                 // 0 vanilla, 1 PTDE-matched blur width
    float radius = 1.0f;          // x blur width (on top of Mode=1's factor)
    float refWidth = 1024.0f, refHeight = 720.0f; // PTDE internal resolution (Mode=1)
    float strength = 1.0f, nearStrength = 1.0f, farStrength = 1.0f;
    float focusScale = 1.0f;      // FocusDistanceScale
    float focusOffset = 0.0f;     // FocusDistanceOffset (m)
    float transitionScale = 1.0f;
    float maxBlur = 1.0f;         // 1 = off
    bool autofocus = false;
    float afSpeed = 4.0f;         // 1/s, 0 = instant
    float afRegion = 0.1f;        // fraction of the screen height
    float afMin = 1.0f, afMax = 500.0f; // m
    float afNearRatio = 0.5f;
};

// What has to be substituted. All false (defaults) = the game's programs run untouched (bit-exact vanilla).
struct Activity
{
    bool params = false;   // composite + NearRate substitutes (sliders / autofocus)
    bool blur = false;     // blur pass substitutes (Mode=1 / Radius)
    bool autofocus = false;
};

inline Activity Active(const Settings& s)
{
    Activity a;
    a.autofocus = s.autofocus;
    a.params = s.autofocus || s.strength != 1.0f || s.nearStrength != 1.0f || s.farStrength != 1.0f ||
               s.focusScale != 1.0f || s.focusOffset != 0.0f || s.transitionScale != 1.0f || s.maxBlur < 1.0f;
    a.blur = s.mode == 1 || s.radius != 1.0f;
    return a;
}

// Blur spread per axis for a scene (full-resolution DoF composite target) of w x h.
inline void BlurScale(const Settings& s, float w, float h, float& kx, float& ky)
{
    kx = s.radius * (s.mode == 1 && w > 0.0f ? w / s.refWidth : 1.0f);
    ky = s.radius * (s.mode == 1 && h > 0.0f ? h / s.refHeight : 1.0f);
}

// b1 of the substitutes, mirrors shaders/dof/dof_common.hlsl DofParams.
struct GpuParams
{
    float farMul, nearMul, focusScale, focusOffset;
    float transition, maxBlur, autofocus, nearRatio;
    float blurScaleX, blurScaleY, blurWiden, pad0;
};
static_assert(sizeof(GpuParams) == 48);

inline GpuParams Pack(const Settings& s, float kx, float ky)
{
    GpuParams p{};
    p.farMul = s.strength * s.farStrength;
    p.nearMul = s.strength * s.nearStrength;
    p.focusScale = s.focusScale;
    p.focusOffset = s.focusOffset;
    p.transition = s.transitionScale;
    p.maxBlur = s.maxBlur < 1.0f ? s.maxBlur : 3.4e38f;
    p.autofocus = s.autofocus ? 1.0f : 0.0f;
    p.nearRatio = s.afNearRatio;
    p.blurScaleX = kx;
    p.blurScaleY = ky;
    p.blurWiden = (std::abs(kx - 1.0f) > 0.01f || std::abs(ky - 1.0f) > 0.01f) ? 1.0f : 0.0f;
    return p;
}

// b1 of the autofocus CS, mirrors dof_autofocus.hlsl AfParams.
struct AfParams
{
    float dt, speed, region, minF;
    float maxF, reset, pad0, pad1;
};
static_assert(sizeof(AfParams) == 32);

// DofBank band as the shaders read it: begin / end (m), strength (c9.xyz far, c10.xyz near).
struct Band
{
    float b, e, m;
};

// = DofFarBand / DofNearBand (dof_common.hlsl). focus = the autofocus distance (ignored unless p.autofocus).
inline Band Far(const GpuParams& p, Band in, float focus)
{
    const float f0 = p.autofocus > 0.5f ? focus : in.b;
    const float nb = std::max(f0 * p.focusScale + p.focusOffset, 0.0f);
    return { nb, in.e + (nb - in.b) + (in.e - in.b) * (p.transition - 1.0f), in.m * p.farMul };
}
inline Band Near(const GpuParams& p, Band in, float focus)
{
    float nb = in.b * p.focusScale;
    if (p.autofocus > 0.5f)
        nb = std::min(nb, p.nearRatio * std::max(focus * p.focusScale + p.focusOffset, 0.0f));
    return { nb, in.e + (nb - in.b) + (in.e - in.b) * (p.transition - 1.0f), in.m * p.nearMul };
}

inline float Saturate(float x) { return std::clamp(x, 0.0f, 1.0f); } // NaN -> handled by callers

// Distance of a depth texel (DoF programs' linearisation): zr * c8.y.
inline float Distance(float d, float c8x, float c8y) { return c8y * c8x / (d * (c8x - c8y) + c8y); }

// Far / near CoC rates exactly in the shaders' order of operations (zr space).
inline float FarRate(float d, float c8x, float c8y, Band f)
{
    const float zr = c8x / (d * (c8x - c8y) + c8y);
    const float bb = f.b / c8y, ee = f.e / c8y;
    return Saturate(Saturate((zr - bb) / (ee - bb)) * f.m);
}
inline float NearRate(float d, float c8x, float c8y, Band n)
{
    const float zr = c8x / (d * (c8x - c8y) + c8y);
    const float bb = n.b / c8y, ee = n.e / c8y;
    return Saturate((zr - bb) / (ee - bb)) * n.m;
}

// Autofocus smoothing step (dof_autofocus.hlsl).
inline float Smooth(float prev, bool initialised, float target, float speed, float dt)
{
    if (!initialised || !(prev > 0.0f) || speed <= 0.0f)
        return target;
    return prev + (target - prev) * (1.0f - std::exp(-speed * dt));
}
} // namespace dofmodel
