// Offline check of the HDR_PBL_ColAdj substitute (shaders/tonemap/coladj.hlsl).
//   1. Curve=0: the substitute bytecode the DLL embeds vs the shipped FRPG_Fil_HDR_PBL_ColAdj program, same inputs,
//      RGBA32F target, memcmp, on the hardware adapter and on WARP. Covers cb57.x 0/1/2/invalid/fractional, grain
//      overlay weights (t2 below / at / above 0.5, BC1 and RGBA16F), bloom alpha outside 0..1, the logged key / clamp /
//      bloom sets and adapted values below / inside / above the clamp. Negative control: Curve=1 must differ.
//   2. Curve=1: GPU vs the CPU reference (include/gt7.h).
//   3. The GT7-vs-vanilla tone curve table (GPU output).
//   4. Curve=2 (PTDE, g_tmColAdjPtdePS): GPU vs the CPU model sat(pow(E*x/G, 1/2.2)) (+ PTDEShoulder / PTDEBleach),
//      mid-grey parity with the shipped vanilla curve, game bloom (Mode=0) added before the gain, a tone table and
//      a saturated-colour ramp (cyan sky / warm glow / grey) written as test images (BMP) to argv[2] (default: cwd).
// Usage: tonemap_test [path to FRPG_Fil_HDR_PBL_ColAdj.fpo] [image dir]. Exit code 0 = all checks passed.
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <DirectXPackedVector.h>
#include <wrl/client.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "gt7.h"
#include "tonemap/generated/g_tmColAdjPS.h"
#include "tonemap/generated/g_tmColAdjPtdePS.h"

using Microsoft::WRL::ComPtr;
using namespace DirectX::PackedVector;

namespace
{
constexpr UINT kW = 256, kH = 128;
constexpr uint8_t kVanillaHash[16] = { 0xac, 0x68, 0xbb, 0xad, 0xfa, 0x6b, 0xb6, 0x4b,
                                       0xa0, 0x8b, 0x38, 0x3c, 0xc3, 0x3a, 0xc0, 0x17 };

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

struct TmParams // b1, mirrors coladj.hlsl TonemapParams
{
    uint32_t curve;
    float gain, peak, outScale;
    float midPoint, toe, linearEnd, blend;
    float kA, kB, kC, peakUcs;
    float fadeStart, fadeEnd, pad0, pad1;
};
static_assert(sizeof(TmParams) == 64);

TmParams ToCb(const gt7::Params& p, uint32_t curve)
{
    return { curve, p.gain, p.peak, p.outScale, p.midPoint, p.toe, p.linearEnd, p.blend,
             p.kA, p.kB, p.kC, p.peakUcs, p.fadeStart, p.fadeEnd, 0, 0 };
}

struct Cb0
{
    float r[72][4];
};

// Logged ColAdj sets (dsr_dlaa.log recon): key, clamp min, clamp max, bloomW, farBloomW, shaftW.
const float kLogged[][6] = {
    { 0.15f, 0.15f, 0.21f, 0.08f, 0.08f, 0.0f },
    { 0.25f, 0.025f, 0.08f, 0.0f, 0.016f, 1.0f },
    { 0.18f, 0.04f, 0.2f, 0.112f, 0.112f, 0.0f },
    { 0.25f, 0.04f, 0.2f, 0.08f, 0.08f, 1.0f },
    { 0.15f, 0.03f, 0.25f, 0.048f, 0.08f, 1.0f },
    { 0.25f, 0.035f, 0.15f, 0.064f, 0.08f, 1.0f },
    { 0.247f, 0.1f, 0.2f, 0.0512f, 0.0f, 1.0f },
};
// Logged ToneCorrect matrix rows (c62..c64).
const float kLoggedMatrix[3][4] = { { 1.076f, 0.1241f, 0.01685f, -0.07389f },
                                    { 0.06395f, 1.118f, 0.01685f, -0.06559f },
                                    { 0.06395f, 0.1241f, 1.02f, -0.06974f } };

Cb0 MakeCb0(std::mt19937& rng, const float* set, float curve, float noise, bool loggedMatrix, bool randomHable)
{
    std::uniform_real_distribution<float> u(-3.0f, 3.0f);
    Cb0 c{};
    for (auto& reg : c.r) // registers the program does not read get garbage
        for (float& f : reg)
            f = u(rng);
    // Hable A..F (c55, c54.zw), W (c54.y), as logged; optionally perturbed.
    float A = 0.1f, B = 0.3f, C = 0.1f, D = 0.25f, E = 0.02f, F = 0.3f, W = 4.0f;
    if (randomHable)
    {
        std::uniform_real_distribution<float> p(0.6f, 1.6f);
        A *= p(rng); B *= p(rng); C *= p(rng); D *= p(rng); E *= p(rng); F *= p(rng); W *= p(rng);
    }
    const float c54[4] = { set[0], W, E, F };
    const float c55[4] = { A, B, C, D };
    const float c56[4] = { set[3], set[5], set[1], set[2] };
    const float c57[4] = { curve, 0, 0, 0 };
    std::memcpy(c.r[54], c54, 16);
    std::memcpy(c.r[55], c55, 16);
    std::memcpy(c.r[56], c56, 16);
    std::memcpy(c.r[57], c57, 16);
    c.r[71][1] = set[4];
    c.r[68][0] = noise;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 4; ++j)
            c.r[62 + i][j] = loggedMatrix ? kLoggedMatrix[i][j] : (i == j ? 1.0f : 0.0f);
    return c;
}

struct Gpu
{
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> vanilla, sub, ptde;
    ComPtr<ID3D11Buffer> cb0, cb1;
    ComPtr<ID3D11Texture2D> scene, bloom, noiseBc1, noiseHalf, shaft, adapted, rt, staging;
    ComPtr<ID3D11ShaderResourceView> sceneSrv, bloomSrv, noiseBc1Srv, noiseHalfSrv, shaftSrv, adaptedSrv;
    ComPtr<ID3D11RenderTargetView> rtv;
    std::array<ComPtr<ID3D11SamplerState>, 6> samplers;
    std::vector<float> sceneValues; // decoded R11G11B10 texels (what the GPU samples)
    std::string name;
};

bool Check(HRESULT hr, const char* what)
{
    if (FAILED(hr))
        std::printf("  FAILED %s (0x%08lx)\n", what, static_cast<unsigned long>(hr));
    return SUCCEEDED(hr);
}

ComPtr<ID3D11ShaderResourceView> Srv(ID3D11Device* dev, ID3D11Texture2D* tex)
{
    ComPtr<ID3D11ShaderResourceView> v;
    dev->CreateShaderResourceView(tex, nullptr, &v);
    return v;
}

ComPtr<ID3D11Texture2D> Tex(ID3D11Device* dev, UINT w, UINT h, DXGI_FORMAT f, const void* data, UINT pitch)
{
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = f;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA s{ data, pitch, 0 };
    ComPtr<ID3D11Texture2D> t;
    dev->CreateTexture2D(&d, &s, &t);
    return t;
}

// Scene texels: log-uniform 2^-16 .. 2^9 with random hue, plus exact greys and saturated primaries.
std::vector<uint32_t> MakeScene(std::mt19937& rng, std::vector<float>& decoded)
{
    std::uniform_real_distribution<float> ev(-16.0f, 9.0f), u(0.0f, 1.0f);
    std::vector<uint32_t> packed(kW * kH);
    decoded.resize(kW * kH * 3);
    for (UINT i = 0; i < kW * kH; ++i)
    {
        const float l = std::exp2(ev(rng));
        float rgb[3] = { l * u(rng), l * u(rng), l * u(rng) };
        if (i % 7 == 0)
            rgb[0] = rgb[1] = rgb[2] = l;
        if (i % 11 == 0)
            rgb[1] = rgb[2] = 0.0f;
        if (i % 13 == 0)
            rgb[0] = rgb[1] = 0.0f;
        XMFLOAT3PK pk;
        XMStoreFloat3PK(&pk, DirectX::XMVectorSet(rgb[0], rgb[1], rgb[2], 0));
        packed[i] = pk.v;
        DirectX::XMFLOAT3 back;
        DirectX::XMStoreFloat3(&back, XMLoadFloat3PK(&pk));
        decoded[i * 3] = back.x;
        decoded[i * 3 + 1] = back.y;
        decoded[i * 3 + 2] = back.z;
    }
    return packed;
}

std::vector<HALF> MakeHalf(std::mt19937& rng, UINT w, UINT h, float lo, float hi, float alphaLo, float alphaHi,
                           bool exactHalves)
{
    std::uniform_real_distribution<float> u(lo, hi), a(alphaLo, alphaHi);
    std::vector<HALF> v(w * h * 4);
    const float exact[] = { 0.5f, 0.25f, 0.75f, 0.0f, 1.0f };
    for (UINT i = 0; i < w * h; ++i)
        for (int c = 0; c < 4; ++c)
        {
            float f = c == 3 ? a(rng) : u(rng);
            if (exactHalves && c < 3 && i % 3 == 0)
                f = exact[(i / 3 + c) % 5];
            v[i * 4 + c] = XMConvertFloatToHalf(f);
        }
    return v;
}

bool Init(Gpu& g, D3D_DRIVER_TYPE type, const std::vector<char>& vanillaBytes)
{
    const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    if (!Check(D3D11CreateDevice(nullptr, type, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, &g.dev, nullptr, &g.ctx),
               "D3D11CreateDevice"))
        return false;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC ad{};
    if (SUCCEEDED(g.dev.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&ad)))
    {
        char n[128]{};
        WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, n, sizeof(n) - 1, nullptr, nullptr);
        g.name = n;
    }
    ComPtr<ID3DBlob> vsBlob, err;
    if (!Check(D3DCompile(kVs, sizeof(kVs) - 1, "tonemap_test_vs", nullptr, nullptr, "main", "vs_5_0", 0, 0, &vsBlob,
                          &err), "VS compile"))
        return false;
    g.dev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &g.vs);
    if (!Check(g.dev->CreatePixelShader(vanillaBytes.data(), vanillaBytes.size(), nullptr, &g.vanilla), "vanilla PS") ||
        !Check(g.dev->CreatePixelShader(g_tmColAdjPS, sizeof(g_tmColAdjPS), nullptr, &g.sub), "substitute PS") ||
        !Check(g.dev->CreatePixelShader(g_tmColAdjPtdePS, sizeof(g_tmColAdjPtdePS), nullptr, &g.ptde), "PTDE PS"))
        return false;

    D3D11_BUFFER_DESC bd{};
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.ByteWidth = sizeof(Cb0);
    g.dev->CreateBuffer(&bd, nullptr, &g.cb0);
    bd.ByteWidth = sizeof(TmParams);
    g.dev->CreateBuffer(&bd, nullptr, &g.cb1);

    std::mt19937 rng(1234);
    const auto scene = MakeScene(rng, g.sceneValues);
    g.scene = Tex(g.dev.Get(), kW, kH, DXGI_FORMAT_R11G11B10_FLOAT, scene.data(), kW * 4);
    const auto bloom = MakeHalf(rng, kW / 8, kH / 8, 0.0f, 40.0f, -0.5f, 1.5f, false);
    g.bloom = Tex(g.dev.Get(), kW / 8, kH / 8, DXGI_FORMAT_R16G16B16A16_FLOAT, bloom.data(), kW / 8 * 8);
    const auto shaft = MakeHalf(rng, kW / 4, kH / 4, 0.0f, 3.0f, 0.0f, 1.0f, false);
    g.shaft = Tex(g.dev.Get(), kW / 4, kH / 4, DXGI_FORMAT_R16G16B16A16_FLOAT, shaft.data(), kW / 4 * 8);
    const auto noiseHalf = MakeHalf(rng, 64, 64, 0.0f, 1.0f, 0.0f, 1.0f, true);
    g.noiseHalf = Tex(g.dev.Get(), 64, 64, DXGI_FORMAT_R16G16B16A16_FLOAT, noiseHalf.data(), 64 * 8);
    std::vector<uint8_t> bc1(64 / 4 * 64 / 4 * 8); // random BC1 blocks (the game's grain texture is BC1, fmt71)
    for (auto& b : bc1)
        b = static_cast<uint8_t>(rng());
    g.noiseBc1 = Tex(g.dev.Get(), 64, 64, DXGI_FORMAT_BC1_UNORM, bc1.data(), 64 / 4 * 8);
    const float adapted = 0.1f;
    g.adapted = Tex(g.dev.Get(), 1, 1, DXGI_FORMAT_R32_FLOAT, &adapted, 4);
    if (!g.scene || !g.bloom || !g.shaft || !g.noiseHalf || !g.noiseBc1 || !g.adapted)
        return Check(E_FAIL, "textures");
    g.sceneSrv = Srv(g.dev.Get(), g.scene.Get());
    g.bloomSrv = Srv(g.dev.Get(), g.bloom.Get());
    g.shaftSrv = Srv(g.dev.Get(), g.shaft.Get());
    g.noiseHalfSrv = Srv(g.dev.Get(), g.noiseHalf.Get());
    g.noiseBc1Srv = Srv(g.dev.Get(), g.noiseBc1.Get());
    g.adaptedSrv = Srv(g.dev.Get(), g.adapted.Get());

    D3D11_TEXTURE2D_DESC td{};
    td.Width = kW;
    td.Height = kH;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    g.dev->CreateTexture2D(&td, nullptr, &g.rt);
    g.dev->CreateRenderTargetView(g.rt.Get(), nullptr, &g.rtv);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    g.dev->CreateTexture2D(&td, nullptr, &g.staging);

    for (int i = 0; i < 6; ++i)
    {
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = i == 0 ? D3D11_FILTER_MIN_MAG_MIP_POINT : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        const auto mode = i == 2 ? D3D11_TEXTURE_ADDRESS_WRAP : D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressU = sd.AddressV = sd.AddressW = mode;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        g.dev->CreateSamplerState(&sd, &g.samplers[i]);
    }
    return true;
}

void SetAdapted(Gpu& g, float v) { g.ctx->UpdateSubresource(g.adapted.Get(), 0, nullptr, &v, 4, 4); }

std::vector<float> Render(Gpu& g, ID3D11PixelShader* ps, const Cb0& cb0, const TmParams& cb1, bool bc1Noise)
{
    g.ctx->UpdateSubresource(g.cb0.Get(), 0, nullptr, &cb0, 0, 0);
    g.ctx->UpdateSubresource(g.cb1.Get(), 0, nullptr, &cb1, 0, 0);
    ID3D11Buffer* cbs[2] = { g.cb0.Get(), g.cb1.Get() };
    ID3D11ShaderResourceView* srvs[6] = { g.sceneSrv.Get(), g.bloomSrv.Get(),
                                          bc1Noise ? g.noiseBc1Srv.Get() : g.noiseHalfSrv.Get(), g.shaftSrv.Get(),
                                          nullptr, g.adaptedSrv.Get() };
    ID3D11SamplerState* smp[6];
    for (int i = 0; i < 6; ++i)
        smp[i] = g.samplers[i].Get();
    const float clear[4] = { -7, -7, -7, -7 };
    g.ctx->ClearRenderTargetView(g.rtv.Get(), clear);
    g.ctx->OMSetRenderTargets(1, g.rtv.GetAddressOf(), nullptr);
    D3D11_VIEWPORT vp{ 0, 0, static_cast<float>(kW), static_cast<float>(kH), 0, 1 };
    g.ctx->RSSetViewports(1, &vp);
    g.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g.ctx->IASetInputLayout(nullptr);
    g.ctx->VSSetShader(g.vs.Get(), nullptr, 0);
    g.ctx->PSSetShader(ps, nullptr, 0);
    g.ctx->PSSetConstantBuffers(0, 2, cbs);
    g.ctx->PSSetShaderResources(0, 6, srvs);
    g.ctx->PSSetSamplers(0, 6, smp);
    g.ctx->Draw(3, 0);
    g.ctx->CopyResource(g.staging.Get(), g.rt.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    std::vector<float> out(kW * kH * 4);
    if (SUCCEEDED(g.ctx->Map(g.staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
    {
        for (UINT y = 0; y < kH; ++y)
            std::memcpy(out.data() + y * kW * 4, static_cast<const uint8_t*>(m.pData) + y * m.RowPitch, kW * 16);
        g.ctx->Unmap(g.staging.Get(), 0);
    }
    return out;
}

uint32_t Ulp(float a, float b)
{
    int32_t ia, ib;
    std::memcpy(&ia, &a, 4);
    std::memcpy(&ib, &b, 4);
    if (ia < 0) ia = INT32_MIN - ia;
    if (ib < 0) ib = INT32_MIN - ib;
    const int64_t d = static_cast<int64_t>(ia) - ib;
    return static_cast<uint32_t>(std::min<int64_t>(d < 0 ? -d : d, UINT32_MAX));
}

// Vanilla HDR_PBL_ColAdj curve for one neutral exposed value, mode 0 (Hable) as the logged constants.
float VanillaHable(float x, float W = 4.0f)
{
    const float A = 0.1f, B = 0.3f, C = 0.1f, D = 0.25f, E = 0.02f, F = 0.3f;
    auto h = [&](float v) { return (v * (A * v + C * B) + D * E) / (v * (A * v + B) + D * F) - E / F; };
    return h(x) / h(W);
}

struct Totals
{
    int cases = 0, exact = 0;
    bool ok = true;
};

void BitExact(Gpu& g, Totals& t)
{
    std::mt19937 rng(99);
    const float curves[] = { 0.0f, 1.0f, 2.0f, 7.0f, 1.7f };
    const float noises[] = { 0.0f, 0.35f, 1.0f };
    std::set<uint32_t> distinct;
    uint64_t pixels = 0;
    for (size_t s = 0; s < std::size(kLogged); ++s)
        for (float curve : curves)
            for (float noise : noises)
                for (int adaptedCase = 0; adaptedCase < 3; ++adaptedCase)
                    for (int variant = 0; variant < 2; ++variant)
                    {
                        const float* set = kLogged[s];
                        // adapted below the clamp, inside, above
                        const float adapted = adaptedCase == 0 ? set[1] * 0.5f
                                              : adaptedCase == 1 ? 0.5f * (set[1] + set[2]) : set[2] * 3.0f;
                        SetAdapted(g, adapted);
                        const Cb0 cb0 = MakeCb0(rng, set, curve, noise, variant == 0, variant == 1);
                        const TmParams p = ToCb(gt7::Make(250, 250, 0.6f, 1.0f), 0);
                        const bool bc1 = (s + adaptedCase) % 2 == 0;
                        const auto a = Render(g, g.vanilla.Get(), cb0, p, bc1);
                        const auto b = Render(g, g.sub.Get(), cb0, p, bc1);
                        ++t.cases;
                        pixels += kW * kH;
                        size_t bad = 0;
                        uint32_t maxUlp = 0;
                        for (size_t i = 0; i < a.size(); ++i)
                            if (std::memcmp(&a[i], &b[i], 4) != 0)
                            {
                                ++bad;
                                maxUlp = std::max(maxUlp, Ulp(a[i], b[i]));
                            }
                        for (size_t i = 0; i < a.size() && distinct.size() < 200000; i += 4)
                        {
                            uint32_t bits;
                            std::memcpy(&bits, &a[i], 4);
                            distinct.insert(bits);
                        }
                        if (a[0] == -7.0f)
                        {
                            std::printf("  case %d: nothing rendered\n", t.cases);
                            t.ok = false;
                        }
                        if (bad == 0)
                            ++t.exact;
                        else
                        {
                            t.ok = false;
                            std::printf("  MISMATCH set %zu curve %g noise %g adapted %g variant %d: %zu floats, max %u ulp\n",
                                        s, curve, noise, adapted, variant, bad, maxUlp);
                        }
                    }
    std::printf("  bit-exact: %d / %d cases (%llu pixels x 4 floats, memcmp), %zu distinct red values%s\n", t.exact,
                t.cases, static_cast<unsigned long long>(pixels), distinct.size(),
                distinct.size() < 1000 ? "  <-- TOO FEW (vacuous?)" : "");
    if (distinct.size() < 1000)
        t.ok = false;

    // Negative control: the GT7 path must give different pixels on the same inputs.
    SetAdapted(g, 0.1f);
    const Cb0 cb0 = MakeCb0(rng, kLogged[2], 0.0f, 0.0f, true, false);
    const auto a = Render(g, g.vanilla.Get(), cb0, ToCb(gt7::Make(250, 250, 0.6f, 1.0f), 0), true);
    const auto b = Render(g, g.sub.Get(), cb0, ToCb(gt7::Make(250, 250, 0.6f, 1.0f), 1), true);
    size_t diff = 0;
    for (size_t i = 0; i < a.size(); ++i)
        diff += std::memcmp(&a[i], &b[i], 4) != 0;
    std::printf("  negative control (Curve=1 vs vanilla): %zu / %zu floats differ%s\n", diff, a.size(),
                diff == 0 ? "  <-- FAIL" : "");
    if (diff == 0)
        t.ok = false;
}

// Curve=1 vs the CPU reference: bloom / shafts / grain off, identity colour matrix, point-sampled scene.
bool Gt7VsCpu(Gpu& g)
{
    std::mt19937 rng(5);
    const float set[6] = { 0.18f, 0.04f, 0.2f, 0.0f, 0.0f, 0.0f };
    Cb0 cb0 = MakeCb0(rng, set, 0.0f, 0.0f, false, false);
    const float adapted = 0.1f;
    SetAdapted(g, adapted);
    const float E = 0.18f / (adapted + 0.0001f);
    gt7::Params p = gt7::Make(250, 250, 0.6f, 1.0f);
    p.gain = gt7::SolveGain(p, 0.18f, VanillaHable(0.18f));
    const auto out = Render(g, g.sub.Get(), cb0, ToCb(p, 1), true);
    double maxErr = 0, maxLin = 0, worstRef = 0, worstGpu = 0;
    size_t worst = 0;
    for (size_t i = 0; i < kW * kH; ++i)
    {
        float s709[3], x2020[3], o2020[3], o709[3];
        for (int c = 0; c < 3; ++c)
            s709[c] = std::max(g.sceneValues[i * 3 + c], 0.000001f) * (E * p.gain);
        gt7::Mul3(gt7::k709To2020, s709, x2020);
        gt7::Apply(p, x2020, o2020);
        gt7::Mul3(gt7::k2020To709, o2020, o709);
        for (int c = 0; c < 3; ++c)
        {
            // Linear display error; the gamma-encoded error is only meaningful away from black (pow 1/2.2 has an
            // unbounded slope at 0, where GPU pow / log approximations dominate).
            const double lin = std::clamp(o709[c], 0.0f, 1.0f);
            const double gpu = out[i * 4 + c];
            maxLin = std::max(maxLin, std::abs(lin - std::pow(gpu, 2.2)));
            const double err = lin > 0.01 ? std::abs(std::pow(lin, 1.0 / 2.2) - gpu) : 0.0;
            if (err > maxErr)
            {
                maxErr = err;
                worst = i;
                worstRef = std::pow(lin, 1.0 / 2.2);
                worstGpu = gpu;
            }
        }
    }
    const bool ok = maxLin < 1.0e-3 && maxErr < 2.0e-3;
    std::printf("  GT7 GPU vs CPU reference: max |error| linear %.2e, gamma-encoded (linear > 0.01) %.2e at texel %zu "
                "(ref %.5f gpu %.5f; 8-bit step = 3.9e-3)%s\n", maxLin, maxErr, worst, worstRef, worstGpu,
                ok ? "" : "  <-- FAIL");
    return ok;
}

// Tone curve table: neutral greys at stops around exposed mid-grey (exposed = key * 2^s), GPU output.
void CurveTable(Gpu& g)
{
    const float key = 0.18f, adapted = 0.1f;
    const float E = key / (adapted + 0.0001f);
    gt7::Params p = gt7::Make(250, 250, 0.6f, 1.0f);
    const float target = VanillaHable(key);
    p.gain = gt7::SolveGain(p, key, target);
    // A scene of exact greys in the first row (R11G11B10 has 6 mantissa bits; the table reads the decoded value).
    std::vector<uint32_t> scene(kW * kH, 0);
    std::vector<float> exposed(kW, 0.0f);
    const int stops0 = -8, stops1 = 8;
    for (int s = stops0; s <= stops1; ++s)
    {
        const float v = key * std::exp2(static_cast<float>(s)) / E;
        XMFLOAT3PK pk;
        XMStoreFloat3PK(&pk, DirectX::XMVectorSet(v, v, v, 0));
        DirectX::XMFLOAT3 back;
        DirectX::XMStoreFloat3(&back, XMLoadFloat3PK(&pk));
        scene[s - stops0] = pk.v;
        exposed[s - stops0] = back.x * E;
    }
    g.ctx->UpdateSubresource(g.scene.Get(), 0, nullptr, scene.data(), kW * 4, 0);
    SetAdapted(g, adapted);
    std::mt19937 rng(7);
    const float set[6] = { key, 0.04f, 0.2f, 0.0f, 0.0f, 0.0f };
    const Cb0 cb0 = MakeCb0(rng, set, 0.0f, 0.0f, false, false);
    const auto van = Render(g, g.vanilla.Get(), cb0, ToCb(p, 0), true);
    const auto gt = Render(g, g.sub.Get(), cb0, ToCb(p, 1), true);
    std::printf("  GT7 auto gain %.4f (GT7 grey at exposed %.2f matched to vanilla Hable %.4f linear); peak 250, paper white 250, blend 0.6\n",
                p.gain, key, target);
    std::printf("  stops | exposed  | vanilla lin  disp | GT7 lin  disp | GT7-vanilla (stops of linear output)\n");
    for (int s = stops0; s <= stops1; ++s)
    {
        const int i = s - stops0;
        const float vd = van[i * 4], gd = gt[i * 4];
        const float vl = std::pow(vd, 2.2f), gl = std::pow(gd, 2.2f);
        const float d = (vl > 0 && gl > 0) ? std::log2(gl / vl) : 0.0f;
        std::printf("  %+3d   | %8.4f | %7.4f  %.4f   | %7.4f  %.4f | %+.2f\n", s, exposed[i], vl, vd, gl, gd, d);
    }
    // Saturated colour at a few exposures (hue / desaturation behaviour).
    std::printf("  saturated red (exposed rgb = k*(1, 0.05, 0.05)), display rgb vanilla -> GT7:\n");
    for (int s = 0; s < 6; ++s)
    {
        const float k = key * std::exp2(static_cast<float>(s * 2 - 2)) / E;
        XMFLOAT3PK pk;
        XMStoreFloat3PK(&pk, DirectX::XMVectorSet(k, k * 0.05f, k * 0.05f, 0));
        scene[s] = pk.v;
    }
    g.ctx->UpdateSubresource(g.scene.Get(), 0, nullptr, scene.data(), kW * 4, 0);
    const auto van2 = Render(g, g.vanilla.Get(), cb0, ToCb(p, 0), true);
    const auto gt2 = Render(g, g.sub.Get(), cb0, ToCb(p, 1), true);
    for (int s = 0; s < 6; ++s)
        std::printf("    %+d stops: (%.3f %.3f %.3f) -> (%.3f %.3f %.3f)\n", s * 2 - 2, van2[s * 4], van2[s * 4 + 1],
                    van2[s * 4 + 2], gt2[s * 4], gt2[s * 4 + 1], gt2[s * 4 + 2]);
}

// ---- Curve=2 (PTDE) -------------------------------------------------------------------------------------------------
// G with VanillaHable(G * 0.18) = 0.18, as tonemap.cpp MidGain.
float MidGainCpu()
{
    double lo = 0.01, hi = 100.0;
    for (int i = 0; i < 60; ++i)
    {
        const double m = std::sqrt(lo * hi);
        (VanillaHable(static_cast<float>(m * 0.18)) < 0.18f ? lo : hi) = m;
    }
    return static_cast<float>(std::sqrt(lo * hi));
}

TmParams PtdeCb(float G, float shoulder, float bleach)
{
    TmParams p{};
    p.curve = 2;
    p.gain = 1.0f / G;
    p.peak = shoulder;
    p.outScale = bleach;
    return p;
}

// CPU model of the PTDE_CURVE path for one texel (exposed = E * scene), before the colour matrix.
void PtdeCpu(const float exposed[3], float G, float shoulder, float bleach, double out[3])
{
    double gp[3];
    for (int c = 0; c < 3; ++c)
        gp[c] = std::pow(static_cast<double>(exposed[c]) / G, 1.0 / 2.2);
    if (bleach > 0)
    {
        const double m = std::max({ gp[0], gp[1], gp[2] });
        const double t = std::clamp((m - 1.0) * bleach, 0.0, 1.0);
        for (double& v : gp)
            v += (m - v) * t;
    }
    if (shoulder > 0)
        for (double& v : gp)
        {
            const double y = std::min(v, 1.0 + shoulder);
            const double k = std::max(y - (1.0 - shoulder), 0.0);
            v = y - k * k / (4.0 * shoulder);
        }
    for (int c = 0; c < 3; ++c)
        out[c] = std::clamp(gp[c], 0.0, 1.0);
}

void WriteBmp(const std::string& path, const std::vector<float>& rgb, UINT w, UINT h, UINT scale)
{
    const UINT W = w * scale, H = h * scale, row = (W * 3 + 3) & ~3u;
    std::vector<uint8_t> px(static_cast<size_t>(row) * H, 0);
    for (UINT y = 0; y < H; ++y)
        for (UINT x = 0; x < W; ++x)
            for (int c = 0; c < 3; ++c)
            {
                const float v = std::clamp(rgb[(static_cast<size_t>(y / scale) * w + x / scale) * 3 + c], 0.0f, 1.0f);
                px[static_cast<size_t>(H - 1 - y) * row + x * 3 + (2 - c)] = static_cast<uint8_t>(std::lround(v * 255.0f));
            }
    uint8_t hdr[54]{};
    const uint32_t size = 54 + static_cast<uint32_t>(px.size());
    auto put32 = [&](int o, uint32_t v) { std::memcpy(hdr + o, &v, 4); };
    hdr[0] = 'B';
    hdr[1] = 'M';
    put32(2, size);
    put32(10, 54);
    put32(14, 40);
    put32(18, W);
    put32(22, H);
    hdr[26] = 1;
    hdr[28] = 24;
    put32(34, static_cast<uint32_t>(px.size()));
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(hdr), 54);
    f.write(reinterpret_cast<const char*>(px.data()), static_cast<std::streamsize>(px.size()));
    std::printf("  wrote %s (%ux%u)\n", path.c_str(), W, H);
}

void UploadRandomScene(Gpu& g)
{
    std::mt19937 r2(1234); // the scene Init made
    std::vector<float> dec;
    const auto packed = MakeScene(r2, dec);
    g.ctx->UpdateSubresource(g.scene.Get(), 0, nullptr, packed.data(), kW * 4, 0);
    g.sceneValues = dec;
}

bool PtdeChecks(Gpu& g, const std::string& imageDir, bool writeImages)
{
    bool ok = true;
    const float G = MidGainCpu();
    std::mt19937 rng(77);
    const float set[6] = { 0.18f, 0.04f, 0.2f, 0.0f, 0.0f, 0.0f }; // no bloom / shaft weight
    const Cb0 cb0 = MakeCb0(rng, set, 0.0f, 0.0f, false, false);  // identity matrix, no grain
    const float adapted = 0.1f;
    const float E = 0.18f / (adapted + 0.0001f);

    // 1. GPU vs CPU model on the random scene (log-uniform 2^-16..2^9, random hue), four knob settings.
    UploadRandomScene(g);
    SetAdapted(g, adapted);
    const float knobs[][2] = { { 0.0f, 0.0f }, { 0.1f, 0.0f }, { 0.0f, 2.0f }, { 0.25f, 4.0f } };
    for (const auto& k : knobs)
    {
        const auto out = Render(g, g.ptde.Get(), cb0, PtdeCb(G, k[0], k[1]), true);
        double maxErr = 0;
        size_t clipped = 0, nonFinite = 0;
        for (size_t i = 0; i < kW * kH; ++i)
        {
            float ex[3];
            for (int c = 0; c < 3; ++c)
                ex[c] = std::max(g.sceneValues[i * 3 + c], 0.000001f) * E;
            double ref[3];
            PtdeCpu(ex, G, k[0], k[1], ref);
            for (int c = 0; c < 3; ++c)
            {
                const double v = out[i * 4 + c];
                if (!std::isfinite(v))
                    ++nonFinite;
                clipped += v >= 1.0;
                maxErr = std::max(maxErr, std::abs(v - ref[c]));
            }
        }
        const bool pass = maxErr < 2.0e-4 && nonFinite == 0;
        std::printf("  PTDE GPU vs CPU (shoulder %.2f, bleach %.1f): max |error| %.2e (gamma-encoded; 8-bit step 3.9e-3), "
                    "%zu channels at 1.0, non-finite %zu%s\n", k[0], k[1], maxErr, clipped, nonFinite,
                    pass ? "" : "  <-- FAIL");
        ok &= pass;
    }

    // 2. Grey stops around the parity point (exposed = 0.18 * G): shipped vanilla vs PTDE, GPU output.
    std::vector<uint32_t> scene(kW * kH, 0);
    const int s0 = -6, s1 = 4;
    std::vector<float> exposed(kW, 0.0f);
    for (int s = s0; s <= s1; ++s)
    {
        const float v = 0.18f * G * std::exp2(static_cast<float>(s)) / E;
        XMFLOAT3PK pk;
        XMStoreFloat3PK(&pk, DirectX::XMVectorSet(v, v, v, 0));
        DirectX::XMFLOAT3 back;
        DirectX::XMStoreFloat3(&back, XMLoadFloat3PK(&pk));
        scene[s - s0] = pk.v;
        exposed[s - s0] = back.x * E;
    }
    g.ctx->UpdateSubresource(g.scene.Get(), 0, nullptr, scene.data(), kW * 4, 0);
    const auto van = Render(g, g.vanilla.Get(), cb0, PtdeCb(G, 0, 0), true);
    const auto pt = Render(g, g.ptde.Get(), cb0, PtdeCb(G, 0, 0), true);
    std::printf("  PTDE mid-grey gain G %.4f (vanilla Hable W=4: curve(G*0.18) = 0.18). Greys, display (gamma) values:\n", G);
    std::printf("  stops vs parity | exposed | vanilla | PTDE   | PTDE-vanilla\n");
    for (int s = s0; s <= s1; ++s)
    {
        const int i = s - s0;
        std::printf("  %+3d             | %7.4f | %.4f  | %.4f | %+.4f\n", s, exposed[i], van[i * 4], pt[i * 4],
                    pt[i * 4] - van[i * 4]);
    }
    const int z = -s0;
    const float parity = std::abs(pt[z * 4] - van[z * 4]);
    const bool parityOk = parity < 2.0e-3f && std::abs(pt[z * 4] - std::pow(0.18f, 1 / 2.2f)) < 3.0e-3f;
    std::printf("  mid-grey parity: |PTDE - vanilla| at exposed 0.18*G = %.2e (display %.4f)%s\n", parity, pt[z * 4],
                parityOk ? "" : "  <-- FAIL");
    ok &= parityOk;
    const bool whiteOk = pt[(z + 3) * 4] == 1.0f && van[(z + 3) * 4] < 0.999f; // PTDE white = exposed G = +2.47 stops
    std::printf("  +3 stops: PTDE %.4f (clipped), vanilla %.4f (shoulder)%s\n", pt[(z + 3) * 4], van[(z + 3) * 4],
                whiteOk ? "" : "  <-- FAIL");
    ok &= whiteOk;

    // 3. Saturated colours: per-stop display rgb, vanilla -> PTDE (the per-channel clip turns them white).
    const float hues[3][3] = { { 0.35f, 0.8f, 1.0f }, { 1.0f, 0.55f, 0.25f }, { 1.0f, 1.0f, 1.0f } };
    const char* hueNames[2] = { "cyan sky (0.35, 0.8, 1)", "warm glow (1, 0.55, 0.25)" };
    for (int h = 0; h < 2; ++h)
    {
        for (int s = 0; s < 8; ++s)
        {
            const float k = 0.18f * G * std::exp2(static_cast<float>(s - 2)) / E;
            XMFLOAT3PK pk;
            XMStoreFloat3PK(&pk, DirectX::XMVectorSet(k * hues[h][0], k * hues[h][1], k * hues[h][2], 0));
            scene[s] = pk.v;
        }
        g.ctx->UpdateSubresource(g.scene.Get(), 0, nullptr, scene.data(), kW * 4, 0);
        const auto v2 = Render(g, g.vanilla.Get(), cb0, PtdeCb(G, 0, 0), true);
        const auto p2 = Render(g, g.ptde.Get(), cb0, PtdeCb(G, 0, 0), true);
        const auto b2 = Render(g, g.ptde.Get(), cb0, PtdeCb(G, 0, 2.0f), true);
        std::printf("  %s, brightest channel at exposed 0.18*G*2^s, display rgb vanilla -> PTDE | PTDE bleach 2:\n",
                    hueNames[h]);
        for (int s = 0; s < 8; ++s)
            std::printf("    %+d: (%.3f %.3f %.3f) -> (%.3f %.3f %.3f) | (%.3f %.3f %.3f)\n", s - 2, v2[s * 4],
                        v2[s * 4 + 1], v2[s * 4 + 2], p2[s * 4], p2[s * 4 + 1], p2[s * 4 + 2], b2[s * 4],
                        b2[s * 4 + 1], b2[s * 4 + 2]);
        // some stop where every channel is past PTDE white (exposed >= G) while the vanilla shoulder (white only
        // at exposed >= W = 4) still shows a tint
        int hit = -99;
        for (int s = 7; s >= 0; --s)
        {
            const bool white = p2[s * 4] == 1.0f && p2[s * 4 + 1] == 1.0f && p2[s * 4 + 2] == 1.0f;
            const bool tinted = std::min({ v2[s * 4], v2[s * 4 + 1], v2[s * 4 + 2] }) < 0.99f;
            if (white && tinted)
                hit = s - 2;
        }
        std::printf("    first stop where PTDE is white and vanilla still tinted: %+d%s\n", hit,
                    hit != -99 ? "" : "  <-- FAIL");
        ok &= hit != -99;
    }

    // 4. Bloom Mode=0 + Curve=2: the game's linear bloom / shafts are added before the gain; output finite, in 0..1
    //    and never below the no-bloom output.
    {
        UploadRandomScene(g);
        const auto a = Render(g, g.ptde.Get(), cb0, PtdeCb(G, 0, 0), true);
        Cb0 cbB = cb0;
        cbB.r[56][0] = 0.08f;  // near weight
        cbB.r[71][1] = 0.112f; // far weight
        cbB.r[56][1] = 1.0f;   // shaft weight
        const auto b = Render(g, g.ptde.Get(), cbB, PtdeCb(G, 0, 0), true);
        size_t bad = 0, raised = 0;
        for (size_t i = 0; i < a.size(); i += 4)
            for (int c = 0; c < 3; ++c)
            {
                const float v = b[i + c];
                bad += !(std::isfinite(v) && v >= 0.0f && v <= 1.0f && v >= a[i + c] - 1e-6f);
                raised += v > a[i + c];
            }
        std::printf("  Mode=0 + Curve=2 (game bloom + shafts before the gain): %zu bad channels, %zu raised%s\n", bad,
                    raised, bad == 0 && raised > 0 ? "" : "  <-- FAIL");
        ok &= bad == 0 && raised > 0;
    }

    // 5. Test image: three bands (cyan sky, warm glow, grey) x an exposure ramp -4 .. +4 stops around the parity
    //    point, rendered by vanilla (shipped), PTDE, PTDE shoulder 0.1, PTDE bleach 2 (top to bottom).
    if (writeImages)
    {
        for (UINT y = 0; y < kH; ++y)
            for (UINT x = 0; x < kW; ++x)
            {
                const int h = std::min<int>(static_cast<int>(y / (kH / 3)), 2);
                const float stops = -4.0f + 8.0f * (x + 0.5f) / kW;
                const float k = 0.18f * G * std::exp2(stops) / E;
                XMFLOAT3PK pk;
                XMStoreFloat3PK(&pk, DirectX::XMVectorSet(k * hues[h][0], k * hues[h][1], k * hues[h][2], 0));
                scene[y * kW + x] = pk.v;
            }
        g.ctx->UpdateSubresource(g.scene.Get(), 0, nullptr, scene.data(), kW * 4, 0);
        std::vector<float> img;
        size_t nonMonotonic = 0; // along the exposure ramp, per row and channel
        auto add = [&](const std::vector<float>& o) {
            for (UINT y = 0; y < kH; ++y)
                for (UINT x = 1; x < kW; ++x)
                    for (int c = 0; c < 3; ++c)
                        nonMonotonic += o[(y * kW + x) * 4 + c] < o[(y * kW + x - 1) * 4 + c] - 1e-6f;
            for (size_t i = 0; i < kW * kH; ++i)
                for (int c = 0; c < 3; ++c)
                    img.push_back(o[i * 4 + c]);
            for (UINT i = 0; i < kW * 4 * 3; ++i) // 4-pixel black separator
                img.push_back(0.0f);
        };
        add(Render(g, g.vanilla.Get(), cb0, PtdeCb(G, 0, 0), true));
        add(Render(g, g.ptde.Get(), cb0, PtdeCb(G, 0, 0), true));
        add(Render(g, g.ptde.Get(), cb0, PtdeCb(G, 0.1f, 0), true));
        add(Render(g, g.ptde.Get(), cb0, PtdeCb(G, 0, 2.0f), true));
        add(Render(g, g.ptde.Get(), cb0, PtdeCb(G, 0.5f, 10.0f), true)); // knob maxima (checked, not shown)
        img.resize(img.size() - static_cast<size_t>(kW) * (kH + 4) * 3);
        std::printf("  exposure ramps monotonic (vanilla, PTDE, shoulder 0.1, bleach 2, shoulder 0.5 + bleach 10): %zu "
                    "decreasing steps%s\n", nonMonotonic, nonMonotonic == 0 ? "" : "  <-- FAIL");
        ok &= nonMonotonic == 0;
        const bool warp = g.name.find("Basic Render") != std::string::npos || g.name.find("WARP") != std::string::npos;
        WriteBmp(imageDir + "/ptde_ramp_" + (warp ? "warp" : "gpu") + ".bmp", img, kW,
                 static_cast<UINT>(img.size() / 3 / kW), 2);
    }
    UploadRandomScene(g);
    return ok;
}

bool CpuCurveChecks()
{
    bool ok = true;
    const gt7::Params p = gt7::Make(250, 250, 0.6f, 1.0f);
    // identity in the linear section
    for (float x : { 0.6f, 0.8f, 1.0f, 1.1f })
        ok &= std::abs(gt7::Curve(p, x) - x) < 1e-6f;
    // value and slope continuous at the shoulder join
    const float j = p.linearEnd, e = 1e-3f;
    const float below = gt7::Curve(p, j - e), above = gt7::Curve(p, j + e);
    const float slopeAbove = (gt7::Curve(p, j + 2 * e) - above) / e;
    ok &= std::abs(above - below - 2 * e) < 1e-4f && std::abs(slopeAbove - 1.0f) < 2e-3f;
    // monotonic, below the peak, tends to it
    float prev = -1;
    for (float x = 0; x < 64; x += 0.01f)
    {
        const float y = gt7::Curve(p, x);
        ok &= y >= prev;
        prev = y;
    }
    ok &= gt7::Curve(p, 64.0f) > 0.999f * p.peak || gt7::Curve(p, 64.0f) >= p.peak;
    // grey in, grey out through the ICtCp round trip
    float worstGrey = 0;
    for (float x : { 0.01f, 0.1f, 0.5f, 1.0f, 2.0f, 5.0f })
    {
        const float in[3] = { x, x, x };
        float o[3];
        gt7::Apply(p, in, o);
        worstGrey = std::max({ worstGrey, std::abs(o[0] - o[1]), std::abs(o[2] - o[1]),
                               std::abs(o[1] - p.outScale * std::min(gt7::Curve(p, x), p.peak)) });
    }
    ok &= worstGrey < 2e-4f;
    std::printf("CPU GT7 checks: linear-section identity, C1 shoulder join (slope %.4f), monotonic (asymptote kA %.3f, clamped to the peak), grey "
                "round trip err %.1e: %s\n", slopeAbove, gt7::Curve(p, 64.0f), worstGrey, ok ? "ok" : "FAIL");
    return ok;
}
} // namespace

int main(int argc, char** argv)
{
    const char* path = argc > 1 ? argv[1] : TONEMAP_TEST_VANILLA_FPO;
    const std::string imageDir = argc > 2 ? argv[2] : ".";
    std::ifstream f(path, std::ios::binary);
    std::vector<char> vanilla((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (vanilla.size() < 20 || std::memcmp(vanilla.data() + 4, kVanillaHash, 16) != 0)
    {
        std::printf("vanilla program %s missing or not ac68bbad...\n", path);
        return 2;
    }
    std::printf("vanilla: %s (%zu bytes, DXBC hash ac68bbadfa6bb64ba08b383cc33ac017)\nsubstitute: g_tmColAdjPS (%zu bytes)\n",
                path, vanilla.size(), sizeof(g_tmColAdjPS));
    bool ok = CpuCurveChecks();
    for (D3D_DRIVER_TYPE type : { D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP })
    {
        Gpu g;
        std::printf("\n[%s]\n", type == D3D_DRIVER_TYPE_WARP ? "WARP" : "hardware");
        if (!Init(g, type, vanilla))
        {
            ok = false;
            continue;
        }
        std::printf("  adapter: %s\n", g.name.c_str());
        Totals t;
        BitExact(g, t);
        ok &= t.ok;
        ok &= Gt7VsCpu(g);
        CurveTable(g);
        ok &= PtdeChecks(g, imageDir, true);
    }
    std::printf("\n%s\n", ok ? "ALL CHECKS PASSED" : "SOME CHECKS FAILED");
    return ok ? 0 : 1;
}
