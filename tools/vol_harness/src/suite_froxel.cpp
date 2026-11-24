// Suite 3: froxel maths. Oracle checks (the closed forms the GPU passes are held to) run always; the implementer's
// passes are bound by fog_adapter.cpp once shaders/vol/ exists.
#include "fog_adapter.h"
#include "oracle.h"

#include <algorithm>

namespace vh
{
namespace
{
using namespace oracle;

void SliceOracle()
{
    const double n = 64, nearZ = 0.5, farZ = 150;
    double worst = 0;
    bool mono = true;
    double prev = -1;
    for (int i = 0; i <= 6400; ++i)
    {
        const double s = i / 100.0;
        const double z = SliceToDepth(s, n, nearZ, farZ);
        worst = std::max(worst, std::fabs(DepthToSlice(z, n, nearZ, farZ) - s));
        mono = mono && z > prev;
        prev = z;
    }
    CheckNear(SliceToDepth(0, n, nearZ, farZ), nearZ, 1e-12, "oracle: slice 0 = near");
    CheckNear(SliceToDepth(n, n, nearZ, farZ), farZ, 1e-9, "oracle: slice N = MaxDistance");
    Check(worst < 1e-9 && mono, "oracle: slice <-> depth round trip, monotonic", Fmt("max err %.2e", worst));
}

void HgOracle()
{
    for (double g : { -0.9, -0.6, 0.0, 0.3, 0.6, 0.9 })
    {
        // integrate over the sphere in mu = cos(theta): 2 pi * int_{-1}^{1} p(mu) dmu (Simpson, dense near mu = 1)
        const int steps = 200000;
        double sum = 0, mean = 0;
        for (int i = 0; i <= steps; ++i)
        {
            const double mu = -1.0 + 2.0 * i / steps;
            const double w = (i == 0 || i == steps) ? 1 : (i % 2 ? 4 : 2);
            sum += w * Hg(g, mu);
            mean += w * Hg(g, mu) * mu;
        }
        sum *= 2.0 * kPi * (2.0 / steps) / 3.0;
        mean *= 2.0 * kPi * (2.0 / steps) / 3.0;
        CheckNear(sum, 1.0, 2e-5, "oracle: HG integrates to 1 over the sphere", Fmt("g %.1f", g));
        CheckNear(mean, g, 2e-5, "oracle: HG mean cosine = g", Fmt("g %.1f", g));
    }
}

void MediumOracle()
{
    // The energy-conserving per-slice integration (S - S*T)/sigmaT accumulated front to back reproduces the closed
    // form exactly for a homogeneous medium; the GPU integrator is held to the closed form.
    const double L = 3.0, phase = Hg(0.6, 0.4), n = 64, nearZ = 0.5, farZ = 150;
    for (double sigma : { 0.0, 0.002, 0.02, 0.2, 2.0 })
    {
        const double sigmaS = sigma * 0.9;
        double T = 1, S = 0, naive = 0;
        double z0 = 0;
        for (int s = 0; s < n; ++s)
        {
            const double z1 = SliceToDepth(s + 1, n, nearZ, farZ);
            const double dz = z1 - z0;
            const double Ts = std::exp(-sigma * dz);
            const double src = L * phase * sigmaS;
            S += T * (sigma > 0 ? (src - src * Ts) / sigma : src * dz);
            naive += T * src * dz;
            T *= Ts;
            z0 = z1;
        }
        CheckNear(T, Transmittance(sigma, farZ), 1e-12, "oracle: slab product = exp(-sigma d)", Fmt("sigma %.3g", sigma));
        CheckNear(S, InScatter(L, phase, sigmaS, sigma, farZ), 1e-9 * std::max(1.0, S), "oracle: per-slice integral = closed form",
            Fmt("sigma %.3g", sigma));
        if (sigma >= 0.2)
            Info(Fmt("naive Riemann in-scatter at sigma %.2g: %.4g vs closed form %.4g (%.0f%% off; a non-energy-conserving "
                     "integrator fails the GPU check)",
                sigma, naive, S, 100.0 * (naive / S - 1)));
    }
}

void Run()
{
    SliceOracle();
    HgOracle();
    MediumOracle();
    FogSuiteFroxel();
    FogInjectPositions();
}
Register reg(3, "froxel maths (slicing, HG, homogeneous medium, energy)", &Run);
}
}
