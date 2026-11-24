#pragma once
// Far-cascade cache: the maths shared by src/sun_cache.cpp and tools/suncache_test (header only, no D3D).
//
// Matrices are 16 doubles, row-major, acting on column vectors: out[r] = sum_c m[r * 4 + c] * in[c]. This is the
// layout of the game's constant buffers (clip[i] = dot(cb0[i], float4(world, 1))).
//
// Caster space: the game's shadow-pass positions are relative to a per-frame origin O (world_abs = world_rel + O).
// A cached cascade was rendered with VP_old at origin O_old; the live frame has VP_new at O_new. A live clip-space
// point maps into the cached map through
//     R = VP_old * Translate(O_new - O_old) * inverse(VP_new)
// The sun cascades are light-space perspective matrices whose rows 0, 1 and 3 are perpendicular to the light, so
// uv is constant along a light ray in both: R maps (uv, any depth) to one cached texel, and the cached depth goes
// back through inverse(R) to the live depth. Evaluate() checks exactly that property numerically.

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace suncache::math
{
inline void Mul(const double a[16], const double b[16], double out[16])
{
    double t[16];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
        {
            double s = 0.0;
            for (int k = 0; k < 4; ++k)
                s += a[r * 4 + k] * b[k * 4 + c];
            t[r * 4 + c] = s;
        }
    for (int i = 0; i < 16; ++i)
        out[i] = t[i];
}

inline void Apply(const double m[16], const double in[4], double out[4])
{
    double t[4];
    for (int r = 0; r < 4; ++r)
        t[r] = m[r * 4] * in[0] + m[r * 4 + 1] * in[1] + m[r * 4 + 2] * in[2] + m[r * 4 + 3] * in[3];
    for (int i = 0; i < 4; ++i)
        out[i] = t[i];
}

// Gauss-Jordan with partial pivoting. false = singular (or not finite).
inline bool Invert(const double m[16], double out[16])
{
    double a[4][8];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
        {
            if (!std::isfinite(m[r * 4 + c]))
                return false;
            a[r][c] = m[r * 4 + c];
            a[r][4 + c] = r == c ? 1.0 : 0.0;
        }
    for (int col = 0; col < 4; ++col)
    {
        int pivot = col;
        for (int r = col + 1; r < 4; ++r)
            if (std::fabs(a[r][col]) > std::fabs(a[pivot][col]))
                pivot = r;
        if (std::fabs(a[pivot][col]) < 1e-18)
            return false;
        if (pivot != col)
            for (int c = 0; c < 8; ++c)
                std::swap(a[pivot][c], a[col][c]);
        const double inv = 1.0 / a[col][col];
        for (int c = 0; c < 8; ++c)
            a[col][c] *= inv;
        for (int r = 0; r < 4; ++r)
        {
            if (r == col)
                continue;
            const double f = a[r][col];
            if (f == 0.0)
                continue;
            for (int c = 0; c < 8; ++c)
                a[r][c] -= f * a[col][c];
        }
    }
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            out[r * 4 + c] = a[r][4 + c];
    return true;
}

struct Reproj
{
    double r[16]{};    // live clip -> cached clip
    double rinv[16]{}; // cached clip -> live clip
};

// delta = O_new - O_old. false = a matrix is singular.
inline bool BuildReproj(const double vpOld[16], const double vpNew[16], const double delta[3], Reproj& out)
{
    double invNew[16], t[16] = { 1, 0, 0, delta[0], 0, 1, 0, delta[1], 0, 0, 1, delta[2], 0, 0, 0, 1 }, a[16];
    if (!Invert(vpNew, invNew))
        return false;
    Mul(vpOld, t, a);
    Mul(a, invNew, out.r);
    return Invert(out.r, out.rinv);
}

// Clip (x, y in -1..1, y up; z in 0..1) -> uv (0..1, v down) of the cached map. false = behind the projection.
inline bool ToCachedUv(const double r[16], double x, double y, double z, double uv[2])
{
    const double in[4] = { x, y, z, 1.0 };
    double q[4];
    Apply(r, in, q);
    if (!(q[3] > 1e-9))
        return false;
    uv[0] = 0.5 + 0.5 * q[0] / q[3];
    uv[1] = 0.5 - 0.5 * q[1] / q[3];
    return std::isfinite(uv[0]) && std::isfinite(uv[1]);
}

struct Coverage
{
    bool valid = false;        // every sample projects in front of the cached projection
    double excessTexels = 0.0; // how far the live cascade reaches past the cached map's edge (0 = contained)
    double depthShiftTexels = 0.0; // uv change along depth: > ~0.5 means the light direction differs (cache unusable)
    double maxScale = 1.0;     // largest cached-texels-per-live-texel ratio (> 1: live texels skip cached ones)
    double minScale = 1.0;     // smallest (< 1: the cached map is magnified)
};

// Samples a 9 x 9 grid of the live cascade (corners and edges included).
inline Coverage Evaluate(const double r[16], double size)
{
    constexpr int kN = 9;
    Coverage c;
    c.valid = true;
    c.maxScale = 0.0;
    c.minScale = 1e30;
    double uv[kN][kN][2];
    for (int j = 0; j < kN && c.valid; ++j)
        for (int i = 0; i < kN; ++i)
        {
            const double x = -1.0 + 2.0 * i / (kN - 1), y = -1.0 + 2.0 * j / (kN - 1);
            double nearUv[2], farUv[2];
            if (!ToCachedUv(r, x, y, 0.5, uv[j][i]) || !ToCachedUv(r, x, y, 0.05, nearUv) ||
                !ToCachedUv(r, x, y, 0.95, farUv))
            {
                c.valid = false;
                break;
            }
            const double shift = std::max(std::fabs(nearUv[0] - farUv[0]), std::fabs(nearUv[1] - farUv[1])) * size;
            c.depthShiftTexels = std::max(c.depthShiftTexels, shift);
            const double ex = std::max(std::max(-uv[j][i][0], uv[j][i][0] - 1.0),
                std::max(-uv[j][i][1], uv[j][i][1] - 1.0)) * size;
            c.excessTexels = std::max(c.excessTexels, ex);
        }
    if (!c.valid)
    {
        c.excessTexels = 1e30;
        c.maxScale = c.minScale = 1.0;
        return c;
    }
    const double step = 1.0 / (kN - 1); // live uv distance between neighbouring samples
    for (int j = 0; j < kN; ++j)
        for (int i = 0; i < kN; ++i)
        {
            if (i + 1 < kN)
            {
                const double s = std::hypot(uv[j][i + 1][0] - uv[j][i][0], uv[j][i + 1][1] - uv[j][i][1]) / step;
                c.maxScale = std::max(c.maxScale, s);
                c.minScale = std::min(c.minScale, s);
            }
            if (j + 1 < kN)
            {
                const double s = std::hypot(uv[j + 1][i][0] - uv[j][i][0], uv[j + 1][i][1] - uv[j][i][1]) / step;
                c.maxScale = std::max(c.maxScale, s);
                c.minScale = std::min(c.minScale, s);
            }
        }
    return c;
}

// Origin votes (one per static caster seen in both frames). The consensus is the largest group of votes within tol
// of one of them; it needs at least minAgree members and minFraction of all votes. out = the group's mean.
struct Vote
{
    double v[3]{};
};

inline bool Consensus(const Vote* votes, size_t count, double tol, size_t minAgree, double minFraction, double out[3],
    size_t* agreeing = nullptr)
{
    size_t best = 0, bestIndex = 0;
    for (size_t i = 0; i < count; ++i)
    {
        size_t n = 0;
        for (size_t k = 0; k < count; ++k)
            if (std::fabs(votes[k].v[0] - votes[i].v[0]) <= tol && std::fabs(votes[k].v[1] - votes[i].v[1]) <= tol &&
                std::fabs(votes[k].v[2] - votes[i].v[2]) <= tol)
                ++n;
        if (n > best)
        {
            best = n;
            bestIndex = i;
        }
    }
    if (agreeing)
        *agreeing = best;
    if (best < minAgree || static_cast<double>(best) < minFraction * static_cast<double>(count))
        return false;
    double sum[3]{};
    for (size_t k = 0; k < count; ++k)
        if (std::fabs(votes[k].v[0] - votes[bestIndex].v[0]) <= tol &&
            std::fabs(votes[k].v[1] - votes[bestIndex].v[1]) <= tol &&
            std::fabs(votes[k].v[2] - votes[bestIndex].v[2]) <= tol)
            for (int a = 0; a < 3; ++a)
                sum[a] += votes[k].v[a];
    for (int a = 0; a < 3; ++a)
        out[a] = sum[a] / static_cast<double>(best);
    return true;
}

// The light axis of a cascade matrix: the direction along which uv does not change (cross of rows 0 and 1 for the
// game's matrices, whose row 3 is perpendicular to it too). Unit length; false if degenerate.
inline bool LightAxis(const double vp[16], double out[3])
{
    const double a[3] = { vp[0], vp[1], vp[2] }, b[3] = { vp[4], vp[5], vp[6] };
    const double c[3] = { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
    const double len = std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
    if (!(len > 1e-12))
        return false;
    for (int i = 0; i < 3; ++i)
        out[i] = c[i] / len;
    return true;
}
}
