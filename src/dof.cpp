// Depth of field: recon + PTDE-matched blur width + DofBank sliders + GPU autofocus. See include/dof.h and
// "dsrr shader mod/dof-ptde-vs-dsr.md".
#include "dof.h"
#include "dof_model.h"
#include "dof/generated/g_dofAutofocusCS.h"
#include "dof/generated/g_dofBlurUpPS.h"
#include "dof/generated/g_dofCompositePS.h"
#include "dof/generated/g_dofNearMaxPS.h"
#include "dof/generated/g_dofNearRatePS.h"
#include "dof/generated/g_dofUnfocusPS.h"

#include <DirectXPackedVector.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <vector>
#include "ini_stamp.h"

using Microsoft::WRL::ComPtr;

namespace dof
{
namespace
{
enum Kind : int
{
    kNone = -1,
    kComposite = 0,
    kNearRate,
    kUnfocus,
    kBlurUp,
    kNearMax,
    kWeightedDown,
    kDownSample,
    // Never seen bound in DSR (788 logged programs, every session of dsrfix.log): logged if they ever appear.
    kGauss,
    kGaussAdv,
    kStretch,
    kDofRate,
    kDofRateCB,
    kCompositeCB,
    // Order markers (never substituted here)
    kTaa,
    kColAdj,
    kKindCount
};

const char* const kKindNames[kKindCount] = { "composite", "nearRate", "unfocus3x3", "blurUpSample", "unfocusNear3x3",
                                             "weightedDown", "downSample", "gaussXY", "gaussXY_Adv", "stretchAlpha",
                                             "dofRate", "dofRate_CB", "composite_CB", "TAA", "colAdj" };

// DXBC checksum (bytes 4..20) of the shipped DX11 programs (drawparam_compare/shaders/dsr/FRPG_Filter_DX11).
constexpr const char* kKindHashes[kKindCount] = {
    "c775431343d23349322bb6021dcb455a", // FRPG_Fil_Dof
    "97290615b823bfb31b1a7f1047b46e82", // FRPG_Fil_Dof_NearRate
    "90d19ebf1b8cab6027fda56dbcf114de", // FRPG_Fil_Dof_Unfocus3x3
    "e8247e1f64459e12b751f222d3509f5d", // FRPG_Fil_Dof_BlurUpSample
    "011632c9e25a0a8dbc2b8b21e7643293", // FRPG_Fil_Dof_UnfocusNearRate3x3
    "bd593d24eb9a786eaadea53ac0308540", // FRPG_Fil_Dof_WeightedDownsample
    "2dd44ae8aa476c9b11ecbd220e6f3f5d", // FRPG_Fil_Dof_DownSample
    "64ba1f4a67bb24236b5f201d69755f34", // FRPG_Fil_Dof_GaussX = GaussY
    "b7e15328539b84b501050afb3a1ef1b7", // FRPG_Fil_Dof_GaussX_Adv = GaussY_Adv
    "bf77f90b9cbfa24d8276e3e0532056fc", // FRPG_Fil_Dof_StretchAlphaX = Y
    "b9a9980e1e57b4fbfae99c54e25ee31e", // FRPG_Fil_Dof_DofRate
    "0b51bb72e106e2d6f30506f19206e847", // FRPG_Fil_Dof_DofRate_CB
    "924e1d893396f18d425a699e5b744f01", // FRPG_Fil_Dof_CB
    "65ececa0d371bdf79b3e0be532736761", // FRPG_Fil_ResolveTAA (core.cpp kTaaHash)
    "ac68bbadfa6bb64ba08b383cc33ac017", // FRPG_Fil_HDR_PBL_ColAdj
};

constexpr size_t kCbRegs = 72;
constexpr uint32_t kReadbackDelay = 3;
constexpr uint32_t kRing = 4;
constexpr size_t kMaxRecords = 96;

struct Record
{
    int kind = kNone;
    int ctx = 0;
    UINT rtW = 0, rtH = 0;
    DXGI_FORMAT rtFmt = DXGI_FORMAT_UNKNOWN;
    std::string inputs;
    bool havePs = false, haveVs = false;
    std::array<float, kCbRegs * 4> ps{};
    std::array<float, 4> vsScreen{};
    bool substituted = false;
};

struct StagingSlot
{
    ComPtr<ID3D11Texture2D> tex;
    uint32_t frame = 0;
    bool pending = false;
};

struct State
{
    LogFn log = nullptr;
    ConstantsFn constants = nullptr;
    std::filesystem::path ini;
    bool configured = false;
    bool recon = false;
    double logSeconds = 1.0;
    dofmodel::Settings s{};

    std::mutex mutex;
    // Objects (created lazily on the game's device).
    ComPtr<ID3D11PixelShader> compositePs, nearRatePs, unfocusPs, blurUpPs, nearMaxPs;
    ComPtr<ID3D11ComputeShader> afCs;
    ComPtr<ID3D11Buffer> paramsCb, afCb;
    ComPtr<ID3D11Texture2D> afTex;
    ComPtr<ID3D11UnorderedAccessView> afUav;
    ComPtr<ID3D11ShaderResourceView> afSrv;
    bool createTried = false, createFailed = false;
    std::array<StagingSlot, kRing> afStaging{};
    uint32_t afNext = 0;
    std::array<float, 4> afValue{};
    bool afValid = false;
    // Recon
    std::vector<Record> records;
    std::vector<ID3D11DeviceContext*> recordCtx;
    std::string loggedChain;
};

State g;
std::array<std::array<uint8_t, 16>, kKindCount> g_hashes{};
std::atomic<uint32_t> g_present{ 0 };
std::atomic<bool> g_enabled{ false };
std::atomic<bool> g_actParams{ false }, g_actBlur{ false }, g_actAf{ false };
std::atomic<uint32_t> g_recordFrame{ 0 };   // present index whose draws are recorded (0 = none)
std::atomic<uint32_t> g_afFrame{ 0 };       // present index of the last autofocus dispatch
std::atomic<bool> g_afReset{ true };
std::atomic<float> g_dt{ 1.0f / 60.0f };
std::atomic<UINT> g_sceneW{ 0 }, g_sceneH{ 0 }; // the composite's render target (scene resolution)
std::array<std::atomic<uint32_t>, kKindCount> g_draws{};
std::atomic<uint32_t> g_subParams{ 0 }, g_subBlur{ 0 }, g_afRuns{ 0 }, g_failed{ 0 }, g_blurNoScene{ 0 };
std::atomic<uint32_t> g_statsDue{ 600 };

struct Binding
{
    ID3D11DeviceContext* context = nullptr;
    int kind = kNone;
};
thread_local Binding t_binding;

void Log(const std::string& s)
{
    if (g.log)
        g.log("[dof] " + s);
}

std::array<uint8_t, 16> ParseHash(const char* hex)
{
    std::array<uint8_t, 16> h{};
    for (size_t i = 0; i < 16; ++i)
    {
        const char pair[3] = { hex[i * 2], hex[i * 2 + 1], 0 };
        h[i] = static_cast<uint8_t>(std::strtoul(pair, nullptr, 16));
    }
    return h;
}

std::string FormatName(DXGI_FORMAT f)
{
    switch (f)
    {
    case DXGI_FORMAT_R32_FLOAT: return "R32F";
    case DXGI_FORMAT_R16_FLOAT: return "R16F";
    case DXGI_FORMAT_R16G16_FLOAT: return "RG16F";
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return "RGBA16F";
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return "RGBA32F";
    case DXGI_FORMAT_R11G11B10_FLOAT: return "R11G11B10F";
    case DXGI_FORMAT_R8G8B8A8_UNORM: return "RGBA8";
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return "RGBA8_SRGB";
    case DXGI_FORMAT_B8G8R8A8_UNORM: return "BGRA8";
    case DXGI_FORMAT_R10G10B10A2_UNORM: return "RGB10A2";
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS: return "R24X8";
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS: return "R32X8X24";
    case DXGI_FORMAT_R8_UNORM: return "R8";
    default: return "fmt" + std::to_string(static_cast<int>(f));
    }
}

std::string DescribeSrv(ID3D11ShaderResourceView* view)
{
    if (!view)
        return "-";
    D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
    view->GetDesc(&vd);
    ComPtr<ID3D11Resource> res;
    view->GetResource(&res);
    ComPtr<ID3D11Texture2D> tex;
    if (!res || FAILED(res.As(&tex)) || !tex)
        return "non-2D";
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    std::ostringstream t;
    t << d.Width << "x" << d.Height << " " << FormatName(vd.Format);
    if (d.SampleDesc.Count > 1)
        t << " MS" << d.SampleDesc.Count;
    if (d.MipLevels > 1)
        t << " mips" << d.MipLevels;
    return t.str();
}

void RtOf(ID3D11DeviceContext* context, UINT& w, UINT& h, DXGI_FORMAT& f)
{
    w = h = 0;
    f = DXGI_FORMAT_UNKNOWN;
    ComPtr<ID3D11RenderTargetView> rtv;
    context->OMGetRenderTargets(1, &rtv, nullptr);
    if (!rtv)
        return;
    D3D11_RENDER_TARGET_VIEW_DESC vd{};
    rtv->GetDesc(&vd);
    f = vd.Format;
    ComPtr<ID3D11Resource> res;
    rtv->GetResource(&res);
    ComPtr<ID3D11Texture2D> tex;
    if (res && SUCCEEDED(res.As(&tex)) && tex)
    {
        D3D11_TEXTURE2D_DESC d{};
        tex->GetDesc(&d);
        w = d.Width;
        h = d.Height;
    }
}

std::string Vec(const float* v, int n = 4)
{
    std::ostringstream t;
    t << std::setprecision(5) << "(";
    for (int i = 0; i < n; ++i)
        t << (i ? "," : "") << v[i];
    t << ")";
    return t.str();
}

void ReadIni()
{
    const wchar_t* f = g.ini.c_str();
    wchar_t buf[64]{};
    auto real = [&](const wchar_t* key, const wchar_t* def, double lo, double hi) {
        GetPrivateProfileStringW(L"Dof", key, def, buf, 64, f);
        double v = std::wcstod(buf, nullptr);
        if (!std::isfinite(v))
            v = std::wcstod(def, nullptr);
        return static_cast<float>(std::clamp(v, lo, hi));
    };
    dofmodel::Settings s;
    const bool recon = GetPrivateProfileIntW(L"Dof", L"Recon", 0, f) != 0;
    double secs = real(L"LogSeconds", L"1.0", 0.05, 3600.0);
    s.mode = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"Dof", L"Mode", 0, f)), 0, 1);
    s.radius = real(L"Radius", L"1.0", 0.25, 4.0);
    s.refWidth = real(L"RefWidth", L"1024", 64.0, 8192.0);
    s.refHeight = real(L"RefHeight", L"720", 64.0, 8192.0);
    s.strength = real(L"Strength", L"0.37", 0.0, 4.0);
    s.nearStrength = real(L"NearStrength", L"1.0", 0.0, 4.0);
    s.farStrength = real(L"FarStrength", L"1.0", 0.0, 4.0);
    s.focusScale = real(L"FocusDistanceScale", L"1.0", 0.1, 10.0);
    s.focusOffset = real(L"FocusDistanceOffset", L"0.0", -100.0, 500.0);
    s.transitionScale = real(L"TransitionScale", L"1.0", 0.1, 10.0);
    s.maxBlur = real(L"MaxBlur", L"1.0", 0.0, 1.0);
    s.autofocus = GetPrivateProfileIntW(L"Dof", L"Autofocus", 1, f) != 0;
    s.afSpeed = real(L"AutofocusSpeed", L"4.0", 0.0, 30.0);
    s.afRegion = real(L"AutofocusRegion", L"0.1", 0.01, 0.5);
    s.afMin = real(L"AutofocusMin", L"1.0", 0.3, 100.0);
    s.afMax = real(L"AutofocusMax", L"500", 1.0, 5000.0);
    s.afNearRatio = real(L"AutofocusNearRatio", L"0.5", 0.0, 1.0);
    if (s.afMax < s.afMin)
        s.afMax = s.afMin;
    const dofmodel::Settings& o = g.s;
    const bool changed = !g.configured || recon != g.recon || secs != g.logSeconds || s.mode != o.mode ||
                         s.radius != o.radius || s.refWidth != o.refWidth || s.refHeight != o.refHeight ||
                         s.strength != o.strength || s.nearStrength != o.nearStrength || s.farStrength != o.farStrength ||
                         s.focusScale != o.focusScale || s.focusOffset != o.focusOffset ||
                         s.transitionScale != o.transitionScale || s.maxBlur != o.maxBlur || s.autofocus != o.autofocus ||
                         s.afSpeed != o.afSpeed || s.afRegion != o.afRegion || s.afMin != o.afMin || s.afMax != o.afMax ||
                         s.afNearRatio != o.afNearRatio;
    if (s.autofocus && !o.autofocus)
        g_afReset = true;
    g.configured = true;
    g.recon = recon;
    g.logSeconds = secs;
    g.s = s;
    const dofmodel::Activity a = dofmodel::Active(s);
    g_actParams = a.params;
    g_actBlur = a.blur;
    g_actAf = a.autofocus;
    g_enabled = recon || a.params || a.blur;
    if (changed)
    {
        std::ostringstream t;
        t << std::setprecision(4) << "configured: Recon " << (recon ? 1 : 0) << ", Mode " << s.mode
          << (s.mode == 1 ? " (PTDE-matched blur width)" : " (vanilla blur)") << ", Radius " << s.radius << ", Ref "
          << s.refWidth << "x" << s.refHeight << ", Strength " << s.strength << " (near " << s.nearStrength << ", far "
          << s.farStrength << "), FocusDistance x" << s.focusScale << " " << std::showpos << s.focusOffset
          << std::noshowpos << " m, TransitionScale " << s.transitionScale << ", MaxBlur " << s.maxBlur
          << ", Autofocus " << (s.autofocus ? 1 : 0);
        if (s.autofocus)
            t << " (speed " << s.afSpeed << "/s, region " << s.afRegion << ", " << s.afMin << ".." << s.afMax
              << " m, near ratio " << s.afNearRatio << ")";
        t << " | substitutes: " << (a.params ? "composite+nearRate " : "") << (a.blur ? "blur passes " : "")
          << (a.autofocus ? "autofocus CS" : "") << (!a.params && !a.blur ? "none (bit-exact vanilla)" : "");
        Log(t.str());
        g_statsDue = g_present.load() + 600;
    }
}

// Called with g.mutex held.
bool EnsureObjects(ID3D11DeviceContext* context)
{
    if (g.createTried)
        return !g.createFailed;
    g.createTried = true;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    auto buffer = [&](UINT bytes, ComPtr<ID3D11Buffer>& out) {
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = bytes;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        return SUCCEEDED(device->CreateBuffer(&d, nullptr, &out));
    };
    bool ok = device &&
              SUCCEEDED(device->CreatePixelShader(g_dofCompositePS, sizeof(g_dofCompositePS), nullptr, &g.compositePs)) &&
              SUCCEEDED(device->CreatePixelShader(g_dofNearRatePS, sizeof(g_dofNearRatePS), nullptr, &g.nearRatePs)) &&
              SUCCEEDED(device->CreatePixelShader(g_dofUnfocusPS, sizeof(g_dofUnfocusPS), nullptr, &g.unfocusPs)) &&
              SUCCEEDED(device->CreatePixelShader(g_dofBlurUpPS, sizeof(g_dofBlurUpPS), nullptr, &g.blurUpPs)) &&
              SUCCEEDED(device->CreatePixelShader(g_dofNearMaxPS, sizeof(g_dofNearMaxPS), nullptr, &g.nearMaxPs)) &&
              SUCCEEDED(device->CreateComputeShader(g_dofAutofocusCS, sizeof(g_dofAutofocusCS), nullptr, &g.afCs)) &&
              buffer(sizeof(dofmodel::GpuParams), g.paramsCb) && buffer(sizeof(dofmodel::AfParams), g.afCb);
    if (ok)
    {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = d.Height = 1;
        d.MipLevels = d.ArraySize = 1;
        d.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        const float zero[4]{};
        D3D11_SUBRESOURCE_DATA init{ zero, sizeof(zero), 0 };
        ok = SUCCEEDED(device->CreateTexture2D(&d, &init, &g.afTex)) &&
             SUCCEEDED(device->CreateUnorderedAccessView(g.afTex.Get(), nullptr, &g.afUav)) &&
             SUCCEEDED(device->CreateShaderResourceView(g.afTex.Get(), nullptr, &g.afSrv));
    }
    if (!ok)
        g.createFailed = true;
    Log(ok ? std::string("substitute programs created (composite, nearRate, 3 blur passes, autofocus CS)")
           : std::string("substitute program / buffer creation FAILED: DoF stays vanilla"));
    return ok;
}

// Recon: one record per draw of the armed frame. Called before any substitution.
void RecordDraw(ID3D11DeviceContext* context, int kind)
{
    Record r;
    r.kind = kind;
    RtOf(context, r.rtW, r.rtH, r.rtFmt);
    if (kind != kTaa && kind != kColAdj)
    {
        ID3D11ShaderResourceView* srv[6]{};
        context->PSGetShaderResources(0, 6, srv);
        std::ostringstream in;
        for (int i = 0; i < 6; ++i)
            if (srv[i])
            {
                in << " t" << i << " " << DescribeSrv(srv[i]);
                srv[i]->Release();
            }
        r.inputs = in.str();
        ComPtr<ID3D11Buffer> ps, vs;
        context->PSGetConstantBuffers(0, 1, &ps);
        context->VSGetConstantBuffers(0, 1, &vs);
        if (ps && g.constants)
        {
            D3D11_BUFFER_DESC bd{};
            ps->GetDesc(&bd);
            const size_t bytes = std::min<size_t>(bd.ByteWidth, kCbRegs * 16);
            r.havePs = g.constants(ps.Get(), r.ps.data(), bytes);
        }
        if (vs && g.constants)
        {
            D3D11_BUFFER_DESC bd{};
            vs->GetDesc(&bd);
            float regs[13 * 4]{};
            if (bd.ByteWidth >= sizeof(regs) && g.constants(vs.Get(), regs, sizeof(regs)))
            {
                std::memcpy(r.vsScreen.data(), regs + 12 * 4, sizeof(r.vsScreen));
                r.haveVs = true;
            }
        }
    }
    std::lock_guard lock(g.mutex);
    if (g.records.size() >= kMaxRecords)
        return;
    auto it = std::find(g.recordCtx.begin(), g.recordCtx.end(), context);
    r.ctx = static_cast<int>(it - g.recordCtx.begin());
    if (it == g.recordCtx.end())
        g.recordCtx.push_back(context);
    g.records.push_back(std::move(r));
}

// Autofocus compute pass (once per frame), with the depth `depthSlot` of the current PS bindings and its cb0.
void RunAutofocus(ID3D11DeviceContext* context, UINT depthSlot)
{
    const uint32_t frame = g_present.load();
    if (g_afFrame.load() == frame)
        return;
    ComPtr<ID3D11ShaderResourceView> depth;
    ComPtr<ID3D11Buffer> cb0;
    context->PSGetShaderResources(depthSlot, 1, &depth);
    context->PSGetConstantBuffers(0, 1, &cb0);
    if (!depth || !cb0)
        return;
    D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
    depth->GetDesc(&vd);
    if (vd.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D)
        return; // multisampled / array depth: the CS reads a plain Texture2D
    ID3D11ComputeShader* cs = nullptr;
    ID3D11Buffer* af = nullptr;
    ID3D11UnorderedAccessView* uav = nullptr;
    ID3D11Texture2D* afTex = nullptr;
    StagingSlot* slot = nullptr;
    dofmodel::AfParams p{};
    {
        std::lock_guard lock(g.mutex);
        if (!EnsureObjects(context))
        {
            g_failed.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        p.dt = g_dt.load();
        p.speed = g.s.afSpeed;
        p.region = g.s.afRegion;
        p.minF = g.s.afMin;
        p.maxF = g.s.afMax;
        p.reset = g_afReset.exchange(false) ? 1.0f : 0.0f;
        cs = g.afCs.Get();
        af = g.afCb.Get();
        uav = g.afUav.Get();
        afTex = g.afTex.Get();
        if (g.recon)
        {
            StagingSlot& s = g.afStaging[g.afNext];
            if (!s.pending)
            {
                if (!s.tex)
                {
                    ComPtr<ID3D11Device> device;
                    context->GetDevice(&device);
                    D3D11_TEXTURE2D_DESC d{};
                    d.Width = d.Height = 1;
                    d.MipLevels = d.ArraySize = 1;
                    d.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
                    d.SampleDesc.Count = 1;
                    d.Usage = D3D11_USAGE_STAGING;
                    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                    if (device)
                        device->CreateTexture2D(&d, nullptr, &s.tex);
                }
                if (s.tex)
                {
                    slot = &s;
                    s.pending = true;
                    s.frame = frame;
                    g.afNext = (g.afNext + 1) % kRing;
                }
            }
        }
    }
    g_afFrame = frame;
    // Save the game's CS state, dispatch, restore.
    ComPtr<ID3D11ComputeShader> oldCs;
    ID3D11Buffer* oldCb[2]{};
    ID3D11ShaderResourceView* oldSrv = nullptr;
    ID3D11UnorderedAccessView* oldUav = nullptr;
    context->CSGetShader(&oldCs, nullptr, nullptr);
    context->CSGetConstantBuffers(0, 2, oldCb);
    context->CSGetShaderResources(0, 1, &oldSrv);
    context->CSGetUnorderedAccessViews(0, 1, &oldUav);

    context->UpdateSubresource(af, 0, nullptr, &p, 0, 0);
    ID3D11Buffer* cbs[2] = { cb0.Get(), af };
    ID3D11ShaderResourceView* srv = depth.Get();
    const UINT keep = static_cast<UINT>(-1);
    context->CSSetShader(cs, nullptr, 0);
    context->CSSetConstantBuffers(0, 2, cbs);
    context->CSSetShaderResources(0, 1, &srv);
    context->CSSetUnorderedAccessViews(0, 1, &uav, &keep);
    context->Dispatch(1, 1, 1);
    if (slot)
        context->CopyResource(slot->tex.Get(), afTex);

    context->CSSetShader(oldCs.Get(), nullptr, 0);
    context->CSSetConstantBuffers(0, 2, oldCb);
    context->CSSetShaderResources(0, 1, &oldSrv);
    context->CSSetUnorderedAccessViews(0, 1, &oldUav, &keep);
    for (auto* b : oldCb)
        if (b)
            b->Release();
    if (oldSrv)
        oldSrv->Release();
    if (oldUav)
        oldUav->Release();
    g_afRuns.fetch_add(1, std::memory_order_relaxed);
}

void ReadStaging(ID3D11DeviceContext* immediate)
{
    const uint32_t now = g_present.load();
    for (StagingSlot& s : g.afStaging)
    {
        if (!s.pending || now - s.frame < kReadbackDelay)
            continue;
        D3D11_MAPPED_SUBRESOURCE m{};
        const HRESULT hr = immediate->Map(s.tex.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
            continue;
        if (SUCCEEDED(hr))
        {
            std::memcpy(g.afValue.data(), m.pData, sizeof(float) * 4);
            g.afValid = true;
            immediate->Unmap(s.tex.Get(), 0);
        }
        s.pending = false;
    }
}

const float* Reg(const Record& r, int i) { return r.ps.data() + i * 4; }

// Called with g.mutex held.
void LogRecords()
{
    if (g.records.empty())
        return;
    std::ostringstream chain;
    for (size_t i = 0; i < g.records.size(); ++i)
    {
        const Record& r = g.records[i];
        chain << (i ? " -> " : "") << kKindNames[r.kind] << "@ctx" << r.ctx << " " << r.rtW << "x" << r.rtH;
    }
    const std::string c = chain.str();
    if (c != g.loggedChain)
    {
        Log("chain (draw order per frame, TAA / colAdj = markers): " + c);
        g.loggedChain = c;
    }
    const UINT sw = g_sceneW.load(), sh = g_sceneH.load();
    float kx = 1.0f, ky = 1.0f;
    dofmodel::BlurScale(g.s, static_cast<float>(sw), static_cast<float>(sh), kx, ky);
    const dofmodel::GpuParams gp = dofmodel::Pack(g.s, kx, ky);
    const float focus = g.afValid ? g.afValue[0] : NAN;
    for (const Record& r : g.records)
    {
        if (r.kind == kTaa || r.kind == kColAdj)
            continue;
        std::ostringstream t;
        t << std::setprecision(5) << kKindNames[r.kind] << ": rt " << r.rtW << "x" << r.rtH << " " << FormatName(r.rtFmt)
          << " |" << r.inputs;
        if (r.haveVs)
            t << " | VS gVC_ScreenSize " << Vec(r.vsScreen.data());
        if (r.rtW && sw)
            t << " | rt = scene/" << static_cast<float>(sw) / r.rtW << " x /" << static_cast<float>(sh) / std::max(1u, r.rtH)
              << ", PTDE-equivalent rt " << g.s.refWidth * r.rtW / sw << "x" << g.s.refHeight * r.rtH / std::max(1u, sh);
        if (!r.havePs)
            t << " | cb0 NO SNAPSHOT";
        else if (r.kind == kComposite || r.kind == kCompositeCB || r.kind == kDofRate || r.kind == kDofRateCB)
        {
            const float* c8 = Reg(r, 8);
            const float* c9 = Reg(r, 9);
            t << " | c7 " << Vec(Reg(r, 7)) << " c8 " << Vec(c8) << " c9 " << Vec(c9) << " c10 " << Vec(Reg(r, 10))
              << " c12 " << Vec(Reg(r, 12)) << " c66 " << Vec(Reg(r, 66)) << " c67 " << Vec(Reg(r, 67))
              << " | dist(d=0) " << dofmodel::Distance(0.0f, c8[0], c8[1]) << " dist(d=0.99) "
              << dofmodel::Distance(0.99f, c8[0], c8[1]) << " dist(d=1) " << dofmodel::Distance(1.0f, c8[0], c8[1]);
            const dofmodel::Band f = dofmodel::Far(gp, { c9[0], c9[1], c9[2] }, focus);
            t << " | far band bank [" << c9[0] << "," << c9[1] << "] x" << c9[2] << " -> applied [" << f.b << "," << f.e
              << "] x" << f.m;
        }
        else if (r.kind == kNearRate)
        {
            const float* c10 = Reg(r, 10);
            const dofmodel::Band n = dofmodel::Near(gp, { c10[0], c10[1], c10[2] }, focus);
            t << " | c8 " << Vec(Reg(r, 8)) << " c10 " << Vec(c10) << " | near band bank [" << c10[0] << ","
              << c10[1] << "] x" << c10[2] << " -> applied [" << n.b << "," << n.e << "] x" << n.m;
        }
        else if (r.kind == kGauss || r.kind == kGaussAdv)
            t << " | weights c13..c17 " << Reg(r, 13)[0] << " " << Reg(r, 14)[0] << " " << Reg(r, 15)[0] << " "
              << Reg(r, 16)[0] << " " << Reg(r, 17)[0];
        else if (r.kind == kWeightedDown)
            t << " | c12 " << Vec(Reg(r, 12));
        if (r.kind == kUnfocus || r.kind == kBlurUp || r.kind == kNearMax)
            t << " | blur spread " << (g_actBlur.load() ? "x" : "(off) x") << kx << " / " << ky;
        Log(t.str());
    }
    if (g.s.autofocus)
    {
        std::ostringstream t;
        t << std::setprecision(5) << "autofocus: focus " << (g.afValid ? g.afValue[0] : NAN) << " m, target "
          << (g.afValid ? g.afValue[1] : NAN) << " m, valid samples " << (g.afValid ? g.afValue[2] : 0.0f)
          << "/1024, dt " << g_dt.load() << " s";
        Log(t.str());
    }
}

// Called with g.mutex held.
void LogStats(double frames)
{
    std::ostringstream t;
    t << std::setprecision(3) << "draws/frame:";
    for (int k = 0; k < kKindCount; ++k)
    {
        const uint32_t n = g_draws[k].exchange(0);
        if (n)
            t << " " << kKindNames[k] << " " << n / frames;
    }
    t << " | substituted: composite/nearRate " << g_subParams.exchange(0) << ", blur " << g_subBlur.exchange(0)
      << ", autofocus dispatches " << g_afRuns.exchange(0) << ", blur skipped (scene size unknown) "
      << g_blurNoScene.exchange(0) << ", failed " << g_failed.exchange(0) << " | scene " << g_sceneW.load() << "x"
      << g_sceneH.load();
    if (g.createFailed)
        t << " | PROGRAM CREATION FAILED";
    Log(t.str());
}

// Binds `ps` with the b1 params (and the focus texture at t7). Returns true when bound; the scope then restores.
bool Substitute(ID3D11DeviceContext* context, int kind, ID3D11PixelShader*& oldPs, ID3D11Buffer*& oldB1,
                bool& t7Bound, ID3D11ShaderResourceView*& oldT7)
{
    dofmodel::GpuParams p{};
    ID3D11PixelShader* ours = nullptr;
    ID3D11Buffer* cb = nullptr;
    ID3D11ShaderResourceView* focus = nullptr;
    const bool blurKind = kind == kUnfocus || kind == kBlurUp || kind == kNearMax;
    {
        std::lock_guard lock(g.mutex);
        if (!EnsureObjects(context))
        {
            g_failed.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        float kx = 1.0f, ky = 1.0f;
        if (blurKind)
        {
            const UINT sw = g_sceneW.load(), sh = g_sceneH.load();
            if (g.s.mode == 1 && (!sw || !sh))
            {
                g_blurNoScene.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            dofmodel::BlurScale(g.s, static_cast<float>(sw), static_cast<float>(sh), kx, ky);
        }
        p = dofmodel::Pack(g.s, kx, ky);
        if (blurKind && p.blurWiden < 0.5f)
            return false; // the requested width is the game's own
        switch (kind)
        {
        case kComposite: ours = g.compositePs.Get(); break;
        case kNearRate: ours = g.nearRatePs.Get(); break;
        case kUnfocus: ours = g.unfocusPs.Get(); break;
        case kBlurUp: ours = g.blurUpPs.Get(); break;
        case kNearMax: ours = g.nearMaxPs.Get(); break;
        default: return false;
        }
        cb = g.paramsCb.Get();
        if (!blurKind && g.s.autofocus)
            focus = g.afSrv.Get();
    }
    context->PSGetShader(&oldPs, nullptr, nullptr);
    context->PSGetConstantBuffers(1, 1, &oldB1);
    context->UpdateSubresource(cb, 0, nullptr, &p, 0, 0); // whole buffer (safe on deferred contexts)
    context->PSSetConstantBuffers(1, 1, &cb);
    if (focus)
    {
        context->PSGetShaderResources(7, 1, &oldT7);
        context->PSSetShaderResources(7, 1, &focus);
        t7Bound = true;
    }
    context->PSSetShader(ours, nullptr, 0);
    (blurKind ? g_subBlur : g_subParams).fetch_add(1, std::memory_order_relaxed);
    return true;
}
} // namespace

void Configure(const std::filesystem::path& root, LogFn log, ConstantsFn constants)
{
    g.log = log;
    g.constants = constants;
    g.ini = root / "dsr_dof.ini";
    for (int k = 0; k < kKindCount; ++k)
        g_hashes[k] = ParseHash(kKindHashes[k]);
    std::lock_guard lock(g.mutex);
    ReadIni();
}

void OnPSSetShader(ID3D11DeviceContext* context, const std::array<uint8_t, 16>* hash)
{
    t_binding.context = context;
    t_binding.kind = kNone;
    if (!hash || !g_enabled.load(std::memory_order_relaxed))
        return;
    for (int k = 0; k < kKindCount; ++k)
        if (*hash == g_hashes[k])
        {
            t_binding.kind = k;
            return;
        }
}

DrawScope::DrawScope(ID3D11DeviceContext* context)
{
    if (!g_enabled.load(std::memory_order_relaxed))
        return;
    const int kind = t_binding.context == context ? t_binding.kind : kNone;
    if (kind == kNone)
        return;
    g_draws[kind].fetch_add(1, std::memory_order_relaxed);
    if (g_recordFrame.load(std::memory_order_relaxed) == g_present.load(std::memory_order_relaxed))
        RecordDraw(context, kind);
    if (kind == kComposite)
    {
        UINT w = 0, h = 0;
        DXGI_FORMAT f{};
        RtOf(context, w, h, f);
        if (w && h)
        {
            g_sceneW = w;
            g_sceneH = h;
        }
    }
    if (g_actAf.load(std::memory_order_relaxed) && (kind == kNearRate || kind == kComposite))
        RunAutofocus(context, kind == kNearRate ? 1u : 5u);
    const bool params = g_actParams.load(std::memory_order_relaxed) && (kind == kComposite || kind == kNearRate);
    const bool blur = g_actBlur.load(std::memory_order_relaxed) && (kind == kUnfocus || kind == kBlurUp || kind == kNearMax);
    if ((params || blur) && Substitute(context, kind, restorePs_, restoreB1_, t7Bound_, restoreT7_))
    {
        context_ = context;
        substituted_ = true;
    }
}

DrawScope::~DrawScope()
{
    if (!substituted_)
        return;
    if (t7Bound_)
    {
        context_->PSSetShaderResources(7, 1, &restoreT7_);
        if (restoreT7_)
            restoreT7_->Release();
    }
    context_->PSSetConstantBuffers(1, 1, &restoreB1_);
    context_->PSSetShader(restorePs_, nullptr, 0); // through the hook: the binding is the game's program again
    if (restoreB1_)
        restoreB1_->Release();
    if (restorePs_)
        restorePs_->Release();
}

void OnPresent(ID3D11DeviceContext* immediate)
{
    const uint32_t frame = g_present.fetch_add(1) + 1;
    using Clock = std::chrono::steady_clock;
    static Clock::time_point lastPresent = Clock::now(), lastLog = Clock::now();
    static uint32_t lastLogFrame = 0;
    const auto now = Clock::now();
    g_dt = static_cast<float>(std::clamp(std::chrono::duration<double>(now - lastPresent).count(), 0.0, 0.1));
    lastPresent = now;
    std::lock_guard lock(g.mutex);
    static IniStamp stamp; // under g.mutex
    if (frame % 120 == 0 && stamp.Changed(g.ini))
        ReadIni();
    if (immediate)
        ReadStaging(immediate);
    if (!g.recon)
    {
        if ((g_actParams.load() || g_actBlur.load()) && static_cast<int32_t>(frame - g_statsDue.load()) >= 0)
        {
            g_statsDue = frame + 3600;
            LogStats(std::max(1u, frame - lastLogFrame));
            lastLogFrame = frame;
        }
        g.records.clear();
        return;
    }
    if (std::chrono::duration<double>(now - lastLog).count() < g.logSeconds)
        return;
    lastLog = now;
    LogStats(std::max(1u, frame - lastLogFrame));
    lastLogFrame = frame;
    LogRecords();
    g.records.clear();
    g.recordCtx.clear();
    g_recordFrame = frame; // record the draws issued from now until the next present
}
} // namespace dof
