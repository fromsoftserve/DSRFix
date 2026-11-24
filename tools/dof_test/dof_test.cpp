// Offline checks of the depth-of-field substitutes (shaders/dof/*.hlsl, committed bytecode in shaders/dof/generated)
// against the shipped DSR programs (drawparam_compare/shaders/dsr/FRPG_Filter_DX11) and the CPU model in
// include/dof_model.h, on the hardware device and on WARP. Standalone: not part of the DLL build.
//
//   1. Mode=0 / neutral settings bind nothing (dofmodel::Active) and the model's bands are the identity.
//   2. Neutral paths of every substitute bit-exact against the shipped program (composite, NearRate, Unfocus3x3,
//      BlurUpSample, UnfocusNearRate3x3), same VS, same inputs.
//   3. Composite / NearRate with slider sets (incl. autofocus) against the CPU model, point sampling.
//   4. Widened blur (Mode=1 at 2560x1440 -> k = 2.5 x 2.0): flat field kept, impulse width ~k, CoC rejection rule.
//   5. Autofocus CS: harmonic-mean target, sky -> max, clamps, reset, exponential smoothing over 120 frames.
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include "dof_model.h"
#include "dof/generated/g_dofAutofocusCS.h"
#include "dof/generated/g_dofBlurUpPS.h"
#include "dof/generated/g_dofCompositePS.h"
#include "dof/generated/g_dofNearMaxPS.h"
#include "dof/generated/g_dofNearRatePS.h"
#include "dof/generated/g_dofUnfocusPS.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace
{
int g_pass = 0, g_fail = 0;
void Check(bool ok, const std::string& what)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
    (ok ? g_pass : g_fail)++;
}

std::vector<char> ReadFile(const std::string& name)
{
    std::ifstream f(std::string(DOF_TEST_SHADER_DIR) + "/" + name, std::ios::binary);
    return std::vector<char>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

struct Gpu
{
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11SamplerState> point, linear;
    const char* name = "";
};

bool MakeGpu(Gpu& g, D3D_DRIVER_TYPE type, const char* name)
{
    g.name = name;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    if (FAILED(D3D11CreateDevice(nullptr, type, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, &g.dev, nullptr, &g.ctx)))
        return false;
    D3D11_SAMPLER_DESC s{};
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    s.MaxLOD = D3D11_FLOAT32_MAX;
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    g.dev->CreateSamplerState(&s, &g.point);
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    g.dev->CreateSamplerState(&s, &g.linear);
    return true;
}

struct Tex
{
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    std::vector<float> data; // RGBA or R
    UINT w = 0, h = 0, ch = 4;
};

Tex MakeTex(Gpu& g, UINT w, UINT h, UINT ch, const std::vector<float>& data)
{
    Tex t;
    t.w = w;
    t.h = h;
    t.ch = ch;
    t.data = data;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = d.ArraySize = 1;
    d.Format = ch == 4 ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R32_FLOAT;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{ data.data(), w * ch * 4, 0 };
    g.dev->CreateTexture2D(&d, &init, &t.tex);
    g.dev->CreateShaderResourceView(t.tex.Get(), nullptr, &t.srv);
    return t;
}

ComPtr<ID3D11Buffer> MakeCb(Gpu& g, const void* data, UINT bytes)
{
    D3D11_BUFFER_DESC d{};
    d.ByteWidth = (bytes + 15) & ~15u;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    std::vector<char> pad(d.ByteWidth, 0);
    std::memcpy(pad.data(), data, bytes);
    D3D11_SUBRESOURCE_DATA init{ pad.data(), 0, 0 };
    ComPtr<ID3D11Buffer> b;
    g.dev->CreateBuffer(&d, &init, &b);
    return b;
}

// Draws a 4-vertex strip (the shipped VS builds the quad from SV_VertexID) into a w x h RGBA32F target, reads back.
std::vector<float> Draw(Gpu& g, const std::vector<char>& vs, const void* ps, size_t psBytes, UINT w, UINT h,
                        const std::vector<ID3D11ShaderResourceView*>& srvs, ID3D11SamplerState* samp,
                        ID3D11Buffer* cb0, ID3D11Buffer* cb1)
{
    ComPtr<ID3D11VertexShader> v;
    ComPtr<ID3D11PixelShader> p;
    if (FAILED(g.dev->CreateVertexShader(vs.data(), vs.size(), nullptr, &v)) ||
        FAILED(g.dev->CreatePixelShader(ps, psBytes, nullptr, &p)))
        return {};
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> rt, st;
    ComPtr<ID3D11RenderTargetView> rtv;
    g.dev->CreateTexture2D(&d, nullptr, &rt);
    g.dev->CreateRenderTargetView(rt.Get(), nullptr, &rtv);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    g.dev->CreateTexture2D(&d, nullptr, &st);
    g.ctx->ClearState();
    g.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g.ctx->VSSetShader(v.Get(), nullptr, 0);
    g.ctx->PSSetShader(p.Get(), nullptr, 0);
    ID3D11Buffer* cbs[2] = { cb0, cb1 };
    g.ctx->VSSetConstantBuffers(0, 2, cbs);
    g.ctx->PSSetConstantBuffers(0, 2, cbs);
    g.ctx->PSSetShaderResources(0, static_cast<UINT>(srvs.size()), srvs.data());
    ID3D11SamplerState* ss[8] = { samp, samp, samp, samp, samp, samp, samp, samp };
    g.ctx->PSSetSamplers(0, 8, ss);
    D3D11_VIEWPORT vp{ 0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1 };
    g.ctx->RSSetViewports(1, &vp);
    ID3D11RenderTargetView* r = rtv.Get();
    g.ctx->OMSetRenderTargets(1, &r, nullptr);
    g.ctx->Draw(4, 0);
    g.ctx->CopyResource(st.Get(), rt.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    std::vector<float> out(w * h * 4);
    if (SUCCEEDED(g.ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m)))
    {
        for (UINT y = 0; y < h; ++y)
            std::memcpy(out.data() + y * w * 4, static_cast<char*>(m.pData) + y * m.RowPitch, w * 16);
        g.ctx->Unmap(st.Get(), 0);
    }
    return out;
}

bool BitEqual(const std::vector<float>& a, const std::vector<float>& b, size_t* bad = nullptr)
{
    if (a.size() != b.size() || a.empty())
        return false;
    size_t n = 0;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::memcmp(&a[i], &b[i], 4) != 0 && !(std::isnan(a[i]) && std::isnan(b[i])))
            ++n;
    if (bad)
        *bad = n;
    return n == 0;
}

// Game-like constants: c7 edge, c8 (n, f), c9 far, c10 near, c12 edge scale, c66 / c67 blend.
struct Cb
{
    float c[72][4]{};
};
Cb GameCb(float w, float h)
{
    Cb cb{};
    auto set = [&](int r, float x, float y, float z, float ww) {
        cb.c[r][0] = x; cb.c[r][1] = y; cb.c[r][2] = z; cb.c[r][3] = ww;
    };
    set(7, 0.55f, 3.0f, 0.4f, 0.0f);
    set(8, 0.2f, 2000.0f, 0.0f, 0.0f);
    set(9, 12.0f, 90.0f, 0.6f, 0.0f);
    set(10, 1.8f, 0.0f, 0.6f, 0.0f);
    set(12, w, h, 1.0f / w, 1.0f / h); // VS: gVC_ScreenSize; PS: the edge-term scale
    set(66, -3.0f, -1.5f, -0.75f, 0.0f);
    set(67, 1.0f, 1.0f, 1.0f, 1.0f);
    return cb;
}

float Rand(std::mt19937& r, float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(r); }

// Depth texels spanning the near band, the focus zone, the far band and the sky (zr * f = distance).
std::vector<float> Depths(std::mt19937& r, UINT n, float c8x, float c8y)
{
    std::vector<float> d(n);
    for (UINT i = 0; i < n; ++i)
    {
        const float dist = std::exp(Rand(r, std::log(0.3f), std::log(3000.0f)));
        // invert dist = f*n / (d (n - f) + f)
        float v = (c8y * c8x / dist - c8y) / (c8x - c8y);
        if (i % 17 == 0)
            v = 1.0f;
        d[i] = std::clamp(v, 0.0f, 1.0f);
    }
    return d;
}

std::vector<float> RandRgba(std::mt19937& r, UINT n, float alo = 0.0f, float ahi = 1.0f)
{
    std::vector<float> v(n * 4);
    for (UINT i = 0; i < n; ++i)
    {
        v[i * 4 + 0] = Rand(r, 0, 4);
        v[i * 4 + 1] = Rand(r, 0, 4);
        v[i * 4 + 2] = Rand(r, 0, 4);
        v[i * 4 + 3] = Rand(r, alo, ahi);
    }
    return v;
}

void RunGpu(Gpu& g)
{
    const std::string tag = std::string("[") + g.name + "] ";
    const UINT W = 64, H = 48, N = W * H;
    std::mt19937 rng(1234);
    const Cb cb = GameCb(static_cast<float>(W), static_cast<float>(H));
    auto cb0 = MakeCb(g, &cb, sizeof(cb));
    const auto vsComposite = ReadFile("FRPG_Fil_Dof.vpo");
    const auto psComposite = ReadFile("FRPG_Fil_Dof.fpo");
    const auto vsNear = ReadFile("FRPG_Fil_Dof_NearRate.vpo");
    const auto psNear = ReadFile("FRPG_Fil_Dof_NearRate.fpo");
    if (vsComposite.empty() || psComposite.empty() || vsNear.empty() || psNear.empty())
    {
        Check(false, tag + "shipped programs found in " DOF_TEST_SHADER_DIR);
        return;
    }
    Tex t0 = MakeTex(g, W, H, 4, RandRgba(rng, N)), t1 = MakeTex(g, W, H, 4, RandRgba(rng, N)),
        t2 = MakeTex(g, W, H, 4, RandRgba(rng, N)), t3 = MakeTex(g, W, H, 4, RandRgba(rng, N)),
        t4 = MakeTex(g, W, H, 4, RandRgba(rng, N, 0.0f, 0.7f));
    Tex depth = MakeTex(g, W, H, 1, Depths(rng, N, cb.c[8][0], cb.c[8][1]));
    // Point and linear sampling for the bit-exact checks; point for the model checks.
    std::vector<ID3D11ShaderResourceView*> srvC = { t0.srv.Get(), t1.srv.Get(), t2.srv.Get(), t3.srv.Get(), t4.srv.Get(),
                                                    depth.srv.Get() };
    std::vector<ID3D11ShaderResourceView*> srvN = { nullptr, depth.srv.Get() };

    // ---- 2. neutral composite / NearRate vs shipped
    dofmodel::Settings neutral;
    const dofmodel::GpuParams pn = dofmodel::Pack(neutral, 1.0f, 1.0f);
    auto cbn = MakeCb(g, &pn, sizeof(pn));
    for (ID3D11SamplerState* s : { g.point.Get(), g.linear.Get() })
    {
        const char* sn = s == g.point.Get() ? "point" : "linear";
        size_t bad = 0;
        auto a = Draw(g, vsComposite, psComposite.data(), psComposite.size(), W, H, srvC, s, cb0.Get(), nullptr);
        auto b = Draw(g, vsComposite, g_dofCompositePS, sizeof(g_dofCompositePS), W, H, srvC, s, cb0.Get(), cbn.Get());
        Check(BitEqual(a, b, &bad), tag + "composite substitute, neutral params, bit-exact vs FRPG_Fil_Dof (" + sn +
                                        ", " + std::to_string(N) + " px, mismatching floats " + std::to_string(bad) + ")");
        a = Draw(g, vsNear, psNear.data(), psNear.size(), W, H, srvN, s, cb0.Get(), nullptr);
        b = Draw(g, vsNear, g_dofNearRatePS, sizeof(g_dofNearRatePS), W, H, srvN, s, cb0.Get(), cbn.Get());
        Check(BitEqual(a, b, &bad), tag + "nearRate substitute, neutral params, bit-exact vs FRPG_Fil_Dof_NearRate (" +
                                        sn + ", mismatching floats " + std::to_string(bad) + ")");
    }

    // ---- 3. slider sets vs the CPU model (point sampling: every tap is one texel)
    struct Set
    {
        const char* name;
        dofmodel::Settings s;
        float focus;
    };
    std::vector<Set> sets;
    {
        dofmodel::Settings s;
        s.strength = 2.0f; sets.push_back({ "Strength 2", s, 0 });
        s = {}; s.nearStrength = 0.0f; s.farStrength = 1.7f; sets.push_back({ "Near 0 / Far 1.7", s, 0 });
        s = {}; s.focusScale = 2.5f; s.focusOffset = -4.0f; sets.push_back({ "FocusDistance x2.5 -4 m", s, 0 });
        s = {}; s.transitionScale = 0.3f; sets.push_back({ "TransitionScale 0.3", s, 0 });
        s = {}; s.maxBlur = 0.4f; s.strength = 3.0f; sets.push_back({ "MaxBlur 0.4 + Strength 3", s, 0 });
        s = {}; s.autofocus = true; sets.push_back({ "Autofocus F = 6.5 m", s, 6.5f });
        s = {}; s.autofocus = true; s.focusOffset = 3.0f; s.transitionScale = 2.0f; s.afNearRatio = 0.25f;
        sets.push_back({ "Autofocus F = 40 m, +3 m, transition x2, near ratio 0.25", s, 40.0f });
    }
    // focus texture (autofocus state)
    for (const Set& st : sets)
    {
        const dofmodel::GpuParams p = dofmodel::Pack(st.s, 1.0f, 1.0f);
        auto cbp = MakeCb(g, &p, sizeof(p));
        Tex focus = MakeTex(g, 1, 1, 4, { st.focus, st.focus, 1024.0f, 1.0f });
        std::vector<ID3D11ShaderResourceView*> sc = srvC;
        sc.resize(8, nullptr);
        sc[7] = focus.srv.Get();
        std::vector<ID3D11ShaderResourceView*> sn = srvN;
        sn.resize(8, nullptr);
        sn[7] = focus.srv.Get();
        auto out = Draw(g, vsComposite, g_dofCompositePS, sizeof(g_dofCompositePS), W, H, sc, g.point.Get(), cb0.Get(), cbp.Get());
        auto outN = Draw(g, vsNear, g_dofNearRatePS, sizeof(g_dofNearRatePS), W, H, sn, g.point.Get(), cb0.Get(), cbp.Get());
        const dofmodel::Band fb = dofmodel::Far(p, { cb.c[9][0], cb.c[9][1], cb.c[9][2] }, st.focus);
        const dofmodel::Band nb = dofmodel::Near(p, { cb.c[10][0], cb.c[10][1], cb.c[10][2] }, st.focus);
        double maxErr = 0.0, maxErrN = 0.0;
        for (UINT y = 0; y < H; ++y)
            for (UINT x = 0; x < W; ++x)
            {
                const UINT i = y * W + x;
                const float u = (x + 0.5f) / W, v = (y + 0.5f) / H;
                const float d = depth.data[i];
                float farR = dofmodel::FarRate(d, cb.c[8][0], cb.c[8][1], fb);
                const float ex = (u - 0.5f) * cb.c[12][0], ey = (v - 0.5f) * cb.c[12][1];
                const float edge = dofmodel::Saturate((std::sqrt(ex * ex + ey * ey) - cb.c[7][0]) * cb.c[7][1]);
                farR = edge * cb.c[7][2] + farR;
                float r = std::max(t4.data[i * 4 + 3], farR);
                r = std::min(r, p.maxBlur);
                float w4[4];
                for (int k = 0; k < 4; ++k)
                    w4[k] = dofmodel::Saturate(r * cb.c[66][k] + cb.c[67][k]);
                const float wy = w4[1] - w4[0], wz = w4[2] - w4[1], ww = w4[3] - w4[2];
                for (int c = 0; c < 4; ++c)
                {
                    const float o = t0.data[i * 4 + c] * w4[0] + t1.data[i * 4 + c] * wy + t2.data[i * 4 + c] * wz +
                                    t3.data[i * 4 + c] * ww;
                    maxErr = std::max(maxErr, std::abs(static_cast<double>(o) - out[i * 4 + c]));
                }
                const float nr = dofmodel::NearRate(d, cb.c[8][0], cb.c[8][1], nb);
                maxErrN = std::max(maxErrN, std::abs(static_cast<double>(nr) - outN[i * 4 + 3]));
            }
        char buf[256];
        std::snprintf(buf, sizeof(buf), "%s: far [%.3g,%.3g] x%.3g, near [%.3g,%.3g] x%.3g; max |GPU - model| "
                      "composite %.2e, nearRate %.2e", st.name, fb.b, fb.e, fb.m, nb.b, nb.e, nb.m, maxErr, maxErrN);
        Check(maxErr < 2e-4 && maxErrN < 2e-5, tag + buf);
    }

    // ---- 2b / 4. blur passes
    struct BlurProg
    {
        const char* name;
        const char* file;
        const BYTE* sub;
        size_t subBytes;
        bool nearMax;
    };
    const BlurProg progs[] = {
        { "unfocus3x3", "FRPG_Fil_Dof_Unfocus3x3", g_dofUnfocusPS, sizeof(g_dofUnfocusPS), false },
        { "blurUpSample", "FRPG_Fil_Dof_BlurUpSample", g_dofBlurUpPS, sizeof(g_dofBlurUpPS), false },
        { "unfocusNear3x3", "FRPG_Fil_Dof_UnfocusNearRate3x3", g_dofNearMaxPS, sizeof(g_dofNearMaxPS), true },
    };
    const UINT BW = 96, BH = 64, BN = BW * BH;
    const Cb bcb = GameCb(static_cast<float>(BW), static_cast<float>(BH));
    auto bcb0 = MakeCb(g, &bcb, sizeof(bcb));
    Tex src = MakeTex(g, BW, BH, 4, RandRgba(rng, BN));
    float kx = 0, ky = 0;
    dofmodel::Settings m1;
    m1.mode = 1;
    dofmodel::BlurScale(m1, 2560.0f, 1440.0f, kx, ky);
    const dofmodel::GpuParams pw = dofmodel::Pack(m1, kx, ky);
    auto cbw = MakeCb(g, &pw, sizeof(pw));
    for (const BlurProg& bp : progs)
    {
        const auto vs = ReadFile(std::string(bp.file) + ".vpo");
        const auto ps = ReadFile(std::string(bp.file) + ".fpo");
        size_t bad = 0;
        auto a = Draw(g, vs, ps.data(), ps.size(), BW, BH, { src.srv.Get() }, g.linear.Get(), bcb0.Get(), nullptr);
        auto b = Draw(g, vs, bp.sub, bp.subBytes, BW, BH, { src.srv.Get() }, g.linear.Get(), bcb0.Get(), cbn.Get());
        Check(BitEqual(a, b, &bad), tag + bp.name + " substitute, widen off, bit-exact vs shipped (linear, mismatching "
                                    "floats " + std::to_string(bad) + ")");
        // flat field stays flat
        std::vector<float> flat(BN * 4);
        for (UINT i = 0; i < BN; ++i)
        {
            flat[i * 4 + 0] = 0.3f; flat[i * 4 + 1] = 0.6f; flat[i * 4 + 2] = 0.9f; flat[i * 4 + 3] = 0.5f;
        }
        Tex ft = MakeTex(g, BW, BH, 4, flat);
        auto f = Draw(g, vs, bp.sub, bp.subBytes, BW, BH, { ft.srv.Get() }, g.linear.Get(), bcb0.Get(), cbw.Get());
        double ferr = 0.0;
        for (UINT i = 0; i < BN; ++i)
            for (int c = bp.nearMax ? 3 : 0; c < 4; ++c)
                ferr = std::max(ferr, std::abs(static_cast<double>(f[i * 4 + c]) - flat[i * 4 + c]));
        char buf[200];
        std::snprintf(buf, sizeof(buf), "%s widened (k %.3g x %.3g): flat field kept, max error %.2e", bp.name, kx, ky, ferr);
        Check(ferr < 1e-5, tag + buf);
        // impulse: width ratio along x and y (kinds 0/1 blend: spread of the response; kind 2: dilation reach)
        std::vector<float> imp(BN * 4, 0.0f);
        for (UINT i = 0; i < BN; ++i)
            imp[i * 4 + 3] = bp.nearMax ? 0.0f : 0.5f;
        const UINT cx = BW / 2, cy = BH / 2;
        for (int c = 0; c < 4; ++c)
            imp[(cy * BW + cx) * 4 + c] = 1.0f;
        if (!bp.nearMax)
            imp[(cy * BW + cx) * 4 + 3] = 0.5f;
        Tex it = MakeTex(g, BW, BH, 4, imp);
        auto r0 = Draw(g, vs, ps.data(), ps.size(), BW, BH, { it.srv.Get() }, g.linear.Get(), bcb0.Get(), nullptr);
        auto r1 = Draw(g, vs, bp.sub, bp.subBytes, BW, BH, { it.srv.Get() }, g.linear.Get(), bcb0.Get(), cbw.Get());
        auto spread = [&](const std::vector<float>& r, int axis) {
            const int ch = bp.nearMax ? 3 : 0;
            double sw = 0.0, m2 = 0.0, reach = 0.0;
            for (UINT y = 0; y < BH; ++y)
                for (UINT x = 0; x < BW; ++x)
                {
                    const double v = r[(y * BW + x) * 4 + ch];
                    const double dd = axis == 0 ? (x + 0.5) - (cx + 0.5) : (y + 0.5) - (cy + 0.5);
                    sw += v;
                    m2 += v * dd * dd;
                    if (v > 1e-6)
                        reach = std::max(reach, std::abs(dd));
                }
            return bp.nearMax ? reach : std::sqrt(m2 / std::max(sw, 1e-20));
        };
        bool okSpread;
        if (bp.nearMax)
        {
            // dilation reach: the taps move to k x offset and each covers one PTDE texel (k wide), so the support
            // is between k x vanilla reach and k x (vanilla reach + 1) - PTDE's own bilinear footprint, in DSR texels
            const double ax = spread(r0, 0), bx = spread(r1, 0), ay = spread(r0, 1), by = spread(r1, 1);
            std::snprintf(buf, sizeof(buf), "%s widened: impulse reach x %.1f -> %.1f texels (k %.2f), y %.1f -> %.1f "
                          "(k %.2f), within [k r, k (r + 1)]", bp.name, ax, bx, kx, ay, by, ky);
            okSpread = bx >= kx * ax - 1e-6 && bx <= kx * (ax + 1) && by >= ky * ay - 1e-6 && by <= ky * (ay + 1);
        }
        else
        {
            const double rx = spread(r1, 0) / spread(r0, 0), ry = spread(r1, 1) / spread(r0, 1);
            std::snprintf(buf, sizeof(buf), "%s widened: impulse std-dev ratio x %.2f (k %.2f), y %.2f (k %.2f)",
                          bp.name, rx, kx, ry, ky);
            okSpread = rx > 0.75 * kx && rx < 1.6 * kx && ry > 0.75 * ky && ry < 1.6 * ky;
        }
        Check(okSpread, tag + buf);
        if (!bp.nearMax) // kinds 0 / 1 share the rejection rule (tap CoC < centre CoC -> weight 0); kind 2 is a max
        {
            // CoC rule: left half colour A alpha 1, right half colour B alpha 0. A probe pixel left of the edge
            // reaches the right half only through the right-hand tap, whose alpha (< 1) rejects it -> stays A.
            // The probe sits inside the widened reach: 3.5 texels for Unfocus (k x 1 + box), 1.5 for BlurUpSample
            // (k x 0.5 + box).
            std::vector<float> e(BN * 4);
            for (UINT y = 0; y < BH; ++y)
                for (UINT x = 0; x < BW; ++x)
                {
                    float* p = &e[(y * BW + x) * 4];
                    const bool left = x < BW / 2;
                    p[0] = left ? 1.0f : 0.0f; p[1] = left ? 0.0f : 1.0f; p[2] = 0.25f; p[3] = left ? 1.0f : 0.0f;
                }
            Tex et = MakeTex(g, BW, BH, 4, e);
            auto er = Draw(g, vs, bp.sub, bp.subBytes, BW, BH, { et.srv.Get() }, g.linear.Get(), bcb0.Get(), cbw.Get());
            const UINT px = BW / 2 - (bp.sub == g_dofUnfocusPS ? 4 : 2), py = BH / 2;
            const float* o = &er[(py * BW + px) * 4];
            for (UINT i = 0; i < BN; ++i)
                e[i * 4 + 3] = 1.0f; // same image, all alpha equal: the tap is accepted -> mixes
            Tex et2 = MakeTex(g, BW, BH, 4, e);
            auto er2 = Draw(g, vs, bp.sub, bp.subBytes, BW, BH, { et2.srv.Get() }, g.linear.Get(), bcb0.Get(), cbw.Get());
            const float* o2 = &er2[(py * BW + px) * 4];
            std::snprintf(buf, sizeof(buf), "%s widened: CoC rule keeps a lower-CoC neighbour out (rgb %.4f %.4f; "
                          "with equal CoC it mixes: %.4f %.4f)", bp.name, o[0], o[1], o2[0], o2[1]);
            Check(std::abs(o[0] - 1.0f) < 1e-5f && std::abs(o[1]) < 1e-5f && o2[1] > 0.01f, tag + buf);
        }
    }

    // ---- 5. autofocus CS
    {
        ComPtr<ID3D11ComputeShader> cs;
        Check(SUCCEEDED(g.dev->CreateComputeShader(g_dofAutofocusCS, sizeof(g_dofAutofocusCS), nullptr, &cs)),
              tag + "autofocus CS created");
        const UINT DW = 320, DH = 180;
        auto depthFor = [&](float dist) {
            return std::clamp((cb.c[8][1] * cb.c[8][0] / dist - cb.c[8][1]) / (cb.c[8][0] - cb.c[8][1]), 0.0f, 1.0f);
        };
        D3D11_TEXTURE2D_DESC d{};
        d.Width = d.Height = 1;
        d.MipLevels = d.ArraySize = 1;
        d.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> state, stage;
        ComPtr<ID3D11UnorderedAccessView> uav;
        const float zero[4]{};
        D3D11_SUBRESOURCE_DATA init{ zero, 16, 0 };
        g.dev->CreateTexture2D(&d, &init, &state);
        g.dev->CreateUnorderedAccessView(state.Get(), nullptr, &uav);
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        g.dev->CreateTexture2D(&d, nullptr, &stage);
        auto run = [&](const Tex& dt, const dofmodel::AfParams& p) {
            auto cbp = MakeCb(g, &p, sizeof(p));
            g.ctx->ClearState();
            ID3D11Buffer* cbs[2] = { cb0.Get(), cbp.Get() };
            ID3D11ShaderResourceView* s = dt.srv.Get();
            ID3D11UnorderedAccessView* u = uav.Get();
            g.ctx->CSSetShader(cs.Get(), nullptr, 0);
            g.ctx->CSSetConstantBuffers(0, 2, cbs);
            g.ctx->CSSetShaderResources(0, 1, &s);
            g.ctx->CSSetUnorderedAccessViews(0, 1, &u, nullptr);
            g.ctx->Dispatch(1, 1, 1);
            g.ctx->CopyResource(stage.Get(), state.Get());
            D3D11_MAPPED_SUBRESOURCE m{};
            float v[4]{};
            if (SUCCEEDED(g.ctx->Map(stage.Get(), 0, D3D11_MAP_READ, 0, &m)))
            {
                std::memcpy(v, m.pData, 16);
                g.ctx->Unmap(stage.Get(), 0);
            }
            return std::array<float, 4>{ v[0], v[1], v[2], v[3] };
        };
        // left half of the region at 4 m, right half at 20 m, sky elsewhere: harmonic mean 2/(1/4+1/20) = 6.667
        std::vector<float> dd(DW * DH, 1.0f);
        for (UINT y = 0; y < DH; ++y)
            for (UINT x = 0; x < DW; ++x)
                if (std::abs(static_cast<int>(y) - static_cast<int>(DH / 2)) < 40 &&
                    std::abs(static_cast<int>(x) - static_cast<int>(DW / 2)) < 40)
                    dd[y * DW + x] = depthFor(x < DW / 2 ? 4.0f : 20.0f);
        Tex two = MakeTex(g, DW, DH, 1, dd);
        dofmodel::AfParams p{ 1.0f / 60.0f, 4.0f, 0.2f, 1.0f, 500.0f, 1.0f, 0, 0 };
        auto v = run(two, p);
        const float hm = 2.0f / (1.0f / 4.0f + 1.0f / 20.0f);
        char buf[200];
        std::snprintf(buf, sizeof(buf), "autofocus target = harmonic mean %.4f (expect %.4f), reset -> focus %.4f, "
                      "samples %.0f", v[1], hm, v[0], v[2]);
        Check(std::abs(v[1] - hm) < 2e-3f * hm && v[0] == v[1] && v[2] == 1024.0f && v[3] == 1.0f, tag + buf);
        // smoothing toward a plane at 30 m over 120 frames, against the CPU model
        std::vector<float> plane(DW * DH, depthFor(30.0f));
        Tex pl = MakeTex(g, DW, DH, 1, plane);
        p.reset = 0.0f;
        float model = v[0];
        double maxRel = 0.0;
        const float target30 = 1.0f / (1.0f / dofmodel::Distance(depthFor(30.0f), cb.c[8][0], cb.c[8][1]));
        for (int i = 0; i < 120; ++i)
        {
            p.dt = (i % 3 == 0) ? 1.0f / 30.0f : 1.0f / 60.0f;
            v = run(pl, p);
            model = dofmodel::Smooth(model, true, target30, p.speed, p.dt);
            maxRel = std::max(maxRel, std::abs(static_cast<double>(v[0]) - model) / model);
        }
        std::snprintf(buf, sizeof(buf), "autofocus smoothing (speed 4/s, mixed dt) vs CPU model over 120 frames: "
                      "max rel error %.2e, final %.3f m (target %.3f)", maxRel, v[0], target30);
        Check(maxRel < 1e-4, tag + buf);
        // sky only -> AutofocusMax; clamps
        Tex sky = MakeTex(g, DW, DH, 1, std::vector<float>(DW * DH, 1.0f));
        p.reset = 1.0f;
        p.maxF = 250.0f;
        v = run(sky, p);
        Check(v[1] == 250.0f && v[2] == 0.0f, tag + "autofocus: sky only -> target = AutofocusMax (" + std::to_string(v[1]) + ")");
        std::vector<float> nearPlane(DW * DH, depthFor(0.5f));
        Tex np = MakeTex(g, DW, DH, 1, nearPlane);
        p.minF = 2.0f;
        v = run(np, p);
        Check(v[1] == 2.0f, tag + "autofocus: 0.5 m wall -> clamped to AutofocusMin 2 (" + std::to_string(v[1]) + ")");
        p.reset = 0.0f;
        p.speed = 0.0f;
        v = run(pl, p);
        Check(std::abs(v[0] - target30) < 1e-3f * target30, tag + "autofocus: speed 0 = instant (" + std::to_string(v[0]) + ")");
    }
}
} // namespace

int main()
{
    // ---- 1. neutral settings bind nothing; identity bands
    {
        dofmodel::Settings s;
        const dofmodel::Activity a = dofmodel::Active(s);
        Check(!a.params && !a.blur && !a.autofocus, "Mode=0 + neutral sliders + Autofocus=0: nothing substituted");
        auto one = [&](const char* what, auto mod, bool params, bool blur) {
            dofmodel::Settings t;
            mod(t);
            const dofmodel::Activity b = dofmodel::Active(t);
            Check(b.params == params && b.blur == blur, std::string(what) + " activates exactly its substitute");
        };
        one("Mode=1", [](auto& t) { t.mode = 1; }, false, true);
        one("Radius 1.5", [](auto& t) { t.radius = 1.5f; }, false, true);
        one("Strength 0.5", [](auto& t) { t.strength = 0.5f; }, true, false);
        one("FocusDistanceOffset 3", [](auto& t) { t.focusOffset = 3.0f; }, true, false);
        one("MaxBlur 0.8", [](auto& t) { t.maxBlur = 0.8f; }, true, false);
        one("Autofocus", [](auto& t) { t.autofocus = true; }, true, false);
        one("RefWidth 1280 with Mode=0", [](auto& t) { t.refWidth = 1280.0f; }, false, false);
        const dofmodel::GpuParams p = dofmodel::Pack(s, 1.0f, 1.0f);
        std::mt19937 r(7);
        bool exact = true;
        for (int i = 0; i < 100000 && exact; ++i)
        {
            const dofmodel::Band in{ Rand(r, 0, 800), Rand(r, 0, 4000), Rand(r, 0, 1) };
            const dofmodel::Band f = dofmodel::Far(p, in, 0.0f), n = dofmodel::Near(p, in, 0.0f);
            exact = std::memcmp(&f, &in, sizeof(in)) == 0 && std::memcmp(&n, &in, sizeof(in)) == 0;
        }
        Check(exact, "neutral params: model bands are the identity, bit for bit (100000 random bands)");
        float kx, ky;
        dofmodel::Settings m;
        m.mode = 1;
        dofmodel::BlurScale(m, 2560.0f, 1440.0f, kx, ky);
        Check(kx == 2.5f && ky == 2.0f, "Mode=1 at 2560x1440 vs 1024x720: spread 2.5 x 2.0");
        dofmodel::BlurScale(m, 1920.0f, 1080.0f, kx, ky);
        Check(kx == 1.875f && ky == 1.5f, "Mode=1 at 1920x1080: spread 1.875 x 1.5");
    }
    Gpu hw, warp;
    if (MakeGpu(hw, D3D_DRIVER_TYPE_HARDWARE, "hardware"))
        RunGpu(hw);
    else
        Check(false, "hardware device");
    if (MakeGpu(warp, D3D_DRIVER_TYPE_WARP, "WARP"))
        RunGpu(warp);
    else
        Check(false, "WARP device");
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
