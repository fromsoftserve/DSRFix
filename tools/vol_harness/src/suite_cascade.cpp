// Suite 1: cascade selection and atlas mapping on the captured matrices (CPU), and the sun direction against the
// matrices (the in-numbers form of "the fog light direction is the map's directional light").
#include "mirror.h"

#include <algorithm>

namespace vh
{
namespace
{
bool Sunless(const Fixture& f) { return f.dir[0] == 0.0f || (std::fabs(f.dir[1] + 1.0f) < 1e-5f && std::fabs(f.dir[0]) < 1e-5f); }

void SunDirection(const Fixture& f)
{
    const V3 dir = Norm({ f.dir[0], f.dir[1], f.dir[2] });
    const bool sunless = Sunless(f);
    double worstNull = 0, worstZ = 1e9;
    V3 null0 = UvNullDir(f.c[0]);
    for (int k = 0; k < 4; ++k)
    {
        const Cascade& c = f.c[k];
        const V3 n = UvNullDir(c);
        const double a = std::min(AngleDeg(n, dir), 180.0 - AngleDeg(n, dir));
        const double az = AngleDeg(Xyz(c.z), dir);
        const double wDot = std::fabs(Dot(Norm(Xyz(c.w)), dir));
        const double zDot = Dot(Xyz(c.z), dir);
        worstNull = std::max(worstNull, a);
        worstZ = std::min(worstZ, std::min(az, 180.0 - az));
        const std::string ctx = Fmt("%s c%d", f.name, k);
        if (sunless)
        {
            Info(Fmt("%s: sunless (dummy dir); uv-null angle %.3f deg, z-row angle %.2f deg (not checked)", ctx.c_str(), a, az));
            continue;
        }
        Check(a < 0.25, "sun: ShadowLightDir parallel to the cascade's constant-uv axis cross(X,Y)",
            Fmt("%s angle %.4f deg", ctx.c_str(), a));
        Check(wDot < 2e-3, "sun: w row perpendicular to ShadowLightDir (perspective axis is not the light axis)",
            Fmt("%s |W.d|/|W| = %.2e", ctx.c_str(), wDot));
        Check(zDot > 0, "sun: depth grows along light travel (Z.d > 0, needed for cmp GREATER = shadowed)",
            Fmt("%s Z.d = %.4g", ctx.c_str(), zDot));
        const double share = AngleDeg(n, null0);
        Check(std::min(share, 180.0 - share) < 0.25, "sun: all cascades share one light axis",
            Fmt("%s vs c0 %.4f deg", ctx.c_str(), std::min(share, 180.0 - share)));
    }
    if (!sunless)
        std::printf("    sun  %-8s dir (%.4f %.4f %.4f): uv-null axis max %.4f deg; z-row (probe 'mtxZ') min %.2f deg\n",
            f.name, dir.x, dir.y, dir.z, worstNull, worstZ);
    else
        std::printf("    sun  %-8s sunless dummy dir (0,-1,0): uv-null axis %.3f deg from it (informational)\n", f.name,
            worstNull);
}

void Selection(const Fixture& f)
{
    // Slice index: strictly greater than StartDist[k] selects k. Points on several view rays.
    const double rays[5][2] = { { 0, 0 }, { -0.9, -0.9 }, { 0.9, -0.9 }, { -0.9, 0.9 }, { 0.6, 0.2 } };
    for (int k = 1; k < 4; ++k)
        for (const auto& r : rays)
        {
            const double s = f.splits[k];
            const V3 below = PointAtViewZ(f, r[0], r[1], s * (1 - 1e-4));
            const V3 above = PointAtViewZ(f, r[0], r[1], s * (1 + 1e-4));
            const Lookup lb = CascadeLookup(f, below), la = CascadeLookup(f, above);
            Check(lb.slice == k - 1 && la.slice == k, "select: split boundary picks k-1 below, k above",
                Fmt("%s split %d (%.2f m) ray (%.1f,%.1f): got %d / %d", f.name, k, s, r[0], r[1], lb.slice, la.slice));
        }
    const V3 far = PointAtViewZ(f, 0, 0, 1000.0);
    Check(CascadeLookup(f, far).slice == 3, "select: beyond the last split stays slice 3", f.name);
}

void Coverage(const Fixture& f)
{
    // Every point of the view frustum inside [split k, split k+1] should be inside cascade k's clamp rect.
    int caught[3]{};
    double coverage[3]{};
    auto inCascade = [&](int c, V3 p) {
        const Cascade& cs = f.c[c];
        const double w = DotRow(cs.w, p), u = DotRow(cs.x, p) / w, v = DotRow(cs.y, p) / w;
        return w > 0 && u >= cs.clamp[0] && u <= cs.clamp[2] && v >= cs.clamp[1] && v <= cs.clamp[3];
    };
    for (int k = 0; k < 3; ++k)
    {
        int in = 0, total = 0, missUp = 0, missFar = 0, missEdge = 0;
        for (int iz = 0; iz <= 8; ++iz)
        {
            const double z0 = std::max<double>(f.splits[k], 0.3), z1 = f.splits[k + 1];
            const double vz = z0 + (z1 - z0) * (iz / 8.0) * 0.999;
            for (int iy = 0; iy <= 8; ++iy)
                for (int ix = 0; ix <= 8; ++ix)
                {
                    const V3 p = PointAtViewZ(f, -1 + ix / 4.0, -1 + iy / 4.0, vz);
                    if (inCascade(k, p))
                        continue;
                    for (int c = k + 1; c < 4; ++c)
                        if (inCascade(c, p))
                        {
                            ++caught[k];
                            break;
                        }
                }
        }
        for (int iz = 0; iz <= 8; ++iz)
        {
            const double z0 = std::max<double>(f.splits[k], 0.3), z1 = f.splits[k + 1];
            const double vz = z0 + (z1 - z0) * (iz / 8.0) * 0.999;
            for (int iy = 0; iy <= 8; ++iy)
                for (int ix = 0; ix <= 8; ++ix)
                {
                    const V3 p = PointAtViewZ(f, -1 + ix / 4.0, -1 + iy / 4.0, vz);
                    const Lookup l = CascadeLookup(f, p);
                    ++total;
                    const bool hit = l.slice == k && l.inRect;
                    in += hit ? 1 : 0;
                    if (!hit)
                    {
                        missUp += iy > 4 ? 1 : 0;
                        missFar += iz >= 4 ? 1 : 0;
                        missEdge += (ix == 0 || ix == 8 || iy == 0 || iy == 8) ? 1 : 0;
                    }
                }
        }
        // A game fact, not an implementer check: the cascade fit does not always cover the whole frustum slice (see
        // FINDINGS F2). Report the fraction, and whether a later cascade catches the misses (fog fallback).
        Info(Fmt("%s c%d: %d/%d frustum-slice samples inside its rect (%.1f%%); of the misses: %d upper screen half, "
                 "%d far half of the slice, %d on the screen border; caught by a later cascade: %d",
            f.name, k, in, total, 100.0 * in / total, missUp, missFar, missEdge, caught[k]));
        coverage[k] = 100.0 * in / total;
    }
    // Cascade 3 has no far split: find how far along the view it covers (centre ray and the four corners).
    double reach = 1e9;
    const double rays[5][2] = { { 0, 0 }, { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, 1 } };
    for (const auto& r : rays)
    {
        double lastIn = f.splits[3];
        for (double vz = f.splits[3]; vz < 5000; vz *= 1.01)
        {
            if (!CascadeLookup(f, PointAtViewZ(f, r[0], r[1], vz)).inRect)
                break;
            lastIn = vz;
        }
        reach = std::min(reach, lastIn);
    }
    Info(Fmt("%s: cascade 3 covers the whole frustum to view z %.1f m (splits %.1f/%.1f/%.1f); beyond it the receiver "
             "lookup pushes out of [0,1] and reads the border",
        f.name, reach, f.splits[1], f.splits[2], f.splits[3]));
    // Push semantics: a point outside its rect must land outside [0,1] (so it reads the border, never another quadrant).
    int bad = 0, pushed = 0;
    for (double vz = 0.5; vz < 3000; vz *= 1.15)
        for (int iy = 0; iy <= 4; ++iy)
            for (int ix = 0; ix <= 4; ++ix)
            {
                const Lookup l = CascadeLookup(f, PointAtViewZ(f, -1.6 + ix * 0.8, -1.6 + iy * 0.8, vz));
                if (l.slice < 0 || l.inRect)
                {
                    if (l.slice >= 0)
                    {
                        const Cascade& c = f.c[l.slice];
                        bad += (l.u < c.clamp[0] - 1e-6 || l.u > c.clamp[2] + 1e-6 || l.v < c.clamp[1] - 1e-6 ||
                                   l.v > c.clamp[3] + 1e-6) ? 1 : 0;
                    }
                    continue;
                }
                ++pushed;
                bad += (l.u >= 0 && l.u <= 1 && l.v >= 0 && l.v <= 1) ? 1 : 0;
            }
    Check(bad == 0, "map: in-rect uv stays inside its quadrant, pushed uv leaves [0,1]",
        Fmt("%s: %d bad (%d pushed samples)", f.name, bad, pushed));
}

void Continuity(const Fixture& f)
{
    // At each split the same world point must be inside both neighbouring cascades, and a step along the light keeps
    // its uv in both (same light ray), so the shadow is continuous across the split even though uv jumps quadrant.
    const V3 n = UvNullDir(f.c[0]);
    int bothIn = 0, bothTotal = 0;
    for (int k = 1; k < 4; ++k)
        for (int r = 0; r < 9; ++r)
        {
            const double nx = -0.9 + 0.9 * (r % 3), ny = -0.9 + 0.9 * (r / 3);
            const V3 p = PointAtViewZ(f, nx, ny, f.splits[k]);
            bool ok = true;
            std::string why;
            for (int c = k - 1; c <= k; ++c)
            {
                const Cascade& cs = f.c[c];
                auto uv = [&](V3 q, double& u, double& v) {
                    const double w = DotRow(cs.w, q);
                    u = DotRow(cs.x, q) / w;
                    v = DotRow(cs.y, q) / w;
                };
                double u0, v0, u1, v1;
                uv(p, u0, v0);
                uv(p + n * 2.0, u1, v1);
                const bool in = u0 >= cs.clamp[0] && u0 <= cs.clamp[2] && v0 >= cs.clamp[1] && v0 <= cs.clamp[3];
                const double drift = std::max(std::fabs(u1 - u0), std::fabs(v1 - v0)) * 4096.0;
                if (drift > 0.05)
                {
                    ok = false;
                    why += Fmt(" c%d drift %.3f texel", c, drift);
                }
                ++bothTotal;
                bothIn += in ? 1 : 0;
            }
            Check(ok, "continuity: a split point keeps one light ray (constant uv along the axis) in both cascades",
                Fmt("%s split %d ndc (%.1f,%.1f)%s", f.name, k, nx, ny, why.c_str()));
        }
    Info(Fmt("%s: split points inside the rect of both neighbouring cascades: %d/%d", f.name, bothIn, bothTotal));
}

void Footprint(const Fixture& f)
{
    std::string s;
    for (int k = 0; k < 4; ++k)
    {
        const double vz = k < 3 ? 0.5 * (std::max<double>(f.splits[k], 1.0) + f.splits[k + 1]) : f.splits[3] * 1.5;
        const V3 p = PointAtViewZ(f, 0, 0, vz);
        const Lookup a = CascadeLookup(f, p), b = CascadeLookup(f, p + V3{ 0.1, 0, 0 }), c = CascadeLookup(f, p + V3{ 0, 0, 0.1 });
        const double du = std::hypot(b.u - a.u, b.v - a.v), dv = std::hypot(c.u - a.u, c.v - a.v);
        const double texel = 0.1 / (std::max(du, dv) * 4096.0);
        s += Fmt(" c%d %.1f cm", k, texel * 100.0);
    }
    const V3 e = Eye(f);
    Info(Fmt("%s: atlas texel at slice centre:%s; eye in receiver space (%.3f, %.3f, %.3f)", f.name, s.c_str(), e.x, e.y, e.z));
}

void Run()
{
    for (const Fixture& f : Fixtures())
    {
        SunDirection(f);
        Selection(f);
        Coverage(f);
        Continuity(f);
        Footprint(f);
    }
}
Register reg(1, "cascade selection, atlas mapping, sun direction", &Run);
}
}
