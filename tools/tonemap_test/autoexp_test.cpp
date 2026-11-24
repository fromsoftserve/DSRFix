// Offline check of the [AutoExposure] sliders (include/autoexp_model.h, the code the DLL runs), against the shipped
// programs the DLL feeds the rewritten cb0 to:
//   0. CPU: neutral settings (and Enabled=0) rewrite nothing; MinEV / MaxEV move E at the limit by exactly 2^EV
//      (the + 1e-4 accounted for); crossed limits collapse; the speed term.
//   1. FRPG_Fil_CalcAdaptedLum_PBL (shipped): the game's cb = the CPU model; the neutral term is bit-identical;
//      Lock (c54.x = 0) returns prev bit-exactly; AdaptSpeed x k = the model with adaptSpeed * k.
//   2. FRPG_Fil_HDR_PBL_ColAdj (shipped): adapted inside both windows -> output bit-identical to the game's clamp;
//      adapted past a limit -> output = the game's clamp with the key scaled by 2^EV (what the slider promises).
// On the hardware adapter and on WARP. Usage: autoexp_test [analysis/shaders dir]. Exit code 0 = all passed.
#include <d3d11.h>
#include <d3dcompiler.h>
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

#include "autoexp_model.h"

using Microsoft::WRL::ComPtr;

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
    ComPtr<ID3D11SamplerState> linear;
    ComPtr<ID3D11Buffer> cb0;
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
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    g.dev->CreateSamplerState(&sd, &g.linear);
    D3D11_BUFFER_DESC bd{};
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.ByteWidth = sizeof(Cb0);
    g.dev->CreateBuffer(&bd, nullptr, &g.cb0);
    return true;
}

std::vector<float> Draw(Gpu& g, ID3D11PixelShader* ps, UINT w, UINT h, const Cb0& cb0,
                        const std::array<ID3D11ShaderResourceView*, 6>& srv)
{
    auto rt = Tex(g.dev.Get(), w, h, DXGI_FORMAT_R32G32B32A32_FLOAT, nullptr, 0, true);
    ComPtr<ID3D11RenderTargetView> rtv;
    g.dev->CreateRenderTargetView(rt.Get(), nullptr, &rtv);
    g.ctx->UpdateSubresource(g.cb0.Get(), 0, nullptr, &cb0, 0, 0);
    ID3D11SamplerState* s[6];
    for (auto& x : s)
        x = g.linear.Get();
    g.ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
    D3D11_VIEWPORT vp{ 0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1 };
    g.ctx->RSSetViewports(1, &vp);
    g.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g.ctx->IASetInputLayout(nullptr);
    g.ctx->VSSetShader(g.vs.Get(), nullptr, 0);
    g.ctx->PSSetShader(ps, nullptr, 0);
    g.ctx->PSSetConstantBuffers(0, 1, g.cb0.GetAddressOf());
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

bool Report(const char* what, bool ok, const std::string& detail)
{
    std::printf("  %-62s %s  %s\n", what, ok ? "ok  " : "FAIL", detail.c_str());
    return ok;
}

std::string Fmt(const char* f, double a, double b = 0, double c = 0)
{
    char buf[256];
    std::snprintf(buf, sizeof(buf), f, a, b, c);
    return buf;
}

// The (min, max, key, speed) rows seen most in dsr_dlaa.log (adapt c54 = speed, min, max, key).
struct Row
{
    float speed, minLum, maxLum, key;
};
constexpr Row kRows[] = { { 1.0f, 0.15f, 0.21f, 0.15f },     { 3.0f, 0.025f, 0.08f, 0.25f },
                          { 1.5f, 0.00631f, 0.0154f, 0.06133f }, { 3.0f, 0.04f, 0.2f, 0.18f },
                          { 0.5f, 0.0154f, 0.03228f, 0.05445f }, { 0.5f, 0.00631f, 0.02899f, 0.05445f } };

// ---- 0. CPU ------------------------------------------------------------------------------------------------------
bool CpuChecks()
{
    std::printf("\n[CPU: include/autoexp_model.h]\n");
    bool ok = true;
    const autoexp::Settings neutral{};
    ok &= Report("defaults are neutral (no adapt / clamp rewrite)", !autoexp::AnyActive(neutral), "");
    autoexp::Settings off{ false, true, 3.0f, -2.0f, 2.0f };
    ok &= Report("Enabled=0 bypasses every slider", !autoexp::AnyActive(off), "");
    bool bitSame = true;
    for (const Row& r : kRows)
    {
        const autoexp::Clamp c = autoexp::MoveClamp(neutral, r.minLum, r.maxLum);
        bitSame &= std::memcmp(&c.minLum, &r.minLum, 4) == 0 && std::memcmp(&c.maxLum, &r.maxLum, 4) == 0 &&
                   autoexp::SpeedTerm(neutral, r.speed) == r.speed;
    }
    ok &= Report("neutral clamp / speed term = the game's values (bitwise)", bitSame, "");
    // Exposure at the limit moves by exactly 2^EV.
    double worst = 0.0;
    for (const Row& r : kRows)
        for (float ev : { -4.0f, -2.5f, -1.0f, -0.1f, 0.1f, 1.0f, 2.0f, 4.0f })
        {
            autoexp::Settings s{};
            s.minEV = ev;
            s.maxEV = ev;
            const autoexp::Clamp c = autoexp::MoveClamp(s, r.minLum, r.maxLum);
            const double hi = (r.key / (c.minLum + 1e-4)) / (r.key / (r.minLum + 1e-4)); // dark-scene limit
            const double lo = (r.key / (c.maxLum + 1e-4)) / (r.key / (r.maxLum + 1e-4)); // bright-scene limit
            worst = std::max({ worst, std::abs(std::log2(hi) - ev), std::abs(std::log2(lo) - ev) });
        }
    ok &= Report("MinEV / MaxEV: E at each limit x 2^EV (all rows, -4..+4)", worst < 1e-5, Fmt("worst %.2g stops", worst));
    {
        autoexp::Settings s{};
        s.minEV = 3.0f;  // darkest exposure 3 stops brighter
        s.maxEV = -3.0f; // brightest 3 stops darker -> crossed on narrow rows
        const autoexp::Clamp c = autoexp::MoveClamp(s, 0.15f, 0.21f);
        ok &= Report("crossed limits collapse to min = max (fixed exposure)", c.collapsed && c.minLum == c.maxLum,
                     Fmt("[%g, %g]", c.minLum, c.maxLum));
    }
    {
        autoexp::Settings s{};
        s.maxEV = 4.0f;
        const autoexp::Clamp c = autoexp::MoveClamp(s, 0.00631f, 0.0154f);
        ok &= Report("MaxEV +4 on the lowest min stays >= 0", c.minLum >= 0.0f, Fmt("min' %g", c.minLum));
    }
    {
        autoexp::Settings s{};
        s.lock = true;
        s.speed = 4.0f;
        autoexp::Settings f{};
        f.speed = 2.5f;
        ok &= Report("Lock term = 0, speed term = adaptSpeed * k",
                     autoexp::SpeedTerm(s, 3.0f) == 0.0f && autoexp::SpeedTerm(f, 1.5f) == 3.75f &&
                         autoexp::AdaptActive(s) && autoexp::AdaptActive(f) && !autoexp::ClampActive(f),
                     Fmt("blend/frame at adaptSpeed 1: %.5f (half-life %.1f frames)", autoexp::BlendPerFrame(1.0f),
                         autoexp::HalfLifeFrames(1.0f)));
    }
    return ok;
}

// ---- 1. adapt pass -----------------------------------------------------------------------------------------------
bool AdaptChecks(Gpu& g, const std::vector<char>& shipped)
{
    bool ok = true;
    ComPtr<ID3D11PixelShader> ps;
    g.dev->CreatePixelShader(shipped.data(), shipped.size(), nullptr, &ps);
    if (!ps)
        return Report("create shipped CalcAdaptedLum_PBL", false, "");
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> ev(-14.0f, 2.0f);
    double worstModel = 0.0, worstSpeed = 0.0;
    bool neutralSame = true, lockExact = true;
    int cases = 0;
    for (int i = 0; i < 64; ++i)
    {
        const float prev = std::exp2(ev(rng)), cur = std::exp2(ev(rng));
        const float speed = kRows[i % std::size(kRows)].speed;
        auto tPrev = Tex(g.dev.Get(), 1, 1, DXGI_FORMAT_R32_FLOAT, &prev, 4);
        auto tCur = Tex(g.dev.Get(), 1, 1, DXGI_FORMAT_R32_FLOAT, &cur, 4);
        auto sPrev = Srv(g.dev.Get(), tPrev.Get()), sCur = Srv(g.dev.Get(), tCur.Get());
        const std::array<ID3D11ShaderResourceView*, 6> srv = { sPrev.Get(), sCur.Get(), nullptr, nullptr, nullptr, nullptr };
        const Row& r = kRows[i % std::size(kRows)];
        Cb0 cb{};
        cb.r[54][0] = speed;
        cb.r[54][1] = r.minLum;
        cb.r[54][2] = r.maxLum;
        cb.r[54][3] = r.key;
        const float game = Draw(g, ps.Get(), 1, 1, cb, srv)[0];
        const double model = prev + (static_cast<double>(cur) - prev) * autoexp::BlendPerFrame(speed);
        worstModel = std::max(worstModel, std::abs(game - model) / std::max(std::abs(cur - prev), 1e-30f));
        // neutral: the DLL rewrites nothing; its term would equal the game's value anyway
        Cb0 n = cb;
        n.r[54][0] = autoexp::SpeedTerm(autoexp::Settings{}, speed);
        const float neu = Draw(g, ps.Get(), 1, 1, n, srv)[0];
        neutralSame &= std::memcmp(&neu, &game, 4) == 0;
        // Lock
        autoexp::Settings lk{};
        lk.lock = true;
        Cb0 l = cb;
        l.r[54][0] = autoexp::SpeedTerm(lk, speed);
        const float locked = Draw(g, ps.Get(), 1, 1, l, srv)[0];
        lockExact &= std::memcmp(&locked, &prev, 4) == 0;
        // speed x k
        for (float k : { 0.05f, 0.5f, 2.0f, 10.0f })
        {
            autoexp::Settings sp{};
            sp.speed = k;
            Cb0 s = cb;
            s.r[54][0] = autoexp::SpeedTerm(sp, speed);
            const float out = Draw(g, ps.Get(), 1, 1, s, srv)[0];
            const double m = prev + (static_cast<double>(cur) - prev) * autoexp::BlendPerFrame(speed * k);
            worstSpeed = std::max(worstSpeed, std::abs(out - m) / std::max(std::abs(cur - prev), 1e-30f));
        }
        ++cases;
    }
    ok &= Report("shipped adapt = CPU model (game cb)", worstModel < 1e-4,
                 Fmt("%.0f cases, worst %.2g of the step", cases, worstModel));
    ok &= Report("neutral term: output bit-identical to the game's cb", neutralSame, "");
    ok &= Report("Lock: output == prev (bitwise)", lockExact, "");
    ok &= Report("AdaptSpeed x 0.05 / 0.5 / 2 / 10 = model with adaptSpeed * k", worstSpeed < 1e-4,
                 Fmt("worst %.2g of the step", worstSpeed));
    return ok;
}

// ---- 2. ColAdj clamp ---------------------------------------------------------------------------------------------
bool ColAdjChecks(Gpu& g, const std::vector<char>& shipped)
{
    bool ok = true;
    ComPtr<ID3D11PixelShader> ps;
    g.dev->CreatePixelShader(shipped.data(), shipped.size(), nullptr, &ps);
    if (!ps)
        return Report("create shipped HDR_PBL_ColAdj", false, "");
    constexpr UINT W = 64, H = 32;
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> ev(-12.0f, 3.0f), u(0.0f, 1.0f);
    std::vector<float> scene(W * H * 4), bloom(8 * 4 * 4), shaft(16 * 8 * 4, 0.0f), noise(16 * 16 * 4, 0.5f);
    for (UINT i = 0; i < W * H; ++i)
        for (int c = 0; c < 4; ++c)
            scene[i * 4 + c] = c < 3 ? std::exp2(ev(rng)) * u(rng) : 1.0f;
    for (size_t i = 0; i < bloom.size(); ++i)
        bloom[i] = (i % 4 == 3) ? 0.4f : 0.02f * static_cast<float>(i % 5);
    auto tScene = Tex(g.dev.Get(), W, H, DXGI_FORMAT_R32G32B32A32_FLOAT, scene.data(), W * 16);
    auto tBloom = Tex(g.dev.Get(), 8, 4, DXGI_FORMAT_R32G32B32A32_FLOAT, bloom.data(), 8 * 16);
    auto tShaft = Tex(g.dev.Get(), 16, 8, DXGI_FORMAT_R32G32B32A32_FLOAT, shaft.data(), 16 * 16);
    auto tNoise = Tex(g.dev.Get(), 16, 16, DXGI_FORMAT_R32G32B32A32_FLOAT, noise.data(), 16 * 16);
    auto sScene = Srv(g.dev.Get(), tScene.Get()), sBloom = Srv(g.dev.Get(), tBloom.Get()),
         sShaft = Srv(g.dev.Get(), tShaft.Get()), sNoise = Srv(g.dev.Get(), tNoise.Get());
    auto cbFor = [&](const Row& r, float key, float mn, float mx) {
        Cb0 cb{};
        const float c54[4] = { key, 4.0f, 0.02f, 0.3f };
        const float c55[4] = { 0.1f, 0.3f, 0.1f, 0.25f };
        const float c56[4] = { 0.16f, 0.0f, mn, mx };
        std::memcpy(cb.r[54], c54, 16);
        std::memcpy(cb.r[55], c55, 16);
        std::memcpy(cb.r[56], c56, 16);
        cb.r[62][0] = cb.r[63][1] = cb.r[64][2] = 1.0f; // identity colour matrix
        cb.r[71][1] = 0.16f;
        (void)r;
        return cb;
    };
    // Sensitivity: the image responds to exposure (so equal outputs below mean equal exposure, not a dead pass).
    {
        const Row& r = kRows[2];
        const float a = 1e-6f;
        auto tA = Tex(g.dev.Get(), 1, 1, DXGI_FORMAT_R32_FLOAT, &a, 4);
        auto sA = Srv(g.dev.Get(), tA.Get());
        const std::array<ID3D11ShaderResourceView*, 6> srv = { sScene.Get(), sBloom.Get(), sNoise.Get(), sShaft.Get(),
                                                               nullptr, sA.Get() };
        const auto x = Draw(g, ps.Get(), W, H, cbFor(r, r.key, r.minLum, r.maxLum), srv);
        autoexp::Settings s{};
        s.maxEV = 0.1f;
        const autoexp::Clamp c = autoexp::MoveClamp(s, r.minLum, r.maxLum);
        const auto y = Draw(g, ps.Get(), W, H, cbFor(r, r.key, c.minLum, c.maxLum), srv);
        double sum = 0.0, diff = 0.0;
        int mid = 0;
        for (size_t i = 0; i < x.size(); ++i)
            if (i % 4 != 3)
            {
                sum += x[i];
                diff = std::max(diff, static_cast<double>(std::abs(y[i] - x[i])));
                mid += x[i] > 0.02f && x[i] < 0.98f;
            }
        ok &= Report("sanity: image non-trivial and MaxEV +0.1 changes it", mid > 100 && diff > 1e-3,
                     Fmt("mean %.3f, %.0f mid-tone channels, max change %.3g", sum / (W * H * 3), mid, diff));
    }
    double worstLimit = 0.0;
    bool insideSame = true;
    int insideCases = 0, limitCases = 0;
    for (const Row& r : kRows)
        for (float evMin : { -2.0f, -1.7f, 0.0f, 1.0f })
            for (float evMax : { -1.0f, 0.0f, 0.3f, 2.0f })
            {
                autoexp::Settings s{};
                s.minEV = evMin;
                s.maxEV = evMax;
                const autoexp::Clamp c = autoexp::MoveClamp(s, r.minLum, r.maxLum);
                const Cb0 gameCb = cbFor(r, r.key, r.minLum, r.maxLum);
                const Cb0 ourCb = cbFor(r, r.key, c.minLum, c.maxLum);
                auto run = [&](const Cb0& cb, float adapted) {
                    auto tA = Tex(g.dev.Get(), 1, 1, DXGI_FORMAT_R32_FLOAT, &adapted, 4);
                    auto sA = Srv(g.dev.Get(), tA.Get());
                    const std::array<ID3D11ShaderResourceView*, 6> srv = { sScene.Get(), sBloom.Get(), sNoise.Get(),
                                                                           sShaft.Get(), nullptr, sA.Get() };
                    return Draw(g, ps.Get(), W, H, cb, srv);
                };
                // inside both windows
                const float lo = std::max(r.minLum, c.minLum), hi = std::min(r.maxLum, c.maxLum);
                if (lo < hi && !c.collapsed)
                {
                    const float a = std::sqrt(lo * hi);
                    const auto x = run(gameCb, a), y = run(ourCb, a);
                    insideSame &= std::memcmp(x.data(), y.data(), x.size() * 4) == 0;
                    ++insideCases;
                }
                // bright scene (past both max limits): our clamp = the game's with key x 2^MinEV
                // dark scene (below both min limits): our clamp = the game's with key x 2^MaxEV
                const std::pair<float, float> limits[] = { { 10.0f, evMin }, { 1e-6f, evMax } };
                for (const auto& [a, e] : limits)
                {
                    if (c.collapsed)
                        continue;
                    const auto y = run(ourCb, a);
                    const auto x = run(cbFor(r, r.key * std::exp2(e), r.minLum, r.maxLum), a);
                    for (size_t i = 0; i < x.size(); ++i)
                        worstLimit = std::max(worstLimit, static_cast<double>(std::abs(x[i] - y[i])));
                    ++limitCases;
                }
            }
    ok &= Report("adapted inside both windows: output bit-identical", insideSame, Fmt("%.0f cases", insideCases));
    ok &= Report("adapted past a limit: output = game clamp, key x 2^EV", worstLimit < 2e-5,
                 Fmt("%.0f cases, worst |diff| %.2g (display units)", limitCases, worstLimit));
    return ok;
}
} // namespace

int main(int argc, char** argv)
{
    const std::string dir = argc > 1 ? argv[1] : AUTOEXP_TEST_SHADER_DIR;
    const auto adapt = ReadFile(dir + "/FRPG_Fil_CalcAdaptedLum_PBL.fpo");
    const auto colAdj = ReadFile(dir + "/FRPG_Fil_HDR_PBL_ColAdj.fpo");
    const uint8_t adaptHash[16] = { 0xd8, 0xc0, 0x3c, 0xc5, 0x2b, 0x1a, 0x11, 0x5b, 0xd5, 0x94, 0x76, 0xa0, 0x9c, 0x58, 0x2f, 0x3b };
    const uint8_t colAdjHash[16] = { 0xac, 0x68, 0xbb, 0xad, 0xfa, 0x6b, 0xb6, 0x4b, 0xa0, 0x8b, 0x38, 0x3c, 0xc3, 0x3a, 0xc0, 0x17 };
    if (adapt.size() < 20 || std::memcmp(adapt.data() + 4, adaptHash, 16) || colAdj.size() < 20 ||
        std::memcmp(colAdj.data() + 4, colAdjHash, 16))
    {
        std::printf("shipped FRPG_Fil_CalcAdaptedLum_PBL / FRPG_Fil_HDR_PBL_ColAdj not found in %s\n", dir.c_str());
        return 2;
    }
    bool ok = CpuChecks();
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
        ok &= AdaptChecks(g, adapt);
        ok &= ColAdjChecks(g, colAdj);
    }
    std::printf("\n%s\n", ok ? "ALL AUTO-EXPOSURE CHECKS PASSED" : "SOME AUTO-EXPOSURE CHECKS FAILED");
    return ok ? 0 : 1;
}
