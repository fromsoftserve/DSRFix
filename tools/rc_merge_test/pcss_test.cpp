// pcss_test: offline checks for the PCSS sun-shadow patch (docs/pcss.md).
//
//   pcss_test.exe <shaders/pcss/pcss.hlsl> [<pairs dir>] [--warp] [--bench]
//
// 1. Maths (always): shaders/pcss/pcss.hlsl's PcssShadow run in a compute harness against synthetic shadow atlases,
//    with cb11 from pcss::BuildConstants (the DLL's code):
//    - edge profile: a half-plane blocker 10 m above the ground; the shadow across the edge must follow the area
//      fraction of a disk of radius h * tan(angle / 2) (orthographic and LiSPSM-like perspective matrix, both axes);
//    - no blocker -> exactly 0, full cover -> exactly 1;
//    - penumbra grows with blocker height;
//    - quadrant bleed: depth 0 in the neighbouring cascades must not change a pixel at its cascade's border;
//    - inactive (-1, the game keeps its own PCF): no magic, or outside the cascade's clamp rect.
// 2. Programs (with <pairs dir>: list.txt + <name>.base / <name>.pcss, written by pcss_check.py --extract): every
//    patched game program against its base, both drawn with identical inputs (cb0 crafted so the pixel is inside
//    cascade 0, t7 an R32_FLOAT atlas, s7 comparison GREATER like the game's):
//      unbound   cb11 unbound                         -> bit-identical
//      nomagic   cb11 bound, c0.x != 16384           -> bit-identical
//      lit       PCSS on, atlas 1 (no blocker)       -> bit-identical (PCSS 0 == the game's 0)
//      shadowed  PCSS on, atlas 0 (all blocked)      -> close (PCSS 1.0 vs the game's 9 x 0.111111)
//      debug1    PCSS on, Debug 1, atlas 1           -> must differ where the shadow reaches the output (counted)
// 3. --bench: GPU time of PcssShadow over a 2560x1440 grid of receivers in a penumbra-heavy scene (compute, not the
//    game's pixel shaders; an estimate of the added cost, not an in-game measurement).
#include "pcss.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace
{
ComPtr<ID3D11Device> g_dev;
ComPtr<ID3D11DeviceContext> g_ctx;
int g_fail = 0, g_pass = 0;

void Check(bool ok, const char* what, double got, double want)
{
    (ok ? g_pass : g_fail)++;
    std::printf("  %s %-64s got %.5f want %.5f\n", ok ? "PASS" : "FAIL", what, got, want);
}

std::string ReadText(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

std::vector<char> ReadFile(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    return std::vector<char>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

ComPtr<ID3D11Buffer> MakeCb(const void* data, UINT bytes)
{
    D3D11_BUFFER_DESC d{ (bytes + 15) & ~15u, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
    std::vector<uint8_t> tmp(d.ByteWidth, 0);
    std::memcpy(tmp.data(), data, bytes);
    D3D11_SUBRESOURCE_DATA s{ tmp.data(), 0, 0 };
    ComPtr<ID3D11Buffer> b;
    g_dev->CreateBuffer(&d, &s, &b);
    return b;
}

ComPtr<ID3D11ShaderResourceView> MakeAtlas(UINT size, const std::vector<float>& texels)
{
    D3D11_TEXTURE2D_DESC d{};
    d.Width = d.Height = size;
    d.MipLevels = d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R32_FLOAT;
    d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA s{ texels.data(), size * 4, 0 };
    ComPtr<ID3D11Texture2D> t;
    g_dev->CreateTexture2D(&d, &s, &t);
    ComPtr<ID3D11ShaderResourceView> srv;
    g_dev->CreateShaderResourceView(t.Get(), nullptr, &srv);
    return srv;
}

ComPtr<ID3D11SamplerState> GameCmpSampler()
{
    // the game's s7 as logged by the volumetrics probe: filter 0x94, address border, border 0, GREATER
    D3D11_SAMPLER_DESC s{};
    s.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
    s.ComparisonFunc = D3D11_COMPARISON_GREATER;
    s.MaxLOD = 0;
    ComPtr<ID3D11SamplerState> out;
    g_dev->CreateSamplerState(&s, &out);
    return out;
}

// ------------------------------------------------------------------ maths harness
struct CaseIn
{
    float sc[3], pad;
    float v1[4];
    float pix[2], pad2[2];
};

constexpr UINT kAtlas = 1024;
constexpr int kRot = 64; // per receiver: 64 noise rotations, averaged

struct Scene
{
    float k = 0.0f; // perspective along world z: w = 1 + k z (rows 0, 1, 3 stay perpendicular to the light)
    // blocker: 0 none, 1 everywhere, 2 half-plane x < edge, 3 half-plane z < edge
    int blocker = 0;
    float edge = 0.0f, height = 10.0f;
    float outside = 0.0f; // depth stored in the other three quadrants
    float casterBias = 0.0f; // added to every stored depth in the cascade (the game's casters render with a raster bias)
};

// cascade 0 = quadrant [0, 0.5]^2: u = (0.25 + 0.025 x) / w, v = (0.25 + 0.025 z) / w, w = 1 + k z, the light travels
// along -y. Orthographic (k = 0): depth = 0.5 - 0.005 y. Perspective: shaped like the captured LiSPSM-style cascade
// matrices (row 2 = 0.5 row 3 + 0.005 per metre along the light + a small part across it, here an equivalent slope of
// 0.25 along z; the capture's is about |L.P| / w = 0.1..0.3): depth = 0.5 + (-0.005 y + 0.00125 z) / w.
void Rows(const Scene& s, float r[4][4])
{
    const float lat = s.k != 0.0f ? 0.00125f : 0.0f;
    const float m[4][4] = { { 0.025f, 0, 0, 0.25f }, { 0, 0, 0.025f, 0.25f }, { 0, -0.005f, 0.5f * s.k + lat, 0.5f },
        { 0, 0, s.k, 1 } };
    std::memcpy(r, m, sizeof(m));
}

float Depth(const Scene& s, float x, float y, float z)
{
    float r[4][4];
    Rows(s, r);
    const float w = r[3][0] * x + r[3][1] * y + r[3][2] * z + r[3][3];
    return (r[2][0] * x + r[2][1] * y + r[2][2] * z + r[2][3]) / w;
}

std::vector<float> BuildAtlas(const Scene& s)
{
    std::vector<float> t(size_t(kAtlas) * kAtlas, s.outside);
    for (UINT j = 0; j < kAtlas / 2; ++j)
        for (UINT i = 0; i < kAtlas / 2; ++i)
        {
            const float u = (i + 0.5f) / kAtlas, v = (j + 0.5f) / kAtlas;
            // invert the projection on the ground plane (uv does not depend on y)
            const float z = (0.25f - v) / (v * s.k - 0.025f);
            const float w = 1.0f + s.k * z;
            const float x = (u * w - 0.25f) / 0.025f;
            const bool blocked = s.blocker == 1 || (s.blocker == 2 && x < s.edge) || (s.blocker == 3 && z < s.edge);
            t[size_t(j) * kAtlas + i] = Depth(s, x, blocked ? s.height : 0.0f, z) + s.casterBias;
        }
    return t;
}

struct Harness
{
    ComPtr<ID3D11ComputeShader> cs, bench;
    ComPtr<ID3D11SamplerState> cmp;
    ComPtr<ID3D11Buffer> game;
};

bool BuildHarness(const std::string& hlslPath, Harness& h)
{
    std::string src = ReadText(hlslPath);
    if (src.empty())
    {
        std::printf("cannot read %s\n", hlslPath.c_str());
        return false;
    }
    src += R"(
struct CaseIn { float3 sc; float pad; float4 v1; float2 pix; float2 pad2; };
StructuredBuffer<CaseIn> cases : register(t0);
RWStructuredBuffer<float> outv : register(u0);
[numthreads(64, 1, 1)] void CsMain(uint id : SV_DispatchThreadID)
{
    uint n, stride;
    cases.GetDimensions(n, stride);
    if (id < n)
    {
        CaseIn c = cases[id];
        outv[id] = PcssShadow(c.sc, c.v1, c.pix);
    }
}
// bench: 2560 x 1440 ground receivers over 1 x 11 m across the blocker edge (orthographic scene, Rows k = 0)
[numthreads(8, 8, 1)] void CsBench(uint3 id : SV_DispatchThreadID)
{
    const float wx = id.x / 2560.0 - 0.5, wz = (id.y / 1440.0 - 0.5) * 11.0;
    const float3 sc = float3(0.25 + 0.025 * wx, 0.25 + 0.025 * wz, 0.5);
    outv[id.y * 2560 + id.x] = PcssShadow(sc, float4(wx, 0, wz, 5), float2(id.xy));
}
)";
    ComPtr<ID3DBlob> code, err;
    if (FAILED(D3DCompile(src.data(), src.size(), hlslPath.c_str(), nullptr, nullptr, "CsMain", "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err)))
    {
        std::printf("harness compile failed: %s\n", err ? static_cast<const char*>(err->GetBufferPointer()) : "");
        return false;
    }
    g_dev->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &h.cs);
    code.Reset();
    if (FAILED(D3DCompile(src.data(), src.size(), hlslPath.c_str(), nullptr, nullptr, "CsBench", "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err)))
        return false;
    g_dev->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &h.bench);
    h.cmp = GameCmpSampler();
    return h.cs != nullptr;
}

ComPtr<ID3D11Buffer> GameCb(const Scene& s)
{
    std::vector<float> g(210 * 4, 0.0f);
    const float start[4] = { 0, 1e6f, 1e6f, 1e6f };
    std::memcpy(&g[23 * 4], start, 16);
    float r[4][4];
    Rows(s, r);
    std::memcpy(&g[40 * 4], r, 64);
    const float clamp[4] = { 0, 0, 0.5f, 0.5f };
    std::memcpy(&g[56 * 4], clamp, 16);
    return MakeCb(g.data(), UINT(g.size() * 4));
}

// Receivers on the ground (y = 0) at world (x, z); returns the mean over kRot noise rotations for each.
std::vector<float> Run(Harness& h, const Scene& s, const pcss::Settings& set, const std::vector<std::pair<float, float>>& xz,
    bool magic = true, float forceU = -1.0f, std::vector<float>* raw = nullptr)
{
    float r[4][4];
    Rows(s, r);
    std::vector<CaseIn> in;
    for (auto [x, z] : xz)
        for (int k = 0; k < kRot; ++k)
        {
            CaseIn c{};
            const float P[4] = { x, 0, z, 1 };
            float p[4];
            for (int i = 0; i < 4; ++i)
                p[i] = r[i][0] * P[0] + r[i][1] * P[1] + r[i][2] * P[2] + r[i][3] * P[3];
            c.sc[0] = forceU >= 0 ? forceU : p[0] / p[3];
            c.sc[1] = p[1] / p[3];
            c.sc[2] = p[2] / p[3];
            c.v1[0] = x;
            c.v1[1] = 0;
            c.v1[2] = z;
            c.v1[3] = 5.0f; // view depth: cascade 0
            c.pix[0] = float(k * 7 + 3);
            c.pix[1] = float(k * 13 + 1);
            in.push_back(c);
        }
    D3D11_BUFFER_DESC bd{ UINT(in.size() * sizeof(CaseIn)), D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0,
        D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(CaseIn) };
    D3D11_SUBRESOURCE_DATA sd{ in.data(), 0, 0 };
    ComPtr<ID3D11Buffer> cases, outB, stage;
    g_dev->CreateBuffer(&bd, &sd, &cases);
    ComPtr<ID3D11ShaderResourceView> casesSrv;
    g_dev->CreateShaderResourceView(cases.Get(), nullptr, &casesSrv);
    D3D11_BUFFER_DESC od{ UINT(in.size() * 4), D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0,
        D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4 };
    g_dev->CreateBuffer(&od, nullptr, &outB);
    ComPtr<ID3D11UnorderedAccessView> uav;
    g_dev->CreateUnorderedAccessView(outB.Get(), nullptr, &uav);
    od.Usage = D3D11_USAGE_STAGING;
    od.BindFlags = 0;
    od.MiscFlags = 0;
    od.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    g_dev->CreateBuffer(&od, nullptr, &stage);

    pcss::Constants k{};
    pcss::BuildConstants(set, 0, k);
    if (!magic)
        k.c0[0] = 1.0f;
    auto params = MakeCb(&k, sizeof(k));
    auto game = GameCb(s);
    auto atlas = MakeAtlas(kAtlas, BuildAtlas(s));
    g_ctx->CSSetShader(h.cs.Get(), nullptr, 0);
    ID3D11Buffer* cbs[12] = {};
    cbs[0] = game.Get();
    cbs[11] = params.Get();
    g_ctx->CSSetConstantBuffers(0, 12, cbs);
    ID3D11ShaderResourceView* srvs[8] = { casesSrv.Get(), nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, atlas.Get() };
    g_ctx->CSSetShaderResources(0, 8, srvs);
    ID3D11SamplerState* smp[8] = {};
    smp[7] = h.cmp.Get();
    g_ctx->CSSetSamplers(0, 8, smp);
    g_ctx->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);
    g_ctx->Dispatch(UINT((in.size() + 63) / 64), 1, 1);
    ID3D11UnorderedAccessView* noUav = nullptr;
    g_ctx->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
    g_ctx->CopyResource(stage.Get(), outB.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    g_ctx->Map(stage.Get(), 0, D3D11_MAP_READ, 0, &m);
    const float* o = static_cast<const float*>(m.pData);
    std::vector<float> mean(xz.size(), 0.0f);
    for (size_t i = 0; i < xz.size(); ++i)
    {
        double acc = 0;
        for (int r2 = 0; r2 < kRot; ++r2)
        {
            acc += o[i * kRot + r2];
            if (raw)
                raw->push_back(o[i * kRot + r2]);
        }
        mean[i] = float(acc / kRot);
    }
    g_ctx->Unmap(stage.Get(), 0);
    return mean;
}

// area fraction of a disk of radius R centred at signed distance t from a straight edge, on the blocked side
double DiskFraction(double t, double R)
{
    const double a = t / R;
    if (a <= -1)
        return 1;
    if (a >= 1)
        return 0;
    return (std::acos(a) - a * std::sqrt(1 - a * a)) / 3.14159265358979;
}

void SuiteMaths(Harness& h)
{
    pcss::Settings set;
    set.enabled = true;
    set.lightAngle = 2.0f;
    set.maxPenumbra = 0.5f;
    set.minRadius = 1.5f;
    set.maxRadius = 24.0f;
    set.bias = 0.03f;
    set.slopeBias = 1.0f;
    const double R = 10.0 * std::tan(1.0 * 3.14159265358979 / 180.0); // h = 10, half angle 1 deg
    char what[160];

    std::printf("[pcss maths] edge profiles (h 10 m, LightAngle 2 deg -> radius %.4f m)\n", R);
    const double ts[5] = { -1.5, -0.5, 0.0, 0.5, 1.5 };
    struct Prof
    {
        const char* name;
        float k;
        int axis;
        float slope, casterBias;
    } profs[4] = { { "ortho, edge along z (x profile)", 0.0f, 2, 1.0f, 0.0f },
        { "perspective k 0.04, x profile", 0.04f, 2, 1.0f, 0.0f },
        { "perspective k 0.04, z profile (v axis 0.6x as dense)", 0.04f, 3, 1.0f, 0.0f },
        // SlopeBias 0.1 < the matrix's 0.25 lateral slope: only the receiver-plane term keeps the ground from
        // finding itself as a blocker (a 1e-4 caster bias, about 2 cm, stands in for the game's raster bias)
        { "perspective, SlopeBias 0.1 (receiver-plane term), z profile", 0.04f, 3, 0.1f, 1e-4f } };
    for (auto& pr : profs)
    {
        Scene s;
        s.k = pr.k;
        s.blocker = pr.axis;
        s.casterBias = pr.casterBias;
        set.slopeBias = pr.slope;
        std::vector<std::pair<float, float>> xz;
        for (double t : ts)
            xz.push_back(pr.axis == 2 ? std::make_pair(float(t * R), 0.0f) : std::make_pair(0.0f, float(t * R)));
        auto got = Run(h, s, set, xz);
        for (int i = 0; i < 5; ++i)
        {
            const double want = DiskFraction(ts[i] * R, R);
            std::snprintf(what, sizeof(what), "%s at %+.1f R", pr.name, ts[i]);
            Check(std::fabs(got[i] - want) < 0.08, what, got[i], want);
        }
    }
    set.slopeBias = 1.0f;

    std::printf("[pcss maths] limits\n");
    {
        Scene s;
        s.blocker = 0;
        std::vector<float> raw;
        Run(h, s, set, { { 0.0f, 0.0f }, { 3.0f, -2.0f } }, true, -1.0f, &raw);
        float mx = 0;
        for (float v : raw)
            mx = std::max(mx, std::fabs(v));
        Check(mx == 0.0f, "no blocker: every rotation exactly 0", mx, 0);
        s.blocker = 1;
        raw.clear();
        Run(h, s, set, { { 0.0f, 0.0f }, { 3.0f, -2.0f } }, true, -1.0f, &raw);
        float mn = 1;
        for (float v : raw)
            mn = std::min(mn, v);
        Check(mn == 1.0f, "full cover: every rotation exactly 1", mn, 1);
    }

    std::printf("[pcss maths] penumbra grows with blocker height (receiver 0.087 m outside the edge)\n");
    {
        float v[3];
        const float hs[3] = { 5, 10, 20 };
        for (int i = 0; i < 3; ++i)
        {
            Scene s;
            s.blocker = 2;
            s.height = hs[i];
            v[i] = Run(h, s, set, { { float(0.5 * R), 0.0f } })[0];
            const double Ri = hs[i] * std::tan(1.0 * 3.14159265358979 / 180.0);
            std::snprintf(what, sizeof(what), "h %.0f m (radius %.3f m)", hs[i], Ri);
            Check(std::fabs(v[i] - DiskFraction(0.5 * R, Ri)) < 0.08, what, v[i], DiskFraction(0.5 * R, Ri));
        }
        Check(v[0] < v[1] && v[1] < v[2], "monotonic: h 5 < h 10 < h 20", v[2] - v[0], 0);
    }

    std::printf("[pcss maths] quadrant bleed (receiver 2 cm inside the cascade's right border, blocker edge 8 cm in)\n");
    {
        const float x = (0.5f - 0.02f * 0.025f - 0.25f) / 0.025f;
        Scene s;
        s.blocker = 2;
        s.edge = x - 0.08f;
        s.outside = 0.5f;
        auto ref = Run(h, s, set, { { x, 0.0f }, { x, 3.0f } });
        s.outside = 0.0f; // the neighbouring cascades hold depth 0: a blocker everywhere if a tap leaked
        auto got = Run(h, s, set, { { x, 0.0f }, { x, 3.0f } });
        Check(got[0] == ref[0] && got[1] == ref[1], "neighbour depth 0 vs 0.5: identical results", got[0] - ref[0], 0);
        Scene g;
        g.blocker = 0;
        g.outside = 0.0f;
        auto lit = Run(h, g, set, { { x, 0.0f } });
        Check(lit[0] == 0.0f, "no blocker in the cascade, depth 0 next door: 0", lit[0], 0);
    }

    std::printf("[pcss maths] inactive (-1: the game keeps its own PCF)\n");
    {
        Scene s;
        s.blocker = 1;
        auto nm = Run(h, s, set, { { 0.0f, 0.0f } }, false);
        Check(nm[0] == -1.0f, "cb11 without the magic", nm[0], -1);
        auto out = Run(h, s, set, { { 0.0f, 0.0f } }, true, 0.6f);
        Check(out[0] == -1.0f, "u 0.6 outside the cascade rect (0..0.5)", out[0], -1);
    }

    std::printf("[pcss maths] debug views\n");
    {
        Scene s;
        s.blocker = 0;
        pcss::Settings d = set;
        d.debug = 1;
        auto v = Run(h, s, d, { { 0.0f, 0.0f } });
        Check(v[0] == 1.0f, "Debug 1: lit pixel reads 1", v[0], 1);
    }
}

void Bench(Harness& h)
{
    // 2560 x 1440 ground receivers over 1 x 11 m; a blocker 3 m up covers x < 0. With the 0.25 m search radius about
    // three quarters of the receivers find blockers and run the filter; the quarter at x > 0.25 m exits early.
    pcss::Settings set;
    set.enabled = true;
    Scene s;
    s.blocker = 2;
    s.height = 3.0f;
    auto atlas = MakeAtlas(kAtlas, BuildAtlas(s));
    const UINT W = 2560, H = 1440; // CsBench generates the receivers from the thread id (no input buffer to read)
    ComPtr<ID3D11Buffer> outB;
    ID3D11ShaderResourceView* casesSrvRaw = nullptr;
    D3D11_BUFFER_DESC od{ UINT(size_t(W) * H * 4), D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0,
        D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4 };
    g_dev->CreateBuffer(&od, nullptr, &outB);
    ComPtr<ID3D11UnorderedAccessView> uav;
    g_dev->CreateUnorderedAccessView(outB.Get(), nullptr, &uav);
    auto game = GameCb(s);
    struct Cfg
    {
        int b, p;
    } cfgs[7] = { { 0, 0 }, { 1, 1 }, { 8, 16 }, { 16, 16 }, { 16, 32 }, { 32, 32 }, { 64, 64 } }; // 0 = inactive (harness cost)
    std::printf("[pcss bench] PcssShadow over %ux%u receivers, about 3/4 with blockers in the search radius "
                "(the rest skip the filter)\n", W, H);
    for (auto cfg : cfgs)
    {
        pcss::Settings c = set;
        c.blockerSamples = std::max(cfg.b, 1);
        c.pcfSamples = std::max(cfg.p, 1);
        pcss::Constants k{};
        pcss::BuildConstants(c, 0, k);
        if (!cfg.b)
            k.c0[0] = 0.0f;
        auto params = MakeCb(&k, sizeof(k));
        g_ctx->CSSetShader(h.bench.Get(), nullptr, 0);
        ID3D11Buffer* cbs[12] = {};
        cbs[0] = game.Get();
        cbs[11] = params.Get();
        g_ctx->CSSetConstantBuffers(0, 12, cbs);
        ID3D11ShaderResourceView* srvs[8] = { casesSrvRaw, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, atlas.Get() };
        g_ctx->CSSetShaderResources(0, 8, srvs);
        ID3D11SamplerState* smp[8] = {};
        smp[7] = h.cmp.Get();
        g_ctx->CSSetSamplers(0, 8, smp);
        g_ctx->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);
        D3D11_QUERY_DESC qd{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
        ComPtr<ID3D11Query> dj, t0, t1;
        g_dev->CreateQuery(&qd, &dj);
        qd.Query = D3D11_QUERY_TIMESTAMP;
        g_dev->CreateQuery(&qd, &t0);
        g_dev->CreateQuery(&qd, &t1);
        double best = 1e9;
        for (int rep = 0; rep < 8; ++rep)
        {
            g_ctx->Begin(dj.Get());
            g_ctx->End(t0.Get());
            g_ctx->Dispatch(W / 8, H / 8, 1);
            g_ctx->End(t1.Get());
            g_ctx->End(dj.Get());
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};
            while (g_ctx->GetData(dj.Get(), &d, sizeof(d), 0) == S_FALSE) {}
            UINT64 a = 0, b = 0;
            while (g_ctx->GetData(t0.Get(), &a, sizeof(a), 0) == S_FALSE) {}
            while (g_ctx->GetData(t1.Get(), &b, sizeof(b), 0) == S_FALSE) {}
            if (!d.Disjoint && rep > 0)
                best = std::min(best, double(b - a) / double(d.Frequency) * 1000.0);
        }
        if (cfg.b)
            std::printf("  blocker %2d, pcf %2d: %.3f ms\n", cfg.b, cfg.p, best);
        else
            std::printf("  inactive (harness: output write only): %.3f ms\n", best);
        ID3D11UnorderedAccessView* noUav = nullptr;
        g_ctx->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
    }
}

// ------------------------------------------------------------------ patched game programs
struct ProgInputs
{
    ComPtr<ID3D11VertexShader> vs;
    std::vector<std::pair<UINT, ComPtr<ID3D11ShaderResourceView>>> srvs;
    std::vector<std::pair<UINT, ComPtr<ID3D11SamplerState>>> samplers;
    std::vector<UINT> targets;
};

ComPtr<ID3D11ShaderResourceView> Flat(D3D_SRV_DIMENSION dim)
{
    std::vector<float> data(4 * 4 * 6 * 4, 0.5f);
    ComPtr<ID3D11ShaderResourceView> srv;
    if (dim == D3D_SRV_DIMENSION_TEXTURE3D)
    {
        D3D11_TEXTURE3D_DESC d{ 4, 4, 4, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
        D3D11_SUBRESOURCE_DATA s{ data.data(), 64, 256 };
        ComPtr<ID3D11Texture3D> t;
        g_dev->CreateTexture3D(&d, &s, &t);
        g_dev->CreateShaderResourceView(t.Get(), nullptr, &srv);
        return srv;
    }
    const bool cube = dim == D3D_SRV_DIMENSION_TEXTURECUBE;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = d.Height = 4;
    d.MipLevels = 1;
    d.ArraySize = cube ? 6 : 1;
    d.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    d.MiscFlags = cube ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0;
    D3D11_SUBRESOURCE_DATA s[6];
    for (auto& e : s)
        e = { data.data(), 64, 0 };
    ComPtr<ID3D11Texture2D> t;
    g_dev->CreateTexture2D(&d, s, &t);
    g_dev->CreateShaderResourceView(t.Get(), nullptr, &srv);
    return srv;
}

ComPtr<ID3D11ShaderResourceView> Structured(UINT stride, uint32_t first)
{
    std::vector<uint8_t> data(size_t(stride) * 4096, 0);
    for (size_t i = 0; i < 4096; ++i)
        std::memcpy(&data[i * stride], &first, 4);
    D3D11_BUFFER_DESC d{ UINT(data.size()), D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0,
        D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, stride };
    D3D11_SUBRESOURCE_DATA s{ data.data(), 0, 0 };
    ComPtr<ID3D11Buffer> b;
    g_dev->CreateBuffer(&d, &s, &b);
    ComPtr<ID3D11ShaderResourceView> srv;
    g_dev->CreateShaderResourceView(b.Get(), nullptr, &srv);
    return srv;
}

// Single-cascade (*_Sdw) programs: the shadow coordinate TEXCOORD1 is the vertex shader's gVC_ShadowMapMtx x [TEXCOORD0
// .xyz, 1]; the test writes it from the same rows SuitePrograms puts into cb0 (u = 0.3 + 0.01 x, v = 0.3 + 0.01 z,
// depth = 0.5 + 0.01 y, w = 1), so a matching cascade matrix exists wherever the test places those rows.
void SdwCoord(const float p[3], float out[4])
{
    out[0] = 0.3f + 0.01f * p[0];
    out[1] = 0.3f + 0.01f * p[2];
    out[2] = 0.5f + 0.01f * p[1];
    out[3] = 1.0f;
}

bool BuildProgInputs(const std::vector<char>& ps, ProgInputs& in, bool sdw = false)
{
    ComPtr<ID3D11ShaderReflection> refl;
    if (FAILED(D3DReflect(ps.data(), ps.size(), IID_PPV_ARGS(&refl))))
        return false;
    D3D11_SHADER_DESC sd{};
    refl->GetDesc(&sd);
    std::ostringstream hl, body;
    hl.precision(9);
    body.precision(9);
    float wp[3] = { 0, 0, 0 };
    hl << "struct O {\n";
    for (UINT i = 0; i < sd.InputParameters; ++i)
    {
        D3D11_SIGNATURE_PARAMETER_DESC p{};
        refl->GetInputParameterDesc(i, &p);
        if (p.SystemValueType == D3D_NAME_IS_FRONT_FACE || p.SystemValueType == D3D_NAME_SAMPLE_INDEX ||
            p.SystemValueType == D3D_NAME_PRIMITIVE_ID)
            continue;
        const char* type = p.ComponentType == D3D_REGISTER_COMPONENT_UINT32 ? "uint4"
            : p.ComponentType == D3D_REGISTER_COMPONENT_SINT32               ? "int4"
                                                                             : "float4";
        hl << "  " << type << " v" << i << " : " << p.SemanticName << p.SemanticIndex << ";\n";
        const float v[4] = { float(0.31 + 0.07 * i), float(0.53 - 0.05 * i), float(-0.27 + 0.03 * i), 0.9f };
        const bool tc = !std::strcmp(p.SemanticName, "TEXCOORD");
        if (tc && p.SemanticIndex == 0)
            std::memcpy(wp, v, 12);
        if (p.SystemValueType == D3D_NAME_POSITION)
            body << "  o.v" << i << " = float4(float2((id << 1) & 2, id & 2) * float2(2, -2) + float2(-1, 1), 0.5, 1);\n";
        else if (sdw && tc && p.SemanticIndex == 1)
        {
            float s[4];
            SdwCoord(wp, s);
            body << "  o.v" << i << " = float4(" << s[0] << ", " << s[1] << ", " << s[2] << ", " << s[3] << ");\n";
        }
        else
            body << "  o.v" << i << " = " << type << "(" << v[0] << ", " << v[1] << ", " << v[2] << ", " << v[3] << ");\n";
    }
    hl << "};\nO main(uint id : SV_VertexID) { O o;\n" << body.str() << "  return o; }\n";
    const std::string src = hl.str();
    ComPtr<ID3DBlob> code, err;
    if (FAILED(D3DCompile(src.data(), src.size(), "vs", nullptr, nullptr, "main", "vs_5_0", 0, 0, &code, &err)))
        return false;
    g_dev->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &in.vs);
    for (UINT i = 0; i < sd.BoundResources; ++i)
    {
        D3D11_SHADER_INPUT_BIND_DESC b{};
        refl->GetResourceBindingDesc(i, &b);
        if (b.Type == D3D_SIT_TEXTURE && b.BindPoint != 7)
            in.srvs.push_back({ b.BindPoint, Flat(b.Dimension) });
        else if (b.Type == D3D_SIT_STRUCTURED)
            in.srvs.push_back({ b.BindPoint, Structured(b.BindPoint == 18 ? 48 : 4, b.BindPoint == 16 ? 1u : 0u) });
        else if (b.Type == D3D_SIT_SAMPLER)
        {
            if (b.BindPoint == 7)
                in.samplers.push_back({ 7, GameCmpSampler() });
            else
            {
                D3D11_SAMPLER_DESC s{};
                s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
                s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
                s.MaxLOD = D3D11_FLOAT32_MAX;
                ComPtr<ID3D11SamplerState> st;
                g_dev->CreateSamplerState(&s, &st);
                in.samplers.push_back({ b.BindPoint, st });
            }
        }
    }
    for (UINT i = 0; i < sd.OutputParameters; ++i)
    {
        D3D11_SIGNATURE_PARAMETER_DESC p{};
        refl->GetOutputParameterDesc(i, &p);
        if (p.SystemValueType == D3D_NAME_TARGET)
            in.targets.push_back(p.SemanticIndex);
    }
    return true;
}

std::vector<float> DrawProg(const std::vector<char>& blob, const ProgInputs& in, ID3D11Buffer* game, ID3D11Buffer* cb11,
    ID3D11ShaderResourceView* atlas, bool& ok)
{
    ok = false;
    ComPtr<ID3D11PixelShader> ps;
    if (FAILED(g_dev->CreatePixelShader(blob.data(), blob.size(), nullptr, &ps)))
        return {};
    std::vector<ComPtr<ID3D11Texture2D>> rts;
    std::vector<ComPtr<ID3D11RenderTargetView>> rtvs(8);
    for (UINT t : in.targets)
    {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = d.Height = 4;
        d.MipLevels = d.ArraySize = 1;
        d.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        d.SampleDesc.Count = 1;
        d.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> tex;
        g_dev->CreateTexture2D(&d, nullptr, &tex);
        g_dev->CreateRenderTargetView(tex.Get(), nullptr, &rtvs[t]);
        const float clear[4] = { -7, -7, -7, -7 };
        g_ctx->ClearRenderTargetView(rtvs[t].Get(), clear);
        rts.push_back(tex);
    }
    ID3D11RenderTargetView* raw[8];
    for (int i = 0; i < 8; ++i)
        raw[i] = rtvs[i].Get();
    g_ctx->OMSetRenderTargets(8, raw, nullptr);
    D3D11_VIEWPORT vp{ 0, 0, 4, 4, 0, 1 };
    g_ctx->RSSetViewports(1, &vp);
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_ctx->IASetInputLayout(nullptr);
    g_ctx->VSSetShader(in.vs.Get(), nullptr, 0);
    g_ctx->PSSetShader(ps.Get(), nullptr, 0);
    ID3D11ShaderResourceView* nullSrv[32] = {};
    g_ctx->PSSetShaderResources(0, 32, nullSrv);
    for (auto& [slot, srv] : in.srvs)
        g_ctx->PSSetShaderResources(slot, 1, srv.GetAddressOf());
    g_ctx->PSSetShaderResources(7, 1, &atlas);
    for (auto& [slot, s] : in.samplers)
        g_ctx->PSSetSamplers(slot, 1, s.GetAddressOf());
    ID3D11Buffer* cbs[14] = {};
    for (int i = 0; i < 11; ++i)
        cbs[i] = game; // cb1 etc. get the same values (only cb0 matters for the shadow lookup)
    cbs[11] = cb11;
    g_ctx->PSSetConstantBuffers(0, 14, cbs);
    g_ctx->Draw(3, 0);
    std::vector<float> out;
    for (auto& tex : rts)
    {
        D3D11_TEXTURE2D_DESC d{};
        tex->GetDesc(&d);
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> st;
        g_dev->CreateTexture2D(&d, nullptr, &st);
        g_ctx->CopyResource(st.Get(), tex.Get());
        D3D11_MAPPED_SUBRESOURCE m{};
        g_ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m);
        for (UINT y = 0; y < 4; ++y)
        {
            const float* row = reinterpret_cast<const float*>(static_cast<const uint8_t*>(m.pData) + y * m.RowPitch);
            out.insert(out.end(), row, row + 16);
        }
        g_ctx->Unmap(st.Get(), 0);
    }
    ID3D11RenderTargetView* none[8] = {};
    g_ctx->OMSetRenderTargets(8, none, nullptr);
    ok = true;
    return out;
}

void SuitePrograms(const std::string& dir)
{
    // cb0: 0.25 everywhere (like composite_test), then per family: StartDist (0, big..) -> cascade 0; cascade 0 rows
    // u = 0.3 + 0.01 x, v = 0.3 + 0.01 z, depth = 0.5 + 0.01 y, w = 1; clamp rect (0, 0, 1, 1); ShadowMapParam and
    // ShadowColor as logged in game ((0.2, 2e5, 1e-5, 5), 0.8) but with the facing scale .w = 0, so the fade is 1, the
    // facing term 0 and the PCF value reaches the output.
    // slot: which ShadowMapMtxArray entry gets the rows (-1 = none: a stale / not uploaded array for *_Sdw draws)
    auto makeGame = [](int start, int mtx, int clamp, int slot = 0) {
        std::vector<float> g(4096 * 4, 0.25f);
        const float st[4] = { 0, 1e6f, 1e6f, 1e6f };
        const float rows[16] = { 0.01f, 0, 0, 0.3f, 0, 0, 0.01f, 0.3f, 0, 0.01f, 0, 0.5f, 0, 0, 0, 1 };
        const float cl[4] = { 0, 0, 1, 1 };
        std::memcpy(&g[start * 4], st, 16);
        if (slot >= 0)
            std::memcpy(&g[(mtx + 4 * slot) * 4], rows, 64);
        std::memcpy(&g[clamp * 4], cl, 16);
        const float param[4] = { 0.2f, 2e5f, 1e-5f, 0.0f }, color[4] = { 0.8f, 0.8f, 0.8f, 0.0f };
        std::memcpy(&g[(start - 2) * 4], param, 16); // A cb0[21] / B cb0[121]
        std::memcpy(&g[(start - 1) * 4], color, 16); // A cb0[22] / B cb0[122]
        return MakeCb(g.data(), UINT(g.size() * 4));
    };
    auto gameA = makeGame(23, 40, 56), gameB = makeGame(123, 140, 157);
    auto gameA2 = makeGame(23, 40, 56, 2), gameB2 = makeGame(123, 140, 157, 2);
    auto gameAx = makeGame(23, 40, 56, -1), gameBx = makeGame(123, 140, 157, -1);
    // 64 x 64: the game's +-1 texel taps (bilinear) stay inside, so border texels (0 = shadowed) do not leak in
    std::vector<float> ones(64 * 64, 1.0f), zeros(64 * 64, 0.0f), half(64 * 64, 0.5f);
    auto atlas1 = MakeAtlas(64, ones), atlas0 = MakeAtlas(64, zeros), atlasH = MakeAtlas(64, half);
    pcss::Settings on;
    on.enabled = true;
    pcss::Constants k{};
    pcss::BuildConstants(on, 0, k);
    auto cbOn = MakeCb(&k, sizeof(k));
    pcss::Settings dbg = on;
    dbg.debug = 1;
    pcss::BuildConstants(dbg, 0, k);
    auto cbDbg = MakeCb(&k, sizeof(k));
    pcss::BuildConstants(on, 0, k);
    k.c0[0] = 0.25f;
    auto cbNoMagic = MakeCb(&k, sizeof(k));
    pcss::Settings dbg2 = on;
    dbg2.debug = 2;
    pcss::BuildConstants(dbg2, 0, k);
    auto cbDbg2 = MakeCb(&k, sizeof(k));

    std::ifstream list(dir + "/list.txt");
    std::string line;
    int programs = 0, errors = 0, exactFails = 0, closeFails = 0, debugDiffers = 0, shadowVisible = 0;
    int sdwPrograms = 0, sdwSlot2Fails = 0, sdwStaleFails = 0, sdwStaleDebug2 = 0, sdwShadowVisible = 0;
    double worstClose = 0;
    while (std::getline(list, line))
    {
        std::istringstream ls(line);
        std::string name, fam, kind;
        if (!(ls >> name >> fam))
            continue;
        ls >> kind;
        const bool sdw = kind == "sdw";
        auto base = ReadFile(dir + "/" + name + ".base"), pc = ReadFile(dir + "/" + name + ".pcss");
        ProgInputs in;
        if (base.empty() || pc.empty() || !BuildProgInputs(pc, in, sdw))
        {
            ++errors;
            continue;
        }
        ++programs;
        ID3D11Buffer* game = fam == "A" ? gameA.Get() : gameB.Get();
        if (sdw)
        {
            // Single-cascade: the matching matrix only in slot 2 must give the slot-0 result exactly; a stale array (no
            // match) must leave the game's value bit for bit in every case except Debug 2 (unmatched = full shadow).
            ++sdwPrograms;
            ID3D11Buffer* g2 = fam == "A" ? gameA2.Get() : gameB2.Get();
            ID3D11Buffer* gx = fam == "A" ? gameAx.Get() : gameBx.Get();
            bool o1, o2, o3, o4;
            auto lit = DrawProg(base, in, game, nullptr, atlas1.Get(), o1), dark = DrawProg(base, in, game, nullptr, atlas0.Get(), o2);
            const bool visible = o1 && o2 && std::memcmp(lit.data(), dark.data(), lit.size() * 4) != 0;
            sdwShadowVisible += visible ? 1 : 0;
            for (ID3D11ShaderResourceView* at : { atlas1.Get(), atlas0.Get(), atlasH.Get() })
            {
                auto s0 = DrawProg(pc, in, game, cbOn.Get(), at, o1), s2 = DrawProg(pc, in, g2, cbOn.Get(), at, o2);
                if (!o1 || !o2 || std::memcmp(s0.data(), s2.data(), s0.size() * 4) != 0)
                    ++sdwSlot2Fails;
                auto b = DrawProg(base, in, gx, nullptr, at, o3);
                for (ID3D11Buffer* cb : { cbOn.Get(), cbDbg.Get() })
                {
                    auto x = DrawProg(pc, in, gx, cb, at, o4);
                    if (!o3 || !o4 || std::memcmp(b.data(), x.data(), b.size() * 4) != 0)
                        ++sdwStaleFails;
                }
            }
            auto b = DrawProg(base, in, gx, nullptr, atlas1.Get(), o1), x = DrawProg(pc, in, gx, cbDbg2.Get(), atlas1.Get(), o2);
            if (visible && o1 && o2 && std::memcmp(b.data(), x.data(), b.size() * 4) != 0)
                ++sdwStaleDebug2;
        }
        {
            // does the game's own shadow reach the output with these inputs? (vanilla, atlas 0 vs atlas 1)
            bool o1, o2;
            auto lit = DrawProg(base, in, game, nullptr, atlas1.Get(), o1), dark = DrawProg(base, in, game, nullptr, atlas0.Get(), o2);
            if (o1 && o2 && lit.size() == dark.size() && std::memcmp(lit.data(), dark.data(), lit.size() * 4) != 0)
                ++shadowVisible;
        }
        struct C
        {
            const char* n;
            ID3D11Buffer* cb;
            ID3D11ShaderResourceView* atlas;
            int want; // 0 bit-exact, 1 close, 2 differ (counted)
        } cs[5] = { { "unbound", nullptr, atlasH.Get(), 0 }, { "nomagic", cbNoMagic.Get(), atlasH.Get(), 0 },
            { "lit", cbOn.Get(), atlas1.Get(), 0 }, { "shadowed", cbOn.Get(), atlas0.Get(), 1 },
            { "debug1", cbDbg.Get(), atlas1.Get(), 2 } };
        for (auto& c : cs)
        {
            bool okA, okB;
            // the base program never sees cb11: draw it with cb11 unbound
            auto a = DrawProg(base, in, game, nullptr, c.atlas, okA), b = DrawProg(pc, in, game, c.cb, c.atlas, okB);
            if (!okA || !okB || a.size() != b.size())
            {
                ++errors;
                std::printf("  ERROR %s %s\n", name.c_str(), c.n);
                break;
            }
            const bool same = std::memcmp(a.data(), b.data(), a.size() * 4) == 0;
            if (c.want == 0 && !same && ++exactFails <= 20)
            {
                std::printf("  NOT BIT-EXACT %s (%s)\n", name.c_str(), c.n);
                if (exactFails <= 2)
                    for (size_t i = 0; i < a.size(); i += 4)
                        if (std::memcmp(&a[i], &b[i], 16))
                        {
                            std::printf("    [%zu] base %.7g %.7g %.7g %.7g  pcss %.7g %.7g %.7g %.7g\n", i / 4, a[i], a[i + 1],
                                a[i + 2], a[i + 3], b[i], b[i + 1], b[i + 2], b[i + 3]);
                            break;
                        }
            }
            if (c.want == 1)
            {
                double worst = 0;
                for (size_t i = 0; i < a.size(); ++i)
                    worst = std::max(worst, std::fabs(double(a[i]) - b[i]) / std::max(1e-3, std::fabs(double(a[i]))));
                worstClose = std::max(worstClose, worst);
                if (worst > 1e-3 && ++closeFails <= 20)
                    std::printf("  NOT CLOSE %s (shadowed, rel %.2g)\n", name.c_str(), worst);
            }
            if (c.want == 2 && !same)
                ++debugDiffers;
        }
    }
    std::printf("[pcss programs] %d programs, %d errors; unbound / nomagic / lit not bit-exact: %d; shadowed not within "
                "1e-3: %d (worst rel %.2g); the game's shadow reaches the output in %d; Debug 1 changed the output in %d\n",
        programs, errors, exactFails, closeFails, worstClose, shadowVisible, debugDiffers);
    Check(programs > 0 && errors == 0 && exactFails == 0, "patched programs: inactive / lit paths bit-exact", exactFails, 0);
    Check(closeFails == 0, "patched programs: fully shadowed within 1e-3 of the game", worstClose, 0);
    Check(debugDiffers == shadowVisible && shadowVisible > programs * 9 / 10,
        "patched programs: Debug 1 changes every output the game's shadow reaches", debugDiffers, shadowVisible);
    std::printf("[pcss single-cascade] %d programs (shadow reaches the output in %d): matrix only in slot 2 != slot 0: %d; "
                "stale array not bit-exact (PCSS on / Debug 1): %d; stale array + Debug 2 changed the output in %d\n",
        sdwPrograms, sdwShadowVisible, sdwSlot2Fails, sdwStaleFails, sdwStaleDebug2);
    Check(sdwPrograms > 0, "single-cascade programs present in the pairs", sdwPrograms, 0);
    Check(sdwSlot2Fails == 0, "single-cascade: cascade matrix found in any ShadowMapMtxArray slot", sdwSlot2Fails, 0);
    Check(sdwStaleFails == 0, "single-cascade: no matching matrix -> the game's value bit for bit", sdwStaleFails, 0);
    Check(sdwStaleDebug2 == sdwShadowVisible, "single-cascade: Debug 2 marks unmatched pixels", sdwStaleDebug2,
        sdwShadowVisible);
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::printf("usage: pcss_test <pcss.hlsl> [<pairs dir>] [--warp] [--bench]\n");
        return 2;
    }
    bool warp = false, bench = false;
    std::string pairs;
    for (int i = 2; i < argc; ++i)
    {
        if (!std::strcmp(argv[i], "--warp"))
            warp = true;
        else if (!std::strcmp(argv[i], "--bench"))
            bench = true;
        else
            pairs = argv[i];
    }
    const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    if (FAILED(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &fl, 1,
            D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx)))
        return 2;
    Harness h;
    if (!BuildHarness(argv[1], h))
        return 2;
    SuiteMaths(h);
    if (!pairs.empty())
        SuitePrograms(pairs);
    if (bench)
        Bench(h);
    std::printf("%s: %d passed, %d failed\n", warp ? "WARP" : "hardware", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
