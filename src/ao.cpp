#include "ao.h"

#include "ao_probe.h"
#include "rc_merge.h"
#include "rc/generated/g_aoBlur.h"
#include "rc/generated/g_aoBlurSplit.h"
#include "rc/generated/g_aoDepth.h"
#include "rc/generated/g_aoMain.h"

#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace ao
{
namespace
{
using Microsoft::WRL::ComPtr;

struct Settings
{
    bool enabled = false;
    float radius = 1.5f, maxRadius = 0.35f; // max radius: fraction of the screen height
    uint32_t slices = 2, steps = 4; // rc_merge_test: as cheap as 1 x 8, less noisy; 2 x 8 about 1.6x the cost
    float thicknessMin = 0.15f, thicknessScale = 0.03f;
    float power = 1.0f, strength = 1.0f, blurTolerance = 0.05f, fadeDistance = 200.0f;
    float mipOffset = 3.3f; // depth mip for a sample at offset o px: log2(o) - mipOffset (XeGTAO); large = mip 0 only
    bool nearSplit = true;  // P2: near AO within RC's c0 interval into t8.G / B (needs RC's split constants)
    uint32_t nearSteps = 3; // per side, one per octave inward from 2 t0 (slice 0 only; rc_merge_test: 3 is within 0.01 of 32)
    bool familyB = true;    // P3: our AO also at PS t28 for the patched family B programs (--rc-ao-b)
    // Player light AO (patch_shaders.py --player-ao): lerp(1, AO, s) on the player-attached light's diffuse / specular
    float playerLight = 1.0f, playerLightSpec = 0.5f;
};

struct Constants
{
    float screen[4];
    float proj[4];
    float radius[4];
    float shape[4];
    uint32_t info[4];
    float pad[4];
};
static_assert(sizeof(Constants) == 96, "AoParams layout");

struct ContextFrame
{
    ComPtr<ID3D11ShaderResourceView> depth;
    bool replacing = false;
};

LogFn g_log = nullptr;
ProjectionFn g_projection = nullptr;
std::filesystem::path g_ini;
std::mutex g_mutex;
Settings g_set;
uint64_t g_prepares = 0;
uint32_t g_frame = 0;
std::unordered_map<ID3D11DeviceContext*, ContextFrame> g_frames;

// GPU resources (created on first use, recreated on a size change).
ComPtr<ID3D11Device> g_device;
ComPtr<ID3D11ComputeShader> g_depthCs, g_main, g_blur, g_blurSplit;
ComPtr<ID3D11Buffer> g_cb;
ComPtr<ID3D11Texture2D> g_raw;
ComPtr<ID3D11ShaderResourceView> g_rawSrv;
ComPtr<ID3D11UnorderedAccessView> g_rawUav;
ComPtr<ID3D11Texture2D> g_near; // P2 split: near AO G / B (ao.hlsl AoPackNear)
ComPtr<ID3D11ShaderResourceView> g_nearSrv;
ComPtr<ID3D11UnorderedAccessView> g_nearUav;
constexpr UINT kMips = 5; // ao.hlsl kMips (CSAoDepth writes u0..u4)
ComPtr<ID3D11Texture2D> g_mips;            // view-depth pyramid, R32F
ComPtr<ID3D11ShaderResourceView> g_mipsSrv; // all mips
ComPtr<ID3D11UnorderedAccessView> g_mipUav[kMips];
UINT g_mipCount = 0;
UINT g_width = 0, g_height = 0;
bool g_failed = false; // resource failure or an output / depth size mismatch: the game's SSAO stays for good
// For RC (other thread): when our AO last ran with the near split, and its FadeDistance.
std::atomic<uint64_t> g_splitTick{0};
std::atomic<float> g_fadeDistanceShared{200.0f}, g_radiusShared{1.5f};
// Player light AO strengths for the light tagger (rc_voxel.cpp OnLightWrite, immediate context): [AO] PlayerLight /
// PlayerLightSpec, published at Configure and at every settings re-read, whether or not our AO is enabled.
std::atomic<float> g_playerLightShared{1.0f}, g_playerLightSpecShared{0.5f};
// Family B (P3): an SRV on the texture our last run wrote, when that was, and the contexts it is bound on.
constexpr UINT kFamilyBSlot = 28;
constexpr uint64_t kFamilyBMaxAgeMs = 250;
std::mutex g_bindMutex;
ComPtr<ID3D11Resource> g_outRes;
ComPtr<ID3D11ShaderResourceView> g_outSrv;
std::atomic<uint64_t> g_outTick{0};
std::unordered_map<ID3D11DeviceContext*, bool> g_famBBound;

void Log(const std::string& s)
{
    if (g_log)
        g_log("[ao] " + s);
}

float ReadFloat(const wchar_t* key, float fallback)
{
    wchar_t buffer[64] = {};
    GetPrivateProfileStringW(L"AO", key, L"", buffer, 64, g_ini.wstring().c_str());
    if (!buffer[0])
        return fallback;
    wchar_t* end = nullptr;
    const float v = std::wcstof(buffer, &end);
    return end != buffer ? v : fallback;
}

Settings ReadSettings()
{
    Settings s;
    const auto ini = g_ini.wstring();
    s.enabled = GetPrivateProfileIntW(L"AO", L"Enabled", 0, ini.c_str()) != 0;
    s.radius = std::clamp(ReadFloat(L"Radius", s.radius), 0.05f, 20.0f);
    s.maxRadius = std::clamp(ReadFloat(L"MaxRadius", s.maxRadius), 0.01f, 1.0f);
    s.slices = std::clamp<uint32_t>(GetPrivateProfileIntW(L"AO", L"Slices", s.slices, ini.c_str()), 1u, 8u);
    s.steps = std::clamp<uint32_t>(GetPrivateProfileIntW(L"AO", L"Steps", s.steps, ini.c_str()), 1u, 32u);
    s.thicknessMin = std::max(ReadFloat(L"ThicknessMin", s.thicknessMin), 0.0f);
    s.thicknessScale = std::max(ReadFloat(L"ThicknessScale", s.thicknessScale), 0.0f);
    s.power = std::clamp(ReadFloat(L"Power", s.power), 0.1f, 8.0f);
    s.strength = std::clamp(ReadFloat(L"Strength", s.strength), 0.0f, 1.0f);
    s.blurTolerance = std::clamp(ReadFloat(L"BlurTolerance", s.blurTolerance), 0.001f, 1.0f);
    s.fadeDistance = std::max(ReadFloat(L"FadeDistance", s.fadeDistance), 0.0f);
    s.mipOffset = std::clamp(ReadFloat(L"MipOffset", s.mipOffset), 0.0f, 32.0f);
    s.nearSplit = GetPrivateProfileIntW(L"AO", L"NearSplit", 1, ini.c_str()) != 0;
    s.nearSteps = std::clamp<uint32_t>(GetPrivateProfileIntW(L"AO", L"NearSteps", s.nearSteps, ini.c_str()), 1u, 16u);
    s.familyB = GetPrivateProfileIntW(L"AO", L"FamilyB", 1, ini.c_str()) != 0;
    s.playerLight = std::clamp(ReadFloat(L"PlayerLight", s.playerLight), 0.0f, 1.0f);
    s.playerLightSpec = std::clamp(ReadFloat(L"PlayerLightSpec", s.playerLightSpec), 0.0f, 1.0f);
    return s;
}

void PublishShared(const Settings& s)
{
    g_playerLightShared.store(s.playerLight, std::memory_order_relaxed);
    g_playerLightSpecShared.store(s.playerLightSpec, std::memory_order_relaxed);
}

std::string SettingsText(const Settings& s)
{
    std::ostringstream t;
    t << "Enabled " << s.enabled << ", Radius " << s.radius << " m, MaxRadius " << s.maxRadius << " of height, Slices "
      << s.slices << ", Steps " << s.steps << ", thickness " << s.thicknessMin << "+" << s.thicknessScale
      << "z, Power " << s.power << ", Strength " << s.strength << ", BlurTolerance " << s.blurTolerance
      << ", FadeDistance " << s.fadeDistance << " m, MipOffset " << s.mipOffset << ", NearSplit " << s.nearSplit
      << ", NearSteps " << s.nearSteps << ", FamilyB " << s.familyB << ", PlayerLight " << s.playerLight
      << ", PlayerLightSpec " << s.playerLightSpec;
    return t.str();
}

bool EnsureResources(ID3D11DeviceContext* context, UINT width, UINT height) // g_mutex held
{
    if (g_failed)
        return false;
    if (!g_device)
    {
        context->GetDevice(&g_device);
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = sizeof(Constants);
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (!g_device || FAILED(g_device->CreateComputeShader(g_aoDepth, sizeof(g_aoDepth), nullptr, &g_depthCs)) ||
            FAILED(g_device->CreateComputeShader(g_aoMain, sizeof(g_aoMain), nullptr, &g_main)) ||
            FAILED(g_device->CreateComputeShader(g_aoBlur, sizeof(g_aoBlur), nullptr, &g_blur)) ||
            FAILED(g_device->CreateComputeShader(g_aoBlurSplit, sizeof(g_aoBlurSplit), nullptr, &g_blurSplit)) ||
            FAILED(g_device->CreateBuffer(&bd, nullptr, &g_cb)))
        {
            g_failed = true;
            Log("shader / constant buffer creation FAILED: the game's SSAO stays");
            return false;
        }
    }
    if (g_raw && g_width == width && g_height == height)
        return true;
    g_raw.Reset();
    g_rawSrv.Reset();
    g_rawUav.Reset();
    g_near.Reset();
    g_nearSrv.Reset();
    g_nearUav.Reset();
    g_mips.Reset();
    g_mipsSrv.Reset();
    for (auto& u : g_mipUav)
        u.Reset();
    // Mips: 5, or fewer on a tiny target (a mip must be >= 1x1). Unused UAV slots of CSAoDepth stay null.
    UINT mipCount = 1;
    while (mipCount < kMips && (std::max(width, height) >> mipCount) >= 1)
        ++mipCount;
    D3D11_TEXTURE2D_DESC md{};
    md.Width = width;
    md.Height = height;
    md.MipLevels = mipCount;
    md.ArraySize = 1;
    md.Format = DXGI_FORMAT_R32_FLOAT;
    md.SampleDesc.Count = 1;
    md.Usage = D3D11_USAGE_DEFAULT;
    md.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    bool mipsOk = SUCCEEDED(g_device->CreateTexture2D(&md, nullptr, &g_mips)) &&
        SUCCEEDED(g_device->CreateShaderResourceView(g_mips.Get(), nullptr, &g_mipsSrv));
    for (UINT m = 0; mipsOk && m < mipCount; ++m)
    {
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_R32_FLOAT;
        ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        ud.Texture2D.MipSlice = m;
        mipsOk = SUCCEEDED(g_device->CreateUnorderedAccessView(g_mips.Get(), &ud, &g_mipUav[m]));
    }
    if (!mipsOk)
    {
        g_failed = true;
        Log("depth pyramid creation FAILED: the game's SSAO stays");
        return false;
    }
    g_mipCount = mipCount;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = width;
    td.Height = height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R32_UINT; // ao.hlsl AoPackRaw: view z (half), visibility, slice weight; AoPackNear
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(g_device->CreateTexture2D(&td, nullptr, &g_raw)) ||
        FAILED(g_device->CreateShaderResourceView(g_raw.Get(), nullptr, &g_rawSrv)) ||
        FAILED(g_device->CreateUnorderedAccessView(g_raw.Get(), nullptr, &g_rawUav)) ||
        FAILED(g_device->CreateTexture2D(&td, nullptr, &g_near)) ||
        FAILED(g_device->CreateShaderResourceView(g_near.Get(), nullptr, &g_nearSrv)) ||
        FAILED(g_device->CreateUnorderedAccessView(g_near.Get(), nullptr, &g_nearUav)))
    {
        g_failed = true;
        Log("AO texture creation FAILED: the game's SSAO stays");
        return false;
    }
    g_width = width;
    g_height = height;
    Log("AO textures " + std::to_string(width) + "x" + std::to_string(height) + " ready");
    return true;
}

bool TextureSize(ID3D11View* view, UINT& w, UINT& h)
{
    if (!view)
        return false;
    ComPtr<ID3D11Resource> r;
    view->GetResource(&r);
    ComPtr<ID3D11Texture2D> t;
    if (!r || FAILED(r.As(&t)))
        return false;
    D3D11_TEXTURE2D_DESC d{};
    t->GetDesc(&d);
    w = d.Width;
    h = d.Height;
    return true;
}

// Family B: an SRV on what `output` views (same format and mip), created once per texture; then marks this frame's AO
// as fresh for OnSceneTargets.
void PublishOutput(ID3D11UnorderedAccessView* output)
{
    ComPtr<ID3D11Resource> res;
    output->GetResource(&res);
    std::lock_guard lock(g_bindMutex);
    if (res.Get() != g_outRes.Get())
    {
        g_outSrv.Reset();
        g_outRes = res;
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        output->GetDesc(&ud);
        if (ud.ViewDimension == D3D11_UAV_DIMENSION_TEXTURE2D && g_device)
        {
            D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
            sd.Format = ud.Format;
            sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sd.Texture2D.MostDetailedMip = ud.Texture2D.MipSlice;
            sd.Texture2D.MipLevels = 1;
            if (FAILED(g_device->CreateShaderResourceView(res.Get(), &sd, &g_outSrv)))
                g_outSrv.Reset();
        }
        Log(g_outSrv ? "family B AO: t28 view created (format " + std::to_string(int(ud.Format)) + ")"
                     : "family B AO: no view on the AO output; family B stays without AO");
    }
    g_outTick.store(g_outSrv ? GetTickCount64() : 0, std::memory_order_relaxed);
}

// Runs our two passes on `context`, writing `output` (the game's BlurUpsample UAV). CS state touched is restored.
void Run(ID3D11DeviceContext* context, ID3D11ShaderResourceView* depth, ID3D11UnorderedAccessView* output,
    const Settings& s, const float proj[4], uint32_t frame)
{
    // Save what we change.
    ComPtr<ID3D11ComputeShader> oldShader;
    ID3D11ClassInstance* oldInstances[256] = {};
    UINT oldInstanceCount = 256;
    context->CSGetShader(&oldShader, oldInstances, &oldInstanceCount);
    ComPtr<ID3D11Buffer> oldCb;
    context->CSGetConstantBuffers(0, 1, &oldCb);
    ID3D11ShaderResourceView* oldSrvs[2] = {};
    context->CSGetShaderResources(0, 2, oldSrvs);
    ID3D11UnorderedAccessView* oldUavs[kMips] = {};
    context->CSGetUnorderedAccessViews(0, kMips, oldUavs);

    Constants c{};
    c.screen[0] = float(g_width);
    c.screen[1] = float(g_height);
    c.screen[2] = 1.0f / float(g_width);
    c.screen[3] = 1.0f / float(g_height);
    for (int i = 0; i < 4; ++i)
        c.proj[i] = proj[i];
    c.radius[0] = s.radius;
    c.radius[1] = s.maxRadius * float(g_height);
    c.radius[2] = s.thicknessMin;
    c.radius[3] = s.thicknessScale;
    c.shape[0] = s.power;
    c.shape[1] = s.strength;
    c.shape[2] = s.blurTolerance;
    c.shape[3] = s.fadeDistance;
    c.info[0] = s.slices;
    c.info[1] = s.steps;
    c.info[2] = frame;
    c.pad[0] = std::exp2(-s.mipOffset);
    c.pad[1] = float(g_mipCount - 1);
    // Near split (P2): RC's wanted c0 cell per metre of depth (its last frame), so the main pass picks the same LOD
    // level, hence the same t0, per pixel as CSGather. None (0): G = B = R.
    float cellPerZ = 0.0f;
    const bool split = s.nearSplit && rc::AoSplitConstants(cellPerZ);
    c.pad[2] = split ? cellPerZ : 0.0f;
    c.pad[3] = float(s.nearSteps);
    g_splitTick.store(split ? GetTickCount64() : 0, std::memory_order_relaxed);
    g_fadeDistanceShared.store(s.fadeDistance, std::memory_order_relaxed);
    g_radiusShared.store(s.radius, std::memory_order_relaxed);
    context->UpdateSubresource(g_cb.Get(), 0, nullptr, &c, 0, 0);

    ID3D11Buffer* cb = g_cb.Get();
    ID3D11ShaderResourceView* nullSrvs[2] = {};
    ID3D11UnorderedAccessView* nullUavs[kMips] = {};
    const UINT gx = (g_width + 7) / 8, gy = (g_height + 7) / 8;
    context->CSSetConstantBuffers(0, 1, &cb);

    // Depth pyramid (16x16 groups, one mip-4 texel each).
    aoprobe::StampOwnPass(context, 0);
    context->CSSetShader(g_depthCs.Get(), nullptr, 0);
    ID3D11UnorderedAccessView* mips[kMips] = {};
    for (UINT m = 0; m < kMips; ++m)
        mips[m] = g_mipUav[m].Get();
    context->CSSetUnorderedAccessViews(0, kMips, mips, nullptr);
    context->CSSetShaderResources(0, 1, &depth);
    context->Dispatch((g_width + 15) / 16, (g_height + 15) / 16, 1);

    // Main. The pyramid's UAVs come off before its SRV goes on (D3D would null the SRV otherwise).
    aoprobe::StampOwnPass(context, 1);
    context->CSSetUnorderedAccessViews(0, kMips, nullUavs, nullptr);
    ID3D11ShaderResourceView* mipsSrv = g_mipsSrv.Get();
    context->CSSetShaderResources(0, 1, &mipsSrv);
    context->CSSetShader(g_main.Get(), nullptr, 0);
    ID3D11UnorderedAccessView* raw[2] = { g_rawUav.Get(), split ? g_nearUav.Get() : nullptr };
    context->CSSetUnorderedAccessViews(0, 2, raw, nullptr);
    context->Dispatch(gx, gy, 1);

    aoprobe::StampOwnPass(context, 2);
    context->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
    ID3D11ShaderResourceView* rawSrv[2] = { g_rawSrv.Get(), split ? g_nearSrv.Get() : nullptr };
    context->CSSetShaderResources(0, 2, rawSrv);
    context->CSSetShader(split ? g_blurSplit.Get() : g_blur.Get(), nullptr, 0);
    context->CSSetUnorderedAccessViews(0, 1, &output, nullptr);
    context->Dispatch(gx, gy, 1);

    // Restore.
    context->CSSetShaderResources(0, 2, nullSrvs);
    context->CSSetUnorderedAccessViews(0, kMips, oldUavs, nullptr);
    for (auto* u : oldUavs)
        if (u)
            u->Release();
    context->CSSetShaderResources(0, 2, oldSrvs);
    for (auto* v : oldSrvs)
        if (v)
            v->Release();
    ID3D11Buffer* ocb = oldCb.Get();
    context->CSSetConstantBuffers(0, 1, &ocb);
    context->CSSetShader(oldShader.Get(), oldInstances, oldInstanceCount);
    for (UINT i = 0; i < oldInstanceCount && i < 256; ++i)
        if (oldInstances[i])
            oldInstances[i]->Release();
}
} // namespace

void Configure(const std::filesystem::path& root, LogFn log, ProjectionFn projection)
{
    g_log = log;
    g_projection = projection;
    g_ini = root / "dsr_rc.ini";
    std::lock_guard lock(g_mutex);
    g_set = ReadSettings();
    PublishShared(g_set);
    Log("settings: " + SettingsText(g_set));
}

bool BeforeGamePass(ID3D11DeviceContext* context, GamePass pass)
{
    if (!context)
        return false;
    if (pass == GamePass::Prepare)
    {
        Settings s;
        {
            std::lock_guard lock(g_mutex);
            if (++g_prepares % 120 == 0)
            {
                const Settings fresh = ReadSettings();
                if (SettingsText(fresh) != SettingsText(g_set))
                    Log("settings reloaded: " + SettingsText(fresh));
                g_set = fresh;
                PublishShared(g_set);
            }
            s = g_set;
        }
        ComPtr<ID3D11ShaderResourceView> depth;
        if (s.enabled)
            context->CSGetShaderResources(0, 1, &depth);
        float proj[4] = {};
        const bool haveProj = g_projection && g_projection(proj) && proj[0] > 0.0f && proj[1] > 0.0f && proj[2] != 0.0f;
        UINT w = 0, h = 0;
        const bool ok = s.enabled && depth && haveProj && TextureSize(depth.Get(), w, h);
        std::lock_guard lock(g_mutex);
        ContextFrame& f = g_frames[context];
        f.depth = ok ? depth : nullptr;
        f.replacing = ok && EnsureResources(context, w, h);
        static bool loggedWhy = false;
        if (s.enabled && !f.replacing && !loggedWhy)
        {
            loggedWhy = true;
            Log(std::string("not replacing yet: ") + (!depth ? "no depth at t0" : !haveProj ? "no camera projection" :
                "resources"));
        }
        return false;
    }
    std::unique_lock lock(g_mutex);
    const auto it = g_frames.find(context);
    if (it == g_frames.end() || !it->second.replacing)
        return false;
    if (pass == GamePass::Render || pass == GamePass::BlendOut)
        return true;
    if (pass != GamePass::BlurUpsample)
        return false;
    ContextFrame& f = it->second;
    f.replacing = false;
    ComPtr<ID3D11ShaderResourceView> depth = f.depth;
    f.depth.Reset();
    const Settings s = g_set;
    const uint32_t frame = ++g_frame;
    lock.unlock();

    ComPtr<ID3D11UnorderedAccessView> output;
    context->CSGetUnorderedAccessViews(0, 1, &output);
    UINT w = 0, h = 0;
    float proj[4] = {};
    if (!output || !TextureSize(output.Get(), w, h) || w != g_width || h != g_height || !g_projection ||
        !g_projection(proj))
    {
        {
            std::lock_guard relock(g_mutex);
            g_failed = true; // from the next frame on, nothing is skipped
        }
        Log("BlurUpsample output " + std::to_string(w) + "x" + std::to_string(h) + " does not match the depth " +
            std::to_string(g_width) + "x" + std::to_string(g_height) + ": replacement off for this session (this one "
            "frame keeps a stale AO)");
        return false; // the game's BlurUpsample runs on its (skipped) inputs: stale for this frame only
    }
    Run(context, depth.Get(), output.Get(), s, proj, frame);
    if (s.familyB)
        PublishOutput(output.Get());
    else
        g_outTick.store(0, std::memory_order_relaxed); // t28 unbound from the next scene pass: family B vanilla
    static bool logged = false;
    if (!logged)
    {
        logged = true;
        Log("replacing the game's SSAO (" + std::to_string(w) + "x" + std::to_string(h) + "): " + SettingsText(s));
    }
    return true;
}
bool SplitActive()
{
    const uint64_t t = g_splitTick.load(std::memory_order_relaxed);
    return t != 0 && GetTickCount64() - t < 500;
}

float FadeDistance()
{
    return g_fadeDistanceShared.load(std::memory_order_relaxed);
}

float Radius()
{
    return g_radiusShared.load(std::memory_order_relaxed);
}

void PlayerLightStrength(float& diffuse, float& specular)
{
    diffuse = g_playerLightShared.load(std::memory_order_relaxed);
    specular = g_playerLightSpecShared.load(std::memory_order_relaxed);
}

void OnSceneTargets(ID3D11DeviceContext* context, bool mainPass)
{
    if (!context)
        return;
    const uint64_t tick = g_outTick.load(std::memory_order_relaxed);
    const bool fresh = tick != 0 && GetTickCount64() - tick < kFamilyBMaxAgeMs;
    std::lock_guard lock(g_bindMutex);
    bool& bound = g_famBBound[context];
    if (mainPass && fresh && g_outSrv)
    {
        ID3D11ShaderResourceView* srv = g_outSrv.Get();
        context->PSSetShaderResources(kFamilyBSlot, 1, &srv);
        bound = true;
    }
    else if (bound)
    {
        ID3D11ShaderResourceView* none = nullptr;
        context->PSSetShaderResources(kFamilyBSlot, 1, &none);
        bound = false;
    }
}
} // namespace ao
