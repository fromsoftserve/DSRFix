// vol_harness: closed-form references for the fog passes (froxel slicing, HG phase, homogeneous medium).
// These are the expected values the implementer's GPU passes are compared against.
#pragma once

#include <cmath>

namespace vh::oracle
{
constexpr double kPi = 3.14159265358979323846;

// Exponential slicing (contract §5): slice s in [0, n] <-> view depth in [nearZ, farZ].
inline double SliceToDepth(double s, double n, double nearZ, double farZ) { return nearZ * std::pow(farZ / nearZ, s / n); }
inline double DepthToSlice(double z, double n, double nearZ, double farZ) { return n * std::log(z / nearZ) / std::log(farZ / nearZ); }

// Henyey-Greenstein, normalised over the sphere (1/sr). cosTheta = dot(view ray dir, light travel dir).
inline double Hg(double g, double cosTheta)
{
    const double d = 1.0 + g * g - 2.0 * g * cosTheta;
    return (1.0 - g * g) / (4.0 * kPi * d * std::sqrt(d));
}

// Homogeneous medium along a ray of length d, constant sun radiance L * phase, scattering sigmaS, extinction sigmaT.
inline double Transmittance(double sigmaT, double d) { return std::exp(-sigmaT * d); }
inline double InScatter(double L, double phase, double sigmaS, double sigmaT, double d)
{
    if (sigmaT <= 0)
        return L * phase * sigmaS * d;
    return L * phase * sigmaS * (1.0 - std::exp(-sigmaT * d)) / sigmaT;
}
// The same with a visibility step: lit (V = 1) for t < a, shadowed beyond (a shaft that ends at distance a).
inline double InScatterLitUntil(double L, double phase, double sigmaS, double sigmaT, double a, double d)
{
    return InScatter(L, phase, sigmaS, sigmaT, std::fmin(a, d));
}
}
