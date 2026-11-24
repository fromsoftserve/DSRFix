// Suite 3 GPU part: shaders/vol/vol_common.hlsl evaluated on the device through a test kernel (the kernel only calls
// the implementer's functions), against the CPU mirror (mirror.cpp, from the contract) and the oracles (oracle.h).
#include "fog_adapter.h"
#include "mirror.h"
#include "oracle.h"

#include <algorithm>
#include <random>

namespace vh
{
namespace
{
const char kKernel[] = R"(
#include "vol_common.hlsl"
cbuffer P : register(b0)
{
    float4 Op;       // x op, y count
    float4 Grid;     // gridZ, zNear, zFar
    float4 ViewRow;
    float4 EyeP;
    float4 Splits;
    float4 Mtx[16];
    float4 Clamp[4];
    float4 Hist[4];
};
StructuredBuffer<float4> In : register(t0);
Texture3D<float4> Vol : register(t1);
SamplerState Lin : register(s0);
RWStructuredBuffer<float4> Out : register(u0);
[numthreads(64, 1, 1)]
void CS(uint id : SV_DispatchThreadID)
{
    if (id >= (uint)Op.y)
        return;
    const float4 a = In[id * 2], b = In[id * 2 + 1];
    float4 o0 = 0, o1 = 0;
    const int op = (int)Op.x;
    if (op == 0)
    {
        const float vz = VolSliceToViewZ(a.x, Grid.x, Grid.y, Grid.z);
        o0 = float4(vz, VolViewZToSlice(vz, Grid.x, Grid.y, Grid.z), VolFroxelW(vz, Grid.x, Grid.y, Grid.z),
            VolIntegratedW(vz, Grid.x, Grid.y, Grid.z));
        o1 = float4(VolNearFade(vz, Grid.x, Grid.y, Grid.z), 0, 0, 0);
    }
    else if (op == 1)
    {
        const float w = VolIntegratedW(a.x, Grid.x, Grid.y, Grid.z);
        o0 = Vol.SampleLevel(Lin, float3(0.5, 0.5, w), 0);
        o1 = float4(w, VolNearFade(a.x, Grid.x, Grid.y, Grid.z), 0, 0);
    }
    else if (op == 2)
    {
        const float vz = dot(ViewRow.xyz, a.xyz) + ViewRow.w;
        const int c = VolCascade(vz, Splits);
        o1 = float4(c, vz, 0, 0);
        if (c >= 0)
            o0 = VolShadowCoord(a.xyz, Mtx[c * 4 + 0], Mtx[c * 4 + 1], Mtx[c * 4 + 2], Mtx[c * 4 + 3], Clamp[c]);
        o1.z = VolSunVisibility(1.0, o0.w, 1.0); // fully "shadowed" compare: uncovered must still be lit
    }
    else if (op == 3)
    {
        o0 = float4(VolPhaseHG(a.x, a.y), 0, 0, 0);
    }
    else if (op == 4)
    {
        // a.x = extinction, b.xyz = scattering radiance per metre; on-axis ray through every slice.
        float4 acc = float4(0, 0, 0, 1);
        float z0 = 0;
        for (int i = 0; i < (int)Grid.x; ++i)
        {
            const float z1 = VolSliceToViewZ(i + 1, Grid.x, Grid.y, Grid.z);
            acc = VolIntegrateStep(acc, b.xyz, a.x, z1 - z0);
            z0 = z1;
        }
        o0 = acc;
    }
    else if (op == 5)
    {
        o0 = VolHistoryCoord(a.xyz, Hist[0], Hist[1], Hist[2], Hist[3], Grid.x, Grid.y, Grid.z);
    }
    else if (op == 6)
    {
        o0 = float4(VolRayPoint(EyeP.xyz, a.xyz, ViewRow, a.w), VolRayStretch(a.xyz, ViewRow));
    }
    else if (op == 7)
    {
        o0 = float4(VolSunVisibility(a.x, a.y, a.z), VolShadowFade(a.w, b.x, b.y), 0, 0);
    }
    else if (op == 8)
    {
        o0 = float4(VolDensity(a.x, a.y, a.z, a.w, b.x, b.y, b.z), 0, 0, 0);
    }
    else if (op == 9)
    {
        // a = (u, v, inset, edgeFade), b = clamp rect; the uv goes through an identity "matrix" (u, v, 0.5, 1)
        const float4 q = VolShadowCoordInset(float3(a.xy, 0.5), float4(1, 0, 0, 0), float4(0, 1, 0, 0),
            float4(0, 0, 0, 0.5), float4(0, 0, 0, 1), b, a.z);
        const float e = VolCoverEdge(a.xy, b, a.z);
        o0 = float4(q.w, e, VolUncoveredVisibility(0.2, 0.5, e, a.w), 0);
    }
    else if (op == 10)
    {
        o0 = float4(VolFarAmount(a.x, a.y, a.z), 0, 0, 0);
    }
    Out[id * 2] = o0;
    Out[id * 2 + 1] = o1;
}
)";

ComPtr<ID3D11ComputeShader> g_cs;
bool g_tried = false;
}

std::string VolCommonPath() { return g_repo + "/shaders/vol/vol_common.hlsl"; }
bool VolCommonPresent() { return FileExists(VolCommonPath()); }

std::vector<float> RunCommonKernel(int op, const std::vector<float>& in, const KernelParams& p, ID3D11ShaderResourceView* vol)
{
    if (!g_tried)
    {
        g_tried = true;
        auto blob = Compile(kKernel, "vol_harness_common_kernel", "CS", "cs_5_0");
        if (blob)
            Dev()->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &g_cs);
        Check(g_cs != nullptr, "vol_common: compiles (#include into cs_5_0 test kernel)");
    }
    if (!g_cs)
        return {};
    const UINT count = static_cast<UINT>(in.size() / 8);
    struct
    {
        float op[4];
        KernelParams k;
    } cbData{};
    cbData.op[0] = static_cast<float>(op);
    cbData.op[1] = static_cast<float>(count);
    cbData.k = p;
    auto cb = MakeCB(sizeof(cbData));
    UpdateCB(cb.Get(), &cbData, sizeof(cbData));
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = count * 32;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    bd.StructureByteStride = 16;
    D3D11_SUBRESOURCE_DATA sd{ in.data(), 0, 0 };
    ComPtr<ID3D11Buffer> inBuf, outBuf, stage;
    Dev()->CreateBuffer(&bd, &sd, &inBuf);
    bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    Dev()->CreateBuffer(&bd, nullptr, &outBuf);
    bd.BindFlags = 0;
    bd.Usage = D3D11_USAGE_STAGING;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    bd.MiscFlags = 0;
    Dev()->CreateBuffer(&bd, nullptr, &stage);
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    Dev()->CreateShaderResourceView(inBuf.Get(), nullptr, &srv);
    Dev()->CreateUnorderedAccessView(outBuf.Get(), nullptr, &uav);
    D3D11_SAMPLER_DESC s{};
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    s.MaxLOD = D3D11_FLOAT32_MAX;
    ComPtr<ID3D11SamplerState> lin;
    Dev()->CreateSamplerState(&s, &lin);
    ID3D11ShaderResourceView* srvs[2] = { srv.Get(), vol };
    ID3D11Buffer* cbs[1] = { cb.Get() };
    ID3D11SamplerState* smp = lin.Get();
    ID3D11UnorderedAccessView* u = uav.Get();
    Ctx()->CSSetShader(g_cs.Get(), nullptr, 0);
    Ctx()->CSSetConstantBuffers(0, 1, cbs);
    Ctx()->CSSetShaderResources(0, 2, srvs);
    Ctx()->CSSetSamplers(0, 1, &smp);
    Ctx()->CSSetUnorderedAccessViews(0, 1, &u, nullptr);
    Ctx()->Dispatch((count + 63) / 64, 1, 1);
    ID3D11UnorderedAccessView* nu = nullptr;
    ID3D11ShaderResourceView* ns[2]{};
    Ctx()->CSSetUnorderedAccessViews(0, 1, &nu, nullptr);
    Ctx()->CSSetShaderResources(0, 2, ns);
    Ctx()->CopyResource(stage.Get(), outBuf.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    std::vector<float> out(count * 8);
    if (SUCCEEDED(Ctx()->Map(stage.Get(), 0, D3D11_MAP_READ, 0, &m)))
    {
        std::memcpy(out.data(), m.pData, out.size() * 4);
        Ctx()->Unmap(stage.Get(), 0);
    }
    return out;
}

namespace
{
using namespace oracle;
constexpr double kN = 64, kNear = 0.5, kFar = 150;

KernelParams GridParams()
{
    KernelParams p;
    p.grid[0] = static_cast<float>(kN);
    p.grid[1] = static_cast<float>(kNear);
    p.grid[2] = static_cast<float>(kFar);
    return p;
}

void Slices()
{
    std::vector<float> in;
    for (int i = 0; i <= 640; ++i)
    {
        in.insert(in.end(), { static_cast<float>(i / 10.0), 0, 0, 0, 0, 0, 0, 0 });
    }
    const auto out = RunCommonKernel(0, in, GridParams());
    if (out.empty())
        return;
    double worstZ = 0, worstS = 0, worstFw = 0, worstIw = 0;
    for (int i = 0; i <= 640; ++i)
    {
        const double s = i / 10.0;
        const double z = SliceToDepth(s, kN, kNear, kFar);
        worstZ = std::max(worstZ, std::fabs(out[i * 8 + 0] - z) / z);
        worstS = std::max(worstS, std::fabs(out[i * 8 + 1] - s));
        worstFw = std::max(worstFw, std::fabs(out[i * 8 + 2] - s / kN));
        worstIw = std::max(worstIw, std::fabs(out[i * 8 + 3] - (std::clamp(s, 0.0, kN) - 0.5) / kN));
    }
    Check(worstZ < 2e-6, "froxel: VolSliceToViewZ = zNear (zFar/zNear)^(s/N)", Fmt("max rel err %.2e", worstZ));
    Check(worstS < 1e-4, "froxel: slice -> viewZ -> slice round trip", Fmt("max err %.2e slices", worstS));
    Check(worstFw < 2e-6, "froxel: VolFroxelW = s / N (injected texel i centre = slice centre)", Fmt("max err %.2e", worstFw));
    Check(worstIw < 2e-6, "froxel: VolIntegratedW = (s - 0.5) / N", Fmt("max err %.2e", worstIw));
    CheckNear(out[0], kNear, 1e-6, "froxel: slice 0 = zNear");
    CheckNear(out[640 * 8], kFar, 1e-4 * kFar, "froxel: slice N = zFar");
}

void IntegratedLookup()
{
    // An integrated volume 1 x 1 x N whose texel i holds A(s = i + 1) for a known accumulation A(s) (here linear in
    // s, which trilinear filtering reproduces exactly). Sampling at VolIntegratedW(viewZ) must return A(s(viewZ)) for
    // s in [1, N], and VolNearFade must take it to 0 at the eye.
    const int n = static_cast<int>(kN);
    std::vector<float> texels(static_cast<size_t>(n) * 4);
    for (int i = 0; i < n; ++i)
    {
        const float a = 0.01f * (i + 1);
        texels[i * 4 + 0] = a;
        texels[i * 4 + 1] = a;
        texels[i * 4 + 2] = a;
        texels[i * 4 + 3] = 1.0f - a * 0.5f;
    }
    D3D11_TEXTURE3D_DESC d{ 1, 1, static_cast<UINT>(n), 1, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE, 0, 0 };
    D3D11_SUBRESOURCE_DATA sd{ texels.data(), 16, 16 };
    ComPtr<ID3D11Texture3D> t;
    ComPtr<ID3D11ShaderResourceView> srv;
    Dev()->CreateTexture3D(&d, &sd, &t);
    Dev()->CreateShaderResourceView(t.Get(), nullptr, &srv);
    std::vector<float> in;
    std::vector<double> sl;
    for (int i = 0; i <= 400; ++i)
    {
        const double s = 0.02 + (kN - 0.02) * i / 400.0;
        sl.push_back(s);
        in.insert(in.end(), { static_cast<float>(SliceToDepth(s, kN, kNear, kFar)), 0, 0, 0, 0, 0, 0, 0 });
    }
    const auto out = RunCommonKernel(1, in, GridParams(), srv.Get());
    if (out.empty())
        return;
    double worst = 0, worstFade = 0;
    std::string where;
    for (size_t i = 0; i < sl.size(); ++i)
    {
        const double s = sl[i];
        if (s >= 1.0)
        {
            const double e = std::fabs(out[i * 8] - 0.01 * s);
            if (e > worst)
            {
                worst = e;
                where = Fmt("s %.3f got %.5f expected %.5f", s, out[i * 8], 0.01 * s);
            }
        }
        else
        {
            // composite uses lerp(no fog, A(1), fade): fade must equal s so the result is A(s) = s * A(1) (A(0) = 0)
            worstFade = std::max(worstFade, std::fabs(out[i * 8 + 5] - s));
        }
    }
    // 8-bit filter weights: 1/256 of one texel step (0.01)
    Check(worst < 0.01 / 128 + 1e-6, "froxel: integrated-volume lookup at VolIntegratedW returns the accumulation at viewZ",
        Fmt("max err %.2e (%s)", worst, where.c_str()));
    Check(worstFade < 1e-4, "froxel: VolNearFade = s for s < 1 (fog fades in over the first slice)", Fmt("max err %.2e", worstFade));
}

void Phase()
{
    for (double g : { -0.8, 0.0, 0.3, 0.6, 0.9 })
    {
        const int steps = 20000;
        std::vector<float> in;
        for (int i = 0; i <= steps; ++i)
            in.insert(in.end(), { static_cast<float>(-1.0 + 2.0 * i / steps), static_cast<float>(g), 0, 0, 0, 0, 0, 0 });
        const auto out = RunCommonKernel(3, in, GridParams());
        if (out.empty())
            return;
        double sum = 0, maxRel = 0;
        for (int i = 0; i <= steps; ++i)
        {
            const double mu = -1.0 + 2.0 * i / steps;
            const double w = (i == 0 || i == steps) ? 1 : (i % 2 ? 4 : 2);
            sum += w * out[i * 8];
            maxRel = std::max(maxRel, std::fabs(out[i * 8] / (4 * kPi * Hg(g, mu)) - 1.0));
        }
        // VolPhaseHG = 4 pi p_HG (isotropic = 1): its mean over the sphere must be 1.
        const double mean = sum * (2.0 / steps) / 3.0 * 2.0 * kPi / (4.0 * kPi);
        CheckNear(mean, 1.0, 3e-4, "froxel: HG phase normalised (mean over the sphere = 1, i.e. 4 pi p_HG)", Fmt("g %.1f", g));
        Check(maxRel < 1e-4, "froxel: VolPhaseHG = 4 pi HG(g, cos)", Fmt("g %.1f max rel err %.2e", g, maxRel));
    }
}

void Medium()
{
    std::vector<float> in;
    const double sigmas[] = { 0.0, 1e-8, 1e-4, 0.002, 0.02, 0.2, 2.0, 50.0, 1e4 };
    for (double s : sigmas)
        in.insert(in.end(), { static_cast<float>(s), 0, 0, 0, static_cast<float>(0.9 * s * 2.0), static_cast<float>(0.9 * s),
            static_cast<float>(0.9 * s * 0.5), 0 });
    // sigma 0 with scattering 0.001 (a pure in-scatter source with no extinction, the ext > 1e-7 branch)
    in.insert(in.end(), { 0.0f, 0, 0, 0, 0.001f, 0.001f, 0.001f, 0 });
    const auto out = RunCommonKernel(4, in, GridParams());
    if (out.empty())
        return;
    for (size_t i = 0; i <= std::size(sigmas); ++i)
    {
        const bool last = i == std::size(sigmas);
        const double sigma = last ? 0.0 : sigmas[i];
        const double scat = last ? 0.001 : 0.9 * sigma * 2.0;
        const double T = Transmittance(sigma, kFar);
        const double S = sigma > 0 ? scat * (1 - std::exp(-sigma * kFar)) / sigma : scat * kFar;
        const float* o = &out[i * 8];
        const bool finite = std::isfinite(o[0]) && std::isfinite(o[1]) && std::isfinite(o[2]) && std::isfinite(o[3]);
        const std::string ctx = Fmt("sigma %.3g", sigma);
        Check(finite && o[3] >= 0 && o[3] <= 1, "froxel: energy (finite, transmittance in [0,1])", ctx);
        CheckNear(o[3], T, 1e-5 + 1e-4 * T, "froxel: integrated transmittance = exp(-sigma d)", ctx);
        CheckNear(o[0], S, 1e-6 + 2e-4 * S, "froxel: integrated in-scatter = closed form (energy conserving)", ctx);
        Check(o[0] <= scat / std::max(sigma, 1e-30) * (1 + 1e-4) || sigma == 0, "froxel: in-scatter <= sigma_s L / sigma_t bound", ctx);
    }
}

void RaysAndFroxelCentres()
{
    // Froxel centre (x, y, slice) -> world (VolRayPoint) -> history coordinate with a static camera (VolHistoryCoord
    // with the same rows) must return the froxel's own (u, v, w): froxel centre <-> world round trip.
    for (const char* name : { "s3_b4", "s6_b13", "s1_b3" })
    {
        const Fixture* f = FindFixture(name);
        if (!f)
            continue;
        KernelParams p = GridParams();
        std::copy(f->vc[3].begin(), f->vc[3].end(), p.viewRow);
        const V3 e = Eye(*f);
        p.eye[0] = static_cast<float>(e.x);
        p.eye[1] = static_cast<float>(e.y);
        p.eye[2] = static_cast<float>(e.z);
        for (int r = 0; r < 4; ++r)
            std::copy(f->vc[r].begin(), f->vc[r].end(), p.hist + r * 4);
        std::vector<float> in;
        struct Cell { double u, v, s; };
        std::vector<Cell> cells;
        for (int gy = 0; gy < 9; ++gy)
            for (int gx = 0; gx < 16; ++gx)
                for (int gz : { 0, 7, 31, 63 })
                {
                    const double u = (gx * 10 + 0.5) / 160.0, v = (gy * 10 + 0.5) / 90.0, s = gz + 0.5;
                    const V3 q = Unproject(*f, u * 2 - 1, 1 - v * 2, 0.5);
                    const V3 dir = q - e;
                    in.insert(in.end(), { static_cast<float>(dir.x), static_cast<float>(dir.y), static_cast<float>(dir.z),
                        static_cast<float>(SliceToDepth(s, kN, kNear, kFar)), 0, 0, 0, 0 });
                    cells.push_back({ u, v, s });
                }
        const auto pts = RunCommonKernel(6, in, p);
        if (pts.empty())
            return;
        std::vector<float> in2;
        double worstVz = 0;
        for (size_t i = 0; i < cells.size(); ++i)
        {
            const V3 w{ pts[i * 8], pts[i * 8 + 1], pts[i * 8 + 2] };
            const double vz = DotRow(f->vc[3], w), want = SliceToDepth(cells[i].s, kN, kNear, kFar);
            worstVz = std::max(worstVz, std::fabs(vz - want) / want);
            in2.insert(in2.end(), { pts[i * 8], pts[i * 8 + 1], pts[i * 8 + 2], 0, 0, 0, 0, 0 });
        }
        Check(worstVz < 1e-5, "froxel: VolRayPoint lands at the requested view depth", Fmt("%s max rel err %.2e", name, worstVz));
        const auto uvw = RunCommonKernel(5, in2, p);
        double worstUv = 0, worstW = 0;
        int invalid = 0;
        for (size_t i = 0; i < cells.size(); ++i)
        {
            invalid += uvw[i * 8 + 3] != 1.0f ? 1 : 0;
            worstUv = std::max(worstUv, std::max(std::fabs(uvw[i * 8] - cells[i].u) * 160, std::fabs(uvw[i * 8 + 1] - cells[i].v) * 90));
            worstW = std::max(worstW, std::fabs(uvw[i * 8 + 2] - cells[i].s / kN) * kN);
        }
        Check(invalid == 0 && worstUv < 2e-3 && worstW < 2e-3,
            "froxel: froxel centre -> world -> VolHistoryCoord (static camera) returns the same froxel",
            Fmt("%s invalid %d, max err %.2e froxel xy, %.2e slices", name, invalid, worstUv, worstW));
    }
}

void ShadowCoordVsMirror()
{
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> ndc(-1.3, 1.3), lz(-0.3, 6.5);
    for (const Fixture& f : Fixtures())
    {
        KernelParams p = GridParams();
        std::copy(f.vc[3].begin(), f.vc[3].end(), p.viewRow);
        std::copy(f.splits.begin(), f.splits.end(), p.splits);
        for (int k = 0; k < 4; ++k)
        {
            const Row* rows[4] = { &f.c[k].x, &f.c[k].y, &f.c[k].z, &f.c[k].w };
            for (int r = 0; r < 4; ++r)
                std::copy(rows[r]->begin(), rows[r]->end(), p.mtx + (k * 4 + r) * 4);
            std::copy(f.c[k].clamp.begin(), f.c[k].clamp.end(), p.clamp + k * 4);
        }
        std::vector<float> in;
        std::vector<V3> pts;
        for (int i = 0; i < 4000; ++i)
        {
            const V3 q = PointAtViewZ(f, ndc(rng), ndc(rng), std::exp(lz(rng)));
            pts.push_back(q);
            in.insert(in.end(), { static_cast<float>(q.x), static_cast<float>(q.y), static_cast<float>(q.z), 0, 0, 0, 0, 0 });
        }
        const auto out = RunCommonKernel(2, in, p);
        if (out.empty())
            return;
        int sliceBad = 0, coordBad = 0, coverBad = 0, litBad = 0, uncovered = 0, nearEdge = 0;
        double worst = 0;
        for (size_t i = 0; i < pts.size(); ++i)
        {
            const Lookup l = CascadeLookup(f, pts[i]);
            const float* o = &out[i * 8];
            // float view depth may flip the slice exactly at a split; skip those
            if (std::fabs(l.viewZ - f.splits[std::clamp(l.slice, 0, 3)]) < 1e-3 * l.viewZ ||
                (l.slice < 3 && std::fabs(l.viewZ - f.splits[l.slice + 1]) < 1e-3 * l.viewZ))
                continue;
            sliceBad += static_cast<int>(o[4]) != l.slice ? 1 : 0;
            if (l.slice < 0)
                continue;
            const double u = l.px / l.pw, v = l.py / l.pw, z = l.pz / l.pw;
            const Cascade& c = f.c[l.slice];
            const double edge = std::min({ std::fabs(u - c.clamp[0]), std::fabs(u - c.clamp[2]), std::fabs(v - c.clamp[1]),
                std::fabs(v - c.clamp[3]) });
            if (edge < 1e-5)
            {
                ++nearEdge;
                continue;
            }
            if (l.pw > 1e-6)
            {
                const double e = std::max({ std::fabs(o[0] - u), std::fabs(o[1] - v), std::fabs(o[2] - z) });
                worst = std::max(worst, e);
                coordBad += e > 2e-6 * std::max(1.0, std::fabs(u) + std::fabs(v)) ? 1 : 0;
            }
            coverBad += (o[3] == 1.0f) != l.inRect ? 1 : 0;
            if (!l.inRect)
            {
                ++uncovered;
                litBad += o[6] != 1.0f ? 1 : 0;
            }
        }
        Check(sliceBad == 0, "shadow coord: VolCascade == mirror (count of splits < viewZ, minus 1)", Fmt("%s %d bad", f.name, sliceBad));
        Check(coordBad == 0, "shadow coord: VolShadowCoord (u, v, depth) == mirror", Fmt("%s %d bad, max err %.2e", f.name, coordBad, worst));
        Check(coverBad == 0, "shadow coord: covered == inside the clamp rect", Fmt("%s %d bad (%d skipped at the rect edge)", f.name, coverBad, nearEdge));
        Check(litBad == 0, "shadow coord: VolSunVisibility(covered 0) = 1 whatever the compare (callers apply UncoveredSun)",
            Fmt("%s %d of %d uncovered", f.name, litBad, uncovered));
    }
}

void Visibility()
{
    std::vector<float> in = {
        1, 1, 1, 0, 2e5f, 1e-5f, 0, 0,   // shadowed, covered, fade 1 -> 0
        1, 0, 1, 0, 2e5f, 1e-5f, 0, 0,   // uncovered -> 1
        1, 1, 0, 0, 2e5f, 1e-5f, 0, 0,   // faded out -> 1
        0.25f, 1, 1, 0, 2e5f, 1e-5f, 0, 0, // partial -> 0.75
        2, 1, 1, 150, 100, 0.01f, 0, 0,  // compare saturates; eye 150 m past fade start 100 -> fade 0
    };
    const auto out = RunCommonKernel(7, in, GridParams());
    if (out.empty())
        return;
    CheckNear(out[0], 0, 0, "visibility: shadowed + covered + fade 1 = 0");
    CheckNear(out[8], 1, 0, "visibility: uncovered = 1");
    CheckNear(out[16], 1, 0, "visibility: faded = 1");
    CheckNear(out[24], 0.75, 1e-7, "visibility: partial compare");
    CheckNear(out[32], 0, 1e-7, "visibility: compare > 1 saturates");
    CheckNear(out[33], 0, 0, "visibility: VolShadowFade beyond fade start = 0");
    CheckNear(out[1], 1, 0, "visibility: VolShadowFade game params (2e5, 1e-5) at 0 m = 1");
    // density
    std::vector<float> d = { 0.02f, 10, 0, 0.1f, 4, 0.5f, 0, 0,  0.02f, -50, 0, 0.1f, 4, 0.5f, 0, 0,  0.02f, 0, 0, 0, 4, 0.0f, 2, 0 };
    const auto od = RunCommonKernel(8, d, GridParams());
    CheckNear(od[0], 0.02 * std::exp(-1.0), 1e-8, "density: exponential height falloff");
    CheckNear(od[8], 0.02 * 4, 1e-8, "density: clamped to maxFactor below the base");
    CheckNear(od[16], 0, 0, "density: noise never negative (noise 0, amount 2)");
}

// F2/F3/F5 helpers (vol-fog.md section 4): VolShadowCoordInset, VolCoverEdge, VolUncoveredVisibility, VolFarAmount
void CoverageHelpers()
{
    const float rect[4] = { 0.5f, 0.0f, 1.0f, 0.5f }; // a quadrant, 2048 texels a side
    const float texel = 1.0f / 4096.0f, edgeFade = 0.1f;
    std::vector<float> in;
    std::vector<double> us;
    for (int i = 0; i <= 2000; ++i)
    {
        const double u = 0.49 + 0.03 * i / 2000.0; // across the left edge, 0.25 v (well inside vertically)
        us.push_back(u);
        in.insert(in.end(), { static_cast<float>(u), 0.25f, texel, edgeFade, rect[0], rect[1], rect[2], rect[3] });
    }
    const auto out = RunCommonKernel(9, in, GridParams());
    if (out.empty())
        return;
    int coverBad = 0, edgeBad = 0, visBad = 0;
    double maxStep = 0, prev = -1;
    for (size_t i = 0; i < us.size(); ++i)
    {
        const double u = static_cast<float>(us[i]);
        const double d = u - rect[0] - texel;
        if (std::fabs(d) > 1e-6)
            coverBad += (out[i * 8] > 0.5f) != (d >= 0) ? 1 : 0;
        const double e = std::clamp(d / 0.5, 0.0, 1.0);
        edgeBad += std::fabs(out[i * 8 + 1] - e) > 1e-6 ? 1 : 0;
        const double vis = 0.5 + (0.2 - 0.5) * std::clamp(e / edgeFade, 0.0, 1.0);
        visBad += std::fabs(out[i * 8 + 2] - vis) > 1e-6 ? 1 : 0;
        if (prev >= 0)
            maxStep = std::max(maxStep, std::fabs(out[i * 8 + 2] - prev));
        prev = out[i * 8 + 2];
    }
    Check(coverBad == 0, "coverage: VolShadowCoordInset covered only inside the rect shrunk by the inset (1 texel)",
        Fmt("%d bad", coverBad));
    Check(edgeBad == 0, "coverage: VolCoverEdge = distance to the inset edge / smaller side, saturated", Fmt("%d bad", edgeBad));
    Check(visBad == 0 && maxStep < 1e-3, "coverage: VolUncoveredVisibility = lerp(U, vis, edge / EdgeFade), continuous at the edge",
        Fmt("%d bad, max step %.2e over a 1.5e-5 uv scan", visBad, maxStep));
    // VolFarAmount: 1 up to 0.75 zFar, smoothstep to farAmount at zFar, constant beyond, C1 at both ends
    std::vector<float> fin;
    std::vector<double> zs;
    for (int i = 0; i <= 4000; ++i)
    {
        const double z = 50.0 + 200.0 * i / 4000.0;
        zs.push_back(z);
        fin.insert(fin.end(), { static_cast<float>(z), 150.0f, 0.3f, 0, 0, 0, 0, 0 });
    }
    const auto fo = RunCommonKernel(10, fin, GridParams());
    int farBad = 0;
    double farStep = 0;
    for (size_t i = 0; i < zs.size(); ++i)
    {
        double t = std::clamp((zs[i] - 112.5) / 37.5, 0.0, 1.0);
        t = t * t * (3 - 2 * t);
        farBad += std::fabs(fo[i * 8] - (1.0 + (0.3 - 1.0) * t)) > 2e-6 ? 1 : 0;
        if (i)
            farStep = std::max(farStep, static_cast<double>(std::fabs(fo[i * 8] - fo[(i - 1) * 8])));
    }
    Check(farBad == 0 && farStep < 2e-3, "far amount: VolFarAmount = 1 to 0.75 MaxDistance, smoothstep to FarAmount, no step",
        Fmt("%d bad, max step %.2e per 5 cm", farBad, farStep));
}
}

void FogSuiteFroxel()
{
    if (!VolCommonPresent())
    {
        Pending("froxel: GPU checks of shaders/vol/vol_common.hlsl", "file not present");
        return;
    }
    Slices();
    IntegratedLookup();
    Phase();
    Medium();
    RaysAndFroxelCentres();
    ShadowCoordVsMirror();
    Visibility();
    CoverageHelpers();
}
}
