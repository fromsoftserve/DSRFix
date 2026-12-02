#include "ao.h"

#include "ao_probe.h"
#include "cortao_lut.h"
#include "cortao_parameters.h"
#include "cortao_shaders.h"
#include "lvf_ao.h"
#include "rc_merge.h"
#include "rc_voxel.h"
#include "rc/generated/g_aoBlur.h"
#include "rc/generated/g_aoBlurSplit.h"
#include "rc/generated/g_aoDepth.h"
#include "rc/generated/g_aoMain.h"
namespace lvf_blob { // names clash with the ComPtr globals below (g_lvfNear)
#include "rc/generated/g_lvfFar.h"
#include "rc/generated/g_lvfNear.h"
#include "rc/generated/g_lvfResolve.h"
}
namespace cortao_blob { // names clash with the ComPtr globals below (g_cortaoPrepass)
#include "rc/generated/g_cortaoFilter5Sym.h"
#include "rc/generated/g_cortaoMain12.h"
#include "rc/generated/g_cortaoPrepass.h"
}

#include <d3dcompiler.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <limits>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include "ini_stamp.h"

namespace ao
{
namespace
{
using Microsoft::WRL::ComPtr;

constexpr UINT kGtaoMips = 5;    // ao.hlsl kMips (CSAoDepth writes u0..u4)
constexpr UINT kCortaoMaxMips = 8; // CORTAO packed pyramid max mip levels (u0..u7)

struct Settings
{
    Mode mode = Mode::Vanilla;
    // Shared between GTAO and CORTAO
    float radius = 0.94f;
    float power = 1.0f, strength = 1.0f, fadeDistance = 200.0f;
    bool familyB = true; // P3: our AO also at PS t28 for the patched family B programs (--rc-ao-b)
    // Player light AO (patch_shaders.py --player-ao): lerp(1, AO, s) on the player-attached light's diffuse / specular
    float playerLight = 0.0f, playerLightSpec = 0.0f;

    // GTAO (Mode::Gtao)
    float maxRadius = 0.35f;        // max radius: fraction of the screen height
    uint32_t slices = 2, steps = 4; // rc_merge_test: as cheap as 1 x 8, less noisy; 2 x 8 about 1.6x the cost
    float thicknessMin = 0.15f, thicknessScale = 0.03f;
    float blurTolerance = 0.05f;
    float mipOffset = 3.3f; // depth mip for a sample at offset o px: log2(o) - mipOffset (XeGTAO); large = mip 0 only
    bool nearSplit = true;  // P2: near AO within RC's c0 interval into t8.G / B (needs RC's split constants)
    uint32_t nearSteps = 3; // per side, one per octave inward from 2 t0 (slice 0 only)

    // CORTAO (Mode::Cortao)
    uint32_t cortaoSamples = 12;          // 4, 6, 8, 12, 16, 24, 32
    float cortaoMaxScreenRadius = 0.20f;  // maxScreenspaceRadiusHeightRatio (0.01..0.5)
    float cortaoMipBias = -4.0f;          // mipBias (-8..0)
    float cortaoSlopeCompensation = 4.0f; // maxSlopeCompensation (1..16)
    float cortaoBackfaceThreshold = 0.5f; // backfaceThreshold (0..1)
    float cortaoBackfaceBoost = 0.0f;     // backfaceBoost (0..1)
    uint32_t cortaoFilter = 1;            // 0 = off, 1 = fast 5-tap, 2 = large 13-tap
    bool cortaoFilterSymmetry = true;     // CORTAO_FILTER_SYMMETRY
    float cortaoFilterDepthSens = 512.0f; // filterDepthSensitivity (0..2048)
    float cortaoFilterNormalSens = 128.0f;// filterNormalSensitivity (0..512)
    bool cortaoTemporal = true;           // randomize seed per frame (1 for TAA, 0 static)

    // LVF-AO (Mode::Lvf, docs/lvf-ao-port.md). Also reads the GTAO MaxRadius / Thickness* / BlurTolerance / MipOffset /
    // NearSplit / NearSteps; the shared Radius scales LvfNearRadius and LvfFarRadius relative to 1.5 m.
    float lvfNearRadius = 1.5f;   // m: base screen-space near field [0, t0) at Radius=1.5 m
    float lvfFarRadius = 8.0f;    // m: base far field [t0, R_far] in the RC voxel clipmap (0 = near field only)
    uint32_t lvfFarRays = 3;      // 1..4 per half-res pixel
    float lvfConeRatio = 0.08f;   // voxel level choice: voxel size <= max(v0, t * ConeRatio)
    float lvfFarTemporal = 0.1f;  // history blend of the far field
    uint32_t lvfSlices = 2, lvfSteps = 6; // near field
    bool lvfFeedsRc = true;               // LvfFeedsRC: with RC compositing active, auto-engage split and feed V_far to RC pack t27
};

struct GtaoConstants
{
    float screen[4];
    float proj[4];
    float radius[4];
    float shape[4];
    uint32_t info[4];
    float pad[4];
};
static_assert(sizeof(GtaoConstants) == 96, "AoParams layout");

struct CortaoPrepassCB
{
    cortao::PrepassParameters params;
    float unprojectParams[4];
    float screenInv[4]; // 1/w, 1/h, w, h
};
static_assert(sizeof(CortaoPrepassCB) == 64, "CortaoPrepassCB layout");

struct CortaoMainCB
{
    cortao::MainPassParameters params;
    float depthParams[4]; // depthScale, depthOffset, 1/w, 1/h
    float shapeParams[4]; // power, strength, fadeDistance, 0
};
static_assert(sizeof(CortaoMainCB) == 112, "CortaoMainCB layout");

struct CortaoFilterCB
{
    cortao::FilterPassParameters params;
    float shapeParams[4]; // power, strength, fadeDistance, 0
    float invRes[4];      // 1/w, 1/h, 0, 0
};
static_assert(sizeof(CortaoFilterCB) == 48, "CortaoFilterCB layout");

struct ContextFrame
{
    ComPtr<ID3D11ShaderResourceView> depth;
    Settings settings;
    bool replacing = false;
};

LogFn g_log = nullptr;
ProjectionFn g_projection = nullptr;
std::filesystem::path g_ini;
std::mutex g_mutex;
Settings g_set;
std::atomic<bool> g_reloadRequested{false};
uint64_t g_prepares = 0;
uint32_t g_frame = 0;
std::unordered_map<ID3D11DeviceContext*, ContextFrame> g_frames;

// Shared device
ComPtr<ID3D11Device> g_device;

// GTAO GPU resources (created on first GTAO use, recreated on size change).
ComPtr<ID3D11ComputeShader> g_depthCs, g_main, g_blur, g_blurSplit;
ComPtr<ID3D11Buffer> g_cb;
ComPtr<ID3D11Texture2D> g_raw;
ComPtr<ID3D11ShaderResourceView> g_rawSrv;
ComPtr<ID3D11UnorderedAccessView> g_rawUav;
ComPtr<ID3D11Texture2D> g_near; // P2 split: near AO G / B (ao.hlsl AoPackNear)
ComPtr<ID3D11ShaderResourceView> g_nearSrv;
ComPtr<ID3D11UnorderedAccessView> g_nearUav;
ComPtr<ID3D11Texture2D> g_mips;            // view-depth pyramid, R32F
ComPtr<ID3D11ShaderResourceView> g_mipsSrv; // all mips
ComPtr<ID3D11UnorderedAccessView> g_mipUav[kGtaoMips];
UINT g_mipCount = 0;
UINT g_gtaoWidth = 0, g_gtaoHeight = 0;
bool g_gtaoFailed = false;

// CORTAO GPU resources (created on first CORTAO use, recreated on size change).
ComPtr<ID3D11ComputeShader> g_cortaoPrepass;
std::unordered_map<uint32_t, ComPtr<ID3D11ComputeShader>> g_cortaoMainCache;   // key: (samples << 1) | directOutput
std::unordered_map<uint32_t, ComPtr<ID3D11ComputeShader>> g_cortaoFilterCache; // key: (large << 1) | symmetry
ComPtr<ID3D11Buffer> g_cortaoPrepassCb, g_cortaoMainCb, g_cortaoFilterCb;
ComPtr<ID3D11SamplerState> g_cortaoNearestBorder, g_cortaoNearestClamp;
ComPtr<ID3D11Texture3D> g_cortaoLut;
ComPtr<ID3D11ShaderResourceView> g_cortaoLutSrv;
ComPtr<ID3D11Texture2D> g_cortaoPacked; // R32_FLOAT packed linear depth + 10-bit normal pyramid
ComPtr<ID3D11ShaderResourceView> g_cortaoPackedSrv;
ComPtr<ID3D11UnorderedAccessView> g_cortaoPackedMipUav[kCortaoMaxMips];
ComPtr<ID3D11Texture2D> g_cortaoRaw; // R8_UNORM intermediate raw occlusion for filter pass
ComPtr<ID3D11ShaderResourceView> g_cortaoRawSrv;
ComPtr<ID3D11UnorderedAccessView> g_cortaoRawUav;
UINT g_cortaoMipCount = 0;
UINT g_cortaoWidth = 0, g_cortaoHeight = 0;
bool g_cortaoFailed = false;

// LVF-AO GPU resources (created on first LVF use on top of the GTAO ones, recreated on size change).
ComPtr<ID3D11ComputeShader> g_lvfNear, g_lvfFar, g_lvfResolve;
ComPtr<ID3D11Buffer> g_lvfCamCb, g_lvfParamsCb; // LvfCamera (b1, DEFAULT, immediate context writes only), LvfParams (b2)
ComPtr<ID3D11Texture2D> g_lvfAux0, g_lvfAux1;    // RGBA16F full res: (bent normal, V_near), (normal, view z)
ComPtr<ID3D11ShaderResourceView> g_lvfAux0Srv, g_lvfAux1Srv;
ComPtr<ID3D11UnorderedAccessView> g_lvfAux0Uav, g_lvfAux1Uav;
ComPtr<ID3D11Texture2D> g_lvfHist[2];            // RG16F half res (V_far, view z), ping-pong
ComPtr<ID3D11ShaderResourceView> g_lvfHistSrv[2];
ComPtr<ID3D11UnorderedAccessView> g_lvfHistUav[2];
UINT g_lvfWidth = 0, g_lvfHeight = 0;
bool g_lvfFailed = false;
std::atomic<uint64_t> g_lvfRuns{0};        // far-field runs since the textures were made (parity of the history texture)
std::atomic<bool> g_lvfHistValid{false};   // the previous run wrote the other history texture
std::atomic<bool> g_lvfActive{false};      // [AO] Enabled=3: BeforeExecuteList keeps LvfCamera current
std::atomic<int> g_lvfFarLogState{-1};     // single-shot state transition logging for LVF far field
std::mutex g_aoListMutex;
std::unordered_set<ID3D11DeviceContext*> g_aoContexts;
std::unordered_set<ID3D11CommandList*> g_aoLists;
// Immediate-context thread only (BeforeExecuteList): the camera of the newest TAA capture and the one before.
lvf::CameraState g_lvfCur, g_lvfPrev;
uint64_t g_lvfSeq = 0;
lvf::CameraCb g_lvfLast{};
bool g_lvfLastValid = false;
uint64_t g_lvfNewCams = 0, g_lvfAoExecs = 0, g_lvfAoNoCapture = 0, g_lvfAoSameSeq = 0;
uint64_t g_lvfCuts = 0, g_lvfUploads = 0, g_lvfNoVoxels = 0;
// Sync diagnostics (2026-12-02, panning-ghost hunt). Far-field run index (+1) recorded per context / list (g_aoListMutex).
std::unordered_map<ID3D11DeviceContext*, uint64_t> g_ctxFarRun;
std::unordered_map<ID3D11CommandList*, uint64_t> g_listFarRun;
// Immediate-context thread only. Interval counters, reset at every "LVF sync" log line.
uint64_t g_lvfPrevSeq = 0;               // seq of g_lvfPrev
uint64_t g_lvfTaaSeqLast = 0;            // seq of the last TAA point (OnTaaPoint)
uint32_t g_lvfAoSinceTaa = 0;            // AO list execs since the last TAA point
uint64_t g_lvfAoCurSeq = 0, g_lvfAoPrevSeq = 0; // camera seqs the last AO list exec ran with
uint64_t g_lvfLastFarRun = 0, g_lvfLastFarCamSeq = 0; // last executed far run (+1) and its camera seq
struct LvfSyncStats
{
    uint64_t taaPoints = 0, camOk = 0, camCurWrong = 0, camPrevWrong = 0, noAo = 0, multiAo = 0;
    uint64_t farExecs = 0, histOrderBad = 0, histCamBad = 0, rotFrames = 0;
    double rotMaxDeg = 0.0;
} g_lvfSync;

// For RC (other thread): when our AO last ran with the near split, and its FadeDistance / Radius.
std::atomic<uint64_t> g_splitTick{0};
// LvfFeedsRC: the full-res upsampled V_far (R16F, 1 = open / sky) CSLvfResolve writes, and when the last run that fed it
// happened; 0 = nothing valid. The SRV is read under g_mutex.
ComPtr<ID3D11Texture2D> g_lvfFarFull;
ComPtr<ID3D11ShaderResourceView> g_lvfFarFullSrv;
ComPtr<ID3D11UnorderedAccessView> g_lvfFarFullUav;
std::atomic<uint64_t> g_lvfFarTick{0};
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

const char* ModeName(Mode m)
{
    switch (m)
    {
    case Mode::Gtao:   return "GTAO";
    case Mode::Cortao: return "CORTAO";
    case Mode::Lvf:    return "LVF-AO";
    default:           return "Vanilla";
    }
}

uint32_t SnapCortaoSamples(uint32_t v)
{
    static constexpr uint32_t kAllowed[] = { 4u, 6u, 8u, 12u, 16u, 24u, 32u };
    uint32_t best = kAllowed[0];
    uint32_t bestDist = (v > best) ? (v - best) : (best - v);
    for (uint32_t a : kAllowed)
    {
        const uint32_t d = (v > a) ? (v - a) : (a - v);
        if (d < bestDist)
        {
            best = a;
            bestDist = d;
        }
    }
    return best;
}

uint32_t HashSeed(uint32_t x)
{
    x += 0x9e3779b9u;
    x = (x ^ (x >> 16u)) * 0x85ebca6bu;
    x = (x ^ (x >> 13u)) * 0xc2b2ae35u;
    return x ^ (x >> 16u);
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
    const int modeRaw = GetPrivateProfileIntW(L"AO", L"Enabled", 3, ini.c_str());
    s.mode = modeRaw == 3 ? Mode::Lvf
        : (modeRaw == 2 ? Mode::Cortao : (modeRaw == 1 ? Mode::Gtao : Mode::Vanilla));

    // Shared
    s.radius = std::clamp(ReadFloat(L"Radius", s.radius), 0.05f, 20.0f);
    s.power = std::clamp(ReadFloat(L"Power", s.power), 0.1f, 8.0f);
    s.strength = std::clamp(ReadFloat(L"Strength", s.strength), 0.0f, 1.0f);
    s.fadeDistance = std::max(ReadFloat(L"FadeDistance", s.fadeDistance), 0.0f);
    s.familyB = GetPrivateProfileIntW(L"AO", L"FamilyB", 1, ini.c_str()) != 0;
    s.playerLight = std::clamp(ReadFloat(L"PlayerLight", s.playerLight), 0.0f, 1.0f);
    s.playerLightSpec = std::clamp(ReadFloat(L"PlayerLightSpec", s.playerLightSpec), 0.0f, 1.0f);

    // GTAO
    s.maxRadius = std::clamp(ReadFloat(L"MaxRadius", s.maxRadius), 0.01f, 1.0f);
    s.slices = std::clamp<uint32_t>(GetPrivateProfileIntW(L"AO", L"Slices", s.slices, ini.c_str()), 1u, 8u);
    s.steps = std::clamp<uint32_t>(GetPrivateProfileIntW(L"AO", L"Steps", s.steps, ini.c_str()), 1u, 32u);
    s.thicknessMin = std::max(ReadFloat(L"ThicknessMin", s.thicknessMin), 0.0f);
    s.thicknessScale = std::max(ReadFloat(L"ThicknessScale", s.thicknessScale), 0.0f);
    s.blurTolerance = std::clamp(ReadFloat(L"BlurTolerance", s.blurTolerance), 0.001f, 1.0f);
    s.mipOffset = std::clamp(ReadFloat(L"MipOffset", s.mipOffset), 0.0f, 32.0f);
    s.nearSplit = GetPrivateProfileIntW(L"AO", L"NearSplit", 1, ini.c_str()) != 0;
    s.nearSteps = std::clamp<uint32_t>(GetPrivateProfileIntW(L"AO", L"NearSteps", s.nearSteps, ini.c_str()), 1u, 16u);

    // CORTAO
    const uint32_t rawSamples =
        std::clamp<uint32_t>(GetPrivateProfileIntW(L"AO", L"CortaoSamples", s.cortaoSamples, ini.c_str()), 4u, 32u);
    s.cortaoSamples = SnapCortaoSamples(rawSamples);
    s.cortaoMaxScreenRadius = std::clamp(ReadFloat(L"CortaoMaxScreenRadius", s.cortaoMaxScreenRadius), 0.01f, 0.5f);
    s.cortaoMipBias = std::clamp(ReadFloat(L"CortaoMipBias", s.cortaoMipBias), -8.0f, 0.0f);
    s.cortaoSlopeCompensation =
        std::clamp(ReadFloat(L"CortaoSlopeCompensation", s.cortaoSlopeCompensation), 1.0f, 16.0f);
    s.cortaoBackfaceThreshold =
        std::clamp(ReadFloat(L"CortaoBackfaceThreshold", s.cortaoBackfaceThreshold), 0.0f, 1.0f);
    s.cortaoBackfaceBoost = std::clamp(ReadFloat(L"CortaoBackfaceBoost", s.cortaoBackfaceBoost), 0.0f, 1.0f);
    s.cortaoFilter = std::clamp<uint32_t>(
        GetPrivateProfileIntW(L"AO", L"CortaoFilter", s.cortaoFilter, ini.c_str()), 0u, 2u);
    s.cortaoFilterSymmetry = GetPrivateProfileIntW(L"AO", L"CortaoFilterSymmetry", 1, ini.c_str()) != 0;
    s.cortaoFilterDepthSens = std::clamp(ReadFloat(L"CortaoFilterDepthSens", s.cortaoFilterDepthSens), 0.0f, 2048.0f);
    s.cortaoFilterNormalSens =
        std::clamp(ReadFloat(L"CortaoFilterNormalSens", s.cortaoFilterNormalSens), 0.0f, 512.0f);
    s.cortaoTemporal = GetPrivateProfileIntW(L"AO", L"CortaoTemporal", 1, ini.c_str()) != 0;

    // LVF-AO
    s.lvfNearRadius = std::clamp(ReadFloat(L"LvfNearRadius", 1.0f), 0.1f, 8.0f);
    s.lvfFarRadius = std::clamp(ReadFloat(L"LvfFarRadius", s.lvfFarRadius), 0.0f, 64.0f);
    s.lvfFarRays = std::clamp<uint32_t>(GetPrivateProfileIntW(L"AO", L"LvfFarRays", s.lvfFarRays, ini.c_str()), 1u, 4u);
    s.lvfConeRatio = std::clamp(ReadFloat(L"LvfConeRatio", s.lvfConeRatio), 0.005f, 1.0f);
    s.lvfFarTemporal = std::clamp(ReadFloat(L"LvfFarTemporal", s.lvfFarTemporal), 0.02f, 1.0f);
    s.lvfSlices = std::clamp<uint32_t>(GetPrivateProfileIntW(L"AO", L"LvfSlices", s.lvfSlices, ini.c_str()), 1u, 8u);
    s.lvfSteps = std::clamp<uint32_t>(GetPrivateProfileIntW(L"AO", L"LvfSteps", s.lvfSteps, ini.c_str()), 1u, 32u);
    s.lvfFeedsRc = GetPrivateProfileIntW(L"AO", L"LvfFeedsRC", 1, ini.c_str()) != 0;
    return s;
}

void PublishShared(const Settings& s)
{
    g_playerLightShared.store(s.playerLight, std::memory_order_relaxed);
    g_playerLightSpecShared.store(s.playerLightSpec, std::memory_order_relaxed);
    g_lvfActive.store(s.mode == Mode::Lvf, std::memory_order_relaxed);
    if (s.mode == Mode::Vanilla || s.mode == Mode::Cortao)
        g_splitTick.store(0, std::memory_order_relaxed);
    if (s.mode == Mode::Vanilla)
        g_outTick.store(0, std::memory_order_relaxed);
    if (s.mode != Mode::Lvf)
    {
        g_lvfHistValid.store(false, std::memory_order_relaxed); // LVF -> other -> LVF: never blend a stale history
        g_lvfFarTick.store(0, std::memory_order_relaxed);       // nothing to feed RC any more
        g_lvfFarLogState.store(-1, std::memory_order_relaxed);
        std::lock_guard lock(g_aoListMutex);
        g_aoContexts.clear();
        g_aoLists.clear();
    }
}

void LvfEffectiveRadii(const Settings& s, float& effNearR, float& effFarR)
{
    const float radiusScale = s.radius / 1.5f;
    effNearR = std::clamp(s.lvfNearRadius * radiusScale, 0.05f, 8.0f);
    effFarR = s.lvfFarRadius > 0.0f ? std::clamp(s.lvfFarRadius * radiusScale, 0.0f, 32.0f) : 0.0f;
}

std::string SettingsText(const Settings& s)
{
    std::ostringstream t;
    t << "Mode " << ModeName(s.mode) << " (" << uint32_t(s.mode) << "), Radius " << s.radius << " m, Power "
      << s.power << ", Strength " << s.strength << ", FadeDistance " << s.fadeDistance << " m, FamilyB " << s.familyB
      << ", PlayerLight " << s.playerLight << ", PlayerLightSpec " << s.playerLightSpec;
    if (s.mode == Mode::Cortao)
    {
        t << " | CORTAO: Samples " << s.cortaoSamples << ", MaxScreenRadius " << s.cortaoMaxScreenRadius
          << ", MipBias " << s.cortaoMipBias << ", SlopeComp " << s.cortaoSlopeCompensation << ", BackfaceThresh "
          << s.cortaoBackfaceThreshold << ", BackfaceBoost " << s.cortaoBackfaceBoost << ", Filter " << s.cortaoFilter
          << ", Symmetry " << s.cortaoFilterSymmetry << ", DepthSens " << s.cortaoFilterDepthSens << ", NormalSens "
          << s.cortaoFilterNormalSens << ", Temporal " << s.cortaoTemporal;
    }
    else if (s.mode == Mode::Lvf)
    {
        float effNearR = 0.0f, effFarR = 0.0f;
        LvfEffectiveRadii(s, effNearR, effFarR);
        t << " | LVF: NearRadius " << s.lvfNearRadius << " m (eff " << effNearR << " m), FarRadius " << s.lvfFarRadius
          << " m (eff " << effFarR << " m), FarRays " << s.lvfFarRays << ", ConeRatio " << s.lvfConeRatio
          << ", FarTemporal " << s.lvfFarTemporal << ", Slices " << s.lvfSlices << ", Steps " << s.lvfSteps
          << ", MaxRadius " << s.maxRadius << ", thickness " << s.thicknessMin << "+" << s.thicknessScale
          << "z, BlurTolerance " << s.blurTolerance << ", MipOffset " << s.mipOffset << ", NearSplit " << s.nearSplit
          << ", NearSteps " << s.nearSteps << ", FeedsRC " << s.lvfFeedsRc;
    }
    else if (s.mode == Mode::Gtao)
    {
        t << " | GTAO: MaxRadius " << s.maxRadius << ", Slices " << s.slices << ", Steps " << s.steps << ", thickness "
          << s.thicknessMin << "+" << s.thicknessScale << "z, BlurTolerance " << s.blurTolerance << ", MipOffset "
          << s.mipOffset << ", NearSplit " << s.nearSplit << ", NearSteps " << s.nearSteps;
    }
    return t.str();
}

void EnsureDevice(ID3D11DeviceContext* context) // g_mutex held
{
    if (!g_device)
        context->GetDevice(&g_device);
}

bool EnsureGtaoResources(ID3D11DeviceContext* context, UINT width, UINT height) // g_mutex held
{
    if (g_gtaoFailed)
        return false;
    EnsureDevice(context);
    if (!g_main)
    {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = sizeof(GtaoConstants);
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (!g_device || FAILED(g_device->CreateComputeShader(g_aoDepth, sizeof(g_aoDepth), nullptr, &g_depthCs)) ||
            FAILED(g_device->CreateComputeShader(g_aoMain, sizeof(g_aoMain), nullptr, &g_main)) ||
            FAILED(g_device->CreateComputeShader(g_aoBlur, sizeof(g_aoBlur), nullptr, &g_blur)) ||
            FAILED(g_device->CreateComputeShader(g_aoBlurSplit, sizeof(g_aoBlurSplit), nullptr, &g_blurSplit)) ||
            FAILED(g_device->CreateBuffer(&bd, nullptr, &g_cb)))
        {
            g_gtaoFailed = true;
            Log("GTAO shader / constant buffer creation FAILED: the game's SSAO stays");
            return false;
        }
    }
    if (g_raw && g_gtaoWidth == width && g_gtaoHeight == height)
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
    while (mipCount < kGtaoMips && (std::max(width, height) >> mipCount) >= 1)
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
        g_gtaoFailed = true;
        Log("GTAO depth pyramid creation FAILED: the game's SSAO stays");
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
        g_gtaoFailed = true;
        Log("GTAO texture creation FAILED: the game's SSAO stays");
        return false;
    }
    g_gtaoWidth = width;
    g_gtaoHeight = height;
    Log("GTAO textures " + std::to_string(width) + "x" + std::to_string(height) + " ready");
    return true;
}

// LVF-AO: the GTAO resources (depth pyramid, raw, near, blur) plus the near / far / resolve shaders, the camera and
// parameter cbuffers, the aux textures and the half-res far-field history pair.
bool EnsureLvfResources(ID3D11DeviceContext* context, UINT width, UINT height) // g_mutex held
{
    if (g_lvfFailed)
        return false;
    if (!EnsureGtaoResources(context, width, height))
        return false;
    if (!g_lvfNear)
    {
        D3D11_BUFFER_DESC bd{};
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.ByteWidth = sizeof(lvf::CameraCb);
        const lvf::CameraCb zero{}; // valid = 0 until the first BeforeExecuteList: the far field returns 1
        D3D11_SUBRESOURCE_DATA init{ &zero, 0, 0 };
        const bool ok =
            SUCCEEDED(g_device->CreateComputeShader(lvf_blob::g_lvfNear, sizeof(lvf_blob::g_lvfNear), nullptr, &g_lvfNear)) &&
            SUCCEEDED(g_device->CreateComputeShader(lvf_blob::g_lvfFar, sizeof(lvf_blob::g_lvfFar), nullptr, &g_lvfFar)) &&
            SUCCEEDED(g_device->CreateComputeShader(
                lvf_blob::g_lvfResolve, sizeof(lvf_blob::g_lvfResolve), nullptr, &g_lvfResolve)) &&
            SUCCEEDED(g_device->CreateBuffer(&bd, &init, &g_lvfCamCb));
        bd.ByteWidth = sizeof(lvf::ParamsCb);
        if (!ok || FAILED(g_device->CreateBuffer(&bd, nullptr, &g_lvfParamsCb)))
        {
            g_lvfNear.Reset();
            g_lvfFailed = true;
            Log("LVF-AO shader / constant buffer creation FAILED: the game's SSAO stays");
            return false;
        }
    }
    if (g_lvfAux0 && g_lvfWidth == width && g_lvfHeight == height)
        return true;
    g_lvfAux0.Reset();
    g_lvfAux0Srv.Reset();
    g_lvfAux0Uav.Reset();
    g_lvfAux1.Reset();
    g_lvfAux1Srv.Reset();
    g_lvfAux1Uav.Reset();
    g_lvfFarFull.Reset();
    g_lvfFarFullSrv.Reset();
    g_lvfFarFullUav.Reset();
    g_lvfFarTick.store(0, std::memory_order_relaxed);
    for (int i = 0; i < 2; ++i)
    {
        g_lvfHist[i].Reset();
        g_lvfHistSrv[i].Reset();
        g_lvfHistUav[i].Reset();
    }
    g_lvfHistValid.store(false, std::memory_order_relaxed);
    g_lvfRuns.store(0, std::memory_order_relaxed);
    auto make = [&](UINT w, UINT h, DXGI_FORMAT fmt, ComPtr<ID3D11Texture2D>& tex, ComPtr<ID3D11ShaderResourceView>& srv,
                    ComPtr<ID3D11UnorderedAccessView>& uav) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = fmt;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        return SUCCEEDED(g_device->CreateTexture2D(&td, nullptr, &tex)) &&
            SUCCEEDED(g_device->CreateShaderResourceView(tex.Get(), nullptr, &srv)) &&
            SUCCEEDED(g_device->CreateUnorderedAccessView(tex.Get(), nullptr, &uav));
    };
    const UINT hw = (width + 1) / 2, hh = (height + 1) / 2;
    if (!make(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, g_lvfAux0, g_lvfAux0Srv, g_lvfAux0Uav) ||
        !make(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, g_lvfAux1, g_lvfAux1Srv, g_lvfAux1Uav) ||
        !make(width, height, DXGI_FORMAT_R16_FLOAT, g_lvfFarFull, g_lvfFarFullSrv, g_lvfFarFullUav) ||
        !make(hw, hh, DXGI_FORMAT_R16G16_FLOAT, g_lvfHist[0], g_lvfHistSrv[0], g_lvfHistUav[0]) ||
        !make(hw, hh, DXGI_FORMAT_R16G16_FLOAT, g_lvfHist[1], g_lvfHistSrv[1], g_lvfHistUav[1]))
    {
        g_lvfFailed = true;
        Log("LVF-AO texture creation FAILED: the game's SSAO stays");
        return false;
    }
    g_lvfWidth = width;
    g_lvfHeight = height;
    Log("LVF-AO textures " + std::to_string(width) + "x" + std::to_string(height) + " (far field " +
        std::to_string(hw) + "x" + std::to_string(hh) + ") ready");
    return true;
}

ComPtr<ID3D11ComputeShader> CompileCortaoShader(
    const char* entry, const D3D_SHADER_MACRO* macros, const char* label) // g_mutex held
{
    static const std::string kSource = cortao::ShaderSource();
    ComPtr<ID3DBlob> code, err;
    const HRESULT hr = D3DCompile(kSource.data(), kSource.size(), "cortao.hlsl", macros, nullptr, entry, "cs_5_0",
        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr) || !code)
    {
        std::string msg = std::string("CORTAO shader compile FAILED (") + label + ")";
        if (err && err->GetBufferPointer())
            msg += std::string(": ") + std::string(static_cast<const char*>(err->GetBufferPointer()),
                                           err->GetBufferSize());
        Log(msg);
        return nullptr;
    }
    ComPtr<ID3D11ComputeShader> shader;
    if (FAILED(g_device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader)))
    {
        Log(std::string("CORTAO CreateComputeShader FAILED (") + label + ")");
        return nullptr;
    }
    return shader;
}

// Default permutations precompiled by shaders/rc/compile.py (same source + macros, fxc /O3): created from the
// blob without the runtime D3DCompile hitch. Other permutations, or a rejected blob, fall back to D3DCompile.
ComPtr<ID3D11ComputeShader> CortaoShader(const BYTE* blob, size_t bytes, const char* entry,
    const D3D_SHADER_MACRO* macros, const char* label) // g_mutex held
{
    if (blob)
    {
        ComPtr<ID3D11ComputeShader> shader;
        if (SUCCEEDED(g_device->CreateComputeShader(blob, bytes, nullptr, &shader)))
            return shader;
        Log(std::string("CORTAO precompiled ") + label + " rejected: compiling at runtime");
    }
    return CompileCortaoShader(entry, macros, label);
}

bool EnsureCortaoResources(ID3D11DeviceContext* context, UINT width, UINT height, const Settings& s) // g_mutex held
{
    if (g_cortaoFailed)
        return false;
    EnsureDevice(context);
    if (!g_device)
    {
        g_cortaoFailed = true;
        return false;
    }

    // Static CORTAO objects: constant buffers, samplers, 3D R16_UNORM occluder LUT, prepass CS.
    if (!g_cortaoPrepass)
    {
        auto makeCb = [](UINT bytes, ComPtr<ID3D11Buffer>& out) {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = bytes;
            bd.Usage = D3D11_USAGE_DEFAULT;
            bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            return SUCCEEDED(g_device->CreateBuffer(&bd, nullptr, &out));
        };

        auto makeSampler = [](D3D11_TEXTURE_ADDRESS_MODE addr, ComPtr<ID3D11SamplerState>& out) {
            D3D11_SAMPLER_DESC sd{};
            sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
            sd.AddressU = addr;
            sd.AddressV = addr;
            sd.AddressW = addr;
            sd.MaxAnisotropy = 1;
            sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
            sd.MinLOD = 0.0f;
            sd.MaxLOD = D3D11_FLOAT32_MAX;
            return SUCCEEDED(g_device->CreateSamplerState(&sd, &out));
        };

        D3D11_TEXTURE3D_DESC ld{};
        ld.Width = cortao::kOccluderLutWidth;
        ld.Height = cortao::kOccluderLutHeight;
        ld.Depth = cortao::kOccluderLutDepth;
        ld.MipLevels = 1;
        ld.Format = DXGI_FORMAT_R16_UNORM;
        ld.Usage = D3D11_USAGE_IMMUTABLE;
        ld.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{};
        init.pSysMem = cortao::kOccluderLut;
        init.SysMemPitch = cortao::kOccluderLutWidth * sizeof(uint16_t);
        init.SysMemSlicePitch = cortao::kOccluderLutWidth * cortao::kOccluderLutHeight * sizeof(uint16_t);

        const D3D_SHADER_MACRO preMacros[] = { { "CORTAO_PASS_PREPASS", "1" }, { nullptr, nullptr } };
        g_cortaoPrepass = CortaoShader(cortao_blob::g_cortaoPrepass, sizeof(cortao_blob::g_cortaoPrepass),
            "CSCortaoPrepass", preMacros, "prepass");

        if (!g_cortaoPrepass || !makeCb(sizeof(CortaoPrepassCB), g_cortaoPrepassCb) ||
            !makeCb(sizeof(CortaoMainCB), g_cortaoMainCb) || !makeCb(sizeof(CortaoFilterCB), g_cortaoFilterCb) ||
            !makeSampler(D3D11_TEXTURE_ADDRESS_BORDER, g_cortaoNearestBorder) ||
            !makeSampler(D3D11_TEXTURE_ADDRESS_CLAMP, g_cortaoNearestClamp) ||
            FAILED(g_device->CreateTexture3D(&ld, &init, &g_cortaoLut)) ||
            FAILED(g_device->CreateShaderResourceView(g_cortaoLut.Get(), nullptr, &g_cortaoLutSrv)))
        {
            g_cortaoFailed = true;
            Log("CORTAO static resource / LUT / prepass creation FAILED: the game's SSAO stays");
            return false;
        }
    }

    // Main pass permutation (keyed by sample count + direct output flag).
    const bool directOutput = (s.cortaoFilter == 0u);
    const uint32_t mainKey = (s.cortaoSamples << 1u) | (directOutput ? 1u : 0u);
    if (g_cortaoMainCache.find(mainKey) == g_cortaoMainCache.end())
    {
        const std::string samplesStr = std::to_string(s.cortaoSamples);
        const char* directStr = directOutput ? "1" : "0";
        const D3D_SHADER_MACRO mainMacros[] = {
            { "CORTAO_PASS_MAIN", "1" },
            { "CORTAO_SAMPLE_COUNT", samplesStr.c_str() },
            { "CORTAO_RAY_COUNT", "16" },
            { "CORTAO_OCCLUDER_LOOKUP_TABLE", "1" },
            { "CORTAO_DIRECT_OUTPUT", directStr },
            { nullptr, nullptr },
        };
        const std::string label = "main(" + samplesStr + (directOutput ? ",direct)" : ",filtered)");
        const bool pre = s.cortaoSamples == 12u && !directOutput; // g_cortaoMain12: 12 samples, 16 rays, LUT, filtered
        ComPtr<ID3D11ComputeShader> cs = CortaoShader(pre ? cortao_blob::g_cortaoMain12 : nullptr,
            sizeof(cortao_blob::g_cortaoMain12), "CSCortaoMain", mainMacros, label.c_str());
        if (!cs)
        {
            g_cortaoFailed = true;
            return false;
        }
        g_cortaoMainCache[mainKey] = std::move(cs);
    }

    // Filter pass permutation (only needed when cortaoFilter > 0).
    if (!directOutput)
    {
        const bool largeFilter = (s.cortaoFilter >= 2u);
        const uint32_t filterKey = (largeFilter ? 2u : 0u) | (s.cortaoFilterSymmetry ? 1u : 0u);
        if (g_cortaoFilterCache.find(filterKey) == g_cortaoFilterCache.end())
        {
            const D3D_SHADER_MACRO fltMacros[] = {
                { "CORTAO_PASS_FILTER", "1" },
                { "CORTAO_LARGE_FILTER", largeFilter ? "1" : "0" },
                { "CORTAO_FILTER_SYMMETRY", s.cortaoFilterSymmetry ? "1" : "0" },
                { nullptr, nullptr },
            };
            const std::string label = std::string("filter(") + (largeFilter ? "13tap," : "5tap,") +
                (s.cortaoFilterSymmetry ? "sym)" : "asym)");
            const bool pre = !largeFilter && s.cortaoFilterSymmetry; // g_cortaoFilter5Sym: 5-tap, symmetric
            ComPtr<ID3D11ComputeShader> cs = CortaoShader(pre ? cortao_blob::g_cortaoFilter5Sym : nullptr,
                sizeof(cortao_blob::g_cortaoFilter5Sym), "CSCortaoFilter", fltMacros, label.c_str());
            if (!cs)
            {
                g_cortaoFailed = true;
                return false;
            }
            g_cortaoFilterCache[filterKey] = std::move(cs);
        }
    }

    if (g_cortaoPacked && g_cortaoWidth == width && g_cortaoHeight == height)
        return true;

    g_cortaoPacked.Reset();
    g_cortaoPackedSrv.Reset();
    for (auto& u : g_cortaoPackedMipUav)
        u.Reset();
    g_cortaoRaw.Reset();
    g_cortaoRawSrv.Reset();
    g_cortaoRawUav.Reset();

    // Generate mips down to ~32..64 px (up to 8 mips, CORTAO recommendation).
    UINT mipCount = 1;
    while (mipCount < kCortaoMaxMips && (std::min(width, height) >> mipCount) >= 16)
        ++mipCount;

    D3D11_TEXTURE2D_DESC pd{};
    pd.Width = width;
    pd.Height = height;
    pd.MipLevels = mipCount;
    pd.ArraySize = 1;
    pd.Format = DXGI_FORMAT_R32_FLOAT; // SM 5.0 workaround: R32_FLOAT with asfloat/asuint
    pd.SampleDesc.Count = 1;
    pd.Usage = D3D11_USAGE_DEFAULT;
    pd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    bool ok = SUCCEEDED(g_device->CreateTexture2D(&pd, nullptr, &g_cortaoPacked)) &&
        SUCCEEDED(g_device->CreateShaderResourceView(g_cortaoPacked.Get(), nullptr, &g_cortaoPackedSrv));
    for (UINT m = 0; ok && m < mipCount; ++m)
    {
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_R32_FLOAT;
        ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        ud.Texture2D.MipSlice = m;
        ok = SUCCEEDED(g_device->CreateUnorderedAccessView(g_cortaoPacked.Get(), &ud, &g_cortaoPackedMipUav[m]));
    }

    D3D11_TEXTURE2D_DESC rd{};
    rd.Width = width;
    rd.Height = height;
    rd.MipLevels = 1;
    rd.ArraySize = 1;
    rd.Format = DXGI_FORMAT_R8_UNORM;
    rd.SampleDesc.Count = 1;
    rd.Usage = D3D11_USAGE_DEFAULT;
    rd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    ok = ok && SUCCEEDED(g_device->CreateTexture2D(&rd, nullptr, &g_cortaoRaw)) &&
        SUCCEEDED(g_device->CreateShaderResourceView(g_cortaoRaw.Get(), nullptr, &g_cortaoRawSrv)) &&
        SUCCEEDED(g_device->CreateUnorderedAccessView(g_cortaoRaw.Get(), nullptr, &g_cortaoRawUav));

    if (!ok)
    {
        g_cortaoFailed = true;
        Log("CORTAO texture creation FAILED: the game's SSAO stays");
        return false;
    }

    g_cortaoMipCount = mipCount;
    g_cortaoWidth = width;
    g_cortaoHeight = height;
    Log("CORTAO textures " + std::to_string(width) + "x" + std::to_string(height) + " (" +
        std::to_string(mipCount) + " mips, 16-ray 24x24x16 LUT) ready");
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

// Runs GTAO passes on `context`, writing `output` (the game's BlurUpsample UAV). CS state touched is restored.
void RunGtao(ID3D11DeviceContext* context, ID3D11ShaderResourceView* depth, ID3D11UnorderedAccessView* output,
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
    ID3D11UnorderedAccessView* oldUavs[kGtaoMips] = {};
    context->CSGetUnorderedAccessViews(0, kGtaoMips, oldUavs);

    GtaoConstants c{};
    c.screen[0] = float(g_gtaoWidth);
    c.screen[1] = float(g_gtaoHeight);
    c.screen[2] = 1.0f / float(g_gtaoWidth);
    c.screen[3] = 1.0f / float(g_gtaoHeight);
    for (int i = 0; i < 4; ++i)
        c.proj[i] = proj[i];
    c.radius[0] = s.radius;
    c.radius[1] = s.maxRadius * float(g_gtaoHeight);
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
    ID3D11UnorderedAccessView* nullUavs[kGtaoMips] = {};
    const UINT gx = (g_gtaoWidth + 7) / 8, gy = (g_gtaoHeight + 7) / 8;
    context->CSSetConstantBuffers(0, 1, &cb);

    // Depth pyramid (16x16 groups, one mip-4 texel each).
    aoprobe::StampOwnPass(context, 0);
    context->CSSetShader(g_depthCs.Get(), nullptr, 0);
    ID3D11UnorderedAccessView* mips[kGtaoMips] = {};
    for (UINT m = 0; m < kGtaoMips; ++m)
        mips[m] = g_mipUav[m].Get();
    context->CSSetUnorderedAccessViews(0, kGtaoMips, mips, nullptr);
    context->CSSetShaderResources(0, 1, &depth);
    context->Dispatch((g_gtaoWidth + 15) / 16, (g_gtaoHeight + 15) / 16, 1);

    // Main. The pyramid's UAVs come off before its SRV goes on (D3D would null the SRV otherwise).
    aoprobe::StampOwnPass(context, 1);
    context->CSSetUnorderedAccessViews(0, kGtaoMips, nullUavs, nullptr);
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
    context->CSSetUnorderedAccessViews(0, kGtaoMips, oldUavs, nullptr);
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

// Runs the LVF-AO passes on `context` (depth pyramid, near, [far, resolve], blur), writing `output` (the game's t8 UAV).
// No RC split (2026-12-02): the split composite (near AO x Vfar' on history-matched pixels, one frame late) left rows of
// dark copies while panning (Anor Londo, under GTAO's NearSplit too), so LVF-AO now works like GTAO / CORTAO without it:
// CSLvfResolve folds V_far into the raw AO (LvfSplit.z) and t8 / t28 carry V_near x V_far of this frame; RC keeps its
// own V. LvfFeedsRC is the far field's on / off switch. LvfCamera (b1) is only read here, never written (deferred
// contexts: ao::BeforeExecuteList writes it on the immediate context before the list executes).
void RunLvf(ID3D11DeviceContext* context, ID3D11ShaderResourceView* depth, ID3D11UnorderedAccessView* output,
    const Settings& s, const float proj[4], uint32_t frame)
{
    {
        std::lock_guard lock(g_aoListMutex);
        g_aoContexts.insert(context);
    }

    constexpr UINT kSrvSlots = 5, kUavSlots = 5;
    ComPtr<ID3D11ComputeShader> oldShader;
    ID3D11ClassInstance* oldInstances[256] = {};
    UINT oldInstanceCount = 256;
    context->CSGetShader(&oldShader, oldInstances, &oldInstanceCount);
    ID3D11Buffer* oldCbs[3] = {};
    context->CSGetConstantBuffers(0, 3, oldCbs);
    ID3D11ShaderResourceView* oldSrvs[kSrvSlots] = {};
    context->CSGetShaderResources(0, kSrvSlots, oldSrvs);
    ID3D11UnorderedAccessView* oldUavs[kUavSlots] = {};
    context->CSGetUnorderedAccessViews(0, kUavSlots, oldUavs);

    g_lvfFarTick.store(0, std::memory_order_relaxed); // no split: RC never reads LvfFarFull (LvfFarForRc false)

    float effNearR = 0.0f, effFarR = 0.0f;
    LvfEffectiveRadii(s, effNearR, effFarR);

    ComPtr<ID3D11ShaderResourceView> occ;
    if (s.lvfFeedsRc && effFarR > effNearR)
    {
        const rcv::Settings& rcs = rcv::CurrentSettings();
        if (rcs.loaded && rcs.enabled && rcs.voxels)
            occ = rcv::Resources().occSrv;
    }

    const bool farOn = s.lvfFeedsRc && occ && effFarR > effNearR &&
        g_lvfAux0 && g_lvfHist[0] && g_lvfHist[1] && g_lvfFarFullUav;
    const bool split = false; // see above: never the RC split in LVF-AO (NearSplit is GTAO's only)

    const int farState = farOn ? 1
        : !s.lvfFeedsRc ? 3
        : !(effFarR > effNearR) ? 4
        : !occ ? 5 : 6;
    if (g_lvfFarLogState.exchange(farState, std::memory_order_relaxed) != farState)
    {
        switch (farState)
        {
        case 1: Log("LVF far field ON (folded into t8/t28: V_near x V_far, no RC split)"); break;
        case 3: Log("LVF far field OFF: LvfFeedsRC=0 (t8/t28 near-only)"); break;
        case 4: Log("LVF far field OFF: effective LvfFarRadius <= LvfNearRadius"); break;
        case 5: Log("LVF far field OFF: no RC voxel occupancy"); break;
        default: Log("LVF far field OFF: resources unavailable"); break;
        }
    }

    GtaoConstants c{};
    c.screen[0] = float(g_gtaoWidth);
    c.screen[1] = float(g_gtaoHeight);
    c.screen[2] = 1.0f / float(g_gtaoWidth);
    c.screen[3] = 1.0f / float(g_gtaoHeight);
    for (int i = 0; i < 4; ++i)
        c.proj[i] = proj[i];
    c.radius[0] = effNearR;
    c.radius[1] = s.maxRadius * float(g_gtaoHeight);
    c.radius[2] = s.thicknessMin;
    c.radius[3] = s.thicknessScale;
    c.shape[0] = s.power;
    c.shape[1] = s.strength;
    c.shape[2] = s.blurTolerance;
    c.shape[3] = s.fadeDistance;
    c.info[0] = s.lvfSlices;
    c.info[1] = s.lvfSteps;
    c.info[2] = frame;
    c.pad[0] = std::exp2(-s.mipOffset);
    c.pad[1] = float(g_mipCount - 1);
    c.pad[2] = 0.0f; // no split
    c.pad[3] = float(s.nearSteps);
    g_splitTick.store(0, std::memory_order_relaxed);
    g_fadeDistanceShared.store(s.fadeDistance, std::memory_order_relaxed);
    // RC drops its own V0 for levels whose t0 is not inside this radius: the near field's, as GTAO's Radius.
    g_radiusShared.store(effNearR, std::memory_order_relaxed);
    context->UpdateSubresource(g_cb.Get(), 0, nullptr, &c, 0, 0);

    const uint64_t run = g_lvfRuns.load(std::memory_order_relaxed);
    const UINT cur = UINT(run & 1u), prev = cur ^ 1u;
    const UINT hw = (g_gtaoWidth + 1) / 2, hh = (g_gtaoHeight + 1) / 2;
    {
        lvf::ParamsCb p{};
        p.range[0] = effFarR;
        p.range[1] = effNearR;
        p.range[2] = s.lvfConeRatio;
        p.range[3] = 1.5f;    // SelfSkip (voxels), as RC's tracer
        p.temporal[0] = 1.5f; // NormalOffset (voxels), as RC's tracer
        p.temporal[1] = s.lvfFarTemporal;
        p.temporal[2] = float(hw);
        p.temporal[3] = float(hh);
        p.rays[0] = s.lvfFarRays;
        p.rays[1] = frame;
        p.rays[2] = g_lvfHistValid.load(std::memory_order_relaxed) ? 1u : 0u;
        p.rays[3] = 96u;
        p.split[0] = 1.0f;                // lodOverlap: split only
        p.split[1] = 0.0f;                // lvfOwnsSplit: split only (without the split CSLvfFar starts at effNearR)
        p.split[2] = farOn ? 1.0f : 0.0f; // fold V_far into the raw AO in CSLvfResolve
        p.split[3] = 0.0f;
        context->UpdateSubresource(g_lvfParamsCb.Get(), 0, nullptr, &p, 0, 0);
    }

    ID3D11Buffer* cbs[3] = { g_cb.Get(), g_lvfCamCb.Get(), g_lvfParamsCb.Get() };
    ID3D11ShaderResourceView* nullSrvs[kSrvSlots] = {};
    ID3D11UnorderedAccessView* nullUavs[kUavSlots] = {};
    const UINT gx = (g_gtaoWidth + 7) / 8, gy = (g_gtaoHeight + 7) / 8;
    context->CSSetConstantBuffers(0, 3, cbs);

    // Depth pyramid: GTAO's (ao.hlsl CSAoDepth, 16x16 groups).
    aoprobe::StampOwnPass(context, 0);
    context->CSSetShader(g_depthCs.Get(), nullptr, 0);
    ID3D11UnorderedAccessView* mips[kGtaoMips] = {};
    for (UINT m = 0; m < kGtaoMips; ++m)
        mips[m] = g_mipUav[m].Get();
    context->CSSetUnorderedAccessViews(0, kGtaoMips, mips, nullptr);
    context->CSSetShaderResources(0, 1, &depth);
    context->Dispatch((g_gtaoWidth + 15) / 16, (g_gtaoHeight + 15) / 16, 1);

    // Near field: raw (V_near), near split (G / B), aux (bent normal / normal).
    aoprobe::StampOwnPass(context, 1);
    context->CSSetUnorderedAccessViews(0, kUavSlots, nullUavs, nullptr);
    ID3D11ShaderResourceView* mipsSrv = g_mipsSrv.Get();
    context->CSSetShaderResources(0, 1, &mipsSrv);
    context->CSSetShader(g_lvfNear.Get(), nullptr, 0);
    ID3D11UnorderedAccessView* nearUavs[4] = { g_rawUav.Get(), split ? g_nearUav.Get() : nullptr, g_lvfAux0Uav.Get(),
        g_lvfAux1Uav.Get() };
    context->CSSetUnorderedAccessViews(0, 4, nearUavs, nullptr);
    context->Dispatch(gx, gy, 1);

    if (farOn)
    {
        // Far field, half res: t0 pyramid, t1 aux0, t2 aux1, t3 occupancy, t4 last frame's history; u0 this frame's.
        aoprobe::StampOwnPass(context, 3);
        context->CSSetUnorderedAccessViews(0, kUavSlots, nullUavs, nullptr);
        ID3D11ShaderResourceView* farSrvs[kSrvSlots] = { g_mipsSrv.Get(), g_lvfAux0Srv.Get(), g_lvfAux1Srv.Get(),
            occ.Get(), g_lvfHistSrv[prev].Get() };
        context->CSSetShaderResources(0, kSrvSlots, farSrvs);
        context->CSSetShader(g_lvfFar.Get(), nullptr, 0);
        ID3D11UnorderedAccessView* histUav = g_lvfHistUav[cur].Get();
        context->CSSetUnorderedAccessViews(0, 1, &histUav, nullptr);
        context->Dispatch((hw + 7) / 8, (hh + 7) / 8, 1);

        // Resolve: bilateral upsample of V_far into full-res LvfFarFull (u0), folded into the raw AO (u1).
        aoprobe::StampOwnPass(context, 4);
        context->CSSetUnorderedAccessViews(0, kUavSlots, nullUavs, nullptr);
        context->CSSetShaderResources(0, kSrvSlots, nullSrvs);
        ID3D11ShaderResourceView* resSrvs[2] = { g_lvfHistSrv[cur].Get(), g_mipsSrv.Get() };
        context->CSSetShaderResources(0, 2, resSrvs);
        context->CSSetShader(g_lvfResolve.Get(), nullptr, 0);
        ID3D11UnorderedAccessView* resUavs[2] = { g_lvfFarFullUav.Get(), g_rawUav.Get() };
        context->CSSetUnorderedAccessViews(0, 2, resUavs, nullptr);
        context->Dispatch(gx, gy, 1);
        context->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
        context->CSSetShaderResources(0, 2, nullSrvs);

        {
            std::lock_guard lock(g_aoListMutex);
            g_ctxFarRun[context] = run + 1; // sync diagnostics: which far run this context's list carries
        }
        g_lvfRuns.store(run + 1, std::memory_order_relaxed);
        g_lvfHistValid.store(true, std::memory_order_relaxed);
    }
    else
    {
        g_lvfHistValid.store(false, std::memory_order_relaxed); // the history pair is not being written
    }

    // Blur (ao.hlsl CSAoBlur, as GTAO): raw V_near (x V_far when farOn) -> the game's t8.
    aoprobe::StampOwnPass(context, 2);
    context->CSSetUnorderedAccessViews(0, kUavSlots, nullUavs, nullptr);
    context->CSSetShaderResources(0, kSrvSlots, nullSrvs);
    ID3D11ShaderResourceView* rawSrv[2] = { g_rawSrv.Get(), split ? g_nearSrv.Get() : nullptr };
    context->CSSetShaderResources(0, 2, rawSrv);
    context->CSSetShader(split ? g_blurSplit.Get() : g_blur.Get(), nullptr, 0);
    context->CSSetUnorderedAccessViews(0, 1, &output, nullptr);
    context->Dispatch(gx, gy, 1);

    // Restore.
    context->CSSetShaderResources(0, kSrvSlots, nullSrvs);
    context->CSSetUnorderedAccessViews(0, kUavSlots, oldUavs, nullptr);
    for (auto* u : oldUavs)
        if (u)
            u->Release();
    context->CSSetShaderResources(0, kSrvSlots, oldSrvs);
    for (auto* v : oldSrvs)
        if (v)
            v->Release();
    context->CSSetConstantBuffers(0, 3, oldCbs);
    for (auto* b : oldCbs)
        if (b)
            b->Release();
    context->CSSetShader(oldShader.Get(), oldInstances, oldInstanceCount);
    for (UINT i = 0; i < oldInstanceCount && i < 256; ++i)
        if (oldInstances[i])
            oldInstances[i]->Release();
}

// Runs CORTAO passes (Prepass -> Main -> optional Filter) on `context`, writing `output` (the game's t8 UAV).
void RunCortao(ID3D11DeviceContext* context, ID3D11ShaderResourceView* depth, ID3D11UnorderedAccessView* output,
    const Settings& s, const float proj[4], uint32_t frame, ID3D11ComputeShader* prepassCs,
    ID3D11ComputeShader* mainCs, ID3D11ComputeShader* filterCs)
{
    // Save all CS state CORTAO modifies.
    ComPtr<ID3D11ComputeShader> oldShader;
    ID3D11ClassInstance* oldInstances[256] = {};
    UINT oldInstanceCount = 256;
    context->CSGetShader(&oldShader, oldInstances, &oldInstanceCount);
    ComPtr<ID3D11Buffer> oldCb;
    context->CSGetConstantBuffers(0, 1, &oldCb);
    ID3D11ShaderResourceView* oldSrvs[3] = {};
    context->CSGetShaderResources(0, 3, oldSrvs);
    ID3D11UnorderedAccessView* oldUavs[kCortaoMaxMips] = {};
    context->CSGetUnorderedAccessViews(0, kCortaoMaxMips, oldUavs);
    ID3D11SamplerState* oldSamplers[2] = {};
    context->CSGetSamplers(0, 2, oldSamplers);

    // CORTAO writes standard full-range AO (R = G = AO, B = 1, A = 1); RC keeps its normal V (no split).
    g_splitTick.store(0, std::memory_order_relaxed);
    g_fadeDistanceShared.store(s.fadeDistance, std::memory_order_relaxed);
    g_radiusShared.store(s.radius, std::memory_order_relaxed);

    // Derive CORTAO configuration from DSR's perspective projection (m00, m11, m22, m32).
    const float m00 = proj[0];
    const float m11 = proj[1];
    const float m22 = proj[2];
    const float m32 = proj[3];
    const float nearPlane = -m32 / m22;
    const float farPlane =
        std::abs(1.0f - m22) > 1e-12f ? (m32 / (1.0f - m22)) : std::numeric_limits<float>::infinity();

    cortao::ConfigurationParameters cfg{};
    cfg.width = g_cortaoWidth;
    cfg.height = g_cortaoHeight;
    cfg.mipCount = g_cortaoMipCount;
    cfg.randomSeed = s.cortaoTemporal ? HashSeed(frame) : 0x517cc1b7u;
    cfg.flipY = true;
    cfg.isPerspective = true;
    cfg.projectionMatrix[0][0] = m00;
    cfg.projectionMatrix[1][1] = m11;
    cfg.inverseProjectionMatrix[0][0] = 1.0f / m00;
    cfg.inverseProjectionMatrix[1][1] = 1.0f / m11;
    cfg.nearPlane = nearPlane;
    cfg.farPlane = farPlane;
    cfg.maxRadius = s.radius;
    cfg.maxScreenspaceRadiusHeightRatio = s.cortaoMaxScreenRadius;
    cfg.mipBias = s.cortaoMipBias;
    cfg.maxSlopeCompensation = s.cortaoSlopeCompensation;
    cfg.backfaceThreshold = s.cortaoBackfaceThreshold;
    cfg.backfaceBoost = s.cortaoBackfaceBoost;
    cfg.filterDepthSensitivity = s.cortaoFilterDepthSens;
    cfg.filterNormalSensitivity = s.cortaoFilterNormalSens;

    const float invW = 1.0f / float(g_cortaoWidth);
    const float invH = 1.0f / float(g_cortaoHeight);

    CortaoMainCB mainCb{};
    cortao::PopulateMainPassParameters(cfg, &mainCb.params);

    CortaoPrepassCB preCb{};
    cortao::PopulatePrepassParameters(cfg, &preCb.params);
    // Compute depth linearization directly from (m22, m32) to avoid float32 cancellation in (1 - m22)
    // when farPlane >> nearPlane (matches ao.hlsl's AoViewZ = m32 / (d - m22) to full precision).
    preCb.params.depthScale = 1.0f / m32;
    preCb.params.depthOffset = -m22 / m32;
    preCb.unprojectParams[0] = mainCb.params.unprojectParamsX;
    preCb.unprojectParams[1] = mainCb.params.unprojectParamsY;
    preCb.unprojectParams[2] = mainCb.params.unprojectParamsZ;
    preCb.unprojectParams[3] = mainCb.params.unprojectParamsW;
    preCb.screenInv[0] = invW;
    preCb.screenInv[1] = invH;
    preCb.screenInv[2] = float(g_cortaoWidth);
    preCb.screenInv[3] = float(g_cortaoHeight);

    mainCb.depthParams[0] = preCb.params.depthScale;
    mainCb.depthParams[1] = preCb.params.depthOffset;
    mainCb.depthParams[2] = invW;
    mainCb.depthParams[3] = invH;
    mainCb.shapeParams[0] = s.power;
    mainCb.shapeParams[1] = s.strength;
    mainCb.shapeParams[2] = s.fadeDistance;
    mainCb.shapeParams[3] = 0.0f;

    ID3D11ShaderResourceView* nullSrvs[3] = {};
    ID3D11UnorderedAccessView* nullUavs[kCortaoMaxMips] = {};
    ID3D11SamplerState* samplers[2] = { g_cortaoNearestBorder.Get(), g_cortaoNearestClamp.Get() };

    // --- Pass 1: Prepass (8x8 threads -> packed R32_FLOAT depth+normal pyramid u0..u7) ---
    aoprobe::StampOwnPass(context, 0);
    context->UpdateSubresource(g_cortaoPrepassCb.Get(), 0, nullptr, &preCb, 0, 0);
    ID3D11Buffer* preCbPtr = g_cortaoPrepassCb.Get();
    context->CSSetConstantBuffers(0, 1, &preCbPtr);
    context->CSSetShader(prepassCs, nullptr, 0);
    ID3D11UnorderedAccessView* packedUavs[kCortaoMaxMips] = {};
    for (UINT m = 0; m < g_cortaoMipCount && m < kCortaoMaxMips; ++m)
        packedUavs[m] = g_cortaoPackedMipUav[m].Get();
    context->CSSetUnorderedAccessViews(0, kCortaoMaxMips, packedUavs, nullptr);
    context->CSSetShaderResources(0, 1, &depth);
    context->Dispatch((g_cortaoWidth + 7) / 8, (g_cortaoHeight + 7) / 8, 1);

    // --- Pass 2: Main pass (16x16 deinterleaved threads -> raw R8_UNORM or direct t8 output) ---
    aoprobe::StampOwnPass(context, 1);
    context->CSSetUnorderedAccessViews(0, kCortaoMaxMips, nullUavs, nullptr);
    context->UpdateSubresource(g_cortaoMainCb.Get(), 0, nullptr, &mainCb, 0, 0);
    ID3D11Buffer* mainCbPtr = g_cortaoMainCb.Get();
    context->CSSetConstantBuffers(0, 1, &mainCbPtr);
    context->CSSetSamplers(0, 2, samplers);
    ID3D11ShaderResourceView* mainSrvs[3] = { g_cortaoPackedSrv.Get(), depth, g_cortaoLutSrv.Get() };
    context->CSSetShaderResources(0, 3, mainSrvs);
    context->CSSetShader(mainCs, nullptr, 0);
    const bool useFilter = (s.cortaoFilter > 0u && filterCs != nullptr);
    ID3D11UnorderedAccessView* mainOut = useFilter ? g_cortaoRawUav.Get() : output;
    context->CSSetUnorderedAccessViews(0, 1, &mainOut, nullptr);
    context->Dispatch((g_cortaoWidth + 15) / 16, (g_cortaoHeight + 15) / 16, 1);

    // --- Pass 3: Optional spatial filter pass (8x8 threads, each processing 2x2 pixels -> 16x16 tile) ---
    if (useFilter)
    {
        aoprobe::StampOwnPass(context, 2);
        context->CSSetUnorderedAccessViews(0, 1, nullUavs, nullptr);
        CortaoFilterCB fltCb{};
        cortao::PopulateFilterPassParameters(cfg, &fltCb.params);
        fltCb.shapeParams[0] = s.power;
        fltCb.shapeParams[1] = s.strength;
        fltCb.shapeParams[2] = s.fadeDistance;
        fltCb.shapeParams[3] = 0.0f;
        fltCb.invRes[0] = invW;
        fltCb.invRes[1] = invH;
        fltCb.invRes[2] = 0.0f;
        fltCb.invRes[3] = 0.0f;
        context->UpdateSubresource(g_cortaoFilterCb.Get(), 0, nullptr, &fltCb, 0, 0);
        ID3D11Buffer* fltCbPtr = g_cortaoFilterCb.Get();
        context->CSSetConstantBuffers(0, 1, &fltCbPtr);
        ID3D11ShaderResourceView* fltSrvs[3] = { g_cortaoPackedSrv.Get(), g_cortaoRawSrv.Get(), nullptr };
        context->CSSetShaderResources(0, 3, fltSrvs);
        context->CSSetShader(filterCs, nullptr, 0);
        context->CSSetUnorderedAccessViews(0, 1, &output, nullptr);
        context->Dispatch((g_cortaoWidth + 15) / 16, (g_cortaoHeight + 15) / 16, 1);
    }

    // Restore all touched CS state.
    context->CSSetShaderResources(0, 3, nullSrvs);
    context->CSSetUnorderedAccessViews(0, kCortaoMaxMips, oldUavs, nullptr);
    for (auto* u : oldUavs)
        if (u)
            u->Release();
    context->CSSetShaderResources(0, 3, oldSrvs);
    for (auto* v : oldSrvs)
        if (v)
            v->Release();
    context->CSSetSamplers(0, 2, oldSamplers);
    for (auto* smp : oldSamplers)
        if (smp)
            smp->Release();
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

void RequestReload()
{
    g_reloadRequested.store(true, std::memory_order_relaxed);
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
            const bool forced = g_reloadRequested.exchange(false, std::memory_order_relaxed);
            static IniStamp stamp; // under g_mutex
            if (forced || (++g_prepares % 120 == 0 && stamp.Changed(g_ini)))
            {
                const Settings fresh = ReadSettings();
                if (SettingsText(fresh) != SettingsText(g_set))
                    Log("settings reloaded: " + SettingsText(fresh));
                g_set = fresh;
                PublishShared(g_set);
            }
            s = g_set;
        }
        const bool active = (s.mode != Mode::Vanilla);
        ComPtr<ID3D11ShaderResourceView> depth;
        if (active)
            context->CSGetShaderResources(0, 1, &depth);
        float proj[4] = {};
        const bool haveProj = g_projection && g_projection(proj) && proj[0] > 0.0f && proj[1] > 0.0f && proj[2] != 0.0f;
        UINT w = 0, h = 0;
        const bool ok = active && depth && haveProj && TextureSize(depth.Get(), w, h);
        std::lock_guard lock(g_mutex);
        ContextFrame& f = g_frames[context];
        f.depth = ok ? depth : nullptr;
        f.settings = s;
        if (!ok)
        {
            f.replacing = false;
        }
        else if (s.mode == Mode::Cortao)
        {
            f.replacing = EnsureCortaoResources(context, w, h, s);
        }
        else if (s.mode == Mode::Lvf)
        {
            f.replacing = EnsureLvfResources(context, w, h);
        }
        else
        {
            f.replacing = EnsureGtaoResources(context, w, h);
        }
        static bool loggedWhy = false;
        if (active && !f.replacing && !loggedWhy)
        {
            loggedWhy = true;
            Log(std::string("not replacing yet (") + ModeName(s.mode) + "): " +
                (!depth ? "no depth at t0" : !haveProj ? "no camera projection" : "resources"));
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
    const Settings s = f.settings;
    const Mode runMode = s.mode;
    f.depth.Reset();
    const uint32_t frame = ++g_frame;

    // Resolve CORTAO shader refs under g_mutex so they stay alive if cache grows later.
    ComPtr<ID3D11ComputeShader> cortaoPrepass, cortaoMain, cortaoFilter;
    UINT expectedW = 0, expectedH = 0;
    if (runMode == Mode::Cortao)
    {
        expectedW = g_cortaoWidth;
        expectedH = g_cortaoHeight;
        const bool directOutput = (s.cortaoFilter == 0u);
        const uint32_t mainKey = (s.cortaoSamples << 1u) | (directOutput ? 1u : 0u);
        const uint32_t filterKey = ((s.cortaoFilter >= 2u) ? 2u : 0u) | (s.cortaoFilterSymmetry ? 1u : 0u);
        cortaoPrepass = g_cortaoPrepass;
        if (const auto mit = g_cortaoMainCache.find(mainKey); mit != g_cortaoMainCache.end())
            cortaoMain = mit->second;
        if (!directOutput)
            if (const auto fit = g_cortaoFilterCache.find(filterKey); fit != g_cortaoFilterCache.end())
                cortaoFilter = fit->second;
    }
    else
    {
        expectedW = g_gtaoWidth;
        expectedH = g_gtaoHeight;
    }
    lock.unlock();

    ComPtr<ID3D11UnorderedAccessView> output;
    context->CSGetUnorderedAccessViews(0, 1, &output);
    UINT w = 0, h = 0;
    float proj[4] = {};
    if (!output || !TextureSize(output.Get(), w, h) || w != expectedW || h != expectedH || !g_projection ||
        !g_projection(proj))
    {
        static bool loggedMismatch = false;
        if (!loggedMismatch)
        {
            loggedMismatch = true;
            Log("BlurUpsample output " + std::to_string(w) + "x" + std::to_string(h) + " does not match the depth " +
                std::to_string(expectedW) + "x" + std::to_string(expectedH) + ": skipping replacement this frame (" +
                ModeName(runMode) + ")");
        }
        return false;
    }

    if (runMode == Mode::Cortao)
    {
        if (!cortaoPrepass || !cortaoMain)
            return false;
        RunCortao(context, depth.Get(), output.Get(), s, proj, frame, cortaoPrepass.Get(), cortaoMain.Get(),
            cortaoFilter.Get());
    }
    else if (runMode == Mode::Lvf)
    {
        RunLvf(context, depth.Get(), output.Get(), s, proj, frame);
    }
    else
    {
        RunGtao(context, depth.Get(), output.Get(), s, proj, frame);
    }

    if (s.familyB)
        PublishOutput(output.Get());
    else
        g_outTick.store(0, std::memory_order_relaxed); // t28 unbound from the next scene pass: family B vanilla

    static Mode loggedMode = Mode::Vanilla;
    if (loggedMode != runMode)
    {
        loggedMode = runMode;
        Log("replacing the game's SSAO with " + std::string(ModeName(runMode)) + " (" + std::to_string(w) + "x" +
            std::to_string(h) + "): " + SettingsText(s));
    }
    return true;
}

void OnFinishCommandList(ID3D11DeviceContext* deferred, ID3D11CommandList* list)
{
    if (!deferred)
        return;
    std::lock_guard lock(g_aoListMutex);
    if (g_aoContexts.erase(deferred) > 0 && list)
        g_aoLists.insert(list);
    const auto farIt = g_ctxFarRun.find(deferred);
    if (farIt != g_ctxFarRun.end())
    {
        if (list)
            g_listFarRun[list] = farIt->second;
        g_ctxFarRun.erase(farIt);
    }
}

void OnTaaPoint(uint64_t seq)
{
    if (!g_lvfActive.load(std::memory_order_relaxed) || seq == 0)
        return;
    LvfSyncStats& s = g_lvfSync;
    ++s.taaPoints;
    if (g_lvfAoSinceTaa == 0)
        ++s.noAo; // the frame's TAA resolves with an LVF result from an earlier frame
    else
    {
        if (g_lvfAoCurSeq != seq)
            ++s.camCurWrong; // AO ran with another frame's camera than the TAA it feeds
        else if (g_lvfTaaSeqLast != 0 && g_lvfAoPrevSeq != g_lvfTaaSeqLast)
            ++s.camPrevWrong; // reprojected from a camera that is not the previous TAA frame's
        else
            ++s.camOk;
        if (g_lvfAoSinceTaa > 1)
            ++s.multiAo;
    }
    g_lvfTaaSeqLast = seq;
    g_lvfAoSinceTaa = 0;
}

void BeforeExecuteList(ID3D11DeviceContext* immediate, ID3D11CommandList* list, const float clipToWorldStored[16],
    const float eye[3], uint64_t seq)
{
    bool isAoList = false;
    uint64_t listFarRun = 0;
    if (list)
    {
        std::lock_guard lock(g_aoListMutex);
        isAoList = g_aoLists.erase(list) > 0;
        const auto farIt = g_listFarRun.find(list);
        if (farIt != g_listFarRun.end())
        {
            listFarRun = farIt->second;
            g_listFarRun.erase(farIt);
        }
    }
    if (!immediate || !g_lvfActive.load(std::memory_order_relaxed))
        return;
    ComPtr<ID3D11Buffer> cb;
    {
        std::lock_guard lock(g_mutex);
        cb = g_lvfCamCb;
    }
    if (!cb)
        return; // LVF resources are made by the first recorded AO pass

    const uint64_t prevSeq = g_lvfSeq;
    if (isAoList)
    {
        ++g_lvfAoExecs;
        if (!clipToWorldStored || !eye)
            ++g_lvfAoNoCapture;
        else if (seq == prevSeq)
            ++g_lvfAoSameSeq;
    }

    // A new TAA capture is the next frame the lists of this frame's AO belong to: shift current -> previous.
    if (clipToWorldStored && eye && seq != 0)
    {
        if (seq != g_lvfSeq)
        {
            const lvf::CameraState fresh = lvf::MakeCameraState(clipToWorldStored, eye);
            if (fresh.valid)
            {
                g_lvfPrev = g_lvfCur;
                g_lvfCur = fresh;
                g_lvfPrevSeq = g_lvfSeq;
                g_lvfSeq = seq;
                ++g_lvfNewCams;
                // Rotation between the two cameras (view-centre ray), to tell panning frames apart.
                double a[3], b[3];
                if (g_lvfPrev.valid && lvf::UnprojectRel(g_lvfCur, 0.0, 0.0, 0.5, a) &&
                    lvf::UnprojectRel(g_lvfPrev, 0.0, 0.0, 0.5, b))
                {
                    const double la = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
                    const double lb = std::sqrt(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
                    if (la > 0.0 && lb > 0.0)
                    {
                        const double d = std::clamp((a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) / (la * lb), -1.0, 1.0);
                        const double deg = std::acos(d) * 57.29577951308232;
                        if (deg > 0.5)
                            ++g_lvfSync.rotFrames;
                        g_lvfSync.rotMaxDeg = std::max(g_lvfSync.rotMaxDeg, deg);
                    }
                }
            }
        }
    }
    if (isAoList)
    {
        g_lvfAoCurSeq = g_lvfSeq;
        g_lvfAoPrevSeq = g_lvfPrevSeq;
        ++g_lvfAoSinceTaa;
        if (listFarRun != 0)
        {
            ++g_lvfSync.farExecs;
            if (g_lvfLastFarRun != 0 && listFarRun != g_lvfLastFarRun + 1)
                ++g_lvfSync.histOrderBad; // history ping-pong executed out of record order
            if (g_lvfLastFarCamSeq != 0 && g_lvfLastFarCamSeq != g_lvfPrevSeq)
                ++g_lvfSync.histCamBad; // history was written under a camera that is not this run's "previous"
            g_lvfLastFarRun = listFarRun;
            g_lvfLastFarCamSeq = g_lvfSeq;
        }
    }

    lvf::Clipmap grid;
    {
        rcv::ClipmapState rs;
        if (rcv::CurrentClipmap(rs))
        {
            grid.valid = true;
            grid.voxelSize = rs.voxelSize;
            grid.levels = rs.levels;
            std::memcpy(grid.origin, rs.origin, sizeof(grid.origin));
        }
        else
        {
            ++g_lvfNoVoxels;
        }
    }
    lvf::CameraCb k;
    lvf::BuildCameraCb(g_lvfCur, &g_lvfPrev, grid, 2.0, k);
    if (g_lvfCur.valid && g_lvfPrev.valid && k.basisY[3] == 0.0f)
        ++g_lvfCuts; // an eye jump of more than 2 m: no history this frame
    if (!g_lvfLastValid || std::memcmp(&k, &g_lvfLast, sizeof(k)) != 0)
    {
        immediate->UpdateSubresource(cb.Get(), 0, nullptr, &k, 0, 0);
        g_lvfLast = k;
        g_lvfLastValid = true;
        ++g_lvfUploads;
    }
    static uint64_t calls = 0;
    if (++calls == 600 || calls % 18000 == 0)
    {
        Log("LVF camera: " + std::to_string(g_lvfNewCams) + " captures, " + std::to_string(g_lvfAoExecs) +
            " AO list execs (" + std::to_string(g_lvfAoNoCapture) + " no-capture, " + std::to_string(g_lvfAoSameSeq) +
            " same-seq), " + std::to_string(g_lvfCuts) + " cuts, " + std::to_string(g_lvfUploads) +
            " cbuffer uploads, " + std::to_string(g_lvfNoVoxels) + " without voxels");
        const LvfSyncStats& s = g_lvfSync;
        char rot[32];
        std::snprintf(rot, sizeof(rot), "%.2f", s.rotMaxDeg);
        Log("LVF sync: " + std::to_string(s.taaPoints) + " TAA points (" + std::to_string(s.camOk) + " ok, " +
            std::to_string(s.camCurWrong) + " cur-cam wrong, " + std::to_string(s.camPrevWrong) + " prev-cam wrong, " +
            std::to_string(s.noAo) + " no AO, " + std::to_string(s.multiAo) + " multi AO), " +
            std::to_string(s.farExecs) + " far execs (" + std::to_string(s.histOrderBad) + " hist order bad, " +
            std::to_string(s.histCamBad) + " hist cam bad), " + std::to_string(s.rotFrames) +
            " rotating frames, max " + rot + " deg");
        g_lvfSync = LvfSyncStats{};
    }
}

bool LvfFarForRc(ID3D11ShaderResourceView*& srv, uint32_t& w, uint32_t& h)
{
    srv = nullptr;
    w = 0;
    h = 0;
    const uint64_t t = g_lvfFarTick.load(std::memory_order_relaxed);
    if (t == 0 || GetTickCount64() - t >= 500)
        return false;
    std::lock_guard lock(g_mutex);
    if (!g_lvfFarFullSrv)
        return false;
    srv = g_lvfFarFullSrv.Get();
    w = g_lvfWidth;
    h = g_lvfHeight;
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
