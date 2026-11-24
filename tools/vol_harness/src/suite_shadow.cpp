// Suite 2: shadow sampling. A synthetic 4096^2 R24G8 atlas (checkerboard plates "rendered" through each captured cascade
// matrix), the game's s7 sampler, and three answers that must agree:
//   analytic  ray test along the light against the plates (ground truth, away from edges),
//   mirror    CPU §4.2 lookup + emulated SampleCmp on the same atlas texels,
//   GPU       the committed GATE-0 shader (src/vol_probe.cpp kGate0) and, once it exists, the fog's own sun lookup.
#include "gpu.h"
#include "mirror.h"
#include "shadow_fixture.h"

#include <algorithm>

namespace vh
{
void FogShadowSuite(ShadowRig& rig);
ShadowRig::~ShadowRig() = default;

bool ShadowRig::Build(const Fixture& fx, UINT w, UINT h)
{
    f = &fx;
    width = w;
    height = h;
    const V3 eye = Eye(fx);
    scene.groundY = eye.y - 1.8; // the eye stands 1.8 m above the receiver plane, plates 4 m above the eye
    scene.plateY = eye.y + 4.0;
    BuildAtlas(fx, scene, atlas);
    atlasTex = MakeTex2D(atlas.size, atlas.size, DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_R24_UNORM_X8_TYPELESS,
        DXGI_FORMAT_UNKNOWN, atlas.texels.data(), atlas.size * 4);
    // Receivers: the ground plane y = groundY seen from the captured camera; sky = 1.0.
    depth.assign(static_cast<size_t>(w) * h, 1.0f);
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x)
        {
            const double nx = (x + 0.5) / w * 2 - 1, ny = 1 - (y + 0.5) / h * 2;
            const V3 a = Unproject(fx, nx, ny, 0.0), b = Unproject(fx, nx, ny, 0.999);
            const V3 d = b - a;
            if (d.y >= -1e-9)
                continue;
            const double t = (scene.groundY - a.y) / d.y;
            if (t < 0)
                continue;
            const V3 p = a + d * t;
            const double vz = DotRow(fx.vc[3], p);
            if (vz <= 0.06 || vz > maxViewZ)
                continue;
            depth[static_cast<size_t>(y) * w + x] = static_cast<float>(ClipDepth(fx, p));
        }
    depthTex = MakeTex2D(w, h, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_UNKNOWN, depth.data(), w * 4);
    return atlasTex.srv && depthTex.srv;
}

V3 ShadowRig::Receiver(UINT x, UINT y) const
{
    const double nx = (x + 0.5) / width * 2 - 1, ny = 1 - (y + 0.5) / height * 2;
    return Unproject(*f, nx, ny, depth[static_cast<size_t>(y) * width + x]);
}

namespace
{
struct Gate0Constants
{
    float inv[16];
    float row3[4];
    float mtx[64];
    float clamp[16];
    float splits[4];
    float param[4];
    float color[4];
    float misc[4];
    float eye[4];
};

struct Gate0
{
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    bool ok = false;
    bool tried = false;
} g_g0;

bool LoadGate0()
{
    if (g_g0.tried)
        return g_g0.ok;
    g_g0.tried = true;
    const std::string src = Gate0Source();
    if (src.empty())
    {
        Info("legacy GATE-0 (kGate0 raw string in src/vol_probe.cpp) not found: moved to shaders/vol/vol_gate0.hlsl");
        return false;
    }
    auto vsb = Compile(src, "vol_probe.cpp:kGate0", "VS", "vs_5_0");
    auto psb = Compile(src, "vol_probe.cpp:kGate0", "PS", "ps_5_0");
    if (!Check(vsb && psb, "gate0: compiles (vs_5_0 / ps_5_0)"))
        return false;
    Dev()->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g_g0.vs);
    Dev()->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g_g0.ps);
    g_g0.ok = g_g0.vs && g_g0.ps;
    return g_g0.ok;
}

void FillGate0(const Fixture& f, Gate0Constants& c, UINT w, UINT h)
{
    M4 inv;
    Inverse(FromRows(f.vc), inv);
    for (int r = 0; r < 4; ++r)
        for (int k = 0; k < 4; ++k)
            c.inv[r * 4 + k] = static_cast<float>(inv.m[r][k]);
    std::copy(f.vc[3].begin(), f.vc[3].end(), c.row3);
    for (int k = 0; k < 4; ++k)
    {
        const Row* rows[4] = { &f.c[k].x, &f.c[k].y, &f.c[k].z, &f.c[k].w };
        for (int r = 0; r < 4; ++r)
            std::copy(rows[r]->begin(), rows[r]->end(), c.mtx + (k * 4 + r) * 4);
        std::copy(f.c[k].clamp.begin(), f.c[k].clamp.end(), c.clamp + k * 4);
    }
    std::copy(f.splits.begin(), f.splits.end(), c.splits);
    // Visibility read-out: fade 1, ShadowColor 1, pow 1 -> mode 2 returns rate = max(1 - s, 1e-4).
    const float param[4] = { 0.0f, 2e5f, 1e-5f, 0.0f };
    std::copy(param, param + 4, c.param);
    c.color[0] = c.color[1] = c.color[2] = 1.0f;
    c.color[3] = 0;
    c.misc[0] = 1.0f;
    c.misc[1] = 2.0f;
    c.misc[2] = static_cast<float>(w);
    c.misc[3] = static_cast<float>(h);
    const V3 e = Eye(f);
    c.eye[0] = static_cast<float>(e.x);
    c.eye[1] = static_cast<float>(e.y);
    c.eye[2] = static_cast<float>(e.z);
    c.eye[3] = 1;
}
}

// GATE-0 "s" (shadowed fraction) per pixel; -1 for sky.
std::vector<float> RunGate0(const ShadowRig& rig)
{
    if (!LoadGate0())
        return {};
    Tex2D out = MakeTex2D(rig.width, rig.height, DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_UNKNOWN,
        DXGI_FORMAT_R32G32B32A32_FLOAT, nullptr, 0);
    Gate0Constants c{};
    FillGate0(*rig.f, c, rig.width, rig.height);
    auto cb = MakeCB(sizeof(c));
    UpdateCB(cb.Get(), &c, sizeof(c));
    ID3D11Buffer* cbs[1] = { cb.Get() };
    Ctx()->PSSetConstantBuffers(0, 1, cbs);
    ID3D11ShaderResourceView* srvs[2] = { rig.depthTex.srv.Get(), rig.atlasTex.srv.Get() };
    Ctx()->PSSetShaderResources(0, 2, srvs);
    auto smp = GameShadowSampler();
    ID3D11SamplerState* s = smp.Get();
    Ctx()->PSSetSamplers(0, 1, &s);
    DrawFullscreen(g_g0.vs.Get(), g_g0.ps.Get(), out.rtv.Get(), rig.width, rig.height);
    ID3D11ShaderResourceView* none[2]{};
    Ctx()->PSSetShaderResources(0, 2, none);
    const std::vector<float> px = ReadbackFloat4(out.tex.Get());
    std::vector<float> sres(static_cast<size_t>(rig.width) * rig.height, -1.0f);
    for (size_t i = 0; i < sres.size(); ++i)
        if (rig.depth[i] < 1.0f)
            sres[i] = 1.0f - px[i * 4 + 0];
    return sres;
}

namespace
{
void RunFixture(const Fixture& f)
{
    ShadowRig rig;
    if (!Check(rig.Build(f, 480, 270), "rig: atlas + depth textures created", f.name))
        return;
    FogShadowSuite(rig);
    const std::vector<float> gpu = RunGate0(rig);
    if (gpu.empty())
        return;
    const V3 lightAxis = [&] {
        V3 n = UvNullDir(f.c[0]);
        const V3 d{ f.dir[0], f.dir[1], f.dir[2] };
        return Dot(n, d) < 0 ? n * -1.0 : n; // the direction the caster pass rendered along (+ = light travel)
    }();
    int nRecv = 0, nStable = 0, gpuBad = 0, edgeBad = 0, nAnalytic = 0, analyticBad = 0, outside = 0, outsideBad = 0;
    int perSlice[4]{}, nearEdgeRect = 0;
    double maxStableDiff = 0, maxEdgeDiff = 0;
    std::string firstBad;
    for (UINT y = 0; y < rig.height; ++y)
        for (UINT x = 0; x < rig.width; ++x)
        {
            const size_t i = static_cast<size_t>(y) * rig.width + x;
            if (rig.depth[i] >= 1.0f)
                continue;
            ++nRecv;
            const V3 p = rig.Receiver(x, y);
            Lookup l;
            const double m = Pcf(f, rig.atlas, p, &l);
            if (l.slice >= 0)
                ++perSlice[l.slice];
            // stability of the mirror under the GPU's reconstruction error (grows with distance)
            const double r = 0.01 + 6e-4 * l.viewZ;
            double lo = m, hi = m;
            const V3 offs[4] = { { r, 0, 0 }, { -r, 0, 0 }, { 0, 0, r }, { 0, 0, -r } };
            for (const V3& o : offs)
            {
                const double q = Pcf(f, rig.atlas, p + o);
                lo = std::min(lo, q);
                hi = std::max(hi, q);
            }
            const double diff = std::fabs(gpu[i] - m);
            if (hi - lo < 1e-3)
            {
                ++nStable;
                maxStableDiff = std::max(maxStableDiff, diff);
                if (diff > 1.0 / 64)
                {
                    ++gpuBad;
                    if (firstBad.empty())
                        firstBad = Fmt("px (%u,%u) slice %d gpu %.4f mirror %.4f", x, y, l.slice, gpu[i], m);
                }
            }
            else
            {
                // edge pixel: GPU must stay inside the mirror's range over the perturbation
                const double out = std::max(0.0, std::max(lo - gpu[i], gpu[i] - hi));
                maxEdgeDiff = std::max(maxEdgeDiff, out);
                edgeBad += out > 1.0 / 16 ? 1 : 0;
            }
            if (!l.inRect)
            {
                ++outside;
                // game semantics: pushed out of [0,1] -> border texel 0 -> ref > 0 -> shadowed
                outsideBad += m < 0.999 ? 1 : 0;
                continue;
            }
            // in-rect: analytic ground truth away from plate edges and quadrant edges
            const Cascade& c = f.c[l.slice];
            const double edgeU = std::min(l.u - c.clamp[0], c.clamp[2] - l.u) * 4096.0;
            const double edgeV = std::min(l.v - c.clamp[1], c.clamp[3] - l.v) * 4096.0;
            if (std::min(edgeU, edgeV) < 3.0)
            {
                ++nearEdgeRect;
                continue;
            }
            const Lookup lx = CascadeLookup(f, p + V3{ 0.05, 0, 0 }), lz = CascadeLookup(f, p + V3{ 0, 0, 0.05 });
            if (lx.slice != l.slice || lz.slice != l.slice)
                continue; // finite difference crosses a split
            const double texel = 0.05 / (std::min(std::hypot(lx.u - l.u, lx.v - l.v), std::hypot(lz.u - l.u, lz.v - l.v)) * 4096.0);
            if (rig.scene.EdgeDistance(p, lightAxis) < 3.0 * texel + 0.05)
                continue;
            ++nAnalytic;
            const double expect = 1.0 - rig.scene.Visibility(p, lightAxis);
            if (std::fabs(m - expect) > 1e-6)
            {
                if (analyticBad++ < 3)
                    Info(Fmt("%s analytic miss px (%u,%u) slice %d viewZ %.2f mirror %.4f expect %.0f edge %.3f m texel %.3f m z %.7f",
                        f.name, x, y, l.slice, l.viewZ, m, expect, rig.scene.EdgeDistance(p, lightAxis), texel, l.z));
            }
        }
    Info(Fmt("%s: %d receivers (slices %d/%d/%d/%d, %d outside every rect, %d near a quadrant edge), %d stable, %d analytic",
        f.name, nRecv, perSlice[0], perSlice[1], perSlice[2], perSlice[3], outside, nearEdgeRect, nStable, nAnalytic));
    Check(nAnalytic > nRecv / 3, "shadow: enough receivers away from edges for the analytic check",
        Fmt("%s %d of %d", f.name, nAnalytic, nRecv));
    Check(analyticBad == 0, "shadow: CPU mirror == analytic plate shadow (in rect, away from edges)",
        Fmt("%s %d of %d differ", f.name, analyticBad, nAnalytic));
    Check(gpuBad == 0, "shadow: GATE-0 GPU == CPU mirror within 1/64 (stable pixels)",
        Fmt("%s %d of %d bad, max %.5f %s", f.name, gpuBad, nStable, maxStableDiff, firstBad.c_str()));
    Check(edgeBad == 0, "shadow: GATE-0 GPU inside the mirror's range at shadow / cascade edges",
        Fmt("%s %d bad, max excess %.4f", f.name, edgeBad, maxEdgeDiff));
    Check(outsideBad == 0, "shadow: mirror reproduces the game's outside-rect result (border -> shadowed)",
        Fmt("%s %d of %d", f.name, outsideBad, outside));
}

void Run()
{
    for (const char* name : { "s3_b4", "s4_b12", "s6_b13", "s1_b3", "s9_b20" })
        if (const Fixture* f = FindFixture(name))
            RunFixture(*f);
}
Register reg(2, "shadow sampling (synthetic atlas, game s7, GATE-0 + fog lookup)", &Run);
}
}
