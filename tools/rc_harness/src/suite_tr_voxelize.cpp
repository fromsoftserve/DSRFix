// Suite "tracer-voxelize": the caster replay of docs/rc-tracer.md §3. The real GSVoxelize / PSVoxelize
// (shaders/rc/rc_voxel.hlsl, RC_PASS_VOXELIZE) rasterize synthetic casters into RcVoxOcc, bound as OnCaster binds them
// (src/rc_voxel.cpp): GS b0 caster camera, b1 game VS cb0 (gVP rows), b2 RcVoxel; PS b2; occupancy UAV u0 through
// OMSetRenderTargetsAndUnorderedAccessViews with no targets; 128x128 viewport; no-cull / no-depth-clip rasterizer.
// A harness VS (rc_voxelize_vs.hlsl) stands in for the game's caster VS: clip = gVP . (camera-relative world, 1).
//
// Casters: 1 cm thick walls (axis-aligned, tilted 30 deg, normal near (1,1,1)) as closed 12-triangle boxes, and a
// sliver triangle; camera at +-1e4 m. Modes per device:
//   dilate       RcVoxSize.w = 0, plain rasterizer (the GS dilation path: FL 11_0, or Conservative=0)
//   conservative RcVoxSize.w = 1, D3D11_CONSERVATIVE_RASTERIZATION_MODE_ON (where the device has tier >= 1)
//   thin         RcCasterCell.w = 1, plain rasterizer (AlphaCasters=1 centre sampling; negative control)
// Checks against an exact double CPU reference (triangle / voxel-cube SAT):
//   - required for dilate and conservative: no ray crossing a wall leaks through the read-back occupancy (exact DDA
//     at every level), and every voxel containing a point of a wall face is set ("no holes");
//   - strict conservative coverage (every voxel the caster's surface touches, shrunk by 1e-3 voxel) is reported per
//     case, and required where the doc promises it;
//   - over-coverage: every set voxel lies within 2 voxels of the caster (depth span <= 1 voxel per side plus the
//     conservative-raster uncertainty region; a sanity bound, thickening is not a correctness issue);
//   - thin must miss voxels on the sliver (shows the strict check can fail).
// Devices: the run's device, a second device at FL 12_1 (the game's device), and WARP 11_0 when the run is not WARP.
#include "tracer.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>

namespace rch {
namespace {

using namespace tracer;

D3 cross(const D3& a, const D3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}
double len(const D3& a) { return std::sqrt(dot(a, a)); }

using Tri = std::array<D3, 3>;

// Akenine-Moller triangle / AABB overlap (separating axes), double. Box centre c, half size h.
bool triBox(const D3& c, double h, const Tri& t)
{
    const D3 v[3] = { sub(t[0], c), sub(t[1], c), sub(t[2], c) };
    const D3 e[3] = { sub(v[1], v[0]), sub(v[2], v[1]), sub(v[0], v[2]) };
    for (int i = 0; i < 3; ++i) {
        const double lo = std::min({ v[0][i], v[1][i], v[2][i] }), hi = std::max({ v[0][i], v[1][i], v[2][i] });
        if (lo > h || hi < -h)
            return false;
    }
    for (int a = 0; a < 3; ++a) {
        for (int ei = 0; ei < 3; ++ei) {
            D3 axis{};
            axis = cross(D3{ a == 0 ? 1.0 : 0.0, a == 1 ? 1.0 : 0.0, a == 2 ? 1.0 : 0.0 }, e[ei]);
            if (dot(axis, axis) < 1e-30)
                continue;
            const double p0 = dot(axis, v[0]), p1 = dot(axis, v[1]), p2 = dot(axis, v[2]);
            const double r = h * (std::abs(axis[0]) + std::abs(axis[1]) + std::abs(axis[2]));
            if (std::min({ p0, p1, p2 }) > r || std::max({ p0, p1, p2 }) < -r)
                return false;
        }
    }
    const D3 n = cross(e[0], e[1]);
    const double d = dot(n, v[0]);
    const double r = h * (std::abs(n[0]) + std::abs(n[1]) + std::abs(n[2]));
    return std::abs(d) <= r;
}

// Distance from point p to triangle t (Ericson, closest point on triangle).
double pointTri(const D3& p, const Tri& t)
{
    const D3 a = t[0], b = t[1], c = t[2];
    const D3 ab = sub(b, a), ac = sub(c, a), ap = sub(p, a);
    const double d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0 && d2 <= 0)
        return len(ap);
    const D3 bp = sub(p, b);
    const double d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0 && d4 <= d3)
        return len(bp);
    const double vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0)
        return len(sub(p, add(a, mul(ab, d1 / (d1 - d3)))));
    const D3 cp = sub(p, c);
    const double d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0 && d5 <= d6)
        return len(cp);
    const double vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0)
        return len(sub(p, add(a, mul(ac, d2 / (d2 - d6)))));
    const double va = d3 * d6 - d5 * d4;
    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0)
        return len(sub(p, add(b, mul(sub(c, b), (d4 - d3) / ((d4 - d3) + (d5 - d6))))));
    const double denom = 1.0 / (va + vb + vc);
    return len(sub(p, add(a, add(mul(ab, vb * denom), mul(ac, vc * denom)))));
}

struct Caster {
    std::string name;
    std::vector<Tri> tris; // camera-relative metres
    bool wall = false;
    D3 centre{}, u{}, v{}, n{}; // wall frame: half extents in u / v, half thickness along n
    double hu = 0, hv = 0, hn = 0;
};

Caster wall(const std::string& name, const D3& centre, const D3& normal, const D3& hint, double hu, double hv,
    double thickness)
{
    Caster c;
    c.name = name;
    c.wall = true;
    c.centre = centre;
    c.n = normalize(normal);
    c.u = normalize(cross(hint, c.n));
    c.v = cross(c.n, c.u);
    c.hu = hu;
    c.hv = hv;
    c.hn = 0.5 * thickness;
    D3 p[8];
    for (int i = 0; i < 8; ++i)
        p[i] = add(centre, add(mul(c.u, (i & 1) ? hu : -hu), add(mul(c.v, (i & 2) ? hv : -hv), mul(c.n, (i & 4) ? c.hn : -c.hn))));
    // 6 faces x 2 triangles (winding irrelevant: cull none).
    const int f[6][4] = { { 0, 1, 3, 2 }, { 4, 5, 7, 6 }, { 0, 1, 5, 4 }, { 2, 3, 7, 6 }, { 0, 2, 6, 4 }, { 1, 3, 7, 5 } };
    for (const auto& q : f) {
        c.tris.push_back({ p[q[0]], p[q[1]], p[q[2]] });
        c.tris.push_back({ p[q[0]], p[q[2]], p[q[3]] });
    }
    return c;
}

// gVP rows (clip[i] = dot(row[i], (rel, 1))): an orthographic sun view, optionally with a mild perspective row.
std::array<std::array<float, 4>, 4> sunMatrix(const D3& dir, double extent, bool perspective)
{
    const D3 f = normalize(dir);
    const D3 r = normalize(cross(D3{ 0, 1, 0 }, f));
    const D3 up = cross(f, r);
    std::array<std::array<float, 4>, 4> m{};
    for (int i = 0; i < 3; ++i) {
        m[0][i] = float(r[i] / extent);
        m[1][i] = float(up[i] / extent);
        m[2][i] = float(f[i] / (4.0 * extent));
    }
    m[0][3] = 0.013f;
    m[1][3] = -0.021f;
    m[2][3] = 0.5f;
    m[3] = { perspective ? 0.004f : 0.0f, perspective ? -0.003f : 0.0f, perspective ? 0.002f : 0.0f, 1.0f };
    return m;
}

struct Pipeline {
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11GeometryShader> gs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11RasterizerState> plain, conservative;
    bool hasDevice3 = false;
    UINT tier = 0;
};

bool buildPipeline(Context& ctx, const Gpu& gpu, Pipeline& p, const std::string& tag,
    const fs::path& voxelFile = "rc_voxel.hlsl")
{
    std::string error;
    const auto dirs = shaderDirs(ctx.options);
    auto vs = gpu.compile("rc_voxelize_vs.hlsl", "VSCaster", "vs_5_0", {}, dirs, error);
    if (!ctx.check(vs != nullptr, tag + "harness caster VS compiles")) {
        std::cout << error << "\n";
        return false;
    }
    auto gs = gpu.compile(voxelFile, "GSVoxelize", "gs_5_0", { { "RC_PASS_VOXELIZE", "1" } }, dirs, error);
    if (!ctx.check(gs != nullptr, tag + "GSVoxelize compiles (gs_5_0, /O3 /WX)")) {
        std::cout << error << "\n";
        return false;
    }
    auto ps = gpu.compile(voxelFile, "PSVoxelize", "ps_5_0", { { "RC_PASS_VOXELIZE", "1" } }, dirs, error);
    if (!ctx.check(ps != nullptr, tag + "PSVoxelize compiles (ps_5_0, /O3 /WX)")) {
        std::cout << error << "\n";
        return false;
    }
    auto* dev = gpu.device();
    bool ok = SUCCEEDED(dev->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &p.vs)) &&
        SUCCEEDED(dev->CreateGeometryShader(gs->GetBufferPointer(), gs->GetBufferSize(), nullptr, &p.gs)) &&
        SUCCEEDED(dev->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &p.ps));
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = FALSE;
    ok = ok && SUCCEEDED(dev->CreateRasterizerState(&rd, &p.plain));
    if (!ctx.check(ok, tag + "voxelizer shaders and rasterizer state created"))
        return false;
    // Same capability query as rcv::EnsureResources.
    ComPtr<ID3D11Device3> dev3;
    D3D11_FEATURE_DATA_D3D11_OPTIONS2 o2{};
    p.hasDevice3 = SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dev3)));
    if (p.hasDevice3 && SUCCEEDED(dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &o2, sizeof(o2))))
        p.tier = UINT(o2.ConservativeRasterizationTier);
    if (p.hasDevice3 && p.tier >= 1) {
        D3D11_RASTERIZER_DESC2 r2{};
        r2.FillMode = D3D11_FILL_SOLID;
        r2.CullMode = D3D11_CULL_NONE;
        r2.DepthClipEnable = FALSE;
        r2.ConservativeRaster = D3D11_CONSERVATIVE_RASTERIZATION_MODE_ON;
        ComPtr<ID3D11RasterizerState2> s2;
        if (ctx.check(SUCCEEDED(dev3->CreateRasterizerState2(&r2, &s2)), tag + "conservative rasterizer state created"))
            p.conservative = s2;
    }
    return true;
}

enum class Mode { Dilate, Conservative, Thin };
const char* modeName(Mode m) { return m == Mode::Dilate ? "dilate" : (m == Mode::Conservative ? "conservative" : "thin"); }

// One replay of `caster` into a cleared occupancy buffer, read back as a Grid.
Grid replay(const Gpu& gpu, const Pipeline& p, const Clipmap& cm, const Caster& caster, Mode mode,
    const std::array<std::array<float, 4>, 4>& vp)
{
    std::vector<std::array<float, 4>> verts;
    for (const Tri& t : caster.tris)
        for (const D3& q : t)
            verts.push_back({ float(q[0]), float(q[1]), float(q[2]), 1.0f });
    auto vb = gpu.structuredBuffer(16, uint32_t(verts.size()), verts.data(), false);
    auto vbSrv = gpu.structuredSrv(vb.Get());
    auto vpCb = gpu.constantBuffer(64, vp.data());

    rcv::CasterCamera cam{};
    for (int i = 0; i < 3; ++i) {
        // rcv::PublishFrame (CasterCameraLead 0).
        const double u = cm.cam[i] / cm.voxelSize;
        const double cell = std::floor(u);
        cam.cell[i] = int32_t(cell);
        cam.frac[i] = float(std::clamp(u - cell, 0.0, 0.9999999));
    }
    cam.cell[3] = mode == Mode::Thin ? 1 : 0;
    auto camCb = gpu.constantBuffer(sizeof(cam), &cam);
    const auto k = voxelConstants(cm, nullptr, mode == Mode::Conservative, 1, 0, defaultFlags());
    auto voxCb = gpu.constantBuffer(sizeof(k), &k);
    auto vox = createVoxelBuffers(gpu, cm.levels);

    auto* c = gpu.context();
    c->ClearState();
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(p.vs.Get(), nullptr, 0);
    ID3D11Buffer* vsCb = vpCb.Get();
    c->VSSetConstantBuffers(0, 1, &vsCb);
    ID3D11ShaderResourceView* srv = vbSrv.Get();
    c->VSSetShaderResources(0, 1, &srv);
    c->GSSetShader(p.gs.Get(), nullptr, 0);
    ID3D11Buffer* gsCbs[3] = { camCb.Get(), vpCb.Get(), voxCb.Get() };
    c->GSSetConstantBuffers(0, 3, gsCbs);
    c->PSSetShader(p.ps.Get(), nullptr, 0);
    ID3D11Buffer* psCb = voxCb.Get();
    c->PSSetConstantBuffers(2, 1, &psCb);
    ID3D11UnorderedAccessView* uav = vox.occUav.Get();
    c->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, 1, &uav, nullptr);
    D3D11_VIEWPORT grid{ 0.0f, 0.0f, float(rcv::kRes), float(rcv::kRes), 0.0f, 1.0f };
    c->RSSetViewports(1, &grid);
    c->RSSetState(mode == Mode::Conservative ? p.conservative.Get() : p.plain.Get());
    c->Draw(UINT(verts.size()), 0);
    c->ClearState();

    Grid g(cm);
    const auto bytes = gpu.readBuffer(vox.occ.Get());
    std::memcpy(g.words.data(), bytes.data(), std::min(bytes.size(), g.words.size() * 4));
    return g;
}

struct Coverage {
    uint64_t must = 0, missing = 0;     // strict: voxels the caster surface touches (cube shrunk by 1e-3)
    uint64_t facePoints = 0, faceHoles = 0; // voxels containing sampled points of the wall's big faces
    uint64_t rays = 0, leaks = 0;
    uint64_t set = 0;
    double maxDist = 0; // max distance (voxels of that level) from a set voxel's cube to the caster
    std::string firstMissing, firstHole, firstLeak, worstFar;
};

void evaluate(const Grid& g, const Caster& caster, Coverage& cov, uint64_t seed)
{
    const Clipmap& cm = g.cm;
    for (uint32_t level = 0; level < cm.levels; ++level) {
        const double size = cm.size(level);
        // Strict coverage, triangle by triangle in level-local voxel units.
        std::vector<uint8_t> must(size_t(128) * 128 * 128, 0);
        for (const Tri& t : caster.tris) {
            Tri l = { g.local(level, t[0]), g.local(level, t[1]), g.local(level, t[2]) };
            I3 lo, hi;
            for (int i = 0; i < 3; ++i) {
                lo[i] = std::max(int32_t(std::floor(std::min({ l[0][i], l[1][i], l[2][i] }))) - 1, 0);
                hi[i] = std::min(int32_t(std::floor(std::max({ l[0][i], l[1][i], l[2][i] }))) + 1, 127);
            }
            for (int32_t z = lo[2]; z <= hi[2]; ++z)
                for (int32_t y = lo[1]; y <= hi[1]; ++y)
                    for (int32_t x = lo[0]; x <= hi[0]; ++x) {
                        uint8_t& m = must[(size_t(z) * 128 + y) * 128 + x];
                        if (!m && triBox({ x + 0.5, y + 0.5, z + 0.5 }, 0.5 - 1e-3, l))
                            m = 1;
                    }
        }
        for (int32_t z = 0; z < 128; ++z)
            for (int32_t y = 0; y < 128; ++y)
                for (int32_t x = 0; x < 128; ++x) {
                    const bool on = g.getLocal(level, { x, y, z });
                    if (must[(size_t(z) * 128 + y) * 128 + x]) {
                        ++cov.must;
                        if (!on && ++cov.missing == 1) {
                            std::ostringstream s;
                            s << "L" << level << " local (" << x << "," << y << "," << z << ")";
                            cov.firstMissing = s.str();
                        }
                    }
                    if (!on)
                        continue;
                    ++cov.set;
                    // Distance from the cube to the caster <= centre distance - nothing; use centre distance minus
                    // the half diagonal as a lower bound of the cube distance, reported in voxels.
                    const D3 centre = { (double(cm.origin[level][0] + x) + 0.5) * size - cm.cam[0],
                        (double(cm.origin[level][1] + y) + 0.5) * size - cm.cam[1],
                        (double(cm.origin[level][2] + z) + 0.5) * size - cm.cam[2] };
                    double dmin = 1e300;
                    for (const Tri& t : caster.tris)
                        dmin = std::min(dmin, pointTri(centre, t));
                    const double beyond = std::max(dmin / size - std::sqrt(3.0) / 2.0, 0.0);
                    if (beyond > cov.maxDist) {
                        cov.maxDist = beyond;
                        std::ostringstream s;
                        s << "L" << level << " local (" << x << "," << y << "," << z << ") " << beyond << " vox";
                        cov.worstFar = s.str();
                    }
                }
        if (!caster.wall)
            continue;
        // Face points and crossing rays.
        Rng rng(seed * 977 + level);
        for (int i = 0; i < 4000; ++i) {
            const double a = rng.range(-0.98, 0.98) * caster.hu, b = rng.range(-0.98, 0.98) * caster.hv;
            const double side = (i & 1) ? caster.hn : -caster.hn;
            const D3 p = add(caster.centre, add(mul(caster.u, a), add(mul(caster.v, b), mul(caster.n, side))));
            const D3 lp = g.local(level, p);
            const I3 cell = { int32_t(std::floor(lp[0])), int32_t(std::floor(lp[1])), int32_t(std::floor(lp[2])) };
            if (g.inside(cell)) {
                ++cov.facePoints;
                if (!g.getLocal(level, cell) && ++cov.faceHoles == 1) {
                    std::ostringstream s;
                    s << "L" << level << " local (" << lp[0] << "," << lp[1] << "," << lp[2] << ")";
                    cov.firstHole = s.str();
                }
            }
            // Crossing ray through the mid plane point, up to 60 deg off the normal.
            const D3 mid = add(caster.centre, add(mul(caster.u, a), mul(caster.v, b)));
            const D3 tang = add(mul(caster.u, rng.range(-1, 1)), mul(caster.v, rng.range(-1, 1)));
            D3 d = normalize(add(caster.n, mul(tang, 1.2)));
            if (i & 2)
                d = mul(d, -1.0);
            const double reach = 3.0 * size;
            const D3 o = sub(mid, mul(d, reach));
            const D3 lo = g.local(level, o), le = g.local(level, add(mid, mul(d, reach)));
            const I3 c0 = { int32_t(std::floor(lo[0])), int32_t(std::floor(lo[1])), int32_t(std::floor(lo[2])) };
            const I3 c1 = { int32_t(std::floor(le[0])), int32_t(std::floor(le[1])), int32_t(std::floor(le[2])) };
            if (!g.inside(c0) || !g.inside(c1))
                continue;
            ++cov.rays;
            bool blocked = false;
            for (const Span& s : traverse(g, level, o, d, 0.0, 2.0 * reach))
                if (g.getLocal(level, s.cell)) {
                    blocked = true;
                    break;
                }
            if (!blocked && ++cov.leaks == 1) {
                std::ostringstream s;
                s << "L" << level << " mid local (" << g.local(level, mid)[0] << "," << g.local(level, mid)[1] << ","
                  << g.local(level, mid)[2] << ")";
                cov.firstLeak = s.str();
            }
        }
    }
}

struct DeviceRun {
    std::string tag;
    const Gpu* gpu;
};

const D3 Cams[2] = { { 10000.37, 51.2, -10000.81 }, { -10000.13, -12.6, 10000.66 } };

std::vector<Caster> makeCasters()
{
    std::vector<Caster> casters;
    casters.push_back(wall("axis wall", { 2.0071, -0.43, 1.37 }, { 1, 0, 0 }, { 0, 1, 0 }, 6.3, 5.1, 0.01));
    casters.push_back(wall("30deg wall", { -1.61, 0.77, 3.03 }, { std::cos(0.5236), 0, std::sin(0.5236) },
        { 0, 1, 0 }, 6.1, 5.3, 0.01));
    casters.push_back(wall("(1,1,1) wall", { 0.53, -2.11, -1.29 }, { 1.0, 1.04, 0.97 }, { 0, 1, 0 }, 5.7, 6.2, 0.01));
    Caster s;
    s.name = "sliver";
    const D3 a = { -3.17, 1.03, -2.41 }, dirL = normalize({ 0.83, 0.37, -0.42 });
    const D3 side = normalize(cross(dirL, { 0.2, 1, 0.1 }));
    s.tris.push_back({ a, add(a, mul(dirL, 7.3)), add(add(a, mul(dirL, 7.1)), mul(side, 0.004)) });
    casters.push_back(s);
    return casters;
}

void runDevice(Context& ctx, const DeviceRun& dr, uint64_t& negativeMisses)
{
    const Gpu& gpu = *dr.gpu;
    Pipeline p;
    if (!buildPipeline(ctx, gpu, p, dr.tag))
        return;
    const bool hostConservative = p.hasDevice3 && p.tier >= 1 && p.conservative;
    ctx.note(dr.tag + gpu.adapterName() + " FL " + featureLevelName(gpu.featureLevel()) + ": ID3D11Device3 " +
        (p.hasDevice3 ? "yes" : "no") + ", conservative tier " + std::to_string(p.tier) + " -> host uses " +
        (hostConservative ? "conservative raster (RcVoxSize.w = 1)" : "GS dilation (RcVoxSize.w = 0)"));

    std::vector<Mode> modes = { Mode::Dilate };
    if (p.conservative)
        modes.push_back(Mode::Conservative);
    modes.push_back(Mode::Thin);

    for (int ci = 0; ci < 2; ++ci) {
        const Clipmap cm = clipmapFor(Cams[ci]);
        const auto vp = sunMatrix({ 0.31, -0.82, 0.48 }, 60.0, ci == 1);
        const auto casters = makeCasters();
        for (size_t ki = 0; ki < casters.size(); ++ki) {
            const Caster& cs = casters[ki];
            for (Mode m : modes) {
                const Grid g = replay(gpu, p, cm, cs, m, vp);
                Coverage cov;
                evaluate(g, cs, cov, ci * 16 + ki);
                std::ostringstream id;
                id << dr.tag << "cam " << ci << " " << cs.name << " [" << modeName(m) << "]";
                std::ostringstream stat;
                stat << id.str() << ": set " << cov.set << ", strict " << (cov.must - cov.missing) << "/" << cov.must
                     << " (missing " << cov.missing << (cov.missing ? ", first " + cov.firstMissing : "") << ")";
                if (cs.wall)
                    stat << ", face holes " << cov.faceHoles << "/" << cov.facePoints << ", leaks " << cov.leaks << "/"
                         << cov.rays;
                stat << ", max over-coverage " << cov.maxDist << " vox";
                ctx.note(stat.str());
                if (m != Mode::Thin)
                    ctx.check(cov.set > 0, id.str() + ": the replay marks voxels");
                if (m == Mode::Thin) {
                    if (!cs.wall)
                        negativeMisses += cov.missing;
                    continue;
                }
                if (cs.wall)
                    ctx.checkMany(uint32_t(cov.rays), uint32_t(cov.leaks),
                        id.str() + ": no crossing ray leaks through the wall (exact DDA, every level)", cov.firstLeak);
                // Every case is strict: conservative raster (the game's 12_1 path) and the 11_0 fallback (AABB quad +
                // PS edge test since the PS span/derivative fix; README findings 1-3, resolved).
                const bool known = false;
                if (known) {
                    if (cov.faceHoles || cov.missing)
                        ctx.note("KNOWN-FAIL (11_0 dilation fallback, not counted; sliver: vertex-miter dilation): " + id.str() + ": " +
                            std::to_string(cov.faceHoles) + " face holes, " + std::to_string(cov.missing) +
                            " strict misses");
                    else
                        ctx.note("known-failing case now passes: " + id.str());
                } else {
                    if (cs.wall)
                        ctx.checkMany(uint32_t(cov.facePoints), uint32_t(cov.faceHoles),
                            id.str() + ": every voxel holding a point of a wall face is set (no holes)", cov.firstHole);
                    ctx.checkMany(uint32_t(cov.must), uint32_t(cov.missing),
                        id.str() + ": strict conservative coverage (every voxel the surface touches is set)",
                        cov.firstMissing);
                }
                ctx.check(cov.maxDist <= 2.0, id.str() + ": over-coverage within 2 voxels of the caster (" +
                    cov.worstFar + ")");
            }
        }
    }
}


// --- Diagnosis: the same sweep with patched copies of rc_voxel.hlsl (written under build/voxdiag, never into
// shaders/rc), to pin the cause of a failure on a single expression. Notes only.
struct Patch {
    std::string name;
    std::vector<std::pair<std::string, std::string>> edits;
};

void diagnose(Context& ctx, const DeviceRun& dr)
{
    std::string src;
    {
        std::ifstream f(ctx.options.rcShaderDir / "rc_voxel.hlsl", std::ios::binary);
        std::ostringstream ss;
        ss << f.rdbuf();
        src = ss.str();
    }
    const std::string spanFrom = "0.5 * max(abs(ddx(c)), abs(ddy(c)))", spanTo = "0.5 * (abs(ddx(c)) + abs(ddy(c)))";
    const std::string dilFrom = "0.7072) * min(len, 4.24)", dilTo = "0.7072) * min(len, 1e9)";
    // The AABB clip returns before the derivatives are used; FXC emits deriv_rt*_coarse after the `ret`, so a quad
    // whose partner lane returned reads an undefined derivative. Patch: keep every lane alive, skip the loop instead.
    const std::string retFrom = "    if (any(px < i.box.xy) || any(px > i.box.zw))\n        return;\n",
                      retTo = "    bool rcOut = any(px < i.box.xy) || any(px > i.box.zw);\n";
    const std::string zFrom = "z1 = min(int(floor(cHi)), z0 + 3);", zTo = "z1 = rcOut ? z0 - 1 : min(int(floor(cHi)), z0 + 3);";
    const std::vector<Patch> patches = {
        { "span = 0.5 (|ddx c| + |ddy c|)", { { spanFrom, spanTo } } },
        { "no early return before the derivatives", { { retFrom, retTo }, { zFrom, zTo } } },
        { "span + no early return", { { spanFrom, spanTo }, { retFrom, retTo }, { zFrom, zTo } } },
        { "span + no early return + no miter clamp",
            { { spanFrom, spanTo }, { retFrom, retTo }, { zFrom, zTo }, { dilFrom, dilTo } } },
    };
    const fs::path dir = ctx.options.root / "build" / "voxdiag";
    std::error_code ec;
    fs::create_directories(dir, ec);
    int index = 0;
    for (const Patch& pa : patches) {
        std::string s = src;
        bool applied = true;
        for (const auto& e : pa.edits) {
            const size_t at = s.find(e.first);
            if (at == std::string::npos) {
                applied = false;
                break;
            }
            s.replace(at, e.first.size(), e.second);
        }
        if (!applied) {
            ctx.note(dr.tag + "diagnosis '" + pa.name + "': pattern not found in rc_voxel.hlsl (source changed)");
            continue;
        }
        const fs::path file = dir / ("rc_voxel_diag" + std::to_string(index++) + ".hlsl");
        {
            std::ofstream f(file, std::ios::binary);
            f << s;
        }
        Context quiet(ctx.options, ctx.gpu);
        Pipeline p;
        if (!buildPipeline(quiet, *dr.gpu, p, dr.tag, file)) {
            ctx.note(dr.tag + "diagnosis '" + pa.name + "': patched copy does not build");
            continue;
        }
        std::vector<Mode> modes = { Mode::Dilate };
        if (p.conservative)
            modes.push_back(Mode::Conservative);
        for (Mode m : modes) {
            std::ostringstream out;
            out << dr.tag << "diagnosis [" << modeName(m) << "] with " << pa.name << ":";
            for (int ci = 0; ci < 2; ++ci) {
                const Clipmap cm = clipmapFor(Cams[ci]);
                const auto vp = sunMatrix({ 0.31, -0.82, 0.48 }, 60.0, ci == 1);
                const auto casters = makeCasters();
                for (size_t ki = 0; ki < casters.size(); ++ki) {
                    Coverage cov;
                    evaluate(replay(*dr.gpu, p, cm, casters[ki], m, vp), casters[ki], cov, ci * 16 + ki);
                    out << " cam" << ci << " " << casters[ki].name << " missing " << cov.missing << "/" << cov.must;
                    if (casters[ki].wall)
                        out << " holes " << cov.faceHoles;
                    out << " over " << cov.maxDist << ";";
                }
            }
            ctx.note(out.str());
        }
    }
}

void run(Context& ctx)
{
    if (!rcFileExists(ctx.options, "rc_voxel.hlsl")) {
        ctx.skip("shaders/rc/rc_voxel.hlsl missing");
        return;
    }
    std::vector<DeviceRun> runs = { { "", ctx.gpu } };
    std::vector<std::unique_ptr<Gpu>> extra;
    if (ctx.gpu->featureLevel() < D3D_FEATURE_LEVEL_12_1) {
        Options o = ctx.options;
        o.maxFeatureLevel = D3D_FEATURE_LEVEL_12_1;
        auto g = std::make_unique<Gpu>();
        if (g->init(o) && g->featureLevel() > ctx.gpu->featureLevel()) {
            runs.push_back({ "[FL " + featureLevelName(g->featureLevel()) + "] ", g.get() });
            extra.push_back(std::move(g));
        } else {
            ctx.note("no device above FL " + featureLevelName(ctx.gpu->featureLevel()) + " on this adapter");
        }
    }
    if (!ctx.gpu->isWarp()) {
        Options o = ctx.options;
        o.forceWarp = true;
        o.maxFeatureLevel = D3D_FEATURE_LEVEL_11_0;
        auto g = std::make_unique<Gpu>();
        if (ctx.check(g->init(o), "WARP 11_0 device for the voxelizer")) {
            runs.push_back({ "[WARP 11_0] ", g.get() });
            extra.push_back(std::move(g));
        }
    }
    uint64_t negativeMisses = 0;
    for (const auto& r : runs)
    {
        runDevice(ctx, r, negativeMisses);
        diagnose(ctx, r);
    }
    ctx.check(negativeMisses > 0, "negative control: the centre-sampled thin path misses sliver voxels (" +
        std::to_string(negativeMisses) + " over all devices), so the strict check can fail");
}

Register reg({ "tracer-voxelize", "GSVoxelize/PSVoxelize: 1 cm walls + sliver, dilation vs conservative raster, no holes",
    true, true, run });

} // namespace
} // namespace rch
