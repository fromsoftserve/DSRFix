// Offline test of the CAS lane (branch taa-cas): cas_test [warp]   (exit 0 = pass)
//
// A. src/cas.cpp (post-tonemap pass, the module itself, unmodified):
//    - Sharpness 0: cas::Apply returns false, issues no work (pipeline statistics: 0 vertices / 0 PS invocations),
//      the target is byte-identical.
//    - (0, 1], Ramp 0 / 1, BGRA8_UNORM (the game's target, gamma-2.0 path; RGBA8_UNORM_SRGB: unsupported, skipped), on
//      noise / edges / gradient / a photo-like image: output = an independent CPU transcription of ffx_cas.h's
//      default no-scaling path (APrx* bit tricks included) within 1 LSB; alpha passes through exactly.
//    - the context state the game had (RTV, viewport, PS, PS t0, b0) is put back.
//    - the live path: dsr_taa.ini in a scratch root, absent -> default, Sharpness=0 -> no pass, 0.75 -> pass,
//      through cas::OnPresent (write-time check every 15 presents) and cas::AfterColAdj.
//    - GPU ms (timestamps, copy + draw) at 1920x1080 and 2560x1440.
#include "cas.h"
#include "cas/generated/g_casVS.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#pragma comment(lib, "d3dcompiler.lib")

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace
{
int g_fail = 0;
bool g_debug = false; // CAS_DEBUG set: dump reference mismatches
void Check(bool ok, const std::string& what)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok)
        ++g_fail;
}
void LogSink(const std::string& s) { std::printf("  log: %s\n", s.c_str()); }

uint32_t U(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
float F(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
// ffx_a.h approximations (lines 1455-1457).
float PrxLoSqrt(float a) { return F((U(a) >> 1) + 0x1fbc4639u); }
float PrxLoRcp(float a) { return F(0x7ef07ebbu - U(a)); }
float PrxMedRcp(float a) { const float b = F(0x7ef19fffu - U(a)); return b * (-b * a + 2.0f); }
float Sat(float x) { return std::min(1.0f, std::max(0.0f, x)); }

struct Rgb { float c[3]; };

// ffx_cas.h CasFilter, noScaling, no CAS_BETTER_DIAGONALS / CAS_SLOW / CAS_GO_SLOWER (green weights for all).
Rgb CasRef(const std::vector<Rgb>& img, int w, int h, int x, int y, float peak)
{
    auto at = [&](int px, int py) {
        px = std::clamp(px, 0, w - 1);
        py = std::clamp(py, 0, h - 1);
        return img[static_cast<size_t>(py) * w + px];
    };
    const Rgb b = at(x, y - 1), d = at(x - 1, y), e = at(x, y), f = at(x + 1, y), hh = at(x, y + 1);
    float amp[3];
    for (int k = 0; k < 3; ++k)
    {
        const float mn = std::min(std::min(std::min(d.c[k], std::min(e.c[k], f.c[k])), b.c[k]), hh.c[k]);
        const float mx = std::max(std::max(std::max(d.c[k], std::max(e.c[k], f.c[k])), b.c[k]), hh.c[k]);
        amp[k] = PrxLoSqrt(Sat(std::min(mn, 1.0f - mx) * PrxLoRcp(mx)));
    }
    const float wG = amp[1] * peak;
    const float rcpW = PrxMedRcp(1.0f + 4.0f * wG);
    Rgb o;
    for (int k = 0; k < 3; ++k)
        o.c[k] = Sat((b.c[k] * wG + d.c[k] * wG + f.c[k] * wG + hh.c[k] * wG + e.c[k]) * rcpW);
    return o;
}

float SrgbToLinear(float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }
float LinearToSrgb(float v) { return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f; }
uint8_t ToUnorm(float v) { return static_cast<uint8_t>(std::lround(Sat(v) * 255.0f)); }

uint32_t g_seed = 12345;
uint32_t Rand() { g_seed = g_seed * 1664525u + 1013904223u; return g_seed >> 8; }
float Rand01() { return static_cast<float>(Rand() & 0xFFFF) / 65535.0f; }

// RGBA8 test images (display-encoded values), w x h.
std::vector<uint8_t> MakeImage(int kind, int w, int h)
{
    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            float r, g, b;
            switch (kind)
            {
            case 0: r = Rand01(); g = Rand01(); b = Rand01(); break; // noise
            case 1: { const float v = (((x / 7) ^ (y / 5)) & 1) ? 0.9f : 0.1f; r = v; g = v * 0.8f; b = 1.0f - v; break; } // edges
            case 2: r = x / float(w - 1); g = y / float(h - 1); b = 0.5f; break; // gradient
            default: // photo-like: smooth shading + an edge + mild noise
            {
                const float s = 0.5f + 0.25f * std::sin(x * 0.07f) * std::cos(y * 0.05f);
                const float edge = (x + y / 2) % 64 < 32 ? 0.15f : 0.0f;
                const float n = (Rand01() - 0.5f) * 0.06f;
                r = s + edge + n; g = s * 0.9f + n; b = s * 0.7f - edge + n;
            }
            }
            uint8_t* p = &px[(static_cast<size_t>(y) * w + x) * 4];
            p[0] = ToUnorm(r); p[1] = ToUnorm(g); p[2] = ToUnorm(b); p[3] = static_cast<uint8_t>(Rand() & 0xFF);
        }
    return px;
}

struct Gpu
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
};

bool CreateDevice(bool warp, Gpu& g)
{
    const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    return SUCCEEDED(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, fl,
        2, D3D11_SDK_VERSION, &g.device, nullptr, &g.ctx));
}

ComPtr<ID3D11Texture2D> MakeTarget(Gpu& g, int w, int h, DXGI_FORMAT fmt, const void* data, UINT pitch)
{
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = fmt; d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{ data, pitch, 0 };
    ComPtr<ID3D11Texture2D> t;
    g.device->CreateTexture2D(&d, data ? &init : nullptr, &t);
    return t;
}

std::vector<uint8_t> Readback(Gpu& g, ID3D11Texture2D* tex, UINT bpp)
{
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> st;
    g.device->CreateTexture2D(&d, nullptr, &st);
    g.ctx->CopyResource(st.Get(), tex);
    D3D11_MAPPED_SUBRESOURCE m{};
    std::vector<uint8_t> out(static_cast<size_t>(d.Width) * d.Height * bpp);
    if (SUCCEEDED(g.ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m)))
    {
        for (UINT y = 0; y < d.Height; ++y)
            std::memcpy(&out[static_cast<size_t>(y) * d.Width * bpp], static_cast<uint8_t*>(m.pData) + y * m.RowPitch,
                d.Width * bpp);
        g.ctx->Unmap(st.Get(), 0);
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------- A
void TestModuleImage(Gpu& g, int kind, DXGI_FORMAT fmt, float slider, int ramp)
{
    const int w = 97, h = 61; // odd sizes: edge clamping on every side
    std::vector<uint8_t> rgba = MakeImage(kind, w, h);
    const bool bgra = fmt == DXGI_FORMAT_B8G8R8A8_UNORM;
    const bool srgb = fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    std::vector<uint8_t> stored = rgba;
    if (bgra)
        for (size_t i = 0; i < stored.size(); i += 4)
            std::swap(stored[i], stored[i + 2]);
    ComPtr<ID3D11Texture2D> tex = MakeTarget(g, w, h, fmt, stored.data(), w * 4);
    ComPtr<ID3D11RenderTargetView> rtv;
    g.device->CreateRenderTargetView(tex.Get(), nullptr, &rtv);

    ComPtr<ID3D11Query> stats;
    D3D11_QUERY_DESC qd{ D3D11_QUERY_PIPELINE_STATISTICS, 0 };
    g.device->CreateQuery(&qd, &stats);
    const uint64_t before = cas::PassCount();
    g.ctx->Begin(stats.Get());
    const bool ran = cas::Apply(g.ctx.Get(), rtv.Get(), slider, ramp);
    g.ctx->End(stats.Get());
    D3D11_QUERY_DATA_PIPELINE_STATISTICS ps{};
    while (g.ctx->GetData(stats.Get(), &ps, sizeof(ps), 0) == S_FALSE) {}
    const std::vector<uint8_t> out = Readback(g, tex.Get(), 4);

    char name[160];
    std::snprintf(name, sizeof(name), "module image %d %s s=%.3f ramp %d", kind,
        bgra ? "BGRA8_UNORM" : srgb ? "RGBA8_SRGB" : "?", slider, ramp);
    if (srgb)
    {
        Check(!ran && cas::PassCount() == before && ps.PSInvocations == 0 && out == stored,
            std::string(name) + ": _SRGB view not supported -> skipped, target byte-identical");
        return;
    }
    if (slider <= 0.0f)
    {
        Check(!ran && cas::PassCount() == before && ps.IAVertices == 0 && ps.PSInvocations == 0 && out == stored,
            std::string(name) + ": skipped (no work, target byte-identical)");
        return;
    }
    Check(ran && cas::PassCount() == before + 1 && ps.IAVertices == 3, std::string(name) + ": one draw");
    // CPU reference.
    std::vector<Rgb> in(static_cast<size_t>(w) * h);
    for (size_t i = 0; i < in.size(); ++i)
        for (int k = 0; k < 3; ++k)
        {
            const float v = rgba[i * 4 + k] / 255.0f;
            in[i].c[k] = srgb ? SrgbToLinear(v) : v * v; // CasInput: gamma 2.0 for UNORM
        }
    const float peak = cas::LobePeak(slider, ramp);
    int maxDiff = 0, alphaBad = 0, changed = 0, linBad = 0;
    float maxLin = 0.0f;
    long long sum = 0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            const Rgb r = CasRef(in, w, h, x, y, peak);
            const size_t i = static_cast<size_t>(y) * w + x;
            for (int k = 0; k < 3; ++k)
            {
                const uint8_t ref = ToUnorm(srgb ? LinearToSrgb(r.c[k]) : std::sqrt(r.c[k]));
                const uint8_t got = out[i * 4 + (bgra ? 2 - k : k)];
                const int dlt = std::abs(int(ref) - int(got));
                if (dlt > 1 && g_debug)
                {
                    std::printf("  dbg (%d,%d) k%d ref %d got %d in %d lin %.6f out %.6f nb", x, y, k, ref, got, rgba[i * 4 + k], in[i].c[k], r.c[k]);
                    for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) if (!dx != !dy || (!dx && !dy))
                        std::printf(" %d", rgba[(static_cast<size_t>(std::clamp(y + dy, 0, h - 1)) * w + std::clamp(x + dx, 0, w - 1)) * 4 + k]);
                    std::printf(" G:");
                    for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) if (!dx != !dy || (!dx && !dy))
                        std::printf(" %d", rgba[(static_cast<size_t>(std::clamp(y + dy, 0, h - 1)) * w + std::clamp(x + dx, 0, w - 1)) * 4 + 1]);
                    std::printf("\n");
                }
                maxDiff = std::max(maxDiff, dlt);
                // sRGB view: the hardware sRGB decode has its own tolerance, and where the lobe drives a pixel to
                // near black (centre almost cancelled) the steep encode turns ~1e-3 linear into several LSB:
                // judged in linear space there (1 LSB or 2e-3 linear).
                const float linErr = srgb ? std::abs(SrgbToLinear(got / 255.0f) - SrgbToLinear(ref / 255.0f)) : 0.0f;
                maxLin = std::max(maxLin, linErr);
                linBad += dlt > 1 && (!srgb || linErr > 2e-3f);
                sum += dlt;
                changed += got != rgba[i * 4 + k];
            }
            alphaBad += out[i * 4 + 3] != rgba[i * 4 + 3];
        }
    char extra[128];
    std::snprintf(extra, sizeof(extra), " (max %d LSB, max linear %.5f, mean %.4f LSB, %d channels changed)", maxDiff,
        maxLin, double(sum) / (w * h * 3), changed);
    Check(linBad == 0, std::string(name) + (srgb ? ": matches the CPU reference (1 LSB or 2e-3 linear)"
                                                 : ": matches the CPU reference within 1 LSB") + extra);
    Check(alphaBad == 0, std::string(name) + ": alpha passes through");
    if (kind != 2)
        Check(changed > 0, std::string(name) + ": the image is sharpened");
}

void TestStateRestore(Gpu& g)
{
    const int w = 64, h = 32;
    std::vector<uint8_t> img = MakeImage(3, w, h);
    ComPtr<ID3D11Texture2D> tex = MakeTarget(g, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, img.data(), w * 4);
    ComPtr<ID3D11Texture2D> other = MakeTarget(g, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, img.data(), w * 4);
    ComPtr<ID3D11RenderTargetView> rtv;
    g.device->CreateRenderTargetView(tex.Get(), nullptr, &rtv);
    ComPtr<ID3D11ShaderResourceView> gameSrv;
    g.device->CreateShaderResourceView(other.Get(), nullptr, &gameSrv);
    ComPtr<ID3D11Buffer> gameCb;
    D3D11_BUFFER_DESC bd{ 256, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
    g.device->CreateBuffer(&bd, nullptr, &gameCb);
    ComPtr<ID3D11VertexShader> gameVs;
    g.device->CreateVertexShader(g_casVS, sizeof(g_casVS), nullptr, &gameVs);
    const D3D11_VIEWPORT gameVp{ 3.0f, 4.0f, 20.0f, 10.0f, 0.0f, 1.0f };
    ID3D11RenderTargetView* r = rtv.Get();
    g.ctx->OMSetRenderTargets(1, &r, nullptr);
    g.ctx->RSSetViewports(1, &gameVp);
    ID3D11ShaderResourceView* s = gameSrv.Get();
    g.ctx->PSSetShaderResources(0, 1, &s);
    ID3D11Buffer* b = gameCb.Get();
    g.ctx->PSSetConstantBuffers(0, 1, &b);
    g.ctx->VSSetShader(gameVs.Get(), nullptr, 0);
    g.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

    const bool ran = cas::Apply(g.ctx.Get(), rtv.Get(), 0.5f, 0);
    ComPtr<ID3D11RenderTargetView> r2;
    g.ctx->OMGetRenderTargets(1, &r2, nullptr);
    UINT n = 1;
    D3D11_VIEWPORT vp{};
    g.ctx->RSGetViewports(&n, &vp);
    ComPtr<ID3D11ShaderResourceView> s2;
    g.ctx->PSGetShaderResources(0, 1, &s2);
    ComPtr<ID3D11Buffer> b2;
    g.ctx->PSGetConstantBuffers(0, 1, &b2);
    ComPtr<ID3D11VertexShader> vs2;
    g.ctx->VSGetShader(&vs2, nullptr, nullptr);
    D3D11_PRIMITIVE_TOPOLOGY topo{};
    g.ctx->IAGetPrimitiveTopology(&topo);
    Check(ran && r2.Get() == rtv.Get() && std::memcmp(&vp, &gameVp, sizeof(vp)) == 0 && s2.Get() == gameSrv.Get() &&
              b2.Get() == gameCb.Get() && vs2.Get() == gameVs.Get() && topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP,
        "module: the game's RTV, viewport, VS, PS t0 / b0 and topology are restored");
    g.ctx->ClearState();
}

void WriteIni(const fs::path& p, const char* text)
{
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    o << text;
}

void TestLiveIni(Gpu& g, const fs::path& root)
{
    const fs::path ini = root / "dsr_taa.ini";
    fs::remove(ini);
    cas::Configure(root, &LogSink);
    Check(cas::Active(), "live: dsr_taa.ini absent -> built-in default Sharpness 0.5 (active)");
    const int w = 32, h = 16;
    std::vector<uint8_t> img = MakeImage(0, w, h);
    ComPtr<ID3D11Texture2D> tex = MakeTarget(g, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, img.data(), w * 4);
    ComPtr<ID3D11RenderTargetView> rtv;
    g.device->CreateRenderTargetView(tex.Get(), nullptr, &rtv);
    auto frame = [&]() {
        ID3D11RenderTargetView* r = rtv.Get();
        g.ctx->OMSetRenderTargets(1, &r, nullptr);
        const uint64_t n = cas::PassCount();
        cas::AfterColAdj(g.ctx.Get());
        for (int i = 0; i < 15; ++i)
            cas::OnPresent();
        return cas::PassCount() - n;
    };
    Check(frame() == 1, "live: default -> AfterColAdj sharpens");
    WriteIni(ini, "[CAS]\r\nSharpness=0\r\n");
    frame(); // this present notices the new file
    Check(!cas::Active() && frame() == 0, "live: Sharpness=0 written -> picked up, pass skipped");
    Sleep(20);
    WriteIni(ini, "[CAS]\r\nSharpness=0.75\r\nRamp=1\r\n");
    frame();
    Check(cas::Active() && frame() == 1, "live: Sharpness=0.75 written -> picked up, pass runs");
    WriteIni(ini, "[CAS]\r\nSharpness=garbage\r\n");
    Sleep(20);
    WriteIni(ini, "[CAS]\r\nSharpness=-3\r\n");
    frame();
    Check(!cas::Active(), "live: Sharpness=-3 clamps to 0 (off)");
    fs::remove(ini);
    frame();
    Check(cas::Active(), "live: file removed -> default again");
    g.ctx->ClearState();
}

// GPU ms per call: the fastest of 12 batches of 20 (the GPU may be shared with a running game: the minimum is the
// pass's own cost, the mean includes other work).
template <class Fn>
double MinBatchMs(Gpu& g, ID3D11Query* disjoint, ID3D11Query* t0, ID3D11Query* t1, Fn&& fn)
{
    double best = 1e9;
    for (int batch = 0; batch < 12; ++batch)
    {
        const int iters = 20;
        g.ctx->Begin(disjoint);
        g.ctx->End(t0);
        for (int i = 0; i < iters; ++i)
            fn();
        g.ctx->End(t1);
        g.ctx->End(disjoint);
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dd{};
        while (g.ctx->GetData(disjoint, &dd, sizeof(dd), 0) == S_FALSE) {}
        UINT64 a = 0, b = 0;
        while (g.ctx->GetData(t0, &a, sizeof(a), 0) == S_FALSE) {}
        while (g.ctx->GetData(t1, &b, sizeof(b), 0) == S_FALSE) {}
        if (!dd.Disjoint && dd.Frequency)
            best = std::min(best, double(b - a) / double(dd.Frequency) * 1000.0 / iters);
    }
    return best < 1e9 ? best : -1.0;
}

double TimeModule(Gpu& g, int w, int h)
{
    ComPtr<ID3D11Texture2D> tex = MakeTarget(g, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, nullptr, 0);
    ComPtr<ID3D11RenderTargetView> rtv;
    g.device->CreateRenderTargetView(tex.Get(), nullptr, &rtv);
    const float clear[4] = { 0.3f, 0.5f, 0.7f, 1.0f };
    g.ctx->ClearRenderTargetView(rtv.Get(), clear);
    D3D11_QUERY_DESC dj{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 }, dt{ D3D11_QUERY_TIMESTAMP, 0 };
    ComPtr<ID3D11Query> disjoint, t0, t1;
    g.device->CreateQuery(&dj, &disjoint);
    g.device->CreateQuery(&dt, &t0);
    g.device->CreateQuery(&dt, &t1);
    cas::Apply(g.ctx.Get(), rtv.Get(), 0.5f, 0); // warm-up: scratch / constants created
    return MinBatchMs(g, disjoint.Get(), t0.Get(), t1.Get(), [&]() { cas::Apply(g.ctx.Get(), rtv.Get(), 0.5f, 0); });
}

}

int main(int argc, char** argv)
{
    const bool warp = argc > 1 && std::string(argv[1]) == "warp";
    size_t dbgLen = 0;
    getenv_s(&dbgLen, nullptr, 0, "CAS_DEBUG");
    g_debug = dbgLen > 0;
    Gpu g;
    if (!CreateDevice(warp, g))
    {
        std::printf("FAIL device (%s)\n", warp ? "WARP" : "hardware");
        return 2;
    }
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC ad{};
    if (SUCCEEDED(g.device.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)))
        adapter->GetDesc(&ad);
    std::printf("device: %ls\n", ad.Description);

    const fs::path root = fs::temp_directory_path() / "cas_test_root";
    fs::create_directories(root);
    fs::remove(root / "dsr_taa.ini");
    cas::Configure(root, &LogSink);

    for (DXGI_FORMAT fmt : { DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB })
        for (int kind = 0; kind < 4; ++kind)
        {
            TestModuleImage(g, kind, fmt, 0.0f, 0);
            for (int ramp = 0; ramp < 2; ++ramp)
                for (float s : { 0.05f, 0.5f, 1.0f })
                    TestModuleImage(g, kind, fmt, s, ramp);
        }
    Check(cas::LobePeak(1.0f, 0) == -0.2f && cas::LobePeak(1.0f, 1) == -0.2f && cas::LobePeak(1e-6f, 0) < -0.1249f &&
              std::abs(cas::LobePeak(0.625f, 1) + 0.125f) < 1e-7f,
        "mapping: 1 = CAS maximum -1/5 (both ramps); Ramp 0 at 0+ = CasSetup(0) -1/8; Ramp 1 at 0.625 = -1/8");
    TestStateRestore(g);
    TestLiveIni(g, root);
    for (auto [w, h] : { std::pair{ 1920, 1080 }, std::pair{ 2560, 1440 } })
        std::printf("TIME module pass (copy + CAS draw) %dx%d BGRA8: %.4f ms%s\n", w, h, TimeModule(g, w, h),
            warp ? " (WARP: not meaningful)" : "");

    std::printf("%s: %d failure(s)\n", g_fail ? "FAILED" : "ALL PASSED", g_fail);
    return g_fail ? 1 : 0;
}
