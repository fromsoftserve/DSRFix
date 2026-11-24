// Offline check of the [Bloom] programs and settings. 0. (CPU, include/bloom_model.h, the code the DLL runs) the
// menu settings: neutral Mode 0 touches nothing, the ToneMap row lookup gives every row's PTDE values from the
// vanilla-bloom cb values and "identity" from the PTDE ones, blends between rows are tracked, slider maths. 4. (GPU)
// Mode 1 on the vanilla-bloom DrawParams through the lookup = Mode 1 on the PTDE DrawParams (bright pass and
// composite, vanilla curve and GT7); Mode 0 ThresholdBias / Strength on the shipped programs = the CPU model.
// Then the Mode=1 programs (shaders/tonemap/bright.hlsl, bloomblur.hlsl and the PTDE_BLOOM
// permutation of coladj.hlsl), on the hardware adapter and on WARP:
//   1. Bright pass: alpha (depth rate) and the vanilla bright pass, side by side with the shipped
//      FRPG_Fil_BrightPassFilter (same cb0 / depth); RGB against a CPU reference of the PTDE math.
//   2. Composite: with zero bloom weights the PTDE_BLOOM permutation equals the default one (memcmp, all three
//      curves: vanilla, GT7, PTDE = the PTDE_CURVE permutations);
//      with weights, out - out(no bloom) = w * Strength/0.16 * bloom in display space (identity matrix, no grain).
//   3. Blur: constant input keeps the kernel's total weight; an impulse's second moment = (k * sigma0)^2 per axis;
//      at k = 1 it is compared with the shipped FRPG_Fil_Bloom (informational).
// Usage: bloom_test [analysis/shaders dir]. Exit code 0 = all checks passed.
#include <d3d11.h>
#include <d3dcompiler.h>
#include <DirectXPackedVector.h>
#include <wrl/client.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "bloom_model.h"
#include "gt7.h"
#include "tonemap/generated/g_tmBloomBlurPS.h"
#include "tonemap/generated/g_tmBrightPS.h"
#include "tonemap/generated/g_tmColAdjBloomPS.h"
#include "tonemap/generated/g_tmColAdjPS.h"
#include "tonemap/generated/g_tmColAdjPtdeBloomPS.h"
#include "tonemap/generated/g_tmColAdjPtdePS.h"

using Microsoft::WRL::ComPtr;
using namespace DirectX::PackedVector;

namespace
{
const char kVs[] = R"(
struct O { float4 pos : SV_Position; float4 v1 : TEXCOORD1; };
O main(uint id : SV_VertexID)
{
    float2 uv = float2((id << 1) & 2, id & 2);
    O o;
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    o.v1 = float4(uv, uv * float2(5.37, 3.11) + 0.123);
    return o;
})";

struct Cb0
{
    float r[72][4];
};

struct Gpu
{
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11SamplerState> point, linear;
    ComPtr<ID3D11Buffer> cb0, cb1;
    std::string name;
};

std::vector<char> ReadFile(const std::string& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::vector<char>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

ComPtr<ID3D11Texture2D> Tex(ID3D11Device* dev, UINT w, UINT h, DXGI_FORMAT f, const void* data, UINT pitch, bool rt = false)
{
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = f;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = rt ? D3D11_BIND_RENDER_TARGET : D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA s{ data, pitch, 0 };
    ComPtr<ID3D11Texture2D> t;
    dev->CreateTexture2D(&d, data ? &s : nullptr, &t);
    return t;
}

ComPtr<ID3D11ShaderResourceView> Srv(ID3D11Device* dev, ID3D11Texture2D* t)
{
    ComPtr<ID3D11ShaderResourceView> v;
    dev->CreateShaderResourceView(t, nullptr, &v);
    return v;
}

bool Init(Gpu& g, D3D_DRIVER_TYPE type)
{
    const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    if (FAILED(D3D11CreateDevice(nullptr, type, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, &g.dev, nullptr, &g.ctx)))
        return false;
    ComPtr<ID3DBlob> vsBlob, err;
    if (FAILED(D3DCompile(kVs, sizeof(kVs) - 1, "vs", nullptr, nullptr, "main", "vs_5_0", 0, 0, &vsBlob, &err)))
        return false;
    g.dev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &g.vs);
    for (int i = 0; i < 2; ++i)
    {
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = i == 0 ? D3D11_FILTER_MIN_MAG_MIP_POINT : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        g.dev->CreateSamplerState(&sd, i == 0 ? &g.point : &g.linear);
    }
    D3D11_BUFFER_DESC bd{};
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.ByteWidth = sizeof(Cb0);
    g.dev->CreateBuffer(&bd, nullptr, &g.cb0);
    bd.ByteWidth = 64;
    g.dev->CreateBuffer(&bd, nullptr, &g.cb1);
    return true;
}

// Full-screen draw into a w x h RGBA32F target; returns the texels.
std::vector<float> Draw(Gpu& g, ID3D11PixelShader* ps, UINT w, UINT h, const Cb0& cb0, const void* cb1, size_t cb1Bytes,
                        const std::array<ID3D11ShaderResourceView*, 6>& srv, bool linear)
{
    auto rt = Tex(g.dev.Get(), w, h, DXGI_FORMAT_R32G32B32A32_FLOAT, nullptr, 0, true);
    ComPtr<ID3D11RenderTargetView> rtv;
    g.dev->CreateRenderTargetView(rt.Get(), nullptr, &rtv);
    std::array<uint8_t, 64> b1{};
    std::memcpy(b1.data(), cb1, cb1Bytes);
    g.ctx->UpdateSubresource(g.cb0.Get(), 0, nullptr, &cb0, 0, 0);
    g.ctx->UpdateSubresource(g.cb1.Get(), 0, nullptr, b1.data(), 0, 0);
    ID3D11Buffer* cbs[2] = { g.cb0.Get(), g.cb1.Get() };
    ID3D11SamplerState* s[6];
    for (auto& x : s)
        x = linear ? g.linear.Get() : g.point.Get();
    g.ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
    D3D11_VIEWPORT vp{ 0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1 };
    g.ctx->RSSetViewports(1, &vp);
    g.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g.ctx->IASetInputLayout(nullptr);
    g.ctx->VSSetShader(g.vs.Get(), nullptr, 0);
    g.ctx->PSSetShader(ps, nullptr, 0);
    g.ctx->PSSetConstantBuffers(0, 2, cbs);
    g.ctx->PSSetShaderResources(0, 6, srv.data());
    g.ctx->PSSetSamplers(0, 6, s);
    g.ctx->Draw(3, 0);
    D3D11_TEXTURE2D_DESC d{};
    rt->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> st;
    g.dev->CreateTexture2D(&d, nullptr, &st);
    g.ctx->CopyResource(st.Get(), rt.Get());
    std::vector<float> out(w * h * 4);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(g.ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m)))
    {
        for (UINT y = 0; y < h; ++y)
            std::memcpy(out.data() + y * w * 4, static_cast<const uint8_t*>(m.pData) + y * m.RowPitch, w * 16);
        g.ctx->Unmap(st.Get(), 0);
    }
    return out;
}

ComPtr<ID3D11PixelShader> Ps(Gpu& g, const void* bytes, size_t n)
{
    ComPtr<ID3D11PixelShader> ps;
    g.dev->CreatePixelShader(bytes, n, nullptr, &ps);
    return ps;
}

bool Report(const char* what, bool ok, const std::string& detail)
{
    std::printf("  %-58s %s  %s\n", what, ok ? "ok  " : "FAIL", detail.c_str());
    return ok;
}

std::string Fmt(const char* f, double a, double b = 0, double c = 0)
{
    char buf[256];
    std::snprintf(buf, sizeof(buf), f, a, b, c);
    return buf;
}

// ---- 1. bright pass ------------------------------------------------------------------------------------------------
bool BrightChecks(Gpu& g, const std::vector<char>& shipped)
{
    bool ok = true;
    constexpr UINT W = 160, H = 90;
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> ev(-14.0f, 6.0f), u(0.0f, 1.0f);
    std::vector<HALF> scene(W * H * 4);
    std::vector<float> sceneF(W * H * 3);
    for (UINT i = 0; i < W * H; ++i)
        for (int c = 0; c < 4; ++c)
        {
            const float v = c < 3 ? std::exp2(ev(rng)) * u(rng) : 1.0f;
            scene[i * 4 + c] = XMConvertFloatToHalf(v);
            if (c < 3)
                sceneF[i * 3 + c] = XMConvertHalfToFloat(scene[i * 4 + c]);
        }
    std::vector<float> depth(W * H);
    for (auto& d : depth)
        d = u(rng);
    const float adapted = 0.0123f;
    auto tScene = Tex(g.dev.Get(), W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, scene.data(), W * 8);
    auto tDepth = Tex(g.dev.Get(), W, H, DXGI_FORMAT_R32_FLOAT, depth.data(), W * 4);
    auto tAdapt = Tex(g.dev.Get(), 1, 1, DXGI_FORMAT_R32_FLOAT, &adapted, 4);
    auto sScene = Srv(g.dev.Get(), tScene.Get()), sDepth = Srv(g.dev.Get(), tDepth.Get()),
         sAdapt = Srv(g.dev.Get(), tAdapt.Get());

    Cb0 cb{};
    // c8 = depth decode (near/far ratio form as captured: 0.05007, 3100), c11 = near (begin, weight),
    // c71 = far (begin, weight, nearDist, farDist): a captured set.
    const float c8[4] = { 0.05007f, 3100.0f, -3100.0f, 155.2f }, c11[4] = { 0.6f, 0.048f, 0, 0 },
                c71[4] = { 0.5f, 0.08f, 10.0f, 60.0f };
    std::memcpy(cb.r[8], c8, 16);
    std::memcpy(cb.r[11], c11, 16);
    std::memcpy(cb.r[71], c71, 16);
    struct
    {
        float key, mn, mx, invG, bias, p0, p1, p2;
    } p{ 0.25f * 16.0f, 0.025f, 0.08f, 1.0f / 2.368f, 0.05f, 0, 0, 0 };

    auto shippedPs = Ps(g, shipped.data(), shipped.size());
    auto ours = Ps(g, g_tmBrightPS, sizeof(g_tmBrightPS));
    // point sampling at texel centres: the target has the same size as the inputs
    const auto van = Draw(g, shippedPs.Get(), W, H, cb, &p, sizeof(p), { sScene.Get(), nullptr, sDepth.Get(), nullptr, nullptr, nullptr }, false);
    const auto sub = Draw(g, ours.Get(), W, H, cb, &p, sizeof(p), { sScene.Get(), nullptr, sDepth.Get(), nullptr, nullptr, sAdapt.Get() }, false);

    // alpha (depth rate) identical to the shipped program; RGB vs the CPU reference
    double worstA = 0, worstRgb = 0, worstVanRef = 0;
    const float E = p.key / (std::min(std::max(adapted, p.mn), p.mx) + 0.0001f);
    for (UINT i = 0; i < W * H; ++i)
    {
        worstA = std::max(worstA, static_cast<double>(std::abs(van[i * 4 + 3] - sub[i * 4 + 3])));
        const float rate = sub[i * 4 + 3];
        const float T = rate * (c71[0] - c11[0]) + c11[0];
        const float t = std::max(T + p.bias, 0.0f);
        for (int c = 0; c < 3; ++c)
        {
            const float x = sceneF[i * 3 + c];
            const float gma = std::min(1.0f, std::pow(std::max(x * E * p.invG, 1e-12f), 1.0f / 2.2f));
            const float ref = t < 1.0f ? std::min(1.0f, std::max(gma - t, 0.0f) / (1.0f - t)) : 0.0f;
            worstRgb = std::max(worstRgb, static_cast<double>(std::abs(ref - sub[i * 4 + c])));
            const float vref = std::min(1.0f, std::max(x - T, 0.0f) / (1.0f - T)); // vanilla math, raw scene
            worstVanRef = std::max(worstVanRef, static_cast<double>(std::abs(vref - van[i * 4 + c])));
        }
    }
    ok &= Report("bright: depth rate (alpha) = shipped program", worstA <= 1e-6, Fmt("max |diff| %.2e", worstA));
    ok &= Report("bright: shipped program = CPU vanilla model (sanity)", worstVanRef <= 1e-5, Fmt("max |diff| %.2e", worstVanRef));
    ok &= Report("bright: RGB = CPU PTDE model", worstRgb <= 2e-5, Fmt("max |diff| %.2e", worstRgb));
    // threshold >= 1 (begin 100, or a large bias): nothing passes, even clipped (g = 1) pixels
    p.bias = 0.5f;
    p.key *= 100.0f; // most texels clip to g = 1
    const auto hi = Draw(g, ours.Get(), W, H, cb, &p, sizeof(p), { sScene.Get(), nullptr, sDepth.Get(), nullptr, nullptr, sAdapt.Get() }, false);
    double worstHi = 0;
    for (UINT i = 0; i < W * H; ++i)
        for (int c = 0; c < 3; ++c)
            worstHi = std::max(worstHi, static_cast<double>(std::abs(hi[i * 4 + c])));
    ok &= Report("bright: threshold >= 1 passes nothing (clipped input)", worstHi == 0.0, Fmt("max %.2e", worstHi));
    return ok;
}

// ---- 2. composite ------------------------------------------------------------------------------------------------
bool CompositeChecks(Gpu& g)
{
    bool ok = true;
    constexpr UINT W = 128, H = 64;
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> ev(-12.0f, 6.0f), u(0.0f, 1.0f);
    std::vector<float> scene(W * H * 4);
    for (UINT i = 0; i < W * H; ++i)
        for (int c = 0; c < 4; ++c)
            scene[i * 4 + c] = c < 3 ? std::exp2(ev(rng)) * u(rng) : 1.0f;
    const float bloomVal[4] = { 0.4f, 0.25f, 0.1f, 0.3f }; // constant: bilinear sampling returns it exactly
    std::vector<float> bloom(16 * 8 * 4);
    for (size_t i = 0; i < bloom.size(); ++i)
        bloom[i] = bloomVal[i % 4];
    std::vector<float> shaft(32 * 16 * 4, 0.0f), noise(16 * 16 * 4, 0.5f);
    const float adapted = 0.02f;
    auto tScene = Tex(g.dev.Get(), W, H, DXGI_FORMAT_R32G32B32A32_FLOAT, scene.data(), W * 16);
    auto tBloom = Tex(g.dev.Get(), 16, 8, DXGI_FORMAT_R32G32B32A32_FLOAT, bloom.data(), 16 * 16);
    auto tShaft = Tex(g.dev.Get(), 32, 16, DXGI_FORMAT_R32G32B32A32_FLOAT, shaft.data(), 32 * 16);
    auto tNoise = Tex(g.dev.Get(), 16, 16, DXGI_FORMAT_R32G32B32A32_FLOAT, noise.data(), 16 * 16);
    auto tAdapt = Tex(g.dev.Get(), 1, 1, DXGI_FORMAT_R32_FLOAT, &adapted, 4);
    const std::array<ID3D11ShaderResourceView*, 6> srv = { Srv(g.dev.Get(), tScene.Get()).Detach(),
        Srv(g.dev.Get(), tBloom.Get()).Detach(), Srv(g.dev.Get(), tNoise.Get()).Detach(),
        Srv(g.dev.Get(), tShaft.Get()).Detach(), nullptr, Srv(g.dev.Get(), tAdapt.Get()).Detach() };

    Cb0 cb{};
    const float c54[4] = { 0.25f, 4.0f, 0.02f, 0.3f }, c55[4] = { 0.1f, 0.3f, 0.1f, 0.25f },
                c56[4] = { 0.0f, 1.0f, 0.025f, 0.08f };
    std::memcpy(cb.r[54], c54, 16);
    std::memcpy(cb.r[55], c55, 16);
    std::memcpy(cb.r[56], c56, 16);
    for (int i = 0; i < 3; ++i)
        cb.r[62 + i][i] = 1.0f; // identity ToneCorrect matrix
    cb.r[68][0] = 0.0f;         // no grain
    auto def0 = Ps(g, g_tmColAdjPS, sizeof(g_tmColAdjPS));
    auto blm0 = Ps(g, g_tmColAdjBloomPS, sizeof(g_tmColAdjBloomPS));
    auto defP = Ps(g, g_tmColAdjPtdePS, sizeof(g_tmColAdjPtdePS));
    auto blmP = Ps(g, g_tmColAdjPtdeBloomPS, sizeof(g_tmColAdjPtdeBloomPS));
    const char* const names[3] = { "vanilla curve", "GT7", "PTDE (Curve=2)" };

    for (uint32_t curve : { 0u, 1u, 2u })
    {
        auto& def = curve == 2 ? defP : def0;
        auto& blm = curve == 2 ? blmP : blm0;
        // b1: curve, gain, peak, outScale, midPoint, toe, linearEnd, blend, kA, kB, kC, peakUcs, fadeStart, fadeEnd, pad0
        const gt7::Params q = gt7::Make(250.0f, 250.0f, 0.6f, 1.0f);
        float b1[16] = { 0, q.gain, q.peak, q.outScale, q.midPoint, q.toe, q.linearEnd, q.blend, q.kA, q.kB, q.kC,
                         q.peakUcs, q.fadeStart, q.fadeEnd, 0.0f, 0.0f };
        std::memcpy(&b1[0], &curve, 4);
        if (curve == 2) // PTDE: gain 1/G (Hable W=4), hard clip, no bleach
        {
            b1[1] = 1.0f / 2.368f;
            b1[2] = 0.0f;
            b1[3] = 0.0f;
        }
        // zero bloom weights: the permutation must not change anything
        cb.r[56][0] = 0.0f;
        cb.r[71][1] = 0.0f;
        const auto a = Draw(g, def.Get(), W, H, cb, b1, sizeof(b1), srv, true);
        b1[14] = 6.25f;
        const auto b = Draw(g, blm.Get(), W, H, cb, b1, sizeof(b1), srv, true);
        const bool same = std::memcmp(a.data(), b.data(), a.size() * 4) == 0;
        ok &= Report((std::string("composite ") + names[curve] + ": zero weights = default permutation (memcmp)").c_str(), same,
                     "");
        // with weights: display-space add of w * scale * bloom
        cb.r[56][0] = 0.048f;  // near weight (engine units: 30% * 0.16)
        cb.r[71][1] = 0.08f;   // far weight (50% * 0.16)
        const float scale = 1.0f / 0.16f;
        b1[14] = scale;
        const auto c = Draw(g, blm.Get(), W, H, cb, b1, sizeof(b1), srv, true);
        const float w = (bloomVal[3] * (0.08f - 0.048f) + 0.048f) * scale;
        double worst = 0;
        for (UINT i = 0; i < W * H; ++i)
            for (int k = 0; k < 3; ++k)
                worst = std::max(worst, static_cast<double>(std::abs((c[i * 4 + k] - a[i * 4 + k]) - w * bloomVal[k])));
        ok &= Report((std::string("composite ") + names[curve] + ": out - out(no bloom) = w*bloom (display)").c_str(),
                     worst < 2e-6, Fmt("max |err| %.2e (w %.4f)", worst, w));
    }
    for (auto* s : srv)
        if (s)
            s->Release();
    return ok;
}

// ---- 3. blur -----------------------------------------------------------------------------------------------------
Cb0 GaussKernel(bool horizontal, float sigma0, float mult, UINT w, UINT h)
{
    Cb0 cb{};
    double sum = 0;
    for (int i = 0; i < 15; ++i)
    {
        const int x = i - 7;
        const float wgt = mult * std::exp(-0.5f * x * x / (sigma0 * sigma0)) / (std::sqrt(2.0f * 3.14159265f) * sigma0);
        sum += wgt;
        cb.r[22 + i][0] = horizontal ? x / static_cast<float>(w) : 0.0f;
        cb.r[22 + i][1] = horizontal ? 0.0f : x / static_cast<float>(h);
        for (int c = 0; c < 4; ++c)
            cb.r[38 + i][c] = wgt;
    }
    return cb;
}

bool BlurChecks(Gpu& g, const std::vector<char>& shippedBloom)
{
    bool ok = true;
    constexpr UINT W = 320, H = 180;
    auto ours = Ps(g, g_tmBloomBlurPS, sizeof(g_tmBloomBlurPS));
    auto shipped = Ps(g, shippedBloom.data(), shippedBloom.size());
    // constant input
    std::vector<float> flat(W * H * 4, 0.37f);
    auto tFlat = Tex(g.dev.Get(), W, H, DXGI_FORMAT_R32G32B32A32_FLOAT, flat.data(), W * 16);
    auto sFlat = Srv(g.dev.Get(), tFlat.Get());
    const float sigma0 = 3.0f, mult = 2.0f;
    const float scale[4] = { 2.5f, 2.0f, 0, 0 };
    for (bool horizontal : { true, false })
    {
        const Cb0 cb = GaussKernel(horizontal, sigma0, mult, W, H);
        float gain = 0;
        for (int i = 0; i < 15; ++i)
            gain += cb.r[38 + i][0];
        const auto o = Draw(g, ours.Get(), W, H, cb, scale, sizeof(scale), { sFlat.Get() }, true);
        const float centre = o[(H / 2 * W + W / 2) * 4];
        ok &= Report(horizontal ? "blur H: flat input keeps the kernel gain" : "blur V: flat input keeps the kernel gain",
                     std::abs(centre - 0.37f * gain) < 1e-4f * gain, Fmt("got %.5f want %.5f", centre, 0.37f * gain));
    }
    // impulse: second moment along the axis
    std::vector<float> imp(W * H * 4, 0.0f);
    const UINT cx = W / 2, cy = H / 2;
    for (int c = 0; c < 4; ++c)
        imp[(cy * W + cx) * 4 + c] = 1.0f;
    auto tImp = Tex(g.dev.Get(), W, H, DXGI_FORMAT_R32G32B32A32_FLOAT, imp.data(), W * 16);
    auto sImp = Srv(g.dev.Get(), tImp.Get());
    for (bool horizontal : { true, false })
    {
        const Cb0 cb = GaussKernel(horizontal, sigma0, mult, W, H);
        const auto o = Draw(g, ours.Get(), W, H, cb, scale, sizeof(scale), { sImp.Get() }, true);
        double s0 = 0, s2 = 0;
        for (int d = -100; d <= 100; ++d)
        {
            const int x = horizontal ? static_cast<int>(cx) + d : static_cast<int>(cx);
            const int y = horizontal ? static_cast<int>(cy) : static_cast<int>(cy) + d;
            if (x < 0 || y < 0 || x >= static_cast<int>(W) || y >= static_cast<int>(H))
                continue;
            const double v = o[(y * W + x) * 4];
            s0 += v;
            s2 += v * d * d;
        }
        // game kernel's own discrete second moment (truncated at +-7) times k
        double gw = 0, gm = 0;
        for (int i = 0; i < 15; ++i)
        {
            gw += cb.r[38 + i][0];
            gm += cb.r[38 + i][0] * (i - 7) * (i - 7);
        }
        const double k = horizontal ? scale[0] : scale[1];
        const double want = k * std::sqrt(gm / gw), got = std::sqrt(s2 / s0);
        ok &= Report(horizontal ? "blur H: impulse sigma = k * game sigma (texels)" : "blur V: impulse sigma = k * game sigma",
                     std::abs(got - want) / want < 0.05, Fmt("got %.3f want %.3f (k %.2f)", got, want, k));
    }
    // informational: k = 1 refit vs the shipped program (same kernel), centre row of the impulse
    {
        const Cb0 cb = GaussKernel(true, sigma0, mult, W, H);
        const float one[4] = { 1.0f, 1.0f, 0, 0 };
        const auto a = Draw(g, ours.Get(), W, H, cb, one, sizeof(one), { sImp.Get() }, true);
        const auto b = Draw(g, shipped.Get(), W, H, cb, one, sizeof(one), { sImp.Get() }, true);
        double worst = 0, peak = 0;
        for (size_t i = 0; i < a.size(); i += 4)
        {
            worst = std::max(worst, static_cast<double>(std::abs(a[i] - b[i])));
            peak = std::max(peak, static_cast<double>(b[i]));
        }
        std::printf("  %-58s info  max |diff| %.4f of peak %.4f (the DLL keeps the game's program at k = 1)\n",
                    "blur k=1 refit vs shipped FRPG_Fil_Bloom", worst, peak);
    }
    return ok;
}

// ---- 0. menu settings, CPU (bloom_model.h) -------------------------------------------------------------------------
namespace bm = bloommodel;

// The cb registers the engine builds from a row's values (param units), m = 0.16. `alt` = another plausible float
// order for /100 and x0.16 (the engine's own is not known).
struct EngineCb
{
    float c11[4], c54[4], c56[4], c71[4];
};
EngineCb MakeEngineCb(const float* bloom6, const float* extra3, bool alt = false)
{
    auto begin = [&](float v) { return alt ? v * 0.01f : bm::BeginToCb(v); };
    auto mul = [&](float v) { return alt ? v * (0.01f * 0.16f) : bm::MulToCb(v, 0.16f); };
    EngineCb e{};
    const float c11[4] = { begin(bloom6[0]), mul(bloom6[2]), 0, 0 };
    const float c54[4] = { extra3[0], 4.0f, 0.02f, 0.3f };
    const float c56[4] = { mul(bloom6[2]), 1.0f, extra3[1], extra3[2] };
    const float c71[4] = { begin(bloom6[1]), mul(bloom6[3]), bloom6[4], bloom6[5] };
    std::memcpy(e.c11, c11, 16);
    std::memcpy(e.c54, c54, 16);
    std::memcpy(e.c56, c56, 16);
    std::memcpy(e.c71, c71, 16);
    return e;
}
bm::Sig SigOf(const EngineCb& e, bool withBegin = true)
{
    return bm::SigFromCb(withBegin ? e.c11 : nullptr, e.c54, e.c56, e.c71, 0.16f);
}
int FindRow(const char* file, int row, int setBit)
{
    for (int i = 0; i < bm::kRowCount; ++i)
        if (std::strcmp(bm::kBloomRowFiles[bm::kBloomRows[i].file], file) == 0 && bm::kBloomRows[i].row == row &&
            (bm::kBloomRows[i].set & setBit))
            return i;
    return -1;
}

bool MenuCpuChecks()
{
    bool ok = true;
    std::printf("\n[CPU: bloom_model.h]\n");
    // neutral Mode 0 = nothing bound, no trace; Mode 1 (any sliders) always active
    {
        bm::Settings s;
        const float c11[4] = { 0.0f, 0.0f, 0, 0 }, c56[4] = { 0.0f, 1, 0.0063f, 0.047f },
                    c71[4] = { 0.05f, 0.016f, 41, 40 };
        const auto bp = bm::MakeBrightPatch(s, c11, c71, nullptr, false, 0.16f);
        const auto cp = bm::MakeColAdjPatch(s, c56, c71, false, nullptr, false, 0.16f);
        ok &= Report("Mode 0 neutral: no substitution, no trace, no cb0 rewrite",
                     !bm::AnyActive(s) && !bm::NeedsTrace(s) && !bp.any && !cp.any, "");
        bm::Settings r = s;
        r.radius = 1.005f;
        ok &= Report("Mode 0 Radius within 1% of 1 keeps the game's blur", !bm::AnyActive(r), "");
        bm::Settings p = s;
        p.mode = 1;
        float kx = 0, ky = 0;
        bm::BlurScale(p, 320, 180, kx, ky);
        ok &= Report("Mode 1 blur width at 1440p = 2.5 / 2.0 (unchanged)", kx == 2.5f && ky == 2.0f, Fmt("%.3f %.3f", kx, ky));
    }
    // every row: vanilla-bloom cb values -> the row's PTDE values; ptde-bloom cb values -> identity
    {
        int usedVan = 0, usedVanBad = 0, unusedBad = 0, ptde = 0, ptdeBad = 0, regBad = 0;
        // a row whose values exist in one set only: seeing it first tells the resolver which set is installed
        int primeVan = -1, primePtde = -1;
        for (int i = 0; i < bm::kRowCount; ++i)
        {
            if (bm::kBloomRows[i].set == 1 && bm::kBloomRows[i].used && primeVan < 0)
                primeVan = i;
            if (bm::kBloomRows[i].set == 2 && bm::kBloomRows[i].used && primePtde < 0)
                primePtde = i;
        }
        for (int i = 0; i < bm::kRowCount; ++i)
        {
            const auto& e = bm::kBloomRows[i];
            const EngineCb cb = MakeEngineCb(e.key, e.key + 6);
            for (int setBit : { 1, 2 })
            for (bool withBegin : { true, false })
            {
                if (!(e.set & setBit))
                    continue;
                bm::Resolver res;
                const auto& pr = bm::kBloomRows[setBit == 1 ? primeVan : primePtde];
                res.Update(SigOf(MakeEngineCb(pr.key, pr.key + 6)));
                const bm::Sig s = SigOf(cb, withBegin);
                const bm::Resolved r = res.Update(s);
                const bool same = r.valid() && std::memcmp(r.p, e.ptde, sizeof(r.p)) == 0;
                const bool identity = r.valid() && bm::IsIdentity(r, s);
                if ((setBit == 1 && e.used && !same) || (setBit == 2 && !identity))
                    std::printf("    miss: %s row %d set %d used %d begin-dim %d -> %s row %d\n", bm::kBloomRowFiles[e.file],
                                e.row, setBit, e.used, withBegin ? 1 : 0,
                                r.entry >= 0 ? bm::kBloomRowFiles[bm::kBloomRows[r.entry].file] : "-",
                                r.entry >= 0 ? bm::kBloomRows[r.entry].row : -1);
                if (setBit == 1)
                {
                    if (e.used)
                    {
                        ++usedVan;
                        usedVanBad += !same;
                    }
                    else
                        unusedBad += !same;
                }
                else
                {
                    ++ptde;
                    ptdeBad += !identity;
                }
                // the registers written = the registers the engine builds from the PTDE values
                if (setBit == 1 && same && withBegin)
                {
                    bm::Settings m1;
                    m1.mode = 1;
                    const auto bp = bm::MakeBrightPatch(m1, cb.c11, cb.c71, &r, identity, 0.16f);
                    const auto cp = bm::MakeColAdjPatch(m1, cb.c56, cb.c71, true, &r, identity, 0.16f);
                    const EngineCb want = MakeEngineCb(e.ptde, e.key + 6);
                    // identity (the set's values = PTDE's within the lookup tolerance, e.g. a14 row 12's near
                    // distance 20.1000004 vs 20.0999985): cb0 left alone; otherwise exactly the engine's registers
                    const bool bad = identity ? (bp.any || cp.any)
                                              : (std::memcmp(bp.c11, want.c11, 8) != 0 || std::memcmp(bp.c71, want.c71, 16) != 0 ||
                                                 cp.c56[0] != want.c56[0] || cp.c71[1] != want.c71[1] ||
                                                 std::memcmp(cp.c56 + 1, cb.c56 + 1, 12) != 0);
                    if (bad)
                        std::printf("    registers differ: %s row %d identity %d c11 %g/%g want %g/%g c71 %g/%g want %g/%g\n",
                                    bm::kBloomRowFiles[e.file], e.row, identity ? 1 : 0, bp.c11[0], bp.c11[1], want.c11[0],
                                    want.c11[1], bp.c71[0], bp.c71[1], want.c71[0], want.c71[1]);
                    regBad += bad;
                }
            }
        }
        ok &= Report("lookup: every used row, vanilla-bloom cb -> its PTDE values", usedVanBad == 0,
                     Fmt("%.0f lookups, %.0f wrong", usedVan, usedVanBad));
        std::printf("  %-58s info  %d (the 2 keys an unused a15 row shares with a used one)\n",
                    "lookup: unused rows resolved to another row's values", unusedBad);
        ok &= Report("lookup: every row, ptde-bloom cb -> identity (no rewrite)", ptdeBad == 0,
                     Fmt("%.0f lookups, %.0f not identity", ptde, ptdeBad));
        ok &= Report("rewrite: registers = the engine's from the PTDE values", regBad == 0, Fmt("%.0f differ", regBad));
    }
    // Firelink against the log: vanilla c11 (0,0) c71 (0.05,0.016,41,40) -> PTDE 60/50 30/50 20/60
    {
        const int fl = FindRow("a10/m10_ToneMapBank.param", 20, 1);
        bool good = fl >= 0;
        if (good)
        {
            const EngineCb cb = MakeEngineCb(bm::kBloomRows[fl].key, bm::kBloomRows[fl].key + 6);
            const float logC11[2] = { 0.0f, 0.0f }, logC71[4] = { 0.05f, 0.016f, 41.0f, 40.0f };
            good = std::abs(cb.c11[0] - logC11[0]) < 1e-6f && std::abs(cb.c11[1] - logC11[1]) < 1e-6f;
            for (int k = 0; k < 4; ++k)
                good &= std::abs(cb.c71[k] - logC71[k]) < 1e-5f;
            bm::Resolver res;
            const auto r = res.Update(SigOf(cb));
            const float want[6] = { 60, 50, 30, 50, 20, 60 };
            good &= r.how == bm::How::Exact && std::memcmp(r.p, want, sizeof(want)) == 0;
        }
        ok &= Report("Firelink (a10 row 20): log's vanilla cb -> PTDE 60/50 30/50 20/60", good, "");
    }
    // blends: the engine lerps every field toward the new row; retargeted halfway; then off any line (held)
    {
        const int A = FindRow("a10/m10_ToneMapBank.param", 20, 1), B = FindRow("a10/m10_ToneMapBank.param", 10, 1),
                  C = FindRow("a10/m10_ToneMapBank.param", 5, 1);
        double worst = 0;
        int notTracked = 0;
        bool held = false;
        if (A >= 0 && B >= 0 && C >= 0)
        {
            bm::Resolver res;
            auto lerp9 = [](const float* a, const float* b, float t, float* o) {
                for (int d = 0; d < 9; ++d)
                    o[d] = a[d] + t * (b[d] - a[d]);
            };
            float x[9], start[9];
            float pStart[6];
            std::memcpy(x, bm::kBloomRows[A].key, sizeof(x));
            res.Update(SigOf(MakeEngineCb(x, x + 6)));
            std::memcpy(start, x, sizeof(x));
            std::memcpy(pStart, bm::kBloomRows[A].ptde, sizeof(pStart));
            for (int phase = 0; phase < 2; ++phase)
            {
                const auto& T = bm::kBloomRows[phase == 0 ? B : C];
                const int frames = phase == 0 ? 20 : 60; // phase 0 stops at t = 20/60 and retargets to C
                for (int k = 1; k <= frames; ++k)
                {
                    const float t = k / 60.0f;
                    lerp9(start, T.key, t, x);
                    const auto r = res.Update(SigOf(MakeEngineCb(x, x + 6)));
                    notTracked += r.how != bm::How::Tracked && r.how != bm::How::Exact;
                    for (int d = 0; d < 6; ++d)
                        worst = std::max(worst, static_cast<double>(std::abs(r.p[d] - (pStart[d] + t * (T.ptde[d] - pStart[d])))));
                }
                std::memcpy(start, x, sizeof(x));
                for (int d = 0; d < 6; ++d)
                    pStart[d] = pStart[d] + (20.0f / 60.0f) * (T.ptde[d] - pStart[d]);
            }
            // off any line: the result is held
            float y[9];
            std::memcpy(y, bm::kBloomRows[C].key, sizeof(y));
            y[1] += 3.3f;
            y[4] += 1.7f;
            const auto r = res.Update(SigOf(MakeEngineCb(y, y + 6)));
            held = r.how == bm::How::Held && std::memcmp(r.p, bm::kBloomRows[C].ptde, sizeof(r.p)) == 0;
        }
        ok &= Report("blend A->B, retarget ->C: PTDE values = the same lerp", A >= 0 && notTracked == 0 && worst < 2e-3,
                     Fmt("max |err| %.2e (param units), %.0f frames untracked", worst, notTracked));
        ok &= Report("change off any row line: last result held", held, "");
        bm::Resolver fresh;
        float z[9];
        std::memcpy(z, bm::kBloomRows[A].key, sizeof(z));
        z[1] += 3.3f;
        ok &= Report("unknown values with no history: no row (vanilla chain)", !fresh.Update(SigOf(MakeEngineCb(z, z + 6))).valid(), "");
    }
    // slider maths
    {
        bm::Settings s;
        s.bias = 0.25f;
        const float c11[4] = { 0.9f, 0.08f, 0, 0 }, c71[4] = { 0.8f, 0.08f, 10, 60 }, c56[4] = { 0.08f, 1, 0.01f, 0.05f };
        const auto bp = bm::MakeBrightPatch(s, c11, c71, nullptr, false, 0.16f);
        bool good = bp.any && bp.c11[0] == bm::kMaxVanillaThreshold && bp.c71[0] == std::min(0.8f + 0.25f, 0.99f) &&
                    bp.c11[1] == c11[1] && std::memcmp(bp.c71 + 1, c71 + 1, 12) == 0;
        s.bias = -2.0f;
        const auto bn = bm::MakeBrightPatch(s, c11, c71, nullptr, false, 0.16f);
        good &= bn.c11[0] == 0.0f && bn.c71[0] == 0.0f;
        ok &= Report("Mode 0 threshold: T + bias, clamped to [0, 0.99], rest untouched", good, "");
        bm::Settings w;
        w.strength = 2.0f;
        w.nearStrength = 0.5f;
        w.farStrength = 3.0f;
        const auto cp = bm::MakeColAdjPatch(w, c56, c71, false, nullptr, false, 0.16f);
        good = cp.any && cp.c56[0] == 0.08f * 1.0f && cp.c71[1] == 0.08f * 6.0f && cp.c56[2] == c56[2] && cp.c71[0] == c71[0];
        w.mode = 1;
        const auto c1 = bm::MakeColAdjPatch(w, c56, c71, true, nullptr, true, 0.16f);   // identity row: only Near/Far
        const auto cf = bm::MakeColAdjPatch(w, c56, c71, false, nullptr, true, 0.16f);  // Mode 1 vanilla fallback
        good &= c1.c56[0] == 0.08f * 0.5f && c1.c71[1] == 0.08f * 3.0f && !cf.any;
        ok &= Report("weights: Mode 0 x Strength x Near/Far; Mode 1 x Near/Far", good, "");
    }
    return ok;
}

// ---- 4. menu settings, GPU ---------------------------------------------------------------------------------------
bool MenuGpuChecks(Gpu& g, const std::vector<char>& shippedBright, const std::vector<char>& shippedColAdj)
{
    bool ok = true;
    constexpr UINT W = 160, H = 90;
    std::mt19937 rng(23);
    std::uniform_real_distribution<float> ev(-14.0f, 6.0f), u(0.0f, 1.0f);
    std::vector<HALF> scene(W * H * 4);
    std::vector<float> sceneF(W * H * 3), sceneLin(W * H * 4), depth(W * H);
    for (UINT i = 0; i < W * H; ++i)
        for (int c = 0; c < 4; ++c)
        {
            const float v = c < 3 ? std::exp2(ev(rng)) * u(rng) : 1.0f;
            scene[i * 4 + c] = XMConvertFloatToHalf(v);
            sceneLin[i * 4 + c] = XMConvertHalfToFloat(scene[i * 4 + c]);
            if (c < 3)
                sceneF[i * 3 + c] = sceneLin[i * 4 + c];
        }
    for (auto& d : depth)
        d = u(rng);
    const float adapted = 0.0123f;
    auto tScene = Tex(g.dev.Get(), W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, scene.data(), W * 8);
    auto tDepth = Tex(g.dev.Get(), W, H, DXGI_FORMAT_R32_FLOAT, depth.data(), W * 4);
    auto tAdapt = Tex(g.dev.Get(), 1, 1, DXGI_FORMAT_R32_FLOAT, &adapted, 4);
    auto sScene = Srv(g.dev.Get(), tScene.Get()), sDepth = Srv(g.dev.Get(), tDepth.Get()), sAdapt = Srv(g.dev.Get(), tAdapt.Get());
    auto shippedB = Ps(g, shippedBright.data(), shippedBright.size());
    auto ours = Ps(g, g_tmBrightPS, sizeof(g_tmBrightPS));
    auto blm0 = Ps(g, g_tmColAdjBloomPS, sizeof(g_tmColAdjBloomPS));
    auto shippedC = Ps(g, shippedColAdj.data(), shippedColAdj.size());
    const float c8[4] = { 0.05007f, 3100.0f, -3100.0f, 155.2f };

    // Mode 1 on the vanilla-bloom DrawParams (lookup + rewrite) vs Mode 1 on the PTDE DrawParams, a few rows
    const struct
    {
        const char* file;
        int row;
    } rows[] = { { "a10/m10_ToneMapBank.param", 20 }, { "a10/m10_ToneMapBank.param", 10 },
                 { "a12/m12_ToneMapBank.param", 20 }, { "a18/m18_ToneMapBank.param", 22 } };
    // composite inputs
    constexpr UINT CW = 128, CH = 64;
    std::vector<float> cscene(CW * CH * 4);
    for (UINT i = 0; i < CW * CH; ++i)
        for (int c = 0; c < 4; ++c)
            cscene[i * 4 + c] = c < 3 ? std::exp2(ev(rng)) * u(rng) : 1.0f;
    std::vector<float> bloomTex(16 * 8 * 4), zeroTex(16 * 8 * 4, 0.0f), shaft(32 * 16 * 4, 0.0f), noise(16 * 16 * 4, 0.5f);
    for (size_t i = 0; i < bloomTex.size(); ++i)
        bloomTex[i] = (i % 4 == 3) ? 0.35f : 0.1f + 0.2f * static_cast<float>(i % 3);
    auto tCScene = Tex(g.dev.Get(), CW, CH, DXGI_FORMAT_R32G32B32A32_FLOAT, cscene.data(), CW * 16);
    auto tBloom = Tex(g.dev.Get(), 16, 8, DXGI_FORMAT_R32G32B32A32_FLOAT, bloomTex.data(), 16 * 16);
    auto tZero = Tex(g.dev.Get(), 16, 8, DXGI_FORMAT_R32G32B32A32_FLOAT, zeroTex.data(), 16 * 16);
    auto tShaft = Tex(g.dev.Get(), 32, 16, DXGI_FORMAT_R32G32B32A32_FLOAT, shaft.data(), 32 * 16);
    auto tNoise = Tex(g.dev.Get(), 16, 16, DXGI_FORMAT_R32G32B32A32_FLOAT, noise.data(), 16 * 16);
    auto sCScene = Srv(g.dev.Get(), tCScene.Get()), sBloom = Srv(g.dev.Get(), tBloom.Get()), sZero = Srv(g.dev.Get(), tZero.Get()),
         sShaft = Srv(g.dev.Get(), tShaft.Get()), sNoise = Srv(g.dev.Get(), tNoise.Get());
    auto colAdjCb = [&](const EngineCb& e) {
        Cb0 cb{};
        std::memcpy(cb.r[54], e.c54, 16);
        const float c55[4] = { 0.1f, 0.3f, 0.1f, 0.25f };
        std::memcpy(cb.r[55], c55, 16);
        std::memcpy(cb.r[56], e.c56, 16);
        std::memcpy(cb.r[71], e.c71, 16);
        cb.r[54][0] = 0.25f; // a usable exposure key (the rows' converted keys are ~0.05..0.07)
        const float m[3][4] = { { 1.2f, -0.05f, -0.01f, -0.07f }, { -0.02f, 1.19f, -0.01f, -0.07f }, { -0.02f, -0.05f, 1.24f, -0.07f } };
        std::memcpy(cb.r[62], m, sizeof(m));
        cb.r[68][0] = 0.3f; // grain on
        return cb;
    };
    // Warm-up: a hardware driver may swap in a re-optimised shader after the first draws (seen: the same draw twice
    // differing in the last bit); the comparisons below are between identical programs, so run each a few times first.
    {
        const EngineCb e = MakeEngineCb(bm::kBloomRows[0].key, bm::kBloomRows[0].key + 6);
        const std::array<ID3D11ShaderResourceView*, 6> csrv = { sCScene.Get(), sBloom.Get(), sNoise.Get(), sShaft.Get(), nullptr, sAdapt.Get() };
        const gt7::Params q = gt7::Make(250.0f, 250.0f, 1.0f, 1.0f);
        for (uint32_t curve : { 0u, 1u, 0u, 1u, 0u, 1u })
        {
            float b1[16] = { 0, q.gain, q.peak, q.outScale, q.midPoint, q.toe, q.linearEnd, q.blend, q.kA, q.kB,
                             q.kC, q.peakUcs, q.fadeStart, q.fadeEnd, 1.0f / 0.16f, 0.0f };
            std::memcpy(&b1[0], &curve, 4);
            Draw(g, blm0.Get(), CW, CH, colAdjCb(e), b1, sizeof(b1), csrv, true);
        }
    }
    for (const auto& rw : rows)
    {
        const int vi = FindRow(rw.file, rw.row, 1);
        if (vi < 0)
        {
            ok &= Report("row present in the table", false, rw.file);
            continue;
        }
        const auto& e = bm::kBloomRows[vi];
        const EngineCb van = MakeEngineCb(e.key, e.key + 6);
        bm::Resolver res;
        const bm::Resolved r = res.Update(SigOf(van));
        const bool identity = bm::IsIdentity(r, SigOf(van));
        bm::Settings m1;
        m1.mode = 1;
        // bright pass
        Cb0 bv{};
        std::memcpy(bv.r[8], c8, 16);
        std::memcpy(bv.r[11], van.c11, 16);
        std::memcpy(bv.r[71], van.c71, 16);
        const auto bp = bm::MakeBrightPatch(m1, van.c11, van.c71, &r, identity, 0.16f);
        std::memcpy(bv.r[11], bp.c11, 16);
        std::memcpy(bv.r[71], bp.c71, 16);
        double worstAlt = 0;
        bool sameExact = true;
        for (bool alt : { false, true })
        {
            const EngineCb pt = MakeEngineCb(e.ptde, e.key + 6, alt);
            Cb0 bpt{};
            std::memcpy(bpt.r[8], c8, 16);
            std::memcpy(bpt.r[11], pt.c11, 16);
            std::memcpy(bpt.r[71], pt.c71, 16);
            struct
            {
                float key, mn, mx, invG, bias, p0, p1, p2;
            } p{ 0.25f * 16.0f, 0.025f, 0.08f, 1.0f / 2.368f, 0.0f, 0, 0, 0 };
            const std::array<ID3D11ShaderResourceView*, 6> srv = { sScene.Get(), nullptr, sDepth.Get(), nullptr, nullptr, sAdapt.Get() };
            const auto a = Draw(g, ours.Get(), W, H, bv, &p, sizeof(p), srv, false);
            const auto b = Draw(g, ours.Get(), W, H, bpt, &p, sizeof(p), srv, false);
            // composite, vanilla curve and GT7 (the installed Curve=1)
            const std::array<ID3D11ShaderResourceView*, 6> csrv = { sCScene.Get(), sBloom.Get(), sNoise.Get(), sShaft.Get(), nullptr, sAdapt.Get() };
            Cb0 cv = colAdjCb(van), cpt = colAdjCb(pt);
            const auto cp = bm::MakeColAdjPatch(m1, van.c56, van.c71, true, &r, identity, 0.16f);
            std::memcpy(cv.r[56], cp.c56, 16);
            std::memcpy(cv.r[71], cp.c71, 16);
            bool same = std::memcmp(a.data(), b.data(), a.size() * 4) == 0;
            if (!same && !alt)
            {
                const auto a2 = Draw(g, ours.Get(), W, H, bv, &p, sizeof(p), srv, false);
                std::printf("    bright differs; repeat draw of the same input %s; cb0 equal %d/%d\n",
                            std::memcmp(a.data(), a2.data(), a.size() * 4) == 0 ? "identical" : "DIFFERS (device nondeterminism)",
                            std::memcmp(bv.r[11], bpt.r[11], 16) == 0, std::memcmp(bv.r[71], bpt.r[71], 16) == 0);
            }
            double worst = 0;
            for (size_t i = 0; i < a.size(); ++i)
                worst = std::max(worst, static_cast<double>(std::abs(a[i] - b[i])));
            for (uint32_t curve : { 0u, 1u })
            {
                const gt7::Params q = gt7::Make(250.0f, 250.0f, 1.0f, 1.0f);
                float b1[16] = { 0, q.gain, q.peak, q.outScale, q.midPoint, q.toe, q.linearEnd, q.blend, q.kA, q.kB,
                                 q.kC, q.peakUcs, q.fadeStart, q.fadeEnd, 1.0f / 0.16f, 0.0f };
                std::memcpy(&b1[0], &curve, 4);
                const auto x = Draw(g, blm0.Get(), CW, CH, cv, b1, sizeof(b1), csrv, true);
                const auto y = Draw(g, blm0.Get(), CW, CH, cpt, b1, sizeof(b1), csrv, true);
                const bool sameC = std::memcmp(x.data(), y.data(), x.size() * 4) == 0;
                if (!sameC && !alt)
                {
                    const auto x2 = Draw(g, blm0.Get(), CW, CH, cv, b1, sizeof(b1), csrv, true);
                    std::printf("    composite curve %u differs; repeat draw %s; cb0 equal %d/%d/%d\n", curve,
                                std::memcmp(x.data(), x2.data(), x.size() * 4) == 0 ? "identical" : "DIFFERS (device nondeterminism)",
                                std::memcmp(cv.r[54], cpt.r[54], 16) == 0, std::memcmp(cv.r[56], cpt.r[56], 16) == 0,
                                std::memcmp(cv.r[71], cpt.r[71], 16) == 0);
                }
                same &= sameC;
                for (size_t i = 0; i < x.size(); ++i)
                    worst = std::max(worst, static_cast<double>(std::abs(x[i] - y[i])));
            }
            if (alt)
                worstAlt = worst;
            else
                sameExact = same;
        }
        char what[128];
        std::snprintf(what, sizeof(what), "Mode 1 %s row %d: vanilla params+lookup = PTDE params", rw.file + 4, rw.row);
        char detail[160];
        std::snprintf(detail, sizeof(detail), "%s%s; other float order for /100, x0.16: max |diff| %.1e",
                      sameExact ? "memcmp-identical" : "DIFFERENT", identity ? " (identity row)" : "", worstAlt);
        ok &= Report(what, r.how == bm::How::Exact && sameExact && worstAlt < 1e-5, detail);
    }

    // Mode 0 ThresholdBias on the shipped bright pass = vanilla CPU model with T + bias
    {
        Cb0 cb{};
        std::memcpy(cb.r[8], c8, 16);
        const float c11[4] = { 0.02f, 0.0f, 0, 0 }, c71[4] = { 0.05f, 0.016f, 10.0f, 60.0f };
        bm::Settings s;
        s.bias = 0.03f;
        const auto bp = bm::MakeBrightPatch(s, c11, c71, nullptr, false, 0.16f);
        std::memcpy(cb.r[11], bp.c11, 16);
        std::memcpy(cb.r[71], bp.c71, 16);
        const float none[16]{};
        const auto o = Draw(g, shippedB.Get(), W, H, cb, none, sizeof(none), { sScene.Get(), nullptr, sDepth.Get(), nullptr, nullptr, nullptr }, false);
        double worst = 0;
        for (UINT i = 0; i < W * H; ++i)
        {
            const float rate = o[i * 4 + 3];
            const float T = rate * (bp.c71[0] - bp.c11[0]) + bp.c11[0];
            for (int c = 0; c < 3; ++c)
            {
                const float ref = std::min(1.0f, std::max(sceneF[i * 3 + c] - T, 0.0f) / (1.0f - T));
                worst = std::max(worst, static_cast<double>(std::abs(ref - o[i * 4 + c])));
            }
        }
        ok &= Report("Mode 0 threshold +0.03 on the shipped bright pass = CPU model", worst <= 1e-5, Fmt("max |diff| %.2e", worst));
    }
    // Mode 0 Strength 0 on the shipped ColAdj = the shipped ColAdj with no bloom at all (c56.x / c71.y are its only
    // bloom weights); Strength 1 untouched.
    {
        const int fl = FindRow("a10/m10_ToneMapBank.param", 10, 1);
        const EngineCb e = fl >= 0 ? MakeEngineCb(bm::kBloomRows[fl].key, bm::kBloomRows[fl].key + 6) : EngineCb{};
        Cb0 cb = colAdjCb(e);
        bm::Settings s;
        s.strength = 0.0f;
        const auto cp = bm::MakeColAdjPatch(s, e.c56, e.c71, false, nullptr, false, 0.16f);
        Cb0 cz = cb;
        std::memcpy(cz.r[56], cp.c56, 16);
        std::memcpy(cz.r[71], cp.c71, 16);
        const std::array<ID3D11ShaderResourceView*, 6> withBloom = { sCScene.Get(), sBloom.Get(), sNoise.Get(), sShaft.Get(), nullptr, sAdapt.Get() };
        const std::array<ID3D11ShaderResourceView*, 6> noBloom = { sCScene.Get(), sZero.Get(), sNoise.Get(), sShaft.Get(), nullptr, sAdapt.Get() };
        const float none[16]{};
        const auto a = Draw(g, shippedC.Get(), CW, CH, cz, none, sizeof(none), withBloom, true);
        const auto b = Draw(g, shippedC.Get(), CW, CH, cz, none, sizeof(none), noBloom, true);
        const auto c = Draw(g, shippedC.Get(), CW, CH, cb, none, sizeof(none), withBloom, true);
        const bool same = std::memcmp(a.data(), b.data(), a.size() * 4) == 0;
        const bool differs = std::memcmp(a.data(), c.data(), a.size() * 4) != 0;
        ok &= Report("Mode 0 Strength 0, shipped ColAdj: output ignores the bloom texture", fl >= 0 && same && differs, "");
    }
    return ok;
}
} // namespace

int main(int argc, char** argv)
{
    const std::string dir = argc > 1 ? argv[1] : BLOOM_TEST_SHADER_DIR;
    const auto bright = ReadFile(dir + "/FRPG_Fil_BrightPassFilter.fpo");
    const auto bloom = ReadFile(dir + "/FRPG_Fil_Bloom.fpo");
    const uint8_t brightHash[16] = { 0xf7, 0xe5, 0xe4, 0x2b, 0xbe, 0xf9, 0xea, 0x66, 0x43, 0x93, 0x59, 0xef, 0xea, 0x45, 0x36, 0x5e };
    const uint8_t bloomHash[16] = { 0xdb, 0xab, 0x53, 0xbb, 0xed, 0x4e, 0x50, 0xa4, 0xcc, 0xee, 0x71, 0x44, 0xbe, 0xac, 0x23, 0x6d };
    if (bright.size() < 20 || std::memcmp(bright.data() + 4, brightHash, 16) || bloom.size() < 20 ||
        std::memcmp(bloom.data() + 4, bloomHash, 16))
    {
        std::printf("shipped FRPG_Fil_BrightPassFilter / FRPG_Fil_Bloom not found in %s\n", dir.c_str());
        return 2;
    }
    const auto colAdj = ReadFile(dir + "/FRPG_Fil_HDR_PBL_ColAdj.fpo");
    const uint8_t colAdjHash[16] = { 0xac, 0x68, 0xbb, 0xad, 0xfa, 0x6b, 0xb6, 0x4b, 0xa0, 0x8b, 0x38, 0x3c, 0xc3, 0x3a, 0xc0, 0x17 };
    if (colAdj.size() < 20 || std::memcmp(colAdj.data() + 4, colAdjHash, 16))
    {
        std::printf("shipped FRPG_Fil_HDR_PBL_ColAdj not found in %s\n", dir.c_str());
        return 2;
    }
    bool ok = MenuCpuChecks();
    for (D3D_DRIVER_TYPE type : { D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP })
    {
        Gpu g;
        std::printf("\n[%s]\n", type == D3D_DRIVER_TYPE_WARP ? "WARP" : "hardware");
        if (!Init(g, type))
        {
            std::printf("  device creation failed\n");
            ok = false;
            continue;
        }
        ok &= BrightChecks(g, bright);
        ok &= CompositeChecks(g);
        ok &= BlurChecks(g, bloom);
        ok &= MenuGpuChecks(g, bright, colAdj);
    }
    std::printf("\n%s\n", ok ? "ALL BLOOM CHECKS PASSED" : "SOME BLOOM CHECKS FAILED");
    return ok ? 0 : 1;
}
