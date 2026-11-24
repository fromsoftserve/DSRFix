#include "mirror.h"

#include <algorithm>

namespace vh
{
Lookup CascadeLookup(const Fixture& f, V3 p)
{
    Lookup l;
    l.viewZ = DotRow(f.vc[3], p);
    int n = 0;
    for (int i = 0; i < 4; ++i)
        n += f.splits[i] < l.viewZ ? 1 : 0;
    l.slice = n - 1;
    if (l.slice < 0)
        return l;
    const Cascade& c = f.c[l.slice];
    double x = DotRow(c.x, p), y = DotRow(c.y, p), z = DotRow(c.z, p), w = DotRow(c.w, p);
    l.px = x; l.py = y; l.pz = z; l.pw = w;
    const double cl[4] = { c.clamp[0] * w, c.clamp[1] * w, c.clamp[2] * w, c.clamp[3] * w };
    l.inRect = !(x < cl[0] || y < cl[1] || cl[2] < x || cl[3] < y);
    if (x < cl[0]) x -= w;
    if (y < cl[1]) y -= w;
    if (cl[2] < x) x += w;
    if (cl[3] < y) y += w;
    l.u = x / w;
    l.v = y / w;
    l.z = z / w;
    return l;
}

namespace
{
M4 InvVc(const Fixture& f)
{
    M4 inv;
    Inverse(FromRows(f.vc), inv);
    return inv;
}
}

V3 Unproject(const Fixture& f, double ndcX, double ndcY, double depth)
{
    const auto o = Mul(InvVc(f), { ndcX, ndcY, depth, 1.0 });
    return { o[0] / o[3], o[1] / o[3], o[2] / o[3] };
}

V3 Eye(const Fixture& f)
{
    const auto o = Mul(InvVc(f), { 0, 0, 1, 0 });
    return { o[0] / o[3], o[1] / o[3], o[2] / o[3] };
}

V3 PointAtViewZ(const Fixture& f, double ndcX, double ndcY, double viewZ)
{
    const V3 a = Unproject(f, ndcX, ndcY, 0.2), b = Unproject(f, ndcX, ndcY, 0.9);
    const double za = DotRow(f.vc[3], a), zb = DotRow(f.vc[3], b);
    const double t = (viewZ - za) / (zb - za);
    return a + (b - a) * t;
}

double ClipDepth(const Fixture& f, V3 p) { return DotRow(f.vc[2], p) / DotRow(f.vc[3], p); }

V3 UvNullDir(const Cascade& c) { return Norm(Cross(Xyz(c.x), Xyz(c.y))); }

bool Scene::Filled(double x, double z) const
{
    if (std::fabs(x) >= extent || std::fabs(z) >= extent)
        return false;
    const long long i = static_cast<long long>(std::floor(x / cell)), k = static_cast<long long>(std::floor(z / cell));
    return ((i + k) & 1) == 0;
}

double Scene::Visibility(V3 p, V3 d) const
{
    if (d.y >= 0)
        return 1.0;
    const double t = (plateY - p.y) / -d.y;
    if (t <= 0)
        return 1.0;
    const V3 q = p - d * t;
    return Filled(q.x, q.z) ? 0.0 : 1.0;
}

double Scene::EdgeDistance(V3 p, V3 d) const
{
    if (d.y >= 0)
        return 1e9;
    const double t = (plateY - p.y) / -d.y;
    const V3 q = p - d * t;
    auto edge = [&](double a) {
        const double r = a / cell - std::floor(a / cell);
        return std::min(r, 1.0 - r) * cell;
    };
    double e = std::min(edge(q.x), edge(q.z));
    e = std::min(e, std::fabs(std::fabs(q.x) - extent));
    e = std::min(e, std::fabs(std::fabs(q.z) - extent));
    return e;
}

double Atlas::Depth(int x, int y) const
{
    return static_cast<double>(static_cast<float>(texels[static_cast<size_t>(y) * size + x] & 0xffffffu) /
        16777215.0f);
}

void BuildAtlas(const Fixture& f, const Scene& s, Atlas& a, int size)
{
    a.size = size;
    a.texels.assign(static_cast<size_t>(size) * size, 0xffffffu);
    for (int k = 0; k < 4; ++k)
    {
        const Cascade& c = f.c[k];
        const int x0 = static_cast<int>(c.clamp[0] * size), x1 = static_cast<int>(c.clamp[2] * size);
        const int y0 = static_cast<int>(c.clamp[1] * size), y1 = static_cast<int>(c.clamp[3] * size);
        for (int ty = y0; ty < y1; ++ty)
            for (int tx = x0; tx < x1; ++tx)
            {
                const double u = (tx + 0.5) / size, v = (ty + 0.5) / size;
                // (X - uW).p + (X.w - uW.w) = 0, (Y - vW).p + (Y.w - vW.w) = 0, p.y = plateY
                const double a1 = c.x[0] - u * c.w[0], b1 = c.x[1] - u * c.w[1], c1 = c.x[2] - u * c.w[2];
                const double d1 = c.x[3] - u * c.w[3];
                const double a2 = c.y[0] - v * c.w[0], b2 = c.y[1] - v * c.w[1], c2 = c.y[2] - v * c.w[2];
                const double d2 = c.y[3] - v * c.w[3];
                const double r1 = -(b1 * s.plateY + d1), r2 = -(b2 * s.plateY + d2);
                const double det = a1 * c2 - c1 * a2;
                if (std::fabs(det) < 1e-12)
                    continue;
                const V3 p{ (r1 * c2 - c1 * r2) / det, s.plateY, (a1 * r2 - r1 * a2) / det };
                if (!s.Filled(p.x, p.z))
                    continue;
                const double w = DotRow(c.w, p);
                if (w <= 0)
                    continue;
                const double z = std::clamp(DotRow(c.z, p) / w, 0.0, 1.0);
                a.texels[static_cast<size_t>(ty) * size + tx] = static_cast<uint32_t>(std::lround(z * 16777215.0));
            }
    }
}

double SampleCmp(const Atlas& a, double u, double v, double ref, int offX, int offY)
{
    const float r = std::clamp(static_cast<float>(ref), 0.0f, 1.0f);
    const double x = u * a.size - 0.5 + offX, y = v * a.size - 0.5 + offY;
    const double fx0 = std::floor(x), fy0 = std::floor(y);
    const double fx = x - fx0, fy = y - fy0;
    const int x0 = static_cast<int>(fx0), y0 = static_cast<int>(fy0);
    auto tap = [&](int tx, int ty) {
        const double t = (tx < 0 || ty < 0 || tx >= a.size || ty >= a.size) ? 0.0 : a.Depth(tx, ty);
        return static_cast<double>(r) > t ? 1.0 : 0.0;
    };
    return (1 - fx) * (1 - fy) * tap(x0, y0) + fx * (1 - fy) * tap(x0 + 1, y0) + (1 - fx) * fy * tap(x0, y0 + 1) +
        fx * fy * tap(x0 + 1, y0 + 1);
}

double Pcf(const Fixture& f, const Atlas& a, V3 p, Lookup* out)
{
    const Lookup l = CascadeLookup(f, p);
    if (out)
        *out = l;
    if (l.slice < 0)
        return -1.0;
    double s = 0;
    for (int j = -1; j <= 1; ++j)
        for (int i = -1; i <= 1; ++i)
            s += SampleCmp(a, l.u, l.v, l.z, i, j);
    return std::min(s / 9.0, 1.0);
}
}
