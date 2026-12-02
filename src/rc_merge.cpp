// Split RC merge / bake / gather / history pack / debug views, and the lit-shader composite bindings.
// Design and settings: docs/rc-merge.md. Contract: docs/rc-contract.md §11. Shaders: shaders/rc/rc_merge.hlsl,
// rc_gather.hlsl. Registered with rc::RegisterMerge from a static initialiser.
#include "rc_internal.h"
#include "menu.h" // [menu] hotkeys are ignored while the menu is open
#include "rc_merge.h"
#include "rc_trace.h"
#include "ao.h"

#include "rc/generated/g_rcMerge0.h"
#include "rc/generated/g_rcMerge1.h"
#include "rc/generated/g_rcMerge2.h"
#include "rc/generated/g_rcMerge3.h"
#include "rc/generated/g_rcBake.h"
#include "rc/generated/g_rcGather.h"
#include "rc/generated/g_rcPackFill.h"
#include "rc/generated/g_rcHistFillDown.h"
#include "rc/generated/g_rcHistFillUp.h"
#include "rc/generated/g_rcMergeDebugVS.h"
#include "rc/generated/g_rcMergeDebugPS.h"
#include "rc/generated/g_rcAnalyze.h"
#include "rc/generated/g_rcAnalysisVS.h"
#include "rc/generated/g_rcAnalysisPS.h"

#include <DirectXPackedVector.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace rc
{
namespace
{
// --- Settings (dsr_rc.ini [RCMerge]) ---
struct Settings
{
    bool enabled = true;
    float blend = 1.0f;            // 0 = vanilla ambient, 1 = full RC (lit shaders)
    bool skyVisibility = true;     // vanilla ambient survives by the RC sky visibility V
    bool compositeCharacters = false;
    bool backgroundFill = true;    // dynamic pixels' history = the background's value and depth (no uncover trail)
    bool neutralDynamic = true;    // dynamic pixels without background: own depth, E = 0, V = 1 (not the sentinel); review fix D
    bool fillSkipCharacters = true; // history fill skips dynamic pixels' own values (CompositeCharacters): no ghost of the player's GI on ground it uncovers
    float fillFallback = 1.0f;     // lit shaders: weight of the filled history where last frame hid the surface (0 = vanilla there)
    bool countWeight = true;       // DepositCount weighting in merge parents and gather probes
    int visibilityCascades = 4;    // V counts occluders in cascades 0 .. K-1 only (4 = all; AO-style radius below)
    float lodOverlap = 1.0f;       // 0 = lower LOD only, 1 = linear floor-based blend over the octave
    float normalOffset = 0.25f;    // gather position offset along the normal, in c0 cells
    float dynamicMotionPx = 0.0f;  // own motion (beyond the camera's) that makes a velocity-pass pixel dynamic; 0 = any (old rule)
    float gamma = 1.0f;            // scene colour -> lit-sum space: linear (docs/rc-merge.md "Colour space")
    float exposure = 1.0f;
    float gain = 1.0f;
    float depthTolerance = 0.03f;  // lit-shader reprojection depth test (fraction of view depth)
    bool jitterCompensation = true; // history lookup adds the frame's subpixel jitter (history was rendered jittered); review fix F
    bool exactEye = true;          // rewrite the composite cb with frame N+1's true eye before its lit lists execute
    float occlusionStrength = 1.0f; // V' = 1 - s (1 - V) in the pack (0 = no RC darkening, 1 = full)
    bool diagnostics = false;      // [RC] Diagnostics: GPU timers, periodic log lines, Stats / Analysis allowed
    int reloadKey = VK_END;        // re-reads Blend, OcclusionStrength, BounceGain from the ini
    float upsampleTolerance = 0.05f;
    bool litShadows = true;        // bind the tracer's lit-shadow mask at PS t20
    int debugView = 0;
    int debugKey = VK_NEXT;        // Page Down (Insert = probe core, Page Up = tracer)
    float debugScale = 1.0f;
    uint32_t logInterval = 240;
    bool stats = true;             // [rcmerge] stats line: gather readback every LogInterval frames (debug aid)
    bool analysis = true;          // flicker-cause analysis (docs/rc-merge.md): per-frame classifier + [rcmerge] causes lines
    float analysisJump = 0.1f;     // a pixel "jumps" when its relative luminance or V changes by more than this
    float analysisFloor = 0.02f;   // luminance floor of the relative change (dark pixels)
} g_set;

constexpr int kViews = 11;
constexpr int kViewCompositeOff = 8;
constexpr int kViewTermShares = 9;
constexpr int kViewAnalysis = 10;
constexpr const char* kViewNames[kViews] = { "off", "raw c0 irradiance", "merged c0", "merged c1", "merged c2",
    "merged c3", "gathered irradiance", "sky visibility", "composite off (vanilla ambient)",
    "term shares (vanilla ambient, flickers: hemisphere / env-diffuse ablated on alternate frames)",
    "flicker causes (red: jump caused by the eye step alone; with the exact step still jumping: green matched surface "
    "whose value changed, blue off screen last frame, yellow disoccluded)" };
std::atomic_int g_view = 0;
bool g_configured = false;
bool g_failed = false;

// cbuffer RcMergeParams (b4), 128 bytes.
struct MergeParams
{
    float composite[4]; // gamma, exposure, gain, upsample tolerance
    float gather[4];    // LOD overlap, normal offset, dynamic motion threshold (pixels)
    uint32_t flags[4];  // flags, debug view, -, -
    float debug[4];     // display scale, occlusion reduction (1 - OcclusionStrength), AO fade distance, AO radius (m)
    DirectX::XMFLOAT4X4 clipToPrevClip; // row_major, camera only (rcDynamicMotion)
};
static_assert(sizeof(MergeParams) == 128);
constexpr uint32_t kMpSkipCharacters = 1, kMpCountWeight = 2, kMpSkyVisibility = 4, kMpBackgroundFill = 8,
                   kMpNeutralDynamic = 16, kMpAoSplit = 32, kMpLvfFar = 64, kMpFillSkipDynamic = 128;
constexpr uint32_t kMergeFlagCountWeight = 1, kMergeVisShift = 8;

// cbuffer read by the lit shaders (b12), 128 bytes (rc_composite.py).
struct CompositeConstants
{
    float c0[4];  // depth tolerance, blend, lit-shadow bound (1/0), magic
    DirectX::XMFLOAT4X4 m;
    float c5[4];
    float c6[4];
    float c7[4];
};
static_assert(sizeof(CompositeConstants) == 128);
constexpr float kCompositeMagic = 16384.0f; // also keeps core's camera-matrix matcher off this buffer (c0.w != 0)

struct Texture
{
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
};

struct State
{
    ComPtr<ID3D11ComputeShader> merge[kCascades], bake, gather, packFill, fillDown, fillUp;
    // history fill pyramid (FillFallback): per level the mean, the valid fraction and the resolved fill
    std::vector<Texture> fillMean, fillWeight, fillOut;
    std::vector<std::pair<UINT, UINT>> fillSize;
    ComPtr<ID3D11VertexShader> debugVs;
    ComPtr<ID3D11PixelShader> debugPs;
    ComPtr<ID3D11RasterizerState> debugRs;
    ComPtr<ID3D11Buffer> paramsCb, compositeCb;
    RawBuffer mergedAux, reducedAux, mergedT0; // mergedT0: c0 per-bin interval transmittance (AO split)
    Texture bakeA, bakeB, gatherTex, gatherSplit, histA, histB;
    UINT histW = 0, histH = 0, gatherW = 0, gatherH = 0;
    bool needClear = true;
    ID3D11Texture2D* colorTex = nullptr; // identity only
    ComPtr<ID3D11RenderTargetView> colorRtv;
    DirectX::XMFLOAT3 prevEye{};
    bool hasPrevEye = false;
    // Eye-step prediction quality (logged per interval): the step the composite assumed for this frame (last
    // frame's step, or 0 if dropped) against the step that happened.
    DirectX::XMFLOAT3 assumedStep{};
    bool hasAssumed = false;
    bool assumedDropped = false; // the step was >= 1 m and the composite assumed 0
    // Exact eye: frame N's world -> clip and the composite written at its TAA point, waiting for frame N+1's first
    // lit list (BeforeExecuteList). Immediate-context thread only.
    DirectX::XMFLOAT4X4 lastWorldToClip{};
    bool exactPending = false;
    uint32_t exactInTime = 0, exactNoEye = 0, exactNoLitList = 0, exactFar = 0;
    DirectX::XMFLOAT3 exactEyeUsed{};  // the eye the last rewrite assumed, checked at the next TAA point
    bool exactUsed = false;
    uint32_t exactVerified = 0, exactWrong = 0;
    double exactWrongMax = 0.0;
    double eyeErrSum = 0.0, eyeErrMax = 0.0, eyeStepMax = 0.0;
    uint32_t eyeSamples = 0, eyeDropped = 0;
    uint64_t frames = 0;
    // Stats readback (copied half an interval before the log line, mapped without waiting at the log line).
    ComPtr<ID3D11Texture2D> statGather, statHistA, statHistB;
    bool statPending = false;
    uint64_t statFrame = 0;
    // Term shares (view 9): the ablation mask written to the composite cb last frame (what this frame's lit draws
    // used), one 4x1 staging copy of the TAA input at the stat points per mask, running sums.
    int ablateWritten = -1;
    DXGI_FORMAT shareFormat = DXGI_FORMAT_UNKNOWN;
    ComPtr<ID3D11Texture2D> shareStaging[3];
    bool shareCopied[3] = {};
    double shareSum[3][4][3] = {};
    uint32_t shareSamples = 0;
} g;

// Lit-shader bindings (OnSceneTargets), shared with the game's render threads.
std::mutex g_bindMutex;
ComPtr<ID3D11ShaderResourceView> g_bindHistA, g_bindHistB, g_bindLitShadow, g_bindFill;
// AO split constants of the last RC frame (AoSplitConstants).
std::atomic<float> g_aoCellPerZ{ 0.0f };
std::atomic<float> g_aoLodOverlap{ 1.0f };
std::atomic<uint64_t> g_aoTick{ 0 };
ComPtr<ID3D11Buffer> g_bindCb;
std::atomic_uint64_t g_packTick = 0;
std::atomic_uint64_t g_bindsMain = 0;
std::unordered_map<ID3D11DeviceContext*, bool> g_ctxBound;
// Exact eye: deferred contexts that recorded main-pass composite binds since their last FinishCommandList, and the
// finished lists that carry them (g_bindMutex).
std::unordered_map<ID3D11DeviceContext*, bool> g_ctxLitRecorded;
std::unordered_map<ID3D11CommandList*, bool> g_litLists;
constexpr uint64_t kHistMaxAgeMs = 250;
constexpr UINT kHistSlot = 25, kVisSlot = 26, kLitShadowSlot = 20, kCompositeCbSlot = 12, kFillSlot = 27;
constexpr UINT kFillCell = 8; // history pixels per fill level-0 cell (rc_gather.hlsl RcFillCell)
static_assert(kFillCell == 8, "CSPackFill: one 8x8 pack group per fill level-0 cell");

// --- Flicker-cause analysis (shaders/rc/rc_analysis.hlsl, docs/rc-merge.md) ---
struct AnalysisCb
{
    DirectX::XMFLOAT4X4 pred, exact;
    float c5[4], c0[4], c7[4], jump[4];
};
static_assert(sizeof(AnalysisCb) == 192);
// Per category (by the exact-step lookup): count, vanilla (assumed, exact), compared (assumed, exact), jumps (assumed,
// exact), sum rel * 255 (assumed, exact). rc_analysis.hlsl.
constexpr UINT kAnCats = 3, kAnStride = 9, kAnCounters = 1 + kAnCats * kAnStride, kAnRing = 8;
constexpr const char* kAnNames[kAnCats] = { "matched", "off screen last frame", "disoccluded" };
enum : UINT { kAnCount = 0, kAnVanilla = 1, kAnCompared = 3, kAnJumps = 5, kAnRel = 7 };
struct AnalysisAgg
{
    uint64_t frames = 0;
    double eligible = 0.0;
    double v[kAnCats][kAnStride] = {};
    double maxShare[kAnCats] = {};       // worst frame: category share of eligible
    double maxBad[2] = {};               // worst frame: (jumps + vanilla) share, assumed / exact step
    double maxBadExact[kAnCats] = {};    // worst frame: exact-step (jumps + vanilla) share per category
};
struct AnalysisState
{
    ComPtr<ID3D11ComputeShader> cs;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11BlendState> blend;
    ComPtr<ID3D11Buffer> cb;
    RawBuffer counters;
    Texture prevA, prevB, prevFill, cls;
    UINT w = 0, h = 0, fw = 0, fh = 0;
    std::array<ComPtr<ID3D11Buffer>, kAnRing> staging;
    std::array<bool, kAnRing> pending{}, moving{};
    UINT next = 0;
    bool failed = false;
    bool havePrev = false;     // prev* hold the history / fill the lit draws of this frame read
    bool classified = false;   // cls holds this frame's classification (view 10)
    CompositeConstants lastK{}; // composite cb written at the previous RecordMerge
    DirectX::XMFLOAT4X4 prevClipToWorld{}; // last analysed frame's camera (moving = any change or step)
    bool hasPrevClip = false;
    bool hasLastK = false;
    uint64_t lastKFrame = 0;
    AnalysisAgg agg[2];        // 0 = camera still, 1 = camera moving
    uint32_t notAnalysed = 0, ringFull = 0;
} an;

// GPU timing ([rcmerge] lines): own query ring (the core ring has 16 marks shared by core and tracer).
constexpr UINT kTimerRing = 4, kMarks = 12;
struct TimerFrame
{
    ComPtr<ID3D11Query> disjoint;
    std::array<ComPtr<ID3D11Query>, kMarks> stamps;
    std::array<const char*, kMarks> names{};
    UINT used = 0;
    bool pending = false;
};
std::array<TimerFrame, kTimerRing> g_timers;
TimerFrame* g_timer = nullptr;
std::vector<std::pair<std::string, std::pair<double, uint32_t>>> g_times;
bool g_timersOk = false;

void Log(const std::string& text) { LogLine("[rcmerge] " + text); }

std::wstring Ini(const PassContext& pass) { return (pass.root / "dsr_rc.ini").wstring(); }

// Balance keys, read at startup and again on the reload key (render thread).
void ReadBalance(const std::wstring& ini)
{
    const auto f = [&](const wchar_t* key, float fallback) {
        wchar_t text[64]{};
        GetPrivateProfileStringW(L"RCMerge", key, L"", text, 64, ini.c_str());
        return text[0] ? static_cast<float>(_wtof(text)) : fallback;
    };
    g_set.blend = std::clamp(f(L"Blend", 1.0f), 0.0f, 1.0f);
    g_set.occlusionStrength = std::clamp(f(L"OcclusionStrength", 0.25f), 0.0f, 1.0f);
    g_set.gain = std::max(f(L"BounceGain", f(L"CompositeGain", 1.0f)), 0.0f); // CompositeGain: the older name
}

std::string BalanceText()
{
    std::ostringstream t;
    t << "Blend " << g_set.blend << ", OcclusionStrength " << g_set.occlusionStrength << ", BounceGain " << g_set.gain;
    return t.str();
}

void Configure(const PassContext& pass)
{
    const std::wstring ini = Ini(pass);
    const auto f = [&](const wchar_t* key, float fallback) {
        wchar_t text[64]{};
        GetPrivateProfileStringW(L"RCMerge", key, L"", text, 64, ini.c_str());
        return text[0] ? static_cast<float>(_wtof(text)) : fallback;
    };
    const auto i = [&](const wchar_t* key, int fallback) {
        return static_cast<int>(GetPrivateProfileIntW(L"RCMerge", key, fallback, ini.c_str()));
    };
    Settings& s = g_set;
    s.enabled = i(L"Enabled", 1) != 0;
    s.skyVisibility = i(L"SkyVisibility", 1) != 0;
    s.compositeCharacters = i(L"CompositeCharacters", 1) != 0;
    s.backgroundFill = i(L"BackgroundFill", 1) != 0;
    s.neutralDynamic = i(L"NeutralDynamic", 1) != 0;
    s.fillSkipCharacters = i(L"FillSkipCharacters", 1) != 0;
    s.fillFallback = std::clamp(f(L"FillFallback", 1.0f), 0.0f, 1.0f);
    s.countWeight = i(L"CountWeight", 1) != 0;
    s.visibilityCascades = std::clamp(i(L"VisibilityCascades", 4), 1, 4);
    s.lodOverlap = std::clamp(f(L"LodOverlap", 1.0f), 0.0f, 1.0f);
    s.normalOffset = std::clamp(f(L"NormalOffset", 0.25f), 0.0f, 2.0f);
    s.dynamicMotionPx = std::clamp(f(L"DynamicMotionPx", 0.0f), 0.0f, 64.0f);
    s.gamma = std::clamp(f(L"CompositeGamma", 1.0f), 0.1f, 10.0f);
    s.exposure = std::max(f(L"CompositeExposure", 1.0f), 1e-6f);
    ReadBalance(ini);
    s.depthTolerance = std::clamp(f(L"CompositeDepthTolerance", 0.03f), 0.001f, 1.0f);
    s.jitterCompensation = i(L"JitterCompensation", 1) != 0;
    s.exactEye = i(L"ExactEye", 1) != 0;
    s.upsampleTolerance = std::clamp(f(L"UpsampleTolerance", 0.05f), 0.001f, 1.0f);
    s.litShadows = i(L"LitShadows", 1) != 0;
    s.debugView = std::clamp(i(L"DebugView", 0), 0, kViews - 1);
    s.debugKey = i(L"DebugKey", VK_NEXT);
    s.reloadKey = i(L"ReloadKey", VK_END);
    s.diagnostics = GetPrivateProfileIntW(L"RC", L"Diagnostics", 0, ini.c_str()) != 0;
    s.debugScale = std::max(f(L"DebugScale", 1.0f), 0.0f);
    s.logInterval = static_cast<uint32_t>(std::max(i(L"LogInterval", 240), 1));
    s.stats = s.diagnostics && i(L"Stats", 1) != 0;       // off without [RC] Diagnostics, whatever the key says
    s.analysis = s.diagnostics && i(L"Analysis", 0) != 0; // debug view 10 still runs it
    s.analysisJump = std::clamp(f(L"AnalysisJump", 0.1f), 0.001f, 1.0f);
    s.analysisFloor = std::clamp(f(L"AnalysisFloor", 0.02f), 1e-4f, 10.0f);
    g_view = s.debugView;
    std::ostringstream t;
    t << "configured: Enabled " << s.enabled << ", " << BalanceText() << ", SkyVisibility " << s.skyVisibility
      << ", CompositeCharacters " << s.compositeCharacters << ", BackgroundFill " << s.backgroundFill << ", NeutralDynamic " << s.neutralDynamic << ", FillSkipCharacters " << s.fillSkipCharacters << ", FillFallback " << s.fillFallback << ", CountWeight " << s.countWeight << ", VisibilityCascades " << s.visibilityCascades << ", LodOverlap "
      << s.lodOverlap << ", NormalOffset " << s.normalOffset << ", DynamicMotionPx " << s.dynamicMotionPx
      << ", CompositeGamma " << s.gamma
      << ", CompositeExposure " << s.exposure << ", CompositeDepthTolerance "
      << s.depthTolerance << ", JitterCompensation " << s.jitterCompensation << ", ExactEye " << s.exactEye << ", UpsampleTolerance " << s.upsampleTolerance << ", LitShadows " << s.litShadows
      << ", Diagnostics " << s.diagnostics << ", Stats " << s.stats << ", Analysis " << s.analysis << " (jump " << s.analysisJump << ", floor " << s.analysisFloor << ")" << ", DebugView " << s.debugView << " (DebugKey " << s.debugKey << "), ReloadKey " << s.reloadKey;
    Log(t.str());
}

std::atomic_bool g_reload = false; // reload key pressed: RecordMerge re-reads the balance keys

DWORD WINAPI HotkeyThread(void*)
{
    bool was = false, reloadWas = false;
    for (;;)
    {
        Sleep(25);
        DWORD pid = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        const bool focused = pid == GetCurrentProcessId() && !menu::IsOpen();
        const bool down = focused && (GetAsyncKeyState(g_set.debugKey) & 0x8000) != 0;
        if (down && !was)
        {
            const int v = (g_view.load() + 1) % kViews;
            g_view = v;
            Log("debug view -> " + std::to_string(v) + " (" + kViewNames[v] + ")");
        }
        was = down;
        const bool reloadDown = focused && g_set.reloadKey > 0 && (GetAsyncKeyState(g_set.reloadKey) & 0x8000) != 0;
        if (reloadDown && !reloadWas)
            g_reload = true;
        reloadWas = reloadDown;
    }
}

bool CreateTex(ID3D11Device* device, UINT w, UINT h, DXGI_FORMAT format, Texture& out)
{
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = format;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    Texture t;
    if (FAILED(device->CreateTexture2D(&d, nullptr, &t.tex)) ||
        FAILED(device->CreateShaderResourceView(t.tex.Get(), nullptr, &t.srv)) ||
        FAILED(device->CreateUnorderedAccessView(t.tex.Get(), nullptr, &t.uav)))
        return false;
    out = std::move(t);
    return true;
}

bool FormatOk(ID3D11Device* device, DXGI_FORMAT format)
{
    D3D11_FEATURE_DATA_FORMAT_SUPPORT s{ format, 0 };
    return SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT, &s, sizeof(s))) &&
        (s.OutFormatSupport & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) &&
        (s.OutFormatSupport & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE);
}

bool CreateStatic(ID3D11Device* device)
{
    const auto cs = [&](const BYTE* code, size_t size, ComPtr<ID3D11ComputeShader>& out) {
        return SUCCEEDED(device->CreateComputeShader(code, size, nullptr, &out));
    };
    if (!cs(g_rcMerge0, sizeof(g_rcMerge0), g.merge[0]) || !cs(g_rcMerge1, sizeof(g_rcMerge1), g.merge[1]) ||
        !cs(g_rcMerge2, sizeof(g_rcMerge2), g.merge[2]) || !cs(g_rcMerge3, sizeof(g_rcMerge3), g.merge[3]) ||
        !cs(g_rcBake, sizeof(g_rcBake), g.bake) || !cs(g_rcGather, sizeof(g_rcGather), g.gather) ||
        !cs(g_rcPackFill, sizeof(g_rcPackFill), g.packFill) ||
        !cs(g_rcHistFillDown, sizeof(g_rcHistFillDown), g.fillDown) ||
        !cs(g_rcHistFillUp, sizeof(g_rcHistFillUp), g.fillUp) ||
        FAILED(device->CreateVertexShader(g_rcMergeDebugVS, sizeof(g_rcMergeDebugVS), nullptr, &g.debugVs)) ||
        FAILED(device->CreatePixelShader(g_rcMergeDebugPS, sizeof(g_rcMergeDebugPS), nullptr, &g.debugPs)))
    {
        Log("shader creation failed");
        return false;
    }
    for (DXGI_FORMAT fmt : { DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16_FLOAT })
        if (!FormatOk(device, fmt))
        {
            Log("format " + std::to_string(int(fmt)) + " lacks typed UAV / sample support");
            return false;
        }
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = sizeof(MergeParams);
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    D3D11_BUFFER_DESC ccb{};
    ccb.ByteWidth = sizeof(CompositeConstants);
    ccb.Usage = D3D11_USAGE_DEFAULT;
    ccb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(device->CreateRasterizerState(&rd, &g.debugRs)) ||
        FAILED(device->CreateBuffer(&cb, nullptr, &g.paramsCb)) ||
        FAILED(device->CreateBuffer(&ccb, nullptr, &g.compositeCb)) ||
        !CreateRaw(device, kCapacities[0] * BinCount(0) * 4, g.mergedAux) ||
        !CreateRaw(device, kCapacities[0] * BinCount(0) * 4, g.mergedT0) ||
        !CreateRaw(device, kReducedTotal * 4, g.reducedAux) ||
        !CreateTex(device, 2048, 1536, DXGI_FORMAT_R16G16B16A16_FLOAT, g.bakeA) ||
        !CreateTex(device, 2048, 1536, DXGI_FORMAT_R16G16B16A16_FLOAT, g.bakeB))
    {
        Log("resource creation failed");
        return false;
    }
    for (auto& t : g_timers)
    {
        D3D11_QUERY_DESC d{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
        g_timersOk = SUCCEEDED(device->CreateQuery(&d, &t.disjoint));
        d.Query = D3D11_QUERY_TIMESTAMP;
        for (auto& s : t.stamps)
            g_timersOk = g_timersOk && SUCCEEDED(device->CreateQuery(&d, &s));
        if (!g_timersOk)
            break;
    }
    const D3D_FEATURE_LEVEL fl = device->GetFeatureLevel();
    std::ostringstream t;
    t << "resources: aux " << ((g.mergedAux.bytes + g.reducedAux.bytes) >> 20) << " MiB, bake atlas 2048x1536 "
      << "2 x RGBA16F (48 MiB), device feature level 0x" << std::hex << fl << std::dec
      << " (merge uses 6 CS UAVs, c0 with the AO split T0; the 11_0 path is the only path, see docs/rc-merge.md)";
    Log(t.str());
    return true;
}

bool EnsureScreen(ID3D11Device* device, UINT w, UINT h, UINT rx, UINT ry)
{
    if (g.histA.tex && g.histW == w && g.histH == h && g.gatherW == rx && g.gatherH == ry)
        return true;
    {
        std::lock_guard lock(g_bindMutex);
        g_bindHistA.Reset();
        g_bindHistB.Reset();
        g_bindFill.Reset();
    }
    g.histA = {};
    g.histB = {};
    g.gatherTex = {};
    g.gatherSplit = {};
    g.fillMean.clear();
    g.fillWeight.clear();
    g.fillOut.clear();
    g.fillSize.clear();
    g.statGather.Reset();
    g.statHistA.Reset();
    g.statHistB.Reset();
    g.statPending = false;
    if (!CreateTex(device, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, g.histA) ||
        !CreateTex(device, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, g.histB) ||
        !CreateTex(device, rx, ry, DXGI_FORMAT_R16G16B16A16_FLOAT, g.gatherTex) ||
        !CreateTex(device, rx, ry, DXGI_FORMAT_R16G16_FLOAT, g.gatherSplit))
    {
        Log("screen resource creation failed");
        g.histW = g.histH = 0;
        return false;
    }
    // fill pyramid: level 0 = one cell per kFillCell^2 history pixels, then halved (rounded up) down to 1x1
    for (UINT fw = (w + kFillCell - 1) / kFillCell, fh = (h + kFillCell - 1) / kFillCell;; fw = (fw + 1) / 2, fh = (fh + 1) / 2)
    {
        Texture mean, weight, out;
        if (!CreateTex(device, fw, fh, DXGI_FORMAT_R16G16B16A16_FLOAT, mean) ||
            !CreateTex(device, fw, fh, DXGI_FORMAT_R16_FLOAT, weight) ||
            !CreateTex(device, fw, fh, DXGI_FORMAT_R16G16B16A16_FLOAT, out))
        {
            Log("fill resource creation failed");
            g.histW = g.histH = 0;
            return false;
        }
        g.fillMean.push_back(std::move(mean));
        g.fillWeight.push_back(std::move(weight));
        g.fillOut.push_back(std::move(out));
        g.fillSize.emplace_back(fw, fh);
        if (fw == 1 && fh == 1)
            break;
    }
    g.histW = w;
    g.histH = h;
    g.gatherW = rx;
    g.gatherH = ry;
    g_packTick = 0; // nothing valid in the new history yet
    Log("history " + std::to_string(w) + "x" + std::to_string(h) + ", gather " + std::to_string(rx) + "x" +
        std::to_string(ry) + ", fill " + std::to_string(g.fillSize[0].first) + "x" + std::to_string(g.fillSize[0].second) +
        " (" + std::to_string(g.fillSize.size()) + " levels)");
    return true;
}

void BeginTimer(ID3D11DeviceContext* context)
{
    g_timer = nullptr;
    if (!g_timersOk || !g_set.diagnostics)
        return;
    TimerFrame& t = g_timers[g.frames % kTimerRing];
    if (t.pending)
        return; // not resolved yet: skip timing this frame
    context->Begin(t.disjoint.Get());
    t.used = 0;
    g_timer = &t;
}

void MarkTimer(ID3D11DeviceContext* context, const char* name)
{
    if (!g_timer || g_timer->used >= kMarks)
        return;
    context->End(g_timer->stamps[g_timer->used].Get());
    g_timer->names[g_timer->used++] = name;
}

void EndTimer(ID3D11DeviceContext* context)
{
    if (!g_timer)
        return;
    context->End(g_timer->disjoint.Get());
    g_timer->pending = true;
    g_timer = nullptr;
}

void CollectTimers(ID3D11DeviceContext* context)
{
    for (auto& t : g_timers)
    {
        if (!t.pending)
            continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        if (context->GetData(t.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
            continue;
        std::array<UINT64, kMarks> s{};
        bool ready = true;
        for (UINT i = 0; i < t.used && ready; ++i)
            ready = context->GetData(t.stamps[i].Get(), &s[i], sizeof(UINT64), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
        if (!ready)
            continue;
        t.pending = false;
        if (dj.Disjoint || !dj.Frequency || t.used < 2)
            continue;
        const auto add = [&](const std::string& name, double ms) {
            auto it = std::find_if(g_times.begin(), g_times.end(), [&](const auto& e) { return e.first == name; });
            if (it == g_times.end())
                it = g_times.insert(g_times.end(), { name, { 0.0, 0u } });
            it->second.first += ms;
            ++it->second.second;
        };
        for (UINT i = 1; i < t.used; ++i)
            add(t.names[i] ? t.names[i] : "?", double(s[i] - s[i - 1]) * 1000.0 / double(dj.Frequency));
        add("total", double(s[t.used - 1] - s[0]) * 1000.0 / double(dj.Frequency));
    }
}

void LogTimes(uint64_t frame)
{
    std::ostringstream t;
    t.setf(std::ios::fixed);
    t.precision(3);
    t << "frame " << frame << ": view " << g_view.load() << ", lit-shader binds " << g_bindsMain.exchange(0)
      << ", history " << (GetTickCount64() - g_packTick.load() < kHistMaxAgeMs ? "fresh" : "stale");
    t.precision(4);
    t << ", eye step max " << g.eyeStepMax << " m, prediction error mean "
      << (g.eyeSamples ? g.eyeErrSum / g.eyeSamples : 0.0) << " max " << g.eyeErrMax << " m (" << g.eyeSamples
      << " frames, " << g.eyeDropped << " dropped >= 1 m)";
    g.eyeErrSum = g.eyeErrMax = g.eyeStepMax = 0.0;
    g.eyeSamples = g.eyeDropped = 0;
    if (g_set.exactEye)
        t << "; exact eye: in time " << g.exactInTime << ", no eye " << g.exactNoEye << ", no lit list "
          << g.exactNoLitList << ", step >= 1 m " << g.exactFar << "; eye verified at the next TAA point "
          << g.exactVerified << ", wrong " << g.exactWrong << " (max " << g.exactWrongMax << " m)";
    g.exactInTime = g.exactNoEye = g.exactNoLitList = g.exactFar = g.exactVerified = g.exactWrong = 0;
    g.exactWrongMax = 0.0;
    t.precision(3);
    t << ". GPU ms:";
    for (auto& [name, sum] : g_times)
    {
        if (sum.second)
            t << ' ' << name << ' ' << sum.first / sum.second;
        sum = { 0.0, 0u };
    }
    Log(t.str());
}

// --- Stats readback ([rcmerge] stats lines; docs/rc-merge.md section 7) ---
ComPtr<ID3D11Texture2D> MakeStaging(ID3D11Device* device, UINT w, UINT h, DXGI_FORMAT format)
{
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = format;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_STAGING;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> t;
    if (FAILED(device->CreateTexture2D(&d, nullptr, &t)))
        return nullptr;
    return t;
}

// Sample points (fractions of the screen) for the per-pixel part of the stats line: the centre (third-person: often
// the player character, which gets a = -1 / history 0 with CompositeCharacters=0) and three points on the ground
// band below it.
constexpr float kStatPoints[4][2] = { { 0.5f, 0.5f }, { 0.25f, 0.75f }, { 0.5f, 0.75f }, { 0.75f, 0.75f } };

// Copies the gather output and the history pixels at the sample points to staging.
void CopyStats(ID3D11Device* device, ID3D11DeviceContext* context, uint64_t frame)
{
    if (!g.statGather)
    {
        g.statGather = MakeStaging(device, g.gatherW, g.gatherH, DXGI_FORMAT_R16G16B16A16_FLOAT);
        g.statHistA = MakeStaging(device, 4, 1, DXGI_FORMAT_R16G16B16A16_FLOAT);
        g.statHistB = MakeStaging(device, 4, 1, DXGI_FORMAT_R16G16B16A16_FLOAT);
        if (!g.statGather || !g.statHistA || !g.statHistB)
        {
            g.statGather.Reset();
            return;
        }
    }
    context->CopyResource(g.statGather.Get(), g.gatherTex.tex.Get());
    for (UINT i = 0; i < 4; ++i)
    {
        const UINT x = std::min(UINT(kStatPoints[i][0] * float(g.histW)), g.histW - 1);
        const UINT y = std::min(UINT(kStatPoints[i][1] * float(g.histH)), g.histH - 1);
        const D3D11_BOX box{ x, y, 0, x + 1, y + 1, 1 };
        context->CopySubresourceRegion(g.statHistA.Get(), 0, i, 0, 0, g.histA.tex.Get(), 0, &box);
        context->CopySubresourceRegion(g.statHistB.Get(), 0, i, 0, 0, g.histB.tex.Get(), 0, &box);
    }
    g.statPending = true;
    g.statFrame = frame;
}

float Half(uint16_t h) { return DirectX::PackedVector::XMConvertHalfToFloat(h); }

void LogStats(ID3D11DeviceContext* context)
{
    if (!g.statPending || !g.statGather)
        return;
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(context->Map(g.statGather.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m)))
        return; // still in flight: try again at the next log line
    g.statPending = false;
    const UINT w = g.gatherW, h = g.gatherH;
    uint64_t empty = 0, found = 0, vBins[10] = {}, reasons[8] = {};
    double vSum = 0, eSum[3] = {}, eMax = 0;
    UINT maxX = 0, maxY = 0;
    float point[4][4] = {};
    UINT px[4], py[4];
    for (int i = 0; i < 4; ++i)
    {
        // the record holding the history sample pixel (records sit on even pixels, stride 2)
        px[i] = std::min(UINT(kStatPoints[i][0] * float(g.histW)) / 2u, w - 1);
        py[i] = std::min(UINT(kStatPoints[i][1] * float(g.histH)) / 2u, h - 1);
    }
    for (UINT y = 0; y < h; ++y)
    {
        const uint16_t* row = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch);
        for (UINT x = 0; x < w; ++x)
        {
            const float r = Half(row[x * 4]), gg = Half(row[x * 4 + 1]), b = Half(row[x * 4 + 2]), a = Half(row[x * 4 + 3]);
            for (int i = 0; i < 4; ++i)
                if (x == px[i] && y == py[i])
                {
                    point[i][0] = r;
                    point[i][1] = gg;
                    point[i][2] = b;
                    point[i][3] = a;
                }
            if (a < 0.0f)
            {
                ++empty;
                ++reasons[std::clamp(int(r + 0.5f), 0, 7)]; // CSGather's reason code (rc_gather_common.hlsl)
                continue;
            }
            if (!std::isfinite(r + gg + b + a))
                continue;
            ++found;
            vSum += a;
            ++vBins[std::min(int(a * 10.0f), 9)];
            eSum[0] += r;
            eSum[1] += gg;
            eSum[2] += b;
            const double lum = 0.2126 * r + 0.7152 * gg + 0.0722 * b;
            if (lum > eMax)
            {
                eMax = lum;
                maxX = x;
                maxY = y;
            }
        }
    }
    context->Unmap(g.statGather.Get(), 0);
    float histA[4][4] = {}, histB[4] = {}, histVfar[4] = {};
    if (SUCCEEDED(context->Map(g.statHistA.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m)))
    {
        const uint16_t* v = static_cast<const uint16_t*>(m.pData);
        for (int i = 0; i < 16; ++i)
            histA[i / 4][i % 4] = Half(v[i]);
        context->Unmap(g.statHistA.Get(), 0);
    }
    if (SUCCEEDED(context->Map(g.statHistB.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m)))
    {
        const uint16_t* v = static_cast<const uint16_t*>(m.pData);
        for (int i = 0; i < 4; ++i)
        {
            histB[i] = Half(v[i * 4]);
            histVfar[i] = Half(v[i * 4 + 1]);
        }
        context->Unmap(g.statHistB.Get(), 0);
    }
    std::ostringstream t;
    t.setf(std::ios::fixed);
    t.precision(4);
    const double n = found ? double(found) : 1.0;
    t << "stats frame " << g.statFrame << ": gather records with data " << found << ", a = -1 " << empty << " (sky "
      << reasons[1] << ", beyond range " << reasons[2] << ", character " << reasons[3] << ", no normal " << reasons[4]
      << ", no probe " << reasons[5] << ", probes without rays " << reasons[6] << ", other " << reasons[0] + reasons[7]
      << "); V mean " << vSum / n << ", V histogram % [";
    t.precision(1);
    for (int i = 0; i < 10; ++i)
        t << (i ? " " : "") << 100.0 * double(vBins[i]) / n;
    t.precision(4);
    t << "] (0.1 steps); E mean " << eSum[0] / n << "," << eSum[1] / n << "," << eSum[2] / n << ", E max luminance "
      << eMax << " at record " << maxX << "," << maxY << ".";
    for (int i = 0; i < 4; ++i)
    {
        t.precision(2);
        t << " At (" << kStatPoints[i][0] << "," << kStatPoints[i][1] << "):";
        t.precision(4);
        t << " E " << point[i][0] << "," << point[i][1] << "," << point[i][2] << " V " << point[i][3] << " -> E' "
          << histA[i][0] << "," << histA[i][1] << "," << histA[i][2] << " V' " << histB[i] << " Vfar' " << histVfar[i]
          << " depth " << histA[i][3]
          << ";";
    }
    Log(t.str());
}

void WriteParams(ID3D11DeviceContext* context, const PassContext& pass, int view, bool lvfFar)
{
    MergeParams p{};
    if (pass.camera)
        p.clipToPrevClip = pass.camera->clipToPrevClip;
    p.gather[2] = pass.camera ? g_set.dynamicMotionPx : 0.0f;
    p.composite[0] = g_set.gamma;
    p.composite[1] = g_set.exposure;
    p.composite[2] = g_set.gain;
    p.composite[3] = g_set.upsampleTolerance;
    p.gather[0] = g_set.lodOverlap;
    p.gather[1] = g_set.normalOffset;
    const bool aoSplit = ao::SplitActive();
    p.flags[0] = (g_set.compositeCharacters ? 0u : kMpSkipCharacters) | (g_set.countWeight ? kMpCountWeight : 0u) |
        (g_set.skyVisibility ? kMpSkyVisibility : 0u) | (g_set.backgroundFill ? kMpBackgroundFill : 0u) |
        (g_set.neutralDynamic ? kMpNeutralDynamic : 0u) | (aoSplit ? kMpAoSplit : 0u) |
        (aoSplit && lvfFar ? kMpLvfFar : 0u) | (g_set.fillSkipCharacters ? kMpFillSkipDynamic : 0u);
    p.flags[1] = static_cast<uint32_t>(view);
    p.debug[0] = g_set.debugScale;
    p.debug[1] = 1.0f - g_set.occlusionStrength;
    p.debug[2] = ao::FadeDistance(); // CSPack fades Vfar back to V where our AO fades out
    p.debug[3] = ao::Radius();       // CSGather: a level with t0 >= the AO radius gets V0 = 1 (the AO has no near AO there)
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(context->Map(g.paramsCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
    {
        std::memcpy(m.pData, &p, sizeof(p));
        context->Unmap(g.paramsCb.Get(), 0);
    }
}

// Reprojection for the next frame's lit shaders (same scheme as sssr.cpp PackHistory): the next frame's
// camera-relative positions are offset by the predicted eye step, then mapped by this frame's world -> clip.
bool WriteComposite(ID3D11DeviceContext* context, const PassContext& pass, bool litShadowBound)
{
    using namespace DirectX;
    const sssr::ffx::Camera& camera = *pass.camera;
    XMVECTOR det;
    const XMMATRIX worldToClip = XMMatrixInverse(&det, XMLoadFloat4x4(&camera.clipToWorld));
    if (!std::isfinite(XMVectorGetX(det)) || XMVectorGetX(det) == 0.0f)
        return false;
    XMFLOAT3 delta{};
    if (g.hasPrevEye)
        delta = { camera.position.x - g.prevEye.x, camera.position.y - g.prevEye.y, camera.position.z - g.prevEye.z };
    const float step = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
    if (g.exactUsed)
    {
        // the rewrite's eye must be this frame's eye (the same TAA constant the camera comes from)
        const double ex = camera.position.x - g.exactEyeUsed.x, ey = camera.position.y - g.exactEyeUsed.y,
                     ez = camera.position.z - g.exactEyeUsed.z, e = std::sqrt(ex * ex + ey * ey + ez * ez);
        if (e <= 1e-3)
            ++g.exactVerified;
        else
        {
            ++g.exactWrong;
            g.exactWrongMax = std::max(g.exactWrongMax, e);
        }
        g.exactUsed = false;
    }
    if (g.hasPrevEye && g.hasAssumed && std::isfinite(step))
    {
        const float ex = delta.x - g.assumedStep.x, ey = delta.y - g.assumedStep.y, ez = delta.z - g.assumedStep.z;
        const double err = std::sqrt(double(ex) * ex + double(ey) * ey + double(ez) * ez);
        g.eyeErrSum += err;
        g.eyeErrMax = std::max(g.eyeErrMax, err);
        g.eyeStepMax = std::max(g.eyeStepMax, double(step));
        ++g.eyeSamples;
    }
    g.assumedDropped = !(step < 1.0f);
    if (g.assumedDropped)
    {
        if (g.hasPrevEye)
            ++g.eyeDropped;
        delta = {};
    }
    g.assumedStep = delta;
    g.hasAssumed = g.hasPrevEye;
    g.prevEye = camera.position;
    g.hasPrevEye = true;
    CompositeConstants k{};
    const int view = g_view.load();
    k.c0[0] = g_set.depthTolerance;
    k.c0[1] = view == kViewCompositeOff || view == kViewTermShares ? 0.0f : g_set.blend;
    k.c0[2] = litShadowBound ? 1.0f : 0.0f;
    k.c0[3] = kCompositeMagic;
    XMStoreFloat4x4(&k.m, XMMatrixTranslation(delta.x, delta.y, delta.z) * worldToClip);
    XMStoreFloat4x4(&g.lastWorldToClip, worldToClip);
    if (g.exactPending)
        ++g.exactNoLitList; // the previous frame's rewrite never found a lit list
    g.exactPending = g_set.exactEye;
    k.c5[0] = 0.5f * float(pass.width);
    k.c5[1] = -0.5f * float(pass.height);
    // History texel p holds what this frame rendered at pixel p, i.e. with its jitter applied: the surface the
    // unjittered matrix maps to px was drawn at px + jitter.
    const bool jitter = g_set.jitterCompensation;
    k.c5[2] = 0.5f * float(pass.width) + (jitter ? camera.jitterPx.x : 0.0f);
    k.c5[3] = 0.5f * float(pass.height) + (jitter ? camera.jitterPx.y : 0.0f);
    k.c6[0] = 0.5f; // lit-shadow mask: half resolution
    // view 9: 0 = nothing, 1 = hemisphere, 2 = env diffuse / family-B D zeroed (rc_composite.py term ablation)
    const int ablate = view == kViewTermShares ? int(g.frames % 3) : -1;
    k.c6[1] = ablate == 1 ? 1.0f : 0.0f;
    k.c6[2] = ablate == 2 ? 1.0f : 0.0f;
    // history fill (rc_composite.py --rc-fill): c6.w = RC range (view depth), c7 = (fallback weight, pixel -> fill
    // cell, last fill cell x, y). Weight 0 keeps the vanilla fallback where last frame hid the surface.
    k.c6[3] = pass.frame ? pass.frame->params[0] : 0.0f;
    if (!g.fillSize.empty())
    {
        k.c7[0] = g_set.fillFallback;
        k.c7[1] = 1.0f / float(kFillCell);
        k.c7[2] = float(g.fillSize[0].first - 1);
        k.c7[3] = float(g.fillSize[0].second - 1);
    }
    context->UpdateSubresource(g.compositeCb.Get(), 0, nullptr, &k, 0, 0);
    g.ablateWritten = ablate;
    an.lastK = k;
    an.hasLastK = true;
    an.lastKFrame = pass.frameIndex;
    return true;
}

float Float11(uint32_t v, int mantissa)
{
    // unsigned small float (R11G11B10): 5-bit exponent, bias 15
    const uint32_t e = (v >> mantissa) & 31u, m = v & ((1u << mantissa) - 1u);
    if (e == 0)
        return std::ldexp(float(m) / float(1u << mantissa), -14);
    if (e == 31)
        return 65504.0f;
    return std::ldexp(1.0f + float(m) / float(1u << mantissa), int(e) - 15);
}

// View 9: copies the TAA input at the stat points for the ablation mask this frame's lit draws used (the composite
// cb written last frame); once all three masks have a copy, maps them and accumulates. Shares are logged at the log
// line: share(term) = (full - term ablated) / full, per point, in the lit output (blend 0 = vanilla ambient).
void TermShares(const PassContext& pass, int mask)
{
    ID3D11DeviceContext* context = pass.context;
    if (mask < 0 || mask > 2)
        return;
    ComPtr<ID3D11Resource> res;
    pass.color->GetResource(&res);
    ComPtr<ID3D11Texture2D> color;
    if (!res || FAILED(res.As(&color)))
        return;
    D3D11_TEXTURE2D_DESC cd{};
    color->GetDesc(&cd);
    if (cd.Format != DXGI_FORMAT_R11G11B10_FLOAT && cd.Format != DXGI_FORMAT_R16G16B16A16_FLOAT)
    {
        static bool logged = false;
        if (!logged)
            Log("term shares: TAA input format " + std::to_string(int(cd.Format)) + " not decoded");
        logged = true;
        return;
    }
    if (cd.Format != g.shareFormat || !g.shareStaging[0])
    {
        g.shareFormat = cd.Format;
        for (int i = 0; i < 3; ++i)
        {
            g.shareStaging[i] = MakeStaging(pass.device, 4, 1, cd.Format);
            g.shareCopied[i] = false;
        }
        if (!g.shareStaging[0] || !g.shareStaging[1] || !g.shareStaging[2])
            return;
    }
    for (UINT i = 0; i < 4; ++i)
    {
        const UINT x = std::min(UINT(kStatPoints[i][0] * float(cd.Width)), cd.Width - 1);
        const UINT y = std::min(UINT(kStatPoints[i][1] * float(cd.Height)), cd.Height - 1);
        const D3D11_BOX box{ x, y, 0, x + 1, y + 1, 1 };
        context->CopySubresourceRegion(g.shareStaging[mask].Get(), 0, i, 0, 0, color.Get(), 0, &box);
    }
    g.shareCopied[mask] = true;
    if (!(g.shareCopied[0] && g.shareCopied[1] && g.shareCopied[2]) || mask != 2)
        return;
    float v[3][4][3] = {};
    for (int k = 0; k < 3; ++k)
    {
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(context->Map(g.shareStaging[k].Get(), 0, D3D11_MAP_READ, 0, &m)))
            return;
        for (int i = 0; i < 4; ++i)
            for (int c = 0; c < 3; ++c)
            {
                if (g.shareFormat == DXGI_FORMAT_R11G11B10_FLOAT)
                {
                    const uint32_t p = static_cast<const uint32_t*>(m.pData)[i];
                    v[k][i][c] = c == 0 ? Float11(p & 0x7ffu, 6) : c == 1 ? Float11((p >> 11) & 0x7ffu, 6)
                                                                          : Float11(p >> 22, 5);
                }
                else
                    v[k][i][c] = Half(static_cast<const uint16_t*>(m.pData)[i * 4 + c]);
            }
        context->Unmap(g.shareStaging[k].Get(), 0);
    }
    for (int k = 0; k < 3; ++k)
        for (int i = 0; i < 4; ++i)
            for (int c = 0; c < 3; ++c)
                g.shareSum[k][i][c] += v[k][i][c];
    ++g.shareSamples;
    g.shareCopied[0] = g.shareCopied[1] = g.shareCopied[2] = false;
}

void LogTermShares()
{
    if (!g.shareSamples)
        return;
    std::ostringstream t;
    t.setf(std::ios::fixed);
    t << "term shares over " << g.shareSamples << " frame triples (lit output, vanilla ambient; share = (full - ablated) / full,"
      << " luminance):";
    for (int i = 0; i < 4; ++i)
    {
        double lum[3];
        for (int k = 0; k < 3; ++k)
            lum[k] = (0.2126 * g.shareSum[k][i][0] + 0.7152 * g.shareSum[k][i][1] + 0.0722 * g.shareSum[k][i][2]) /
                double(g.shareSamples);
        t.precision(2);
        t << " At (" << kStatPoints[i][0] << "," << kStatPoints[i][1] << "):";
        t.precision(4);
        t << " full " << lum[0];
        t.precision(1);
        if (lum[0] > 1e-6)
            t << ", hemisphere " << 100.0 * (lum[0] - lum[1]) / lum[0] << "%, env diffuse / SH " << 100.0 * (lum[0] - lum[2]) / lum[0]
              << "%, rest (sun, lights, specular, emissive, fog) " << 100.0 * (lum[1] + lum[2] - lum[0]) / lum[0] << "%;";
        else
            t << " (black);";
    }
    Log(t.str());
    std::memset(g.shareSum, 0, sizeof(g.shareSum));
    g.shareSamples = 0;
}

bool EnsureColorRtv(const PassContext& pass)
{
    ComPtr<ID3D11Resource> res;
    pass.color->GetResource(&res);
    ComPtr<ID3D11Texture2D> color;
    if (!res || FAILED(res.As(&color)))
        return false;
    if (color.Get() != g.colorTex)
    {
        g.colorRtv.Reset();
        g.colorTex = nullptr;
        if (FAILED(pass.device->CreateRenderTargetView(color.Get(), nullptr, &g.colorRtv)))
        {
            static bool logged = false;
            if (!logged)
                Log("TAA input colour is not render-targetable; no debug view");
            logged = true;
            return false;
        }
        g.colorTex = color.Get();
    }
    return true;
}

void DrawDebug(const PassContext& pass, int view)
{
    ID3D11DeviceContext* context = pass.context;
    if (!EnsureColorRtv(pass))
        return;
    ID3D11RenderTargetView* rtv = g.colorRtv.Get();
    context->OMSetRenderTargets(1, &rtv, nullptr);
    context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    context->OMSetDepthStencilState(nullptr, 0);
    const D3D11_VIEWPORT vp{ 0.0f, 0.0f, float(pass.width), float(pass.height), 0.0f, 1.0f };
    context->RSSetViewports(1, &vp);
    context->RSSetState(g.debugRs.Get());
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(g.debugVs.Get(), nullptr, 0);
    context->HSSetShader(nullptr, nullptr, 0);
    context->DSSetShader(nullptr, nullptr, 0);
    context->GSSetShader(nullptr, nullptr, 0);
    context->PSSetShader(g.debugPs.Get(), nullptr, 0);
    Resources& r = *pass.res;
    const std::pair<UINT, ID3D11ShaderResourceView*> srvs[] = { { 0, pass.depth }, { 1, pass.gbuffer },
        { 2, pass.objectMotion }, { 4, r.table.srv.Get() }, { 5, r.probes.srv.Get() }, { 6, r.recordProbes.srv.Get() },
        { 16, r.accum[0].srv.Get() }, { 17, r.merged.srv.Get() }, { 18, r.reduced.srv.Get() },
        { 19, g.mergedAux.srv.Get() }, { 23, g.gatherTex.srv.Get() } };
    for (const auto& [slot, srv] : srvs)
        context->PSSetShaderResources(slot, 1, &srv);
    ID3D11Buffer* cbs[5] = { r.frameCb.Get(), nullptr, nullptr, nullptr, g.paramsCb.Get() };
    context->PSSetConstantBuffers(0, 5, cbs);
    context->Draw(3, 0);
    ID3D11ShaderResourceView* none = nullptr;
    for (const auto& b : srvs)
        context->PSSetShaderResources(b.first, 1, &none);
    ID3D11Buffer* noCb[5] = {};
    context->PSSetConstantBuffers(0, 5, noCb);
    ID3D11RenderTargetView* noRtv = nullptr;
    context->OMSetRenderTargets(1, &noRtv, nullptr);
    (void)view;
}

// --- Flicker-cause analysis ---
bool EnsureAnalysis(ID3D11Device* device, UINT w, UINT h)
{
    if (an.failed || g.fillSize.empty())
        return false;
    if (!an.cs)
    {
        D3D11_BUFFER_DESC cb{ sizeof(AnalysisCb), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
        D3D11_BLEND_DESC bd{};
        bd.RenderTarget[0] = { TRUE, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_BLEND_ZERO,
            D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN |
            D3D11_COLOR_WRITE_ENABLE_BLUE };
        bool ok = SUCCEEDED(device->CreateComputeShader(g_rcAnalyze, sizeof(g_rcAnalyze), nullptr, &an.cs)) &&
            SUCCEEDED(device->CreateVertexShader(g_rcAnalysisVS, sizeof(g_rcAnalysisVS), nullptr, &an.vs)) &&
            SUCCEEDED(device->CreatePixelShader(g_rcAnalysisPS, sizeof(g_rcAnalysisPS), nullptr, &an.ps)) &&
            SUCCEEDED(device->CreateBlendState(&bd, &an.blend)) && SUCCEEDED(device->CreateBuffer(&cb, nullptr, &an.cb)) &&
            CreateRaw(device, kAnCounters * 4, an.counters);
        for (auto& st : an.staging)
        {
            D3D11_BUFFER_DESC sd{ kAnCounters * 4, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };
            ok = ok && SUCCEEDED(device->CreateBuffer(&sd, nullptr, &st));
        }
        if (!ok)
        {
            Log("analysis: resource creation failed; analysis off");
            an.failed = true;
            return false;
        }
    }
    const UINT fw = g.fillSize[0].first, fh = g.fillSize[0].second;
    if (an.w != w || an.h != h || an.fw != fw || an.fh != fh)
    {
        an.prevA = {};
        an.prevB = {};
        an.prevFill = {};
        an.cls = {};
        if (!CreateTex(device, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, an.prevA) ||
            !CreateTex(device, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, an.prevB) ||
            !CreateTex(device, fw, fh, DXGI_FORMAT_R16G16B16A16_FLOAT, an.prevFill) ||
            !CreateTex(device, w, h, DXGI_FORMAT_R8_UINT, an.cls))
        {
            Log("analysis: screen resource creation failed; analysis off");
            an.failed = true;
            return false;
        }
        an.w = w;
        an.h = h;
        an.fw = fw;
        an.fh = fh;
        an.hasLastK = false;
    }
    return true;
}

// Frame N's history and fill, before this frame's pack and fill overwrite them. Only when this frame's lit draws used
// the composite cb written at the previous RecordMerge (the previous frame), with a fresh history and no clear.
void AnalysisCopyPrev(const PassContext& pass)
{
    an.havePrev = false;
    an.classified = false;
    if (!an.hasLastK || an.lastKFrame + 1 != pass.frameIndex || (pass.frame->frameInfo[2] & kFlagCleared) ||
        GetTickCount64() - g_packTick.load() >= kHistMaxAgeMs || !pass.camera)
    {
        ++an.notAnalysed;
        return;
    }
    pass.context->CopyResource(an.prevA.tex.Get(), g.histA.tex.Get());
    pass.context->CopyResource(an.prevB.tex.Get(), g.histB.tex.Get());
    pass.context->CopyResource(an.prevFill.tex.Get(), g.fillOut[0].tex.Get());
    an.havePrev = true;
}

void AnalysisPoll(ID3D11DeviceContext* context)
{
    for (UINT i = 0; i < kAnRing; ++i)
    {
        const UINT slot = (an.next + i) % kAnRing; // oldest first
        if (!an.pending[slot])
            continue;
        D3D11_MAPPED_SUBRESOURCE m{};
        if (context->Map(an.staging[slot].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m) != S_OK)
            break;
        uint32_t c[kAnCounters];
        std::memcpy(c, m.pData, sizeof(c));
        context->Unmap(an.staging[slot].Get(), 0);
        an.pending[slot] = false;
        AnalysisAgg& a = an.agg[an.moving[slot] ? 1 : 0];
        ++a.frames;
        a.eligible += c[0];
        double bad[2] = {};
        for (UINT k = 0; k < kAnCats; ++k)
        {
            const uint32_t* v = c + 1 + k * kAnStride;
            for (UINT j = 0; j < kAnStride; ++j)
                a.v[k][j] += v[j];
            for (UINT o = 0; o < 2; ++o)
                bad[o] += double(v[kAnJumps + o]) + v[kAnVanilla + o];
            if (c[0])
            {
                a.maxShare[k] = std::max(a.maxShare[k], double(v[kAnCount]) / c[0]);
                a.maxBadExact[k] = std::max(a.maxBadExact[k], (double(v[kAnJumps + 1]) + v[kAnVanilla + 1]) / c[0]);
            }
        }
        if (c[0])
            for (UINT o = 0; o < 2; ++o)
                a.maxBad[o] = std::max(a.maxBad[o], bad[o] / c[0]);
    }
}

// After this frame's pack and fill, before WriteComposite: classify every eligible pixel (rc_analysis.hlsl).
void AnalysisRun(const PassContext& pass)
{
    if (!an.havePrev)
        return;
    ID3D11DeviceContext* context = pass.context;
    using namespace DirectX;
    const sssr::ffx::Camera& camera = *pass.camera;
    const XMFLOAT3 step{ camera.position.x - g.prevEye.x, camera.position.y - g.prevEye.y, camera.position.z - g.prevEye.z };
    const float len = std::sqrt(step.x * step.x + step.y * step.y + step.z * step.z);
    if (!g.hasPrevEye || !(len < 1.0f) || g.assumedDropped)
    {
        ++an.notAnalysed; // teleport / cut: no comparable step
        an.havePrev = false;
        return;
    }
    const XMMATRIX pred = XMLoadFloat4x4(&an.lastK.m);
    // M_pred = T(assumed) * W_N, so M_exact = T(true) * W_N = T(true - assumed) * M_pred (row vectors)
    const XMMATRIX exact = XMMatrixTranslation(step.x - g.assumedStep.x, step.y - g.assumedStep.y,
        step.z - g.assumedStep.z) * pred;
    // moving: the eye moved, or the camera matrix changed at all (a still camera repeats it bit for bit; clipToPrevClip
    // is a product with an inverse and carries float noise)
    float rot = an.hasPrevClip ? 0.0f : 1.0f;
    for (int r = 0; r < 4 && an.hasPrevClip; ++r)
        for (int c = 0; c < 4; ++c)
            rot = std::max(rot, std::fabs(camera.clipToWorld.m[r][c] - an.prevClipToWorld.m[r][c]));
    an.prevClipToWorld = camera.clipToWorld;
    an.hasPrevClip = true;
    const bool moving = len > 1e-3f || rot > 1e-6f;
    AnalysisCb k{};
    k.pred = an.lastK.m;
    XMStoreFloat4x4(&k.exact, exact);
    std::memcpy(k.c5, an.lastK.c5, sizeof(k.c5));
    k.c0[0] = an.lastK.c0[0];
    k.c0[1] = an.lastK.c7[0];
    k.c0[2] = an.lastK.c7[1];
    k.c0[3] = an.lastK.c6[3];
    k.c7[0] = an.lastK.c7[2];
    k.c7[1] = an.lastK.c7[3];
    k.c7[2] = camera.jitterPx.x;
    k.c7[3] = camera.jitterPx.y;
    k.jump[0] = g_set.analysisFloor;
    k.jump[1] = g_set.analysisJump;
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(context->Map(an.cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        return;
    std::memcpy(m.pData, &k, sizeof(k));
    context->Unmap(an.cb.Get(), 0);
    const UINT zero[4] = {};
    context->ClearUnorderedAccessViewUint(an.counters.uav.Get(), zero);
    ID3D11Buffer* cb = an.cb.Get();
    context->CSSetConstantBuffers(3, 1, &cb);
    Run(pass, an.cs.Get(),
        { { 0u, pass.depth }, { 2u, pass.objectMotion }, { 24u, an.prevA.srv.Get() }, { 25u, an.prevB.srv.Get() },
          { 26u, an.prevFill.srv.Get() }, { 27u, g.histA.srv.Get() }, { 28u, g.histB.srv.Get() } },
        { an.counters.uav.Get(), an.cls.uav.Get() }, (pass.width + 7) / 8, (pass.height + 7) / 8);
    ID3D11Buffer* none = nullptr;
    context->CSSetConstantBuffers(3, 1, &none);
    an.classified = true;
    const UINT slot = an.next;
    if (an.pending[slot])
        ++an.ringFull;
    else
    {
        context->CopyResource(an.staging[slot].Get(), an.counters.buffer.Get());
        an.pending[slot] = true;
        an.moving[slot] = moving;
        an.next = (slot + 1) % kAnRing;
    }
}

void LogAnalysis()
{
    std::ostringstream t;
    t.setf(std::ios::fixed);
    t << "causes:";
    for (int mv = 1; mv >= 0; --mv)
    {
        const AnalysisAgg& a = an.agg[mv];
        t << (mv ? " camera moving " : " | camera still ") << a.frames << " frames";
        if (!a.frames || a.eligible <= 0.0)
        {
            t << ";";
            continue;
        }
        double jumps[2] = {}, vanilla[2] = {};
        for (UINT k = 0; k < kAnCats; ++k)
            for (UINT o = 0; o < 2; ++o)
            {
                jumps[o] += a.v[k][kAnJumps + o];
                vanilla[o] += a.v[k][kAnVanilla + o];
            }
        const auto pct = [&](double v) { return 100.0 * v / a.eligible; };
        t.precision(0);
        t << " (" << a.eligible / double(a.frames) << " eligible px/frame)";
        t.precision(2);
        t << ": jumped " << pct(jumps[0]) << "% + vanilla " << pct(vanilla[0]) << "% with the assumed eye step (worst frame "
          << 100.0 * a.maxBad[0] << "%), " << pct(jumps[1]) << "% + " << pct(vanilla[1])
          << "% with the exact step (worst frame " << 100.0 * a.maxBad[1] << "%); left with the exact step by outcome:";
        for (UINT k = 0; k < kAnCats; ++k)
        {
            const double* v = a.v[k];
            t.precision(2);
            t << ' ' << kAnNames[k] << ' ' << pct(v[kAnCount]) << "% of px (worst " << 100.0 * a.maxShare[k] << "%), jumped "
              << pct(v[kAnJumps + 1]) << "% + vanilla " << pct(v[kAnVanilla + 1]) << "% (worst " << 100.0 * a.maxBadExact[k]
              << "%)";
            t.precision(3);
            if (v[kAnCompared + 1] > 0)
                t << ", mean rel change " << v[kAnRel + 1] / (255.0 * v[kAnCompared + 1]);
            if (v[kAnCompared] > 0)
                t << " (assumed step " << v[kAnRel] / (255.0 * v[kAnCompared]) << ")";
            t << ';';
        }
    }
    t << " not analysed " << an.notAnalysed << " frames, readback ring full " << an.ringFull << '.';
    Log(t.str());
    an.agg[0] = {};
    an.agg[1] = {};
    an.notAnalysed = an.ringFull = 0;
}

void DrawAnalysis(const PassContext& pass)
{
    if (!an.classified || !EnsureColorRtv(pass))
        return;
    ID3D11DeviceContext* context = pass.context;
    ID3D11RenderTargetView* rtv = g.colorRtv.Get();
    context->OMSetRenderTargets(1, &rtv, nullptr);
    context->OMSetBlendState(an.blend.Get(), nullptr, 0xFFFFFFFF);
    context->OMSetDepthStencilState(nullptr, 0);
    const D3D11_VIEWPORT vp{ 0.0f, 0.0f, float(pass.width), float(pass.height), 0.0f, 1.0f };
    context->RSSetViewports(1, &vp);
    context->RSSetState(g.debugRs.Get());
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(an.vs.Get(), nullptr, 0);
    context->HSSetShader(nullptr, nullptr, 0);
    context->DSSetShader(nullptr, nullptr, 0);
    context->GSSetShader(nullptr, nullptr, 0);
    context->PSSetShader(an.ps.Get(), nullptr, 0);
    ID3D11ShaderResourceView* srv = an.cls.srv.Get();
    context->PSSetShaderResources(0, 1, &srv);
    context->Draw(3, 0);
    ID3D11ShaderResourceView* noSrv = nullptr;
    context->PSSetShaderResources(0, 1, &noSrv);
    context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    ID3D11RenderTargetView* noRtv = nullptr;
    context->OMSetRenderTargets(1, &noRtv, nullptr);
}

bool RecordMerge(const PassContext& pass)
{
    if (!g_configured)
    {
        g_configured = true;
        Configure(pass);
        if (g_set.enabled)
            if (HANDLE thread = CreateThread(nullptr, 0, &HotkeyThread, nullptr, 0, nullptr))
                CloseHandle(thread);
    }
    if (!g_set.enabled || g_failed)
        return true;
    if (g_reload.exchange(false))
    {
        ReadBalance(Ini(pass));
        Log("reloaded: " + BalanceText());
    }
    ID3D11DeviceContext* context = pass.context;
    if (!g.bake)
    {
        if (!CreateStatic(pass.device))
        {
            g_failed = true;
            g = {};
            return false;
        }
    }
    Resources& r = *pass.res;
    if (!EnsureScreen(pass.device, pass.width, pass.height, r.recordsX, r.recordsY))
        return false;
    ++g.frames;
    CollectTimers(context);
    BeginTimer(context);
    MarkTimer(context, "start");

    if (g.needClear || (pass.frame->frameInfo[2] & kFlagCleared))
    {
        const UINT zero[4] = {};
        const float fzero[4] = {};
        context->ClearUnorderedAccessViewUint(g.mergedAux.uav.Get(), zero);
        context->ClearUnorderedAccessViewUint(g.mergedT0.uav.Get(), zero);
        context->ClearUnorderedAccessViewUint(g.reducedAux.uav.Get(), zero);
        context->ClearUnorderedAccessViewFloat(g.bakeA.uav.Get(), fzero);
        context->ClearUnorderedAccessViewFloat(g.bakeB.uav.Get(), fzero);
        g.needClear = false;
    }
    const int view = g_view.load();
    // LVF-AO owns the far visibility while its far field ran with the split (docs/lvf-ao-port.md, Option A): bound at
    // pack t27 when it is on the pack's pixel grid (the AO's depth is the same texture; any other size keeps RC's own ratio).
    ID3D11ShaderResourceView* lvfFarSrv = nullptr;
    uint32_t lvfW = 0, lvfH = 0;
    const bool lvfFar = ao::SplitActive() && ao::LvfFarForRc(lvfFarSrv, lvfW, lvfH) && lvfFarSrv &&
        lvfW == pass.width && lvfH == pass.height;
    WriteParams(context, pass, view, lvfFar);
    g_aoCellPerZ.store(pass.frame->params[1] * pass.frame->params[2], std::memory_order_relaxed); // CSGather: wanted = RcParams.y * RcParams.z * z
    g_aoLodOverlap.store(g_set.lodOverlap, std::memory_order_relaxed);
    // Composite-active gate: AO split/far-field only engages when RC compositing actually runs on the lit pass.
    const bool compositeActive = g_set.blend > 0.0f && view != kViewCompositeOff && view != kViewTermShares;
    g_aoTick.store(compositeActive ? GetTickCount64() : 0ull, std::memory_order_relaxed);
    ID3D11Buffer* params = g.paramsCb.Get();
    context->CSSetConstantBuffers(4, 1, &params);
    const bool analyse = (g_set.analysis || view == kViewAnalysis) && EnsureAnalysis(pass.device, pass.width, pass.height);
    if (analyse)
    {
        AnalysisPoll(context);
        AnalysisCopyPrev(pass);
    }
    else
        an.havePrev = an.classified = false;

    // Merge, top-down (one group per active probe of cascade n, indirect args 4 + n).
    static const char* kMergeNames[kCascades] = { "merge c0", "merge c1", "merge c2", "merge c3" };
    const uint32_t mergeFlags = (g_set.countWeight ? kMergeFlagCountWeight : 0u) |
        (g_set.visibilityCascades < int(kCascades) ? uint32_t(g_set.visibilityCascades) << kMergeVisShift : 0u);
    for (int n = int(kCascades) - 1; n >= 0; --n)
    {
        Run(pass, g.merge[n].Get(),
            { { 4u, r.table.srv.Get() }, { 5u, r.probes.srv.Get() }, { 7u, r.counters.srv.Get() } },
            { r.accum[n].uav.Get(), r.merged.uav.Get(), r.reduced.uav.Get(), g.mergedAux.uav.Get(), g.reducedAux.uav.Get(),
              g.mergedT0.uav.Get() },
            0, 1, 1, { uint32_t(n), mergeFlags, 0, 0 }, r.args.buffer.Get(), 12 * (kArgsPerProbeGroup + n));
        MarkTimer(context, kMergeNames[n]);
    }
    // Bake: one group per active c0 probe (args 4).
    Run(pass, g.bake.Get(),
        { { 5u, r.probes.srv.Get() }, { 7u, r.counters.srv.Get() }, { 17u, r.merged.srv.Get() }, { 19u, g.mergedAux.srv.Get() },
          { 20u, g.mergedT0.srv.Get() } },
        { g.bakeA.uav.Get(), g.bakeB.uav.Get() }, 0, 1, 1, {}, r.args.buffer.Get(), 12 * kArgsPerProbeGroup);
    MarkTimer(context, "bake");
    // Gather per record, then the full-resolution history.
    Run(pass, g.gather.Get(),
        { { 0u, pass.depth }, { 1u, pass.gbuffer }, { 2u, pass.objectMotion }, { 4u, r.table.srv.Get() },
          { 5u, r.probes.srv.Get() }, { 21u, g.bakeA.srv.Get() }, { 22u, g.bakeB.srv.Get() } },
        { g.gatherTex.uav.Get(), g.gatherSplit.uav.Get() }, (r.recordsX + 7) / 8, (r.recordsY + 7) / 8);
    MarkTimer(context, "gather");
    // Pack fused with the fill base: one 8x8 pack group = one fill level-0 cell (CSPackFill), so the dispatch is
    // exactly the level-0 size. Then the fill pyramid (push-pull): down to 1x1, resolve top-down into fillOut.
    const auto groups = [](UINT n) { return (n + 7) / 8; };
    const size_t levels = g.fillSize.size();
    Run(pass, g.packFill.Get(),
        { { 0u, pass.depth }, { 2u, pass.objectMotion }, { 20u, g.gatherSplit.srv.Get() }, { 23u, g.gatherTex.srv.Get() },
          { 27u, lvfFar ? lvfFarSrv : nullptr } },
        { g.histA.uav.Get(), g.histB.uav.Get(), g.fillMean[0].uav.Get(), g.fillWeight[0].uav.Get() },
        g.fillSize[0].first, g.fillSize[0].second);
    MarkTimer(context, "pack");
    for (size_t k = 0; k + 1 < levels; ++k)
        Run(pass, g.fillDown.Get(), { { 24u, g.fillMean[k].srv.Get() }, { 25u, g.fillWeight[k].srv.Get() } },
            { g.fillMean[k + 1].uav.Get(), g.fillWeight[k + 1].uav.Get() }, groups(g.fillSize[k + 1].first),
            groups(g.fillSize[k + 1].second));
    for (size_t k = levels; k-- > 0;)
    {
        const bool top = k + 1 == levels;
        Run(pass, g.fillUp.Get(),
            { { 24u, g.fillMean[k].srv.Get() }, { 25u, g.fillWeight[k].srv.Get() },
              { 26u, top ? nullptr : g.fillOut[k + 1].srv.Get() } },
            { g.fillOut[k].uav.Get() }, groups(g.fillSize[k].first), groups(g.fillSize[k].second), 1,
            { top ? 1u : 0u, 0, 0, 0 });
    }
    MarkTimer(context, "fill");
    if (analyse)
    {
        AnalysisRun(pass);
        MarkTimer(context, "analysis");
    }
    ID3D11Buffer* noCb = nullptr;
    context->CSSetConstantBuffers(4, 1, &noCb);

    ID3D11ShaderResourceView* litShadow = g_set.litShadows ? rctrace::LitShadowView() : nullptr;
    // this frame's TAA input was lit with the composite cb written at the previous RecordMerge
    if (view == kViewTermShares && pass.color)
        TermShares(pass, g.ablateWritten);
    if (WriteComposite(context, pass, litShadow != nullptr))
    {
        std::lock_guard lock(g_bindMutex);
        g_bindHistA = g.histA.srv;
        g_bindHistB = g.histB.srv;
        g_bindFill = g.fillOut[0].srv;
        g_bindLitShadow = litShadow;
        g_bindCb = g.compositeCb;
        g_packTick = GetTickCount64();
    }
    if (view >= 1 && view <= 7)
    {
        DrawDebug(pass, view);
        MarkTimer(context, "debug");
    }
    if (view == kViewAnalysis)
        DrawAnalysis(pass);
    if (g_set.stats && g.frames % g_set.logInterval == g_set.logInterval / 2)
        CopyStats(pass.device, context, pass.frameIndex);
    EndTimer(context);
    // Startup lines always; periodic lines with [RC] Diagnostics or while a debug view is shown.
    const bool periodic = g.frames % g_set.logInterval == 0 && (g_set.diagnostics || view != 0);
    if (g.frames <= 3 || periodic)
    {
        LogTimes(pass.frameIndex);
        if (g_set.stats)
            LogStats(context);
        if (g_set.analysis || view == kViewAnalysis)
            LogAnalysis();
        LogTermShares();
    }
    return true;
}

const bool g_registered = RegisterMerge(&RecordMerge);
} // namespace

void OnFinishCommandList(ID3D11DeviceContext* context, ID3D11CommandList* list)
{
    if (!context)
        return;
    std::lock_guard lock(g_bindMutex);
    const auto found = g_ctxLitRecorded.find(context);
    if (found == g_ctxLitRecorded.end() || !found->second)
        return;
    found->second = false;
    if (!list)
        return;
    if (g_litLists.size() > 256) // lists released without executing: keep the map bounded
        g_litLists.clear();
    g_litLists[list] = true;
}

void BeforeExecuteList(ID3D11DeviceContext* immediate, ID3D11CommandList* list, const float* nextEye)
{
    {
        std::lock_guard lock(g_bindMutex);
        const auto found = g_litLists.find(list);
        if (found == g_litLists.end())
            return;
        g_litLists.erase(found);
    }
    if (!g.exactPending || !g_set.enabled || g_failed || !g.compositeCb)
        return;
    g.exactPending = false; // the first lit list of the frame decides
    if (!nextEye || !std::isfinite(nextEye[0]) || !std::isfinite(nextEye[1]) || !std::isfinite(nextEye[2]))
    {
        ++g.exactNoEye;
        return;
    }
    using namespace DirectX;
    const XMFLOAT3 step{ nextEye[0] - g.prevEye.x, nextEye[1] - g.prevEye.y, nextEye[2] - g.prevEye.z };
    if (!(std::sqrt(step.x * step.x + step.y * step.y + step.z * step.z) < 1.0f))
    {
        ++g.exactFar; // a cut: keep what WriteComposite wrote
        return;
    }
    CompositeConstants k = an.lastK;
    XMStoreFloat4x4(&k.m, XMMatrixTranslation(step.x, step.y, step.z) * XMLoadFloat4x4(&g.lastWorldToClip));
    immediate->UpdateSubresource(g.compositeCb.Get(), 0, nullptr, &k, 0, 0);
    an.lastK = k; // the analysis replays what the lit draws used
    g.assumedStep = step;
    g.assumedDropped = false;
    g.exactEyeUsed = { nextEye[0], nextEye[1], nextEye[2] };
    g.exactUsed = true;
    ++g.exactInTime;
}

void OnSceneTargets(ID3D11DeviceContext* context, bool mainPass)
{
    if (!context || !g_set.enabled)
        return;
    const bool fresh = GetTickCount64() - g_packTick.load() < kHistMaxAgeMs;
    std::lock_guard lock(g_bindMutex);
    bool& bound = g_ctxBound[context];
    if (mainPass && fresh && g_bindHistA)
    {
        ID3D11ShaderResourceView* hist[2] = { g_bindHistA.Get(), g_bindHistB.Get() };
        context->PSSetShaderResources(kHistSlot, 2, hist);
        ID3D11ShaderResourceView* fill = g_bindFill.Get();
        context->PSSetShaderResources(kFillSlot, 1, &fill);
        ID3D11ShaderResourceView* shadow = g_bindLitShadow.Get();
        context->PSSetShaderResources(kLitShadowSlot, 1, &shadow);
        ID3D11Buffer* cb = g_bindCb.Get();
        context->PSSetConstantBuffers(kCompositeCbSlot, 1, &cb);
        bound = true;
        g_bindsMain.fetch_add(1);
        if (context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED)
            g_ctxLitRecorded[context] = true;
    }
    else if (bound)
    {
        ID3D11ShaderResourceView* none[2] = {};
        context->PSSetShaderResources(kHistSlot, 2, none);
        context->PSSetShaderResources(kFillSlot, 1, none);
        context->PSSetShaderResources(kLitShadowSlot, 1, none);
        ID3D11Buffer* noCb = nullptr;
        context->PSSetConstantBuffers(kCompositeCbSlot, 1, &noCb);
        bound = false;
    }
}

bool AoSplitConstants(float& wantedCellPerZ, float* lodOverlap)
{
    const uint64_t tick = g_aoTick.load(std::memory_order_relaxed);
    if (!tick || GetTickCount64() - tick > 500)
        return false;
    wantedCellPerZ = g_aoCellPerZ.load(std::memory_order_relaxed);
    if (lodOverlap)
        *lodOverlap = g_aoLodOverlap.load(std::memory_order_relaxed);
    return wantedCellPerZ > 0.0f;
}
} // namespace rc

// [menu] the in-game menu wrote dsr_rc.ini [RCMerge]: same flag as the reload key
void rcmerge::RequestReload() { rc::g_reload = true; }
