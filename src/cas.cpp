// AMD FidelityFX CAS sharpening after the final tonemap. See include/cas.h, docs/cas-integration.md and
// "dsrr shader mod/cas-findings.md". The shader is AMD's ffx_cas.h (shaders/cas/cas.hlsl, compiled by
// shaders/cas/compile.py into shaders/cas/generated/).
#include "cas.h"
#include "d3d11_state.h"
#include "cas/generated/g_casGamma2PS.h"
#include "cas/generated/g_casVS.h"

#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>

using Microsoft::WRL::ComPtr;

namespace cas
{
namespace
{
LogFn g_log = nullptr;
std::filesystem::path g_ini;
std::filesystem::file_time_type g_iniTime{};
bool g_iniExists = false;

std::atomic<float> g_slider{ kDefaultSharpness };
std::atomic<int> g_ramp{ 0 };
std::atomic<uint64_t> g_passes{ 0 };
std::atomic<uint64_t> g_passesLogged{ 0 };
uint32_t g_present = 0;
thread_local bool t_inPass = false;

struct Gpu
{
    ID3D11Device* device = nullptr; // not owned: identity only (resources below are per device)
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> psGamma2;
    ComPtr<ID3D11RasterizerState> rs;
    // Copy of the target (the pass reads it while writing the target).
    ComPtr<ID3D11Texture2D> scratch;
    D3D11_TEXTURE2D_DESC scratchDesc{};
    ComPtr<ID3D11ShaderResourceView> srv;
    DXGI_FORMAT srvFormat = DXGI_FORMAT_UNKNOWN;
    // Immutable constants for (peak, size): created on the device, never mapped (the ColAdj draw is usually
    // recorded on a deferred context, and Map / UpdateSubresource are hooked).
    ComPtr<ID3D11Buffer> cb;
    uint32_t cbPeak = 0, cbW = 0, cbH = 0;
    std::unique_ptr<D3D11State> saved;
    bool loggedTarget = false;
    std::set<int> loggedFormats;
};
std::mutex g_mutex;
Gpu g_gpu;

void Log(const std::string& s)
{
    if (g_log)
        g_log("[cas] " + s);
}

uint32_t Bits(float f)
{
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}

// 0 = not supported; 1 = UNORM (gamma-encoded data: AMD's gamma-2.0 path). The game's ColAdj target is
// B8G8R8A8_UNORM. _SRGB views are not supported: a linear-path variant matched the CPU reference on WARP but not on
// NVIDIA hardware near black (tools/cas_test, "dsrr shader mod/cas-findings.md"), and the game never uses one.
int FormatClass(DXGI_FORMAT f)
{
    switch (f)
    {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
        return 1;
    default:
        return 0;
    }
}

void ReadIni()
{
    float slider = kDefaultSharpness;
    int ramp = 0;
    std::error_code ec;
    g_iniExists = std::filesystem::exists(g_ini, ec);
    if (g_iniExists)
    {
        const wchar_t* f = g_ini.c_str();
        wchar_t buf[64]{};
        GetPrivateProfileStringW(L"CAS", L"Sharpness", L"", buf, 64, f);
        if (buf[0])
        {
            const double v = std::wcstod(buf, nullptr);
            slider = std::isfinite(v) ? static_cast<float>(std::clamp(v, 0.0, 1.0)) : kDefaultSharpness;
        }
        ramp = GetPrivateProfileIntW(L"CAS", L"Ramp", 0, f) != 0 ? 1 : 0;
        g_iniTime = std::filesystem::last_write_time(g_ini, ec);
    }
    const bool changed = slider != g_slider.load() || ramp != g_ramp.load();
    g_slider = slider;
    g_ramp = ramp;
    static bool first = true;
    if (changed || first)
    {
        std::ostringstream t;
        t << "configured: Sharpness " << slider;
        if (slider <= 0.0f)
            t << " (off: pass skipped)";
        else
            t << " (lobe peak " << LobePeak(slider, ramp) << "; CAS range -0.125 .. -0.2)";
        t << ", Ramp " << ramp << (g_iniExists ? "" : " (dsr_taa.ini absent: built-in defaults)");
        Log(t.str());
    }
    first = false;
}

bool EnsureObjects(ID3D11Device* device)
{
    if (g_gpu.device != device)
    {
        g_gpu = Gpu{};
        g_gpu.device = device;
    }
    if (g_gpu.vs)
        return true;
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    if (FAILED(device->CreateVertexShader(g_casVS, sizeof(g_casVS), nullptr, &g_gpu.vs)) ||
        FAILED(device->CreatePixelShader(g_casGamma2PS, sizeof(g_casGamma2PS), nullptr, &g_gpu.psGamma2)) ||
        FAILED(device->CreateRasterizerState(&rd, &g_gpu.rs)))
    {
        Log("shader / state creation failed; CAS disabled for this device");
        g_gpu.vs.Reset();
        return false;
    }
    g_gpu.saved = std::make_unique<D3D11State>();
    return true;
}

bool EnsureScratch(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& target, DXGI_FORMAT viewFormat)
{
    const D3D11_TEXTURE2D_DESC& s = g_gpu.scratchDesc;
    if (g_gpu.scratch && s.Width == target.Width && s.Height == target.Height && s.Format == target.Format &&
        g_gpu.srvFormat == viewFormat)
        return true;
    g_gpu.scratch.Reset();
    g_gpu.srv.Reset();
    D3D11_TEXTURE2D_DESC d{};
    d.Width = target.Width;
    d.Height = target.Height;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = target.Format; // same family for CopySubresourceRegion (typeless stays typeless)
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = viewFormat;
    v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    v.Texture2D.MipLevels = 1;
    if (FAILED(device->CreateTexture2D(&d, nullptr, &g_gpu.scratch)) ||
        FAILED(device->CreateShaderResourceView(g_gpu.scratch.Get(), &v, &g_gpu.srv)))
    {
        g_gpu.scratch.Reset();
        g_gpu.srv.Reset();
        return false;
    }
    g_gpu.scratchDesc = d;
    g_gpu.srvFormat = viewFormat;
    return true;
}

bool EnsureConstants(ID3D11Device* device, float slider, int ramp, uint32_t w, uint32_t h)
{
    const uint32_t peak = Bits(LobePeak(slider, ramp));
    if (g_gpu.cb && g_gpu.cbPeak == peak && g_gpu.cbW == w && g_gpu.cbH == h)
        return true;
    const Constants c = MakeConstants(slider, ramp, w, h);
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(Constants);
    bd.Usage = D3D11_USAGE_IMMUTABLE;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SUBRESOURCE_DATA init{ &c, 0, 0 };
    ComPtr<ID3D11Buffer> cb;
    if (FAILED(device->CreateBuffer(&bd, &init, &cb)))
        return false;
    g_gpu.cb = cb;
    g_gpu.cbPeak = peak;
    g_gpu.cbW = w;
    g_gpu.cbH = h;
    return true;
}

struct PassGuard
{
    PassGuard() { t_inPass = true; }
    ~PassGuard() { t_inPass = false; }
};
}

float LobePeak(float slider, int ramp)
{
    const float s = std::clamp(slider, 0.0f, 1.0f);
    if (ramp)
        return -0.2f * s;
    // ffx_cas.h CasSetup: AF1 sharp=-ARcpF1(ALerpF1(8.0,5.0,ASatF1(sharpness)));
    return -1.0f / (8.0f + (5.0f - 8.0f) * s);
}

Constants MakeConstants(float slider, int ramp, uint32_t width, uint32_t height)
{
    // ffx_cas.h CasSetup(const0, const1, sharpness, in = out = width x height).
    Constants c{};
    const float w = static_cast<float>(width), h = static_cast<float>(height);
    c.const0[0] = Bits(w * (1.0f / w));
    c.const0[1] = Bits(h * (1.0f / h));
    c.const0[2] = Bits(0.5f * w * (1.0f / w) - 0.5f);
    c.const0[3] = Bits(0.5f * h * (1.0f / h) - 0.5f);
    const float sharp = LobePeak(slider, ramp);
    c.const1[0] = Bits(sharp);
    // const1[1] = packed half2(sharp, 0) (CasFilterH only; the fp32 path ignores it).
    c.const1[1] = 0;
    c.const1[2] = Bits(8.0f * w * (1.0f / w));
    c.const1[3] = 0;
    c.maxPixel[0] = static_cast<int32_t>(width) - 1;
    c.maxPixel[1] = static_cast<int32_t>(height) - 1;
    return c;
}

void Configure(const std::filesystem::path& root, LogFn log)
{
    g_log = log;
    g_ini = root / "dsr_taa.ini";
    std::lock_guard lock(g_mutex);
    ReadIni();
}

void OnPresent()
{
    ++g_present;
    if (g_present % 15 == 0)
    {
        std::error_code ec;
        const bool exists = std::filesystem::exists(g_ini, ec);
        const auto time = exists ? std::filesystem::last_write_time(g_ini, ec) : std::filesystem::file_time_type{};
        if (exists != g_iniExists || (exists && time != g_iniTime))
        {
            std::lock_guard lock(g_mutex);
            ReadIni();
        }
    }
    if (g_present % 3600 == 0 && Active())
    {
        const uint64_t n = g_passes.load();
        std::ostringstream t;
        t << "Sharpness " << g_slider.load() << ": " << (n - g_passesLogged.exchange(n)) << " passes in the last 3600 presents";
        Log(t.str());
    }
}

bool InPass() { return t_inPass; }

bool Active() { return g_slider.load(std::memory_order_relaxed) > 0.0f; }

uint64_t PassCount() { return g_passes.load(); }

void AfterColAdj(ID3D11DeviceContext* context)
{
    const float slider = g_slider.load(std::memory_order_relaxed);
    if (!context || t_inPass || !(slider > 0.0f))
        return;
    ComPtr<ID3D11RenderTargetView> rtv;
    context->OMGetRenderTargets(1, &rtv, nullptr);
    if (rtv)
        Apply(context, rtv.Get(), slider, g_ramp.load(std::memory_order_relaxed));
}

bool Apply(ID3D11DeviceContext* context, ID3D11RenderTargetView* rtv, float slider, int ramp)
{
    if (!context || !rtv || !(slider > 0.0f) || t_inPass)
        return false;
    D3D11_RENDER_TARGET_VIEW_DESC vd{};
    rtv->GetDesc(&vd);
    ComPtr<ID3D11Resource> res;
    rtv->GetResource(&res);
    ComPtr<ID3D11Texture2D> tex;
    if (!res || FAILED(res.As(&tex)))
        return false;
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    const int cls = FormatClass(vd.Format);
    std::lock_guard lock(g_mutex);
    if (vd.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D || vd.Texture2D.MipSlice != 0 || td.SampleDesc.Count != 1 ||
        cls == 0)
    {
        if (g_gpu.loggedFormats.insert(static_cast<int>(vd.Format) * 16 + static_cast<int>(vd.ViewDimension)).second)
            Log("target not supported, pass skipped: view format " + std::to_string(vd.Format) + " dimension " +
                std::to_string(vd.ViewDimension) + " samples " + std::to_string(td.SampleDesc.Count));
        return false;
    }
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!EnsureObjects(device.Get()) || !EnsureScratch(device.Get(), td, vd.Format) ||
        !EnsureConstants(device.Get(), slider, ramp, td.Width, td.Height))
        return false;
    if (!g_gpu.loggedTarget)
    {
        g_gpu.loggedTarget = true;
        std::ostringstream t;
        t << "first pass: target " << td.Width << "x" << td.Height << " resource format " << td.Format << " view format "
          << vd.Format << " (UNORM: gamma-2.0 CasInput)" << " bind 0x" << std::hex
          << td.BindFlags << " misc 0x" << td.MiscFlags << std::dec << ", context "
          << (context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED ? "deferred" : "immediate");
        Log(t.str());
    }

    PassGuard guard; // our own binds and draw pass through the hooks: tonemap must not see a ColAdj draw here
    g_gpu.saved->Capture(context);
    context->CopySubresourceRegion(g_gpu.scratch.Get(), 0, 0, 0, 0, tex.Get(), 0, nullptr);

    ID3D11ShaderResourceView* nullSrv = nullptr;
    context->PSSetShaderResources(0, 1, &nullSrv);
    context->OMSetRenderTargets(1, &rtv, nullptr);
    context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
    context->OMSetDepthStencilState(nullptr, 0);
    context->RSSetState(g_gpu.rs.Get());
    const D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(td.Width), static_cast<float>(td.Height), 0.0f, 1.0f };
    context->RSSetViewports(1, &vp);
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(g_gpu.vs.Get(), nullptr, 0);
    context->GSSetShader(nullptr, nullptr, 0);
    context->HSSetShader(nullptr, nullptr, 0);
    context->DSSetShader(nullptr, nullptr, 0);
    context->PSSetShader(g_gpu.psGamma2.Get(), nullptr, 0);
    ID3D11ShaderResourceView* srv = g_gpu.srv.Get();
    context->PSSetShaderResources(0, 1, &srv);
    ID3D11Buffer* cb = g_gpu.cb.Get();
    context->PSSetConstantBuffers(0, 1, &cb);
    context->SetPredication(nullptr, FALSE);
    context->Draw(3, 0);

    context->PSSetShaderResources(0, 1, &nullSrv);
    g_gpu.saved->Restore(context);
    *g_gpu.saved = D3D11State{}; // drop the references to the game's views (a held back buffer blocks ResizeBuffers)
    g_passes.fetch_add(1, std::memory_order_relaxed);
    return true;
}
}
