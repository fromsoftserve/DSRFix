#pragma once

// CPU reference of the GT7 tone mapper (Polyphony Digital, "gt7_tone_mapping.cpp" v1.0, MIT, SIGGRAPH 2025 PBS
// course), SDR path, as shaders/tonemap/coladj.hlsl evaluates it. Used by the DLL (b1 constants + mid-grey gain)
// and by tools/tonemap_test (reference for the GPU path). Units: framebuffer value 1.0 = 100 cd/m2, linear Rec.2020.
//
// Reconstructed from the published algorithm (not copied from the file): curve defaults alpha 0.25, midPoint 0.538,
// linearSection 0.444, toeStrength 1.28; blend ratio 0.6; chroma fade 0.98..1.16 of the peak's ICtCp intensity; SDR
// paper white 250 cd/m2 (so SDR output = 0.4 * min(blended, 2.5)); ICtCp via the BT.2100 LMS / PQ matrices.
#include <algorithm>
#include <cmath>

namespace gt7
{
constexpr float kRefLum = 100.0f;      // cd/m2 per framebuffer unit
constexpr float kPqPeak = 10000.0f;    // cd/m2
constexpr float kSdrPaperWhite = 250.0f;

struct Params
{
    float gain = 1.0f;      // exposed scene -> framebuffer units
    float peak = 2.5f;      // curve peak (framebuffer units)
    float outScale = 0.4f;  // framebuffer units -> display 0..1
    float midPoint = 0.538f;
    float toe = 1.28f;
    float linearEnd = 0.444f * 2.5f;
    float blend = 0.6f;
    float kA = 0, kB = 0, kC = 0;
    float peakUcs = 0;
    float fadeStart = 0.98f;
    float fadeEnd = 1.16f;
};

inline float InvEotfPq(float fb)
{
    const float m1 = 0.1593017578125f, m2 = 78.84375f, c1 = 0.8359375f, c2 = 18.8515625f, c3 = 18.6875f;
    const float y = std::max(fb * (kRefLum / kPqPeak), 0.0f);
    const float ym = std::pow(y, m1);
    return std::exp(m2 * (std::log(c1 + c2 * ym) - std::log(1.0f + c3 * ym)));
}

inline float EotfPq(float n)
{
    const float m1 = 0.1593017578125f, m2 = 78.84375f, c1 = 0.8359375f, c2 = 18.8515625f, c3 = 18.6875f;
    n = std::clamp(n, 0.0f, 1.0f);
    const float np = std::pow(n, 1.0f / m2);
    const float l = std::max(np - c1, 0.0f) / (c2 - c3 * np);
    return std::pow(l, 1.0f / m1) * (kPqPeak / kRefLum);
}

inline void RgbToICtCp(const float rgb[3], float out[3])
{
    const float l = (rgb[0] * 1688.0f + rgb[1] * 2146.0f + rgb[2] * 262.0f) / 4096.0f;
    const float m = (rgb[0] * 683.0f + rgb[1] * 2951.0f + rgb[2] * 462.0f) / 4096.0f;
    const float s = (rgb[0] * 99.0f + rgb[1] * 309.0f + rgb[2] * 3688.0f) / 4096.0f;
    const float lp = InvEotfPq(l), mp = InvEotfPq(m), sp = InvEotfPq(s);
    out[0] = (2048.0f * lp + 2048.0f * mp) / 4096.0f;
    out[1] = (6610.0f * lp - 13613.0f * mp + 7003.0f * sp) / 4096.0f;
    out[2] = (17933.0f * lp - 17390.0f * mp - 543.0f * sp) / 4096.0f;
}

inline void ICtCpToRgb(const float i[3], float rgb[3])
{
    const float l = EotfPq(i[0] + 0.00860904f * i[1] + 0.11103f * i[2]);
    const float m = EotfPq(i[0] - 0.00860904f * i[1] - 0.11103f * i[2]);
    const float s = EotfPq(i[0] + 0.560031f * i[1] - 0.320627f * i[2]);
    rgb[0] = 3.43661f * l - 2.50645f * m + 0.0698454f * s;
    rgb[1] = -0.79133f * l + 1.9836f * m - 0.192271f * s;
    rgb[2] = -0.0259499f * l - 0.0989137f * m + 1.12486f * s;
}

inline float SmoothStep(float e0, float e1, float x)
{
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// peakNits: curve peak; paperWhiteNits: luminance shown as display 1.0 (SDR: both 250).
inline Params Make(float peakNits, float paperWhiteNits, float blend, float gain)
{
    Params p;
    p.gain = gain;
    p.peak = peakNits / kRefLum;
    p.outScale = kRefLum / paperWhiteNits;
    p.blend = blend;
    const float alpha = 0.25f, linearSection = 0.444f;
    p.linearEnd = linearSection * p.peak;
    const float k = (linearSection - 1.0f) / (alpha - 1.0f);
    p.kA = p.peak * linearSection + p.peak * k;
    p.kB = -p.peak * k * std::exp(linearSection / k);
    p.kC = -1.0f / (k * p.peak);
    const float grey[3] = { p.peak, p.peak, p.peak };
    float ucs[3];
    RgbToICtCp(grey, ucs);
    p.peakUcs = ucs[0];
    return p;
}

inline float Curve(const Params& p, float x)
{
    if (x < 0.0f)
        return 0.0f;
    if (x >= p.linearEnd)
        return p.kA + p.kB * std::exp(x * p.kC);
    const float wLinear = SmoothStep(0.0f, p.midPoint, x);
    const float toe = p.midPoint * std::pow(x / p.midPoint, p.toe);
    return (1.0f - wLinear) * toe + wLinear * x;
}

// Framebuffer-unit linear Rec.2020 in -> display-linear Rec.2020 out (0..peak*outScale).
inline void Apply(const Params& p, const float rgb[3], float out[3])
{
    float ucs[3];
    RgbToICtCp(rgb, ucs);
    const float skewed[3] = { Curve(p, rgb[0]), Curve(p, rgb[1]), Curve(p, rgb[2]) };
    float skewedUcs[3];
    RgbToICtCp(skewed, skewedUcs);
    const float chroma = 1.0f - SmoothStep(p.fadeStart, p.fadeEnd, ucs[0] / p.peakUcs);
    const float scaledUcs[3] = { skewedUcs[0], ucs[1] * chroma, ucs[2] * chroma };
    float scaled[3];
    ICtCpToRgb(scaledUcs, scaled);
    for (int i = 0; i < 3; ++i)
        out[i] = p.outScale * std::min((1.0f - p.blend) * skewed[i] + p.blend * scaled[i], p.peak);
}

// Display-linear output for a neutral exposed value x (before gamma), gain applied.
inline float Grey(const Params& p, float x)
{
    const float in[3] = { x * p.gain, x * p.gain, x * p.gain };
    float out[3];
    Apply(p, in, out);
    return out[1];
}

// Gain that maps exposed value `x` to display-linear `target` (bisection in log2 gain, [2^-8, 2^8]).
inline float SolveGain(Params p, float x, float target)
{
    if (!(x > 0.0f) || !(target > 0.0f))
        return 1.0f;
    float lo = -8.0f, hi = 8.0f;
    for (int i = 0; i < 48; ++i)
    {
        const float mid = 0.5f * (lo + hi);
        p.gain = std::exp2(mid);
        (Grey(p, x) < target ? lo : hi) = mid;
    }
    return std::exp2(0.5f * (lo + hi));
}

// Rec.709 <-> Rec.2020 (linear), the same constants as coladj.hlsl.
constexpr float k709To2020[9] = { 0.627403914928f, 0.329283038378f, 0.043313046694f, 0.069097289358f,
    0.919540395075f, 0.011362315566f, 0.016391438875f, 0.088013307877f, 0.895595253248f };
constexpr float k2020To709[9] = { 1.660491002108f, -0.587641138789f, -0.072849863319f, -0.124550474522f,
    1.132899897126f, -0.008349422604f, -0.018150763354f, -0.100578898008f, 1.118729661363f };

inline void Mul3(const float m[9], const float v[3], float out[3])
{
    for (int r = 0; r < 3; ++r)
        out[r] = m[r * 3] * v[0] + m[r * 3 + 1] * v[1] + m[r * 3 + 2] * v[2];
}
}
