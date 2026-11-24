// Offline test of the far-cascade cache (include/sun_cache_math.h, src/sun_cache_passes.cpp).
//   suncache_test [warp]      default: hardware adapter; "warp" = the software rasterizer
// Part 1: the maths (matrix inverse, reprojection, coverage, origin vote).
// Part 2: on a D24S8 atlas like the game's, with cascade matrices taken from dsr_dlaa.log ("[vol] last frame
//         capture" c3 rows, two frames with the same sun, plus a pair from another area):
//   - identity: capture + restore with the same matrix gives the atlas back (to 2 depth steps);
//   - reuse: cascade drawn with matrix A at origin O_A, captured, restored into a frame with matrix B at origin O_B,
//     compared with drawing the same scene directly with B (the every-frame reference);
//   - merge: casters drawn before or after the restore pass combine like in a normal frame;
//   - coverage: what the cached map does not cover stays empty, the edge band inside the slack is filled;
//   - state: both passes leave the pipeline state they touch as they found it.
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "sun_cache_math.h"
#include "sun_cache_passes.h"

using Microsoft::WRL::ComPtr;
using namespace suncache;

namespace
{
int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what, const std::string& detail = {})
{
    ++g_checks;
    if (!ok)
        ++g_failed;
    std::printf("  [%s] %s%s%s\n", ok ? "ok" : "FAIL", what, detail.empty() ? "" : ": ", detail.c_str());
}
std::string F(const char* fmt, ...)
{
    char b[512];
    va_list a;
    va_start(a, fmt);
    std::vsnprintf(b, sizeof(b), fmt, a);
    va_end(a);
    return b;
}

// Receiver matrix of cascade 3 (atlas uv in 0.5..1 on both axes) -> the caster clip matrix of that quadrant.
void ReceiverToClip(const double rx[16], double out[16])
{
    for (int c = 0; c < 4; ++c)
    {
        out[c] = 4.0 * rx[c] - 3.0 * rx[12 + c];
        out[4 + c] = 3.0 * rx[12 + c] - 4.0 * rx[4 + c];
        out[8 + c] = rx[8 + c];
        out[12 + c] = rx[12 + c];
    }
}

// dsr_dlaa.log, 2026-11-22, "[vol] last frame capture": c3 mtx of two reports (same sun, camera turned between).
const double kRxA[16] = { 0.618679, -0.341203, 0.725276, 82.154, 0.0260592, 0.143791, -0.471226, 164.032,
    -0.0758877, -0.418196, 0.90224, 106.808, -0.0528193, -0.291451, 0.955127, 108.169 };
const double kRxB[16] = { 0.695834, -0.336428, 0.665583, 83.4584, -0.0176159, 0.15329, -0.476143, 165.359,
    0.0108588, -0.434843, 0.899976, 108.559, 0.0351952, -0.306261, 0.951297, 109.714 };
const double kDirAB[3] = { -0.17101, -0.93969, -0.2962 };
// Another area (splits 0,60,150,300), another sun direction.
const double kRxC[16] = { 0.681652, 0.240605, 0.37427, 69.2456, 0.251999, 0.192529, 0.237111, 120.187,
    0.339609, 0.191864, 0.422107, 50.23, 0.636408, 0.486221, 0.59881, 89.3592 };
const double kRxD[16] = { 0.527292, 0.368616, 0.463499, -5.70515, 0.176544, 0.245135, 0.271225, 63.3965,
    0.282801, 0.340011, 0.540605, -5.17075, 0.434856, 0.603807, 0.66807, -7.49181 };

void TestMath()
{
    std::printf("maths\n");
    double a[16], b[16], inv[16], id[16];
    ReceiverToClip(kRxA, a);
    ReceiverToClip(kRxB, b);
    Check(math::Invert(a, inv), "invert a logged cascade matrix");
    math::Mul(a, inv, id);
    double worst = 0.0;
    for (int i = 0; i < 16; ++i)
        worst = std::max(worst, std::fabs(id[i] - (i % 5 == 0 ? 1.0 : 0.0)));
    Check(worst < 1e-9, "M * inverse(M) = identity", F("max error %.2e", worst));

    // The property the reprojection rests on: rows 0, 1 and 3 are perpendicular to the sun.
    double perp = 0.0;
    for (const double* m : { a, b })
        for (int r : { 0, 1, 3 })
            perp = std::max(perp, std::fabs(m[r * 4] * kDirAB[0] + m[r * 4 + 1] * kDirAB[1] + m[r * 4 + 2] * kDirAB[2]) /
                std::sqrt(m[r * 4] * m[r * 4] + m[r * 4 + 1] * m[r * 4 + 1] + m[r * 4 + 2] * m[r * 4 + 2]));
    Check(perp < 2e-3, "logged matrices: rows 0, 1, 3 perpendicular to ShadowLightDir", F("max |cos| %.2e", perp));
    double axis[3];
    Check(math::LightAxis(a, axis) && std::fabs(std::fabs(axis[0] * kDirAB[0] + axis[1] * kDirAB[1] + axis[2] * kDirAB[2]) - 1.0) < 1e-4,
        "LightAxis = +-ShadowLightDir");

    const double zero[3]{};
    math::Reproj rp;
    Check(math::BuildReproj(a, a, zero, rp), "reprojection A -> A");
    math::Coverage c = math::Evaluate(rp.r, 2048.0);
    Check(c.valid && c.excessTexels < 1e-6 && c.depthShiftTexels < 1e-6 && std::fabs(c.maxScale - 1.0) < 1e-9,
        "same matrix: contained, no depth shift, scale 1");

    Check(math::BuildReproj(a, b, zero, rp), "reprojection B -> A (same sun)");
    c = math::Evaluate(rp.r, 2048.0);
    Check(c.valid && c.depthShiftTexels < 0.05, "same sun: uv does not depend on depth",
        F("depth shift %.4f texels, excess %.0f texels, scale %.2f..%.2f", c.depthShiftTexels, c.excessTexels, c.minScale, c.maxScale));

    // An origin shift along the sun changes nothing in uv; across it, it moves the map.
    const double along[3] = { kDirAB[0] * 5.0, kDirAB[1] * 5.0, kDirAB[2] * 5.0 };
    math::BuildReproj(a, a, along, rp);
    c = math::Evaluate(rp.r, 2048.0);
    Check(c.valid && c.excessTexels < 1e-3 && c.depthShiftTexels < 1e-3, "origin shift along the sun: uv unchanged",
        F("excess %.2e", c.excessTexels));
    const double across[3] = { 2.0, 0.0, 0.0 };
    math::BuildReproj(a, a, across, rp);
    c = math::Evaluate(rp.r, 2048.0);
    Check(c.valid && c.excessTexels > 1.0 && c.depthShiftTexels < 1e-3, "origin shift across the sun: coverage lost at an edge",
        F("excess %.1f texels for 2 m", c.excessTexels));

    // A large view change in another area (logged frames C and D): the coverage / density limits refuse it.
    {
        double c2[16], d2[16];
        ReceiverToClip(kRxC, c2);
        ReceiverToClip(kRxD, d2);
        math::BuildReproj(c2, d2, zero, rp);
        c = math::Evaluate(rp.r, 2048.0);
        Check(c.valid && c.depthShiftTexels < 0.05 && (c.excessTexels > 16.0 || c.maxScale > 1.5 || c.minScale < 1.0 / 1.5),
            "large view change, same sun: usable direction, refused by coverage / density",
            F("excess %.0f texels, scale %.2f..%.2f, depth shift %.4f", c.excessTexels, c.minScale, c.maxScale, c.depthShiftTexels));
    }
    // Another sun direction: uv depends on depth, the cache must be refused.
    double cc[16];
    ReceiverToClip(kRxC, cc);
    math::BuildReproj(a, cc, zero, rp);
    c = math::Evaluate(rp.r, 2048.0);
    Check(!c.valid || c.depthShiftTexels > 0.5, "other sun direction: refused",
        F("valid %d, depth shift %.1f texels", c.valid, c.depthShiftTexels));

    // Origin vote: 9 static casters agree, 3 moving ones do not.
    std::vector<math::Vote> votes;
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> jitter(-0.0008, 0.0008), wild(-30.0, 30.0);
    for (int i = 0; i < 9; ++i)
        votes.push_back({ { 12.5 + jitter(rng), -3.25 + jitter(rng), 40.0 + jitter(rng) } });
    for (int i = 0; i < 3; ++i)
        votes.push_back({ { wild(rng), wild(rng), wild(rng) } });
    std::shuffle(votes.begin(), votes.end(), rng);
    double origin[3]{};
    size_t agree = 0;
    bool found = math::Consensus(votes.data(), votes.size(), 0.003, 5, 0.7, origin, &agree);
    Check(found && agree == 9 &&
        std::fabs(origin[0] - 12.5) < 0.001 && std::fabs(origin[1] + 3.25) < 0.001 && std::fabs(origin[2] - 40.0) < 0.001,
        "origin vote with 3 outliers of 12", F("%zu agree, origin %.4f %.4f %.4f", agree, origin[0], origin[1], origin[2]));
    for (int i = 0; i < 6; ++i)
        votes.push_back({ { wild(rng), wild(rng), wild(rng) } });
    found = math::Consensus(votes.data(), votes.size(), 0.003, 5, 0.7, origin, &agree);
    Check(!found, "origin vote without a 70 % majority: refused", F("%zu of %zu agree", agree, votes.size()));
    votes.assign(4, math::Vote{ { 1.0, 2.0, 3.0 } });
    Check(!math::Consensus(votes.data(), votes.size(), 0.003, 5, 0.7, origin), "origin vote with fewer than 5 agreeing: refused");
}

// ------------------------------------------------------------------------------------------------ GPU part
constexpr UINT kAtlas = 2048, kQuad = kAtlas / 2; // cascade 3 = the quadrant at (kQuad, kQuad)
constexpr double kStep = 1.0 / 16777215.0;

const char kSceneVs[] = R"(
cbuffer C : register(b0) { float4 gRow[4]; float4 gOrigin; };
float4 main(float3 p : POSITION) : SV_Position
{
    float4 w = float4(p - gOrigin.xyz, 1.0);
    return float4(dot(gRow[0], w), dot(gRow[1], w), dot(gRow[2], w), dot(gRow[3], w));
}
)";

struct Gpu
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11Texture2D> atlas, staging;
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11DepthStencilState> dss;
    ComPtr<ID3D11RasterizerState> rs;
    Passes passes;
};

bool Init(Gpu& g, bool warp)
{
    D3D_FEATURE_LEVEL level{};
    if (FAILED(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, &g.device, &level, &g.ctx)))
        return false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = kAtlas;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R24G8_TYPELESS; // the game's atlas ("fmt 44")
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    D3D11_DEPTH_STENCIL_VIEW_DESC dd{};
    dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MipLevels = 1;
    D3D11_TEXTURE2D_DESC st = td;
    st.Usage = D3D11_USAGE_STAGING;
    st.BindFlags = 0;
    st.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3DBlob> blob, messages;
    if (FAILED(g.device->CreateTexture2D(&td, nullptr, &g.atlas)) ||
        FAILED(g.device->CreateDepthStencilView(g.atlas.Get(), &dd, &g.dsv)) ||
        FAILED(g.device->CreateShaderResourceView(g.atlas.Get(), &sd, &g.srv)) ||
        FAILED(g.device->CreateTexture2D(&st, nullptr, &g.staging)) ||
        FAILED(D3DCompile(kSceneVs, sizeof(kSceneVs) - 1, "scene", nullptr, nullptr, "main", "vs_5_0", 0, 0, &blob, &messages)) ||
        FAILED(g.device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &g.vs)))
        return false;
    const D3D11_INPUT_ELEMENT_DESC el[] = { { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 } };
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = 80;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_DEPTH_STENCIL_DESC ds{};
    ds.DepthEnable = TRUE;
    ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    ds.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    std::string error;
    if (FAILED(g.device->CreateInputLayout(el, 1, blob->GetBufferPointer(), blob->GetBufferSize(), &g.layout)) ||
        FAILED(g.device->CreateBuffer(&bd, nullptr, &g.cb)) || FAILED(g.device->CreateDepthStencilState(&ds, &g.dss)) ||
        FAILED(g.device->CreateRasterizerState(&rd, &g.rs)))
        return false;
    if (!g.passes.Create(g.device.Get(), &error))
    {
        std::printf("  shader setup failed: %s\n", error.c_str());
        return false;
    }
    return true;
}

struct Scene
{
    std::vector<float> verts; // absolute positions, triangle list
    ComPtr<ID3D11Buffer> vb;
    UINT count = 0;
};

void Unproject(const double inv[16], double x, double y, double z, const double origin[3], double out[3])
{
    const double in[4] = { x, y, z, 1.0 };
    double w[4];
    math::Apply(inv, in, w);
    for (int i = 0; i < 3; ++i)
        out[i] = w[i] / w[3] + origin[i];
}

// Geometry inside the clip volume of `vp` (at `origin`): two large sloped sheets (ground) plus boxes above them.
// boxes = false: the sheets only; sheets = false: boxes only.
Scene MakeScene(Gpu& g, const double vp[16], const double origin[3], unsigned seed, bool sheets, int boxes)
{
    Scene s;
    double inv[16];
    math::Invert(vp, inv);
    const auto tri = [&](const double a[3], const double b[3], const double c[3]) {
        for (const double* p : { a, b, c })
            for (int i = 0; i < 3; ++i)
                s.verts.push_back(static_cast<float>(p[i]));
    };
    const auto quad = [&](const double a[3], const double b[3], const double c[3], const double d[3]) {
        tri(a, b, c);
        tri(a, c, d);
    };
    if (sheets)
    {
        double p[4][3];
        const double zs[2][4] = { { 0.90, 0.93, 0.97, 0.94 }, { 0.80, 0.99, 0.99, 0.80 } };
        // The first sheet stops at x = 0.55: beyond it there is nothing under the boxes (silhouettes against empty).
        const double ext[2][4] = { { -1.4, 0.55, -1.4, 1.4 }, { -0.2, 0.5, -1.4, 1.4 } };
        for (int k = 0; k < 2; ++k)
        {
            Unproject(inv, ext[k][0], ext[k][2], zs[k][0], origin, p[0]);
            Unproject(inv, ext[k][1], ext[k][2], zs[k][1], origin, p[1]);
            Unproject(inv, ext[k][1], ext[k][3], zs[k][2], origin, p[2]);
            Unproject(inv, ext[k][0], ext[k][3], zs[k][3], origin, p[3]);
            quad(p[0], p[1], p[2], p[3]);
        }
    }
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> xy(-0.95, 0.95), zd(0.35, 0.85), sz(0.01, 0.06), dz(0.01, 0.05);
    for (int b = 0; b < boxes; ++b)
    {
        const double cx = xy(rng), cy = xy(rng), cz = zd(rng), hx = sz(rng), hy = sz(rng), hz = dz(rng);
        double c[8][3];
        for (int i = 0; i < 8; ++i)
            Unproject(inv, cx + (i & 1 ? hx : -hx), cy + (i & 2 ? hy : -hy), cz + (i & 4 ? hz : -hz), origin, c[i]);
        quad(c[0], c[1], c[3], c[2]);
        quad(c[4], c[5], c[7], c[6]);
        quad(c[0], c[1], c[5], c[4]);
        quad(c[2], c[3], c[7], c[6]);
        quad(c[0], c[2], c[6], c[4]);
        quad(c[1], c[3], c[7], c[5]);
    }
    s.count = static_cast<UINT>(s.verts.size() / 3);
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = static_cast<UINT>(s.verts.size() * sizeof(float));
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA init{ s.verts.data(), 0, 0 };
    g.device->CreateBuffer(&bd, &init, &s.vb);
    return s;
}

void BindQuadrant(Gpu& g)
{
    g.ctx->OMSetRenderTargets(0, nullptr, g.dsv.Get());
    const D3D11_VIEWPORT vp{ static_cast<float>(kQuad), static_cast<float>(kQuad), static_cast<float>(kQuad),
        static_cast<float>(kQuad), 0.0f, 1.0f };
    g.ctx->RSSetViewports(1, &vp);
}

void Clear(Gpu& g)
{
    g.ctx->ClearDepthStencilView(g.dsv.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
}

// The "game": a caster draw of the scene into the cascade-3 quadrant with matrix vp at origin.
void DrawScene(Gpu& g, const Scene& s, const double vp[16], const double origin[3])
{
    float k[20];
    for (int i = 0; i < 16; ++i)
        k[i] = static_cast<float>(vp[i]);
    for (int i = 0; i < 3; ++i)
        k[16 + i] = static_cast<float>(origin[i]);
    k[19] = 0.0f;
    g.ctx->UpdateSubresource(g.cb.Get(), 0, nullptr, k, 0, 0);
    BindQuadrant(g);
    const UINT stride = 12, offset = 0;
    g.ctx->IASetInputLayout(g.layout.Get());
    g.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g.ctx->IASetVertexBuffers(0, 1, s.vb.GetAddressOf(), &stride, &offset);
    g.ctx->VSSetShader(g.vs.Get(), nullptr, 0);
    g.ctx->VSSetConstantBuffers(0, 1, g.cb.GetAddressOf());
    g.ctx->GSSetShader(nullptr, nullptr, 0);
    g.ctx->PSSetShader(nullptr, nullptr, 0);
    g.ctx->OMSetDepthStencilState(g.dss.Get(), 0);
    g.ctx->RSSetState(g.rs.Get());
    g.ctx->Draw(s.count, 0);
}

// The cascade-3 quadrant as 24-bit depth values.
std::vector<uint32_t> ReadQuadrant(Gpu& g)
{
    g.ctx->OMSetRenderTargets(0, nullptr, nullptr);
    g.ctx->CopyResource(g.staging.Get(), g.atlas.Get());
    std::vector<uint32_t> out(static_cast<size_t>(kQuad) * kQuad, 0xFFFFFF);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(g.ctx->Map(g.staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
    {
        for (UINT y = 0; y < kQuad; ++y)
        {
            const auto* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(m.pData) + (y + kQuad) * m.RowPitch);
            for (UINT x = 0; x < kQuad; ++x)
                out[static_cast<size_t>(y) * kQuad + x] = row[x + kQuad] & 0xFFFFFFu;
        }
        g.ctx->Unmap(g.staging.Get(), 0);
    }
    return out;
}

bool Restore(Gpu& g, const math::Reproj& rp, float slack)
{
    BindQuadrant(g);
    const float rect[4] = { static_cast<float>(kQuad), static_cast<float>(kQuad), static_cast<float>(kQuad), static_cast<float>(kQuad) };
    return g.passes.Restore(g.ctx.Get(), 3, rp, rect, slack, 0.0f, 1e-3f);
}

struct Compare
{
    size_t both = 0, onlyRef = 0, onlyTest = 0, empty = 0, interior = 0, interiorOk = 0, lit = 0, litWrong = 0;
    double maxInterior = 0.0, meanInterior = 0.0;
};

// ref = the scene drawn directly; test = the restored cache. Interior = texels whose 5 x 5 neighbourhood in ref is
// fully covered and smooth (a surface, not a silhouette); there the two must agree to a fraction of the local
// depth slope. inset: border texels left out (the edge band the cache may not cover).
Compare CompareMaps(const std::vector<uint32_t>& ref, const std::vector<uint32_t>& test, UINT inset)
{
    Compare c;
    const auto at = [&](const std::vector<uint32_t>& v, UINT x, UINT y) { return v[static_cast<size_t>(y) * kQuad + x]; };
    for (UINT y = inset; y < kQuad - inset; ++y)
        for (UINT x = inset; x < kQuad - inset; ++x)
        {
            const uint32_t r = at(ref, x, y), t = at(test, x, y);
            const bool hr = r != 0xFFFFFF, ht = t != 0xFFFFFF;
            if (hr && ht) ++c.both;
            else if (hr) ++c.onlyRef;
            else if (ht) ++c.onlyTest;
            else ++c.empty;
            if (!hr || !ht || x < 2 || y < 2 || x + 2 >= kQuad || y + 2 >= kQuad)
                continue;
            uint32_t lo = r, hi = r;
            bool covered = true;
            for (int j = -2; j <= 2 && covered; ++j)
                for (int i = -2; i <= 2; ++i)
                {
                    const uint32_t n = at(ref, x + i, y + j);
                    if (n == 0xFFFFFF) { covered = false; break; }
                    lo = std::min(lo, n);
                    hi = std::max(hi, n);
                }
            // Smooth: the 5 x 5 range is what a plane gives (4 texels of slope), bounded.
            if (!covered || hi - lo > 150000)
                continue;
            ++c.interior;
            const double err = std::fabs(static_cast<double>(r) - static_cast<double>(t));
            const double allowed = 4.0 + 0.5 * (hi - lo) / 4.0; // half a texel of the local slope + 4 depth steps
            if (err <= allowed)
                ++c.interiorOk;
            c.maxInterior = std::max(c.maxInterior, err);
            c.meanInterior += err;
        }
    if (c.interior)
        c.meanInterior /= static_cast<double>(c.interior);
    return c;
}

std::string Describe(const Compare& c)
{
    const double covered = static_cast<double>(std::max<size_t>(c.both + c.onlyRef + c.onlyTest, 1));
    return F("covered in both %zu, only reference %zu (%.2f %%), only restored %zu (%.2f %%); smooth texels %zu, within "
             "half a texel of slope %.3f %%, mean error %.1f / max %.0f depth steps (1 step = %.1e)",
        c.both, c.onlyRef, 100.0 * c.onlyRef / covered, c.onlyTest, 100.0 * c.onlyTest / covered, c.interior,
        c.interior ? 100.0 * c.interiorOk / static_cast<double>(c.interior) : 0.0, c.meanInterior, c.maxInterior, kStep);
}

void TestState(Gpu& g)
{
    // Give every piece of state the passes touch a distinctive value, run both, compare.
    ComPtr<ID3D11BlendState> blend;
    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].RenderTargetWriteMask = 5;
    g.device->CreateBlendState(&bd, &blend);
    ComPtr<ID3D11Buffer> psCb;
    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = 32;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    g.device->CreateBuffer(&cbd, nullptr, &psCb);
    ComPtr<ID3D11Texture2D> tex;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = 4;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    g.device->CreateTexture2D(&td, nullptr, &tex);
    ComPtr<ID3D11ShaderResourceView> srv;
    g.device->CreateShaderResourceView(tex.Get(), nullptr, &srv);

    BindQuadrant(g);
    const FLOAT factor[4] = { 0.1f, 0.2f, 0.3f, 0.4f };
    g.ctx->IASetInputLayout(g.layout.Get());
    g.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g.ctx->VSSetShader(g.vs.Get(), nullptr, 0);
    g.ctx->PSSetShader(nullptr, nullptr, 0);
    g.ctx->PSSetConstantBuffers(0, 1, psCb.GetAddressOf());
    g.ctx->PSSetShaderResources(0, 1, srv.GetAddressOf());
    g.ctx->OMSetDepthStencilState(g.dss.Get(), 7);
    g.ctx->RSSetState(g.rs.Get());
    g.ctx->OMSetBlendState(blend.Get(), factor, 0x0F0F0F0Fu);

    const auto same = [&]() {
        ComPtr<ID3D11InputLayout> layout;
        D3D11_PRIMITIVE_TOPOLOGY topo{};
        ComPtr<ID3D11VertexShader> vs;
        ComPtr<ID3D11PixelShader> ps;
        ComPtr<ID3D11Buffer> cb;
        ComPtr<ID3D11ShaderResourceView> s0;
        ComPtr<ID3D11DepthStencilState> dss;
        UINT ref = 0, mask = 0, n = 1;
        ComPtr<ID3D11RasterizerState> rs;
        ComPtr<ID3D11BlendState> b;
        FLOAT f[4]{};
        ComPtr<ID3D11DepthStencilView> dsv;
        ComPtr<ID3D11RenderTargetView> rtv;
        D3D11_VIEWPORT vp{};
        g.ctx->IAGetInputLayout(&layout);
        g.ctx->IAGetPrimitiveTopology(&topo);
        g.ctx->VSGetShader(&vs, nullptr, nullptr);
        g.ctx->PSGetShader(&ps, nullptr, nullptr);
        g.ctx->PSGetConstantBuffers(0, 1, &cb);
        g.ctx->PSGetShaderResources(0, 1, &s0);
        g.ctx->OMGetDepthStencilState(&dss, &ref);
        g.ctx->RSGetState(&rs);
        g.ctx->OMGetBlendState(&b, f, &mask);
        g.ctx->OMGetRenderTargets(1, &rtv, &dsv);
        g.ctx->RSGetViewports(&n, &vp);
        const bool parts[] = { layout == g.layout, topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, vs == g.vs, !ps, cb == psCb,
            s0 == srv, dss == g.dss, ref == 7, rs == g.rs, b == blend, mask == 0x0F0F0F0Fu, f[2] == 0.3f, dsv == g.dsv, !rtv,
            n == 1, vp.TopLeftX == static_cast<float>(kQuad), vp.Width == static_cast<float>(kQuad) };
        bool all = true;
        for (size_t i = 0; i < std::size(parts); ++i)
            if (!parts[i])
            {
                std::printf("  state item %zu differs\n", i);
                all = false;
            }
        return all;
    };
    Check(same(), "state test setup");
    Check(g.passes.Capture(g.ctx.Get(), g.srv.Get(), 3, kQuad, kQuad) && same(), "capture pass leaves the state as it was");
    math::Reproj rp;
    double a[16];
    const double zero[3]{};
    ReceiverToClip(kRxA, a);
    math::BuildReproj(a, a, zero, rp);
    const float rect[4] = { static_cast<float>(kQuad), static_cast<float>(kQuad), static_cast<float>(kQuad), static_cast<float>(kQuad) };
    Check(g.passes.Restore(g.ctx.Get(), 3, rp, rect, 16.0f, 0.0f, 1e-3f) && same(), "restore pass leaves the state as it was");
    g.ctx->ClearState();
}

void TestGpu(bool warp)
{
    std::printf("%s\n", warp ? "GPU passes (WARP)" : "GPU passes (hardware)");
    Gpu g;
    if (!Init(g, warp))
    {
        Check(false, "device / resources");
        return;
    }
    Check(g.passes.EnsureCache(g.device.Get(), 3, kQuad), "cache texture");
    double a[16], b[16];
    ReceiverToClip(kRxA, a);
    ReceiverToClip(kRxB, b);
    const double zero[3]{};
    math::Reproj rp;

    // --- identity ---
    {
        const Scene s = MakeScene(g, a, zero, 11, true, 150);
        Clear(g);
        DrawScene(g, s, a, zero);
        const auto ref = ReadQuadrant(g);
        Check(g.passes.Capture(g.ctx.Get(), g.srv.Get(), 3, kQuad, kQuad), "capture");
        Clear(g);
        math::BuildReproj(a, a, zero, rp);
        Check(Restore(g, rp, 16.0f), "restore");
        const auto got = ReadQuadrant(g);
        size_t differ = 0, coverage = 0, covered = 0;
        uint32_t worst = 0;
        for (size_t i = 0; i < ref.size(); ++i)
        {
            covered += ref[i] != 0xFFFFFF;
            if ((ref[i] == 0xFFFFFF) != (got[i] == 0xFFFFFF))
                ++coverage;
            else if (ref[i] != got[i])
            {
                ++differ;
                worst = std::max<uint32_t>(worst, ref[i] > got[i] ? ref[i] - got[i] : got[i] - ref[i]);
            }
        }
        Check(covered > ref.size() / 2 && coverage == 0 && worst <= 2, "same matrix: the restored quadrant equals the drawn one",
            F("%zu covered texels, %zu coverage differences, %zu depth differences, largest %u steps", covered, coverage, differ, worst));
        // The other three quadrants stay untouched (cleared).
        g.ctx->OMSetRenderTargets(0, nullptr, nullptr);
        g.ctx->CopyResource(g.staging.Get(), g.atlas.Get());
        D3D11_MAPPED_SUBRESOURCE m{};
        size_t stray = 0;
        if (SUCCEEDED(g.ctx->Map(g.staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
        {
            for (UINT y = 0; y < kAtlas; ++y)
                for (UINT x = 0; x < kAtlas; ++x)
                    if ((x < kQuad || y < kQuad) &&
                        (reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(m.pData) + y * m.RowPitch)[x] & 0xFFFFFF) != 0xFFFFFF)
                        ++stray;
            g.ctx->Unmap(g.staging.Get(), 0);
        }
        Check(stray == 0, "restore writes only its own quadrant", F("%zu texels elsewhere", stray));
    }

    // --- reuse across a camera change, with an origin shift ---
    const struct Case
    {
        const char* name;
        const double* oldVp;
        const double* newVp;
        double oldOrigin[3], newOrigin[3];
        bool expectContained;
    } cases[] = {
        { "small move: same matrix, origin moved 0.35 m (walking, 4 frames)", a, a, { 10, 5, -20 }, { 10.25, 5.0, -19.76 }, false },
        { "logged frame A -> logged frame B (camera turned), origin moved 3 m", a, b, { 100, 20, -300 }, { 102, 20.5, -298 }, false },
    };
    for (const Case& k : cases)
    {
        std::printf(" %s\n", k.name);
        double delta[3];
        for (int i = 0; i < 3; ++i)
            delta[i] = k.newOrigin[i] - k.oldOrigin[i];
        if (!math::BuildReproj(k.oldVp, k.newVp, delta, rp))
        {
            Check(false, "reprojection matrix");
            continue;
        }
        const math::Coverage cov = math::Evaluate(rp.r, kQuad);
        std::printf("  coverage check: valid %d, excess %.1f texels, depth shift %.4f texels, scale %.2f..%.2f\n", cov.valid,
            cov.excessTexels, cov.depthShiftTexels, cov.minScale, cov.maxScale);
        // The scene lives in the NEW frame's volume, given in absolute coordinates.
        const Scene s = MakeScene(g, k.newVp, k.newOrigin, 23, true, 150);
        Clear(g);
        DrawScene(g, s, k.oldVp, k.oldOrigin); // the update frame
        g.passes.Capture(g.ctx.Get(), g.srv.Get(), 3, kQuad, kQuad);
        Clear(g);
        DrawScene(g, s, k.newVp, k.newOrigin); // every-frame reference
        const auto ref = ReadQuadrant(g);
        Clear(g);
        Restore(g, rp, 16.0f);                 // reuse frame
        const auto got = ReadQuadrant(g);
        // What the old map covers of the new one: texels whose cached uv is inside (CPU, same maths as the shader).
        size_t inside = 0, insideCovered = 0, insideBoth = 0, outsideWritten = 0, band = 0, bandWritten = 0;
        std::vector<uint32_t> refIn = ref, gotIn = got;
        for (UINT y = 0; y < kQuad; ++y)
            for (UINT x = 0; x < kQuad; ++x)
            {
                double uv[2];
                const size_t i = static_cast<size_t>(y) * kQuad + x;
                const bool ok = math::ToCachedUv(rp.r, (x + 0.5) / kQuad * 2.0 - 1.0, 1.0 - (y + 0.5) / kQuad * 2.0, 0.5, uv);
                const double over = ok ? std::max(std::max(-uv[0], uv[0] - 1.0), std::max(-uv[1], uv[1] - 1.0)) * kQuad : 1e9;
                if (over <= -3.0)
                {
                    ++inside;
                    insideCovered += ref[i] != 0xFFFFFF;
                    insideBoth += ref[i] != 0xFFFFFF && got[i] != 0xFFFFFF;
                }
                else
                {
                    refIn[i] = gotIn[i] = 0xFFFFFF; // left out of the depth comparison
                    if (over > 17.0)
                        outsideWritten += got[i] != 0xFFFFFF;
                    else if (over > 1.0 && over < 15.0)
                    {
                        band += ref[i] != 0xFFFFFF;
                        bandWritten += ref[i] != 0xFFFFFF && got[i] != 0xFFFFFF;
                    }
                }
            }
        std::printf("  the cached map covers %.1f %% of the live cascade\n", 100.0 * inside / (double(kQuad) * kQuad));
        const Compare cmp = CompareMaps(refIn, gotIn, 0);
        std::printf("  %s\n", Describe(cmp).c_str());
        const double covered = static_cast<double>(std::max<size_t>(cmp.both + cmp.onlyRef + cmp.onlyTest, 1));
        Check(inside > 0 && insideCovered > inside / 2, "scene covers the shared region");
        Check(cmp.interior > 1000 && cmp.interiorOk >= cmp.interior * 0.995, "surfaces: restored depth = directly drawn depth",
            F("%.3f %% of %zu smooth texels within half a texel of slope", 100.0 * cmp.interiorOk / std::max<size_t>(cmp.interior, 1), cmp.interior));
        Check((cmp.onlyRef + cmp.onlyTest) / covered < 0.03, "silhouettes: coverage differs only at caster edges",
            F("%.2f %% of covered texels", 100.0 * (cmp.onlyRef + cmp.onlyTest) / covered));
        Check(outsideWritten == 0, "nothing is written where the cached map has no data (beyond the slack)",
            F("%zu texels", outsideWritten));
        if (band)
            Check(bandWritten >= band * 0.9, "the edge band inside the slack is filled (edge texel repeated)",
                F("%zu of %zu", bandWritten, band));
    }

    // --- merge with casters drawn normally ---
    {
        std::printf(" merge\n");
        const double oa[3] = { 4, 1, 9 }, ob[3] = { 4.1, 1.0, 9.2 };
        const Scene stat = MakeScene(g, a, ob, 31, true, 100);
        const Scene dyn = MakeScene(g, a, ob, 57, false, 60);
        double delta[3];
        for (int i = 0; i < 3; ++i)
            delta[i] = ob[i] - oa[i];
        math::BuildReproj(a, a, delta, rp);
        Clear(g);
        DrawScene(g, stat, a, oa);
        g.passes.Capture(g.ctx.Get(), g.srv.Get(), 3, kQuad, kQuad);
        Clear(g);
        DrawScene(g, stat, a, ob);
        DrawScene(g, dyn, a, ob);
        const auto ref = ReadQuadrant(g);
        Clear(g);
        DrawScene(g, dyn, a, ob); // drawn while the cascade was still undecided ...
        Restore(g, rp, 16.0f);    // ... then the restore pass merges under/over it
        const auto first = ReadQuadrant(g);
        Clear(g);
        Restore(g, rp, 16.0f);
        DrawScene(g, dyn, a, ob);
        const auto second = ReadQuadrant(g);
        size_t orderDiff = 0;
        for (size_t i = 0; i < first.size(); ++i)
            orderDiff += first[i] != second[i];
        Check(orderDiff == 0, "casters before or after the restore pass: same result", F("%zu texels differ", orderDiff));
        const Compare cmp = CompareMaps(ref, first, 24);
        std::printf("  %s\n", Describe(cmp).c_str());
        const double covered = static_cast<double>(std::max<size_t>(cmp.both + cmp.onlyRef + cmp.onlyTest, 1));
        Check(cmp.interiorOk >= cmp.interior * 0.995 && (cmp.onlyRef + cmp.onlyTest) / covered < 0.03,
            "restored static casters + drawn casters = everything drawn");
    }
    TestState(g);
}
}

int main(int argc, char** argv)
{
    const bool warp = argc > 1 && std::strcmp(argv[1], "warp") == 0;
    TestMath();
    TestGpu(warp);
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
