// New TAA resolve at the game's TAA draw (include/taa.h, docs/taa-contract.md). CAS: src/cas.cpp (after the tonemap).
#include "taa.h"
#include "prof.h"

#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <sstream>

#if __has_include("taa/generated/g_taaResolvePS.h")
#include "taa/generated/g_taaResolvePS.h"
#include "ini_stamp.h"
#define TAA_HAVE_RESOLVE 1
#else
#define TAA_HAVE_RESOLVE 0
#endif

using Microsoft::WRL::ComPtr;

namespace taa
{
namespace
{
constexpr uint32_t kReloadEvery = 30; // presents

struct Settings
{
    int mode = 1;
    float blend = 0.06f;
    float blendMax = 0.25f;
    float clip = 1.0f;
    float historySharpness = 1.0f;
    float antiFlicker = 0.5f;
    bool unjitterObjectMotion = true;
    int jitterPhases = 8;
    float jitterScale = 1.0f;
    int debug = 0;
    // Resolve knobs from lane taa-resolve (docs/taa-resolve-integration.md, Params3..5). Ini 0 = off for the
    // switches (sent to the shader as -1: the shader reads 0 as "built-in default").
    float velRef = 8.0f;          // px/frame at which the moving weight / motion clip are reached
    float thinLock = 1.0f;        // thin-feature lock strength
    float reactive = 0.5f;        // extra current weight for clipped, motionless content (particles)
    float jitterWeight = 0.5f;    // weight by sample distance to the pixel centre
    float spatialFallback = 1.0f; // jitter-aware 3x3 reconstruction where history is rejected
    float clipGammaMotion = 0.75f;
    float disoccTol = 0.1f;       // relative depth disocclusion tolerance
    float lockFrames = 12.0f;
    float lockMaxVel = 1.5f;
    bool operator==(const Settings&) const = default; // not memcmp: the bool leaves padding
};

struct History
{
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11RenderTargetView> rtv;
};

// Matches cbuffer TaaParams : register(b1) in docs/taa-contract.md 4.3 (append only).
struct TaaParams
{
    float size[4];
    float jitter[4];
    float objMotionJitterUv[4];
    float params0[4];
    float params1[4];
    float params2[4];
    float params3[4]; // VelRefPx, LockStrength, Reactive, JitterWeight (lane taa-resolve)
    float params4[4]; // SpatialFallback, reserved (0), ClipGammaMotion, DisoccTol
    float params5[4]; // LockFrames, LockMaxVelPx, FrameScale (frame time x 60), 0
};
static_assert(sizeof(TaaParams) == 144);

LogFn g_log = nullptr;
std::filesystem::path g_ini;
std::mutex g_mutex; // settings snapshot, resources, identity tracking
Settings g_set;
std::atomic<bool> g_modeNew{ false };
std::atomic<bool> g_wantsJitter{ false };
std::atomic<bool> g_wantsSplit{ false };
std::atomic<uint32_t> g_phases{ 8 };
std::atomic<float> g_jitterScale{ 1.0f };
std::atomic<bool> g_reload{ true };
std::atomic<uint32_t> g_presents{ 0 };
std::atomic<bool> g_resetPending{ true };

ID3D11Device* g_device = nullptr;
bool g_failed = false;
ComPtr<ID3D11PixelShader> g_resolvePs;
ComPtr<ID3D11SamplerState> g_linear;
ComPtr<ID3D11Buffer> g_cbTaa;
std::array<History, 2> g_history;     // RGBA16F, Mode 1
UINT g_width = 0, g_height = 0;

// Identity checks (record order): is t1 the previous TAA draw's RTV0, t4 its RTV1?
ID3D11Resource* g_prevRtv0 = nullptr; // raw pointers, compared only
ID3D11Resource* g_prevRtv1 = nullptr;
uint64_t g_checkFrames = 0, g_t1Match = 0, g_t4Match = 0;
bool g_t1Verified = false, g_t4Verified = false;
int g_lastPlanMode = -1;
uint64_t g_planned = 0, g_resolved = 0, g_rejected = 0;

// Execute-order state (immediate context, or whichever context writes the constants).
int g_lastWritten = -1;
float g_prevJitter[2] = {};
uint32_t g_frameIndex = 0;

void Log(const std::string& s)
{
    if (g_log)
        g_log("[taa] " + s);
}

float ReadFloat(const wchar_t* key, float fallback, float lo, float hi)
{
    wchar_t buffer[64] = {};
    GetPrivateProfileStringW(L"TAA", key, L"", buffer, 64, g_ini.wstring().c_str());
    if (!buffer[0])
        return fallback;
    wchar_t* end = nullptr;
    const float v = std::wcstof(buffer, &end);
    return end != buffer && std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}

int ReadInt(const wchar_t* key, int fallback, int lo, int hi)
{
    return std::clamp(static_cast<int>(GetPrivateProfileIntW(L"TAA", key, fallback, g_ini.wstring().c_str())), lo, hi);
}

void WriteDefaultIni()
{
    if (std::filesystem::exists(g_ini))
        return;
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_ini.wstring().c_str(), L"w") != 0 || !f)
        return;
    std::fputs("[TAA]\n"
               "; 0 = the game's own TAA (as vanilla, no jitter), 1 = the new TAA resolve (jittered, default). Live.\n"
               "Mode=1\n"
               "; New resolve: minimum current-frame weight (lower = steadier but more ghosting), 0.02..0.25\n"
               "Blend=0.06\n"
               "; New resolve: current-frame weight for fast-moving pixels (reached at VelRef), Blend..1\n"
               "BlendMax=0.25\n"
               "; New resolve: variance clip width, 0.5..2 (lower = less ghosting, more flicker)\n"
               "Clip=1.0\n"
               "; New resolve: history resampling sharpness, 0 = bilinear .. 1 = Catmull-Rom\n"
               "HistorySharpness=1.0\n"
               "; New resolve: luma-weighted blend (fights flicker on bright edges), 0..1\n"
               "AntiFlicker=0.5\n"
               "; 1 = remove the jitter baked into the game's object motion vectors (characters)\n"
               "UnjitterObjectMotion=1\n"
               "; Jitter sequence length (Halton 2,3), 4..32, and amplitude 0..1 (0 = no jitter)\n"
               "JitterPhases=8\n"
               "JitterScale=1.0\n"
               "; Resolve debug view: 0 off, 1 velocity / lock, 2 current weight, 3 rejected / disoccluded / reactive\n"
               "Debug=0\n"
               "; Thin-feature lock (railings, wires), 0 = off .. 1\n"
               "ThinLock=1.0\n"
               "; Particles / fog: extra current weight where the history was clipped far, 0 = off .. 2\n"
               "Reactive=0.5\n"
               "; Motion (px/frame) at which the moving-pixel weight and clip width are reached, 1..64\n"
               "VelRef=8\n"
               "; Weight by jitter sample distance to the pixel centre, 0 = off .. 1\n"
               "JitterWeight=0.5\n"
               "; Spatial 3x3 reconstruction where history is rejected, 0 = off (raw sample) .. 1\n"
               "SpatialFallback=1.0\n"
               "; Clip width multiplier at VelRef, 0.25..2\n"
               "ClipGammaMotion=0.75\n"
               "; Depth disocclusion tolerance (relative), 0 = off, 0.02..0.5\n"
               "DisoccTol=0.1\n"
               "; Thin-feature lock lifetime (frames, 2..32) and the motion above which it lets go (px/frame, 0..8)\n"
               "LockFrames=12\n"
               "LockMaxVel=1.5\n"
               "\n"
               "[CAS]\n"
               "; AMD CAS sharpening on the final image, before the HUD (src/cas.cpp), 0 = off .. 1. Live.\n"
               "Sharpness=0.5\n"
               "; 0 = AMD's knob (any value above 0 starts at CAS's lowest strength), 1 = continuous from off\n"
               "Ramp=0\n",
        f);
    std::fclose(f);
}

void ReloadLocked()
{
    Settings s;
    s.mode = ReadInt(L"Mode", 1, 0, 1);
    s.blend = ReadFloat(L"Blend", 0.06f, 0.02f, 0.25f);
    s.blendMax = std::max(s.blend, ReadFloat(L"BlendMax", 0.25f, 0.02f, 1.0f));
    s.clip = ReadFloat(L"Clip", 1.0f, 0.5f, 2.0f);
    s.historySharpness = ReadFloat(L"HistorySharpness", 1.0f, 0.0f, 1.0f);
    s.antiFlicker = ReadFloat(L"AntiFlicker", 0.5f, 0.0f, 1.0f);
    s.unjitterObjectMotion = ReadInt(L"UnjitterObjectMotion", 1, 0, 1) != 0;
    s.jitterPhases = ReadInt(L"JitterPhases", 8, 4, 32);
    s.jitterScale = ReadFloat(L"JitterScale", 1.0f, 0.0f, 1.0f);
    s.debug = ReadInt(L"Debug", 0, 0, 3);
    s.velRef = ReadFloat(L"VelRef", 8.0f, 1.0f, 64.0f);
    s.thinLock = ReadFloat(L"ThinLock", 1.0f, 0.0f, 1.0f);
    s.reactive = ReadFloat(L"Reactive", 0.5f, 0.0f, 2.0f);
    s.jitterWeight = ReadFloat(L"JitterWeight", 0.5f, 0.0f, 1.0f);
    s.spatialFallback = ReadFloat(L"SpatialFallback", 1.0f, 0.0f, 1.0f);
    s.clipGammaMotion = ReadFloat(L"ClipGammaMotion", 0.75f, 0.25f, 2.0f);
    s.disoccTol = ReadFloat(L"DisoccTol", 0.1f, 0.0f, 0.5f);
    if (s.disoccTol > 0.0f)
        s.disoccTol = std::max(s.disoccTol, 0.02f);
    s.lockFrames = ReadFloat(L"LockFrames", 12.0f, 2.0f, 32.0f);
    s.lockMaxVel = ReadFloat(L"LockMaxVel", 1.5f, 0.0f, 8.0f);
    const bool changed = !(s == g_set);
    if (s.mode != g_set.mode)
        g_resetPending = true;
    g_set = s;
    const bool modeNew = s.mode == 1 && TAA_HAVE_RESOLVE;
    g_modeNew = modeNew;
    g_wantsJitter = modeNew && s.jitterScale > 0.0f;
    g_wantsSplit = modeNew;
    g_phases = static_cast<uint32_t>(s.jitterPhases);
    g_jitterScale = s.jitterScale;
    static bool first = true;
    if (changed || first)
    {
        std::ostringstream t;
        t << "settings: Mode " << s.mode << (s.mode == 1 && !TAA_HAVE_RESOLVE ? " (resolve shader not built: vanilla)" : "")
          << ", Blend " << s.blend << ", BlendMax " << s.blendMax << ", Clip " << s.clip << ", HistorySharpness " << s.historySharpness
          << ", AntiFlicker " << s.antiFlicker << ", UnjitterObjectMotion " << s.unjitterObjectMotion
          << ", JitterPhases " << s.jitterPhases << ", JitterScale " << s.jitterScale << ", Debug " << s.debug
          << ", ThinLock " << s.thinLock << ", Reactive " << s.reactive << ", VelRef " << s.velRef << ", JitterWeight "
          << s.jitterWeight << ", SpatialFallback " << s.spatialFallback
          << ", ClipGammaMotion " << s.clipGammaMotion << ", DisoccTol " << s.disoccTol << ", LockFrames " << s.lockFrames
          << ", LockMaxVel " << s.lockMaxVel;
        Log(t.str());
        first = false;
    }
}

bool EnsureDeviceObjectsLocked()
{
    if (g_failed || !g_device)
        return false;
    if (g_cbTaa)
        return true;
    bool ok = true;
#if TAA_HAVE_RESOLVE
    ok &= SUCCEEDED(g_device->CreatePixelShader(g_taaResolvePS, sizeof(g_taaResolvePS), nullptr, &g_resolvePs));
#endif
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = 0.0f;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    ok &= SUCCEEDED(g_device->CreateSamplerState(&sd, &g_linear));
    D3D11_BUFFER_DESC bd{};
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.ByteWidth = sizeof(TaaParams);
    ok &= SUCCEEDED(g_device->CreateBuffer(&bd, nullptr, &g_cbTaa));
    if (!ok)
    {
        g_failed = true;
        g_cbTaa.Reset();
        Log("could not create the TAA shaders / states; the game's TAA stays in use.");
        return false;
    }
    Log(std::string("ready: resolve ") + (TAA_HAVE_RESOLVE ? "built" : "missing"));
    return true;
}

bool MakeTarget(History& h, UINT w, UINT hgt, DXGI_FORMAT format)
{
    h = {};
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = hgt;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = format;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    return SUCCEEDED(g_device->CreateTexture2D(&d, nullptr, &h.tex)) &&
        SUCCEEDED(g_device->CreateShaderResourceView(h.tex.Get(), nullptr, &h.srv)) &&
        SUCCEEDED(g_device->CreateRenderTargetView(h.tex.Get(), nullptr, &h.rtv));
}

bool EnsureTargetsLocked(UINT w, UINT h)
{
    if (g_width == w && g_height == h && g_history[0].tex)
        return true;
    bool ok = true;
    for (auto& t : g_history)
        ok &= MakeTarget(t, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT);
    if (!ok)
    {
        g_history = {};
        g_width = g_height = 0;
        Log("could not allocate the TAA history targets; the game's TAA stays in use.");
        return false;
    }
    g_width = w;
    g_height = h;
    g_resetPending = true;
    std::ostringstream t;
    t << "history targets " << w << 'x' << h << " (RGBA16F x2)";
    Log(t.str());
    return true;
}

bool TextureOf(ID3D11View* view, ComPtr<ID3D11Resource>& res, D3D11_TEXTURE2D_DESC& desc)
{
    if (!view)
        return false;
    view->GetResource(&res);
    ComPtr<ID3D11Texture2D> tex;
    if (!res || FAILED(res.As(&tex)))
        return false;
    tex->GetDesc(&desc);
    return true;
}

std::string DescText(const char* name, const D3D11_TEXTURE2D_DESC& d)
{
    std::ostringstream t;
    t << name << ' ' << d.Width << 'x' << d.Height << " fmt " << d.Format << " mips " << d.MipLevels;
    return t.str();
}

struct Saved
{
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11ClassInstance> psInstances[16];
    UINT psInstanceCount = 16;
    ComPtr<ID3D11ShaderResourceView> srv5;
    ComPtr<ID3D11SamplerState> s0;
    ComPtr<ID3D11Buffer> cb0, cb1;
    ComPtr<ID3D11RenderTargetView> rtv[3];
    ComPtr<ID3D11DepthStencilView> dsv;
};
} // namespace

void Configure(const std::filesystem::path& root, LogFn log)
{
    g_log = log;
    g_ini = root / "dsr_taa.ini";
    WriteDefaultIni();
    std::lock_guard lock(g_mutex);
    ReloadLocked();
    g_reload = false;
}

void HookDevice(ID3D11Device* device)
{
    std::lock_guard lock(g_mutex);
    g_device = device;
}

void RequestReload() { g_reload = true; }

void OnPresent()
{
    static IniStamp stamp; // OnPresent runs on the present thread only
    if (g_reload.exchange(false) || (g_presents.fetch_add(1) % kReloadEvery == 0 && stamp.Changed(g_ini)))
    {
        std::lock_guard lock(g_mutex);
        ReloadLocked();
    }
}

bool ModeNew() { return g_modeNew.load(std::memory_order_relaxed); }
bool WantsJitter() { return g_wantsJitter.load(std::memory_order_relaxed); }
uint32_t JitterPhases() { return g_phases.load(std::memory_order_relaxed); }
float JitterScale() { return g_jitterScale.load(std::memory_order_relaxed); }
bool WantsSplit() { return g_wantsSplit.load(std::memory_order_relaxed); }

Plan MakePlan(ID3D11DeviceContext* context, uint64_t seq)
{
    Plan plan;
    plan.seq = seq;
    std::lock_guard lock(g_mutex);
    const Settings s = g_set;
    ++g_planned;

    ComPtr<ID3D11ShaderResourceView> srv[5];
    ID3D11ShaderResourceView* raw[5]{};
    context->PSGetShaderResources(0, 5, raw);
    for (int i = 0; i < 5; ++i)
        srv[i].Attach(raw[i]);
    ID3D11RenderTargetView* rawRtv[2]{};
    context->OMGetRenderTargets(2, rawRtv, nullptr);
    ComPtr<ID3D11RenderTargetView> rtv0, rtv1;
    rtv0.Attach(rawRtv[0]);
    rtv1.Attach(rawRtv[1]);

    D3D11_TEXTURE2D_DESC d[5]{}, dr0{}, dr1{};
    ComPtr<ID3D11Resource> r[5], rr0, rr1;
    bool have[5]{};
    for (int i = 0; i < 5; ++i)
        have[i] = TextureOf(srv[i].Get(), r[i], d[i]);
    const bool haveR0 = TextureOf(rtv0.Get(), rr0, dr0);
    const bool haveR1 = TextureOf(rtv1.Get(), rr1, dr1);

    // Identity of t1 / t4 vs the previous TAA draw's targets (record order).
    ++g_checkFrames;
    if (have[1] && r[1].Get() == g_prevRtv0)
        ++g_t1Match;
    if (have[4] && r[4].Get() == g_prevRtv1)
        ++g_t4Match;
    g_prevRtv0 = rr0.Get();
    g_prevRtv1 = rr1.Get();
    if (g_checkFrames == 32 || g_checkFrames % 1800 == 0)
    {
        g_t1Verified = g_t1Match * 10 >= (g_checkFrames - 1) * 9;
        g_t4Verified = g_t4Match * 10 >= (g_checkFrames - 1) * 9;
        std::ostringstream t;
        t << "bindings over " << g_checkFrames << " TAA draws: t1 == previous RTV0 in " << g_t1Match << ", t4 == previous RTV1 in "
          << g_t4Match << " -> t1 " << (g_t1Verified ? "VERIFIED" : "not verified") << ", t4 "
          << (g_t4Verified ? "VERIFIED" : "not verified") << "; planned " << g_planned << ", resolved " << g_resolved
          << ", rejected " << g_rejected;
        if (g_checkFrames == 32)
        {
            t << " | ";
            const char* names[5] = { "t0", "t1", "t2", "t3", "t4" };
            for (int i = 0; i < 5; ++i)
                t << (have[i] ? DescText(names[i], d[i]) : std::string(names[i]) + " -") << ", ";
            t << (haveR0 ? DescText("rtv0", dr0) : "rtv0 -") << ", " << (haveR1 ? DescText("rtv1", dr1) : "rtv1 -");
        }
        Log(t.str());
    }

    const bool wantResolve = s.mode == 1 && TAA_HAVE_RESOLVE;
    if (g_lastPlanMode != s.mode)
    {
        g_lastPlanMode = s.mode;
        g_resetPending = true;
    }
    if (!wantResolve)
        return plan;
    if (!EnsureDeviceObjectsLocked())
        return plan;
    // Shape checks: anything unexpected leaves the frame to the game's TAA.
    const bool shapeOk = have[0] && have[2] && have[3] && haveR0 && haveR1 && d[0].Width == dr0.Width &&
        d[0].Height == dr0.Height && d[2].Width == dr0.Width && d[2].Height == dr0.Height && d[3].Width == dr0.Width &&
        d[3].Height == dr0.Height && dr1.Format == DXGI_FORMAT_R16G16_FLOAT && dr1.Width == dr0.Width &&
        dr1.Height == dr0.Height && dr0.SampleDesc.Count == 1;
    if (!shapeOk)
    {
        if (g_rejected++ < 3)
            Log("TAA bindings not as expected; this frame keeps the game's TAA. " +
                (haveR0 ? DescText("rtv0", dr0) : std::string("rtv0 -")) + ", " +
                (haveR1 ? DescText("rtv1", dr1) : std::string("rtv1 -")) + ", " +
                (have[0] ? DescText("t0", d[0]) : std::string("t0 -")));
        return plan;
    }
    if (!EnsureTargetsLocked(dr0.Width, dr0.Height))
        return plan;
    plan.width = dr0.Width;
    plan.height = dr0.Height;
    plan.write = static_cast<int>(seq & 1);
    plan.read = plan.write ^ 1;
    plan.resolve = true;
    ++g_resolved;
    return plan;
}

void WriteConstants(ID3D11DeviceContext* context, const Plan& plan, float jitterX, float jitterY, bool applied)
{
    if (!plan.resolve)
    {
        g_lastWritten = -1; // our history is not being kept up
        return;
    }
    Settings s;
    {
        std::lock_guard lock(g_mutex);
        s = g_set;
    }
    const float w = static_cast<float>(plan.width), h = static_cast<float>(plan.height);
    const float jx = applied ? jitterX : 0.0f, jy = applied ? jitterY : 0.0f;
    bool reset = g_resetPending.exchange(false) || plan.read != g_lastWritten;
    g_lastWritten = plan.write;
    TaaParams k{};
    k.size[0] = w;
    k.size[1] = h;
    k.size[2] = 1.0f / w;
    k.size[3] = 1.0f / h;
    k.jitter[0] = jx;
    k.jitter[1] = jy;
    k.jitter[2] = reset ? jx : g_prevJitter[0];
    k.jitter[3] = reset ? jy : g_prevJitter[1];
    g_prevJitter[0] = jx;
    g_prevJitter[1] = jy;
    if (s.unjitterObjectMotion)
    {
        k.objMotionJitterUv[0] = -jx / w;
        k.objMotionJitterUv[1] = -jy / h;
    }
    k.params0[0] = s.blend;
    k.params0[1] = s.blendMax;
    k.params0[2] = s.clip;
    k.params0[3] = s.historySharpness;
    k.params1[0] = reset ? 1.0f : 0.0f;
    k.params1[1] = s.antiFlicker;
    k.params1[2] = g_t4Verified ? 1.0f : 0.0f;
    k.params1[3] = static_cast<float>(s.debug);
    k.params2[0] = static_cast<float>(g_frameIndex++ & 0xFFFFFF);
    k.params2[1] = static_cast<float>(s.jitterPhases);
    const auto sw = [](float v) { return v > 0.0f ? v : -1.0f; }; // ini 0 = off; the shader reads 0 as default
    k.params3[0] = s.velRef;
    k.params3[1] = sw(s.thinLock);
    k.params3[2] = sw(s.reactive);
    k.params3[3] = sw(s.jitterWeight);
    k.params4[0] = sw(s.spatialFallback);
    k.params4[1] = 0.0f; // reserved (the resolve's KernelSharp kernel is gone, taa-resolve d86429b)
    k.params4[2] = s.clipGammaMotion;
    k.params4[3] = sw(s.disoccTol);
    k.params5[0] = s.lockFrames;
    k.params5[1] = s.lockMaxVel;
    {
        // Frame time x 60 between executed resolves (execute order), for frame-rate-independent weights.
        static LARGE_INTEGER freq{}, last{};
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        if (!freq.QuadPart)
            QueryPerformanceFrequency(&freq);
        float scale = 1.0f;
        if (last.QuadPart && !reset)
            scale = static_cast<float>(double(now.QuadPart - last.QuadPart) / double(freq.QuadPart) * 60.0);
        last = now;
        k.params5[2] = std::clamp(std::isfinite(scale) ? scale : 1.0f, 0.25f, 4.0f);
    }
    context->UpdateSubresource(g_cbTaa.Get(), 0, nullptr, &k, 0, 0);
    static uint32_t logs = 0;
    if (reset && logs < 20)
    {
        ++logs;
        std::ostringstream t;
        t << "history reset (read " << plan.read << ", write " << plan.write << ", seq " << plan.seq << "), jitter " << jx
          << ',' << jy;
        Log(t.str());
    }
}

void Draw(ID3D11DeviceContext* context, const Plan& plan, const DrawHooks& hooks)
{
    if (!plan.resolve)
    {
        hooks.draw(hooks.user);
        return;
    }
    const History* hist = nullptr;
    {
        std::lock_guard lock(g_mutex);
        hist = g_history.data();
    }
    Saved sv;
    {
        ID3D11ClassInstance* inst[16]{};
        UINT n = 16;
        context->PSGetShader(&sv.ps, inst, &n);
        for (UINT i = 0; i < 16; ++i)
            sv.psInstances[i].Attach(i < n ? inst[i] : nullptr);
        sv.psInstanceCount = n;
    }
    context->PSGetShaderResources(5, 1, &sv.srv5);
    context->PSGetSamplers(0, 1, &sv.s0);
    context->PSGetConstantBuffers(0, 1, &sv.cb0);
    context->PSGetConstantBuffers(1, 1, &sv.cb1);
    {
        ID3D11RenderTargetView* r[3]{};
        context->OMGetRenderTargets(3, r, &sv.dsv);
        for (int i = 0; i < 3; ++i)
            sv.rtv[i].Attach(r[i]);
    }

    hooks.setPs(hooks.user, context, g_resolvePs.Get());
    ID3D11ShaderResourceView* t5 = hist[plan.read].srv.Get();
    context->PSSetShaderResources(5, 1, &t5);
    ID3D11SamplerState* s0 = g_linear.Get();
    context->PSSetSamplers(0, 1, &s0);
    ID3D11Buffer* b1 = g_cbTaa.Get();
    context->PSSetConstantBuffers(1, 1, &b1);
    ID3D11RenderTargetView* rtvs[3] = { sv.rtv[0].Get(), sv.rtv[1].Get(), hist[plan.write].rtv.Get() };
    context->OMSetRenderTargets(3, rtvs, nullptr);
    {
        prof::Scope scope(context, "taa resolve");
        hooks.draw(hooks.user);
    }

    // Restore what we touched (the game's TAA program and its bindings).
    {
        ID3D11RenderTargetView* r[3] = { sv.rtv[0].Get(), sv.rtv[1].Get(), sv.rtv[2].Get() };
        context->OMSetRenderTargets(3, r, sv.dsv.Get());
    }
    t5 = sv.srv5.Get();
    context->PSSetShaderResources(5, 1, &t5);
    s0 = sv.s0.Get();
    context->PSSetSamplers(0, 1, &s0);
    ID3D11Buffer* cbs[2] = { sv.cb0.Get(), sv.cb1.Get() };
    context->PSSetConstantBuffers(0, 2, cbs);
    hooks.setPs(hooks.user, context, sv.ps.Get()); // class instances: the game's filter programs use none
}
} // namespace taa
