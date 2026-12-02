// Tonemap / exposure module, gate 0 (recon only). See include/tonemap.h and
// "dsrr shader mod/auto-exposure-tonemap-findings.md".
//
// Nothing here changes what the game renders: we read bound state, snapshot CPU-side constant copies and record
// CopySubresourceRegion of single texels into our own staging textures.
#include "tonemap.h"
#include "cas.h"
#include "autoexp_model.h"
#include "bloom_model.h"
#include "gt7.h"
#include "tonemap/generated/g_tmBloomBlurPS.h"
#include "tonemap/generated/g_tmBrightPS.h"
#include "tonemap/generated/g_tmColAdjBloomPS.h"
#include "tonemap/generated/g_tmColAdjPS.h"
#include "tonemap/generated/g_tmColAdjPtdeBloomPS.h"
#include "tonemap/generated/g_tmColAdjPtdePS.h"

#include <DirectXPackedVector.h>
#include <d3d11_1.h>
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

namespace tonemap
{
namespace
{
enum Kind : int
{
    kNone = -1,
    kSampleLumInitial = 0,
    kSampleLumFinal,
    kCalcAdaptedLum,
    kColAdj,
    kBrightPass,
    kBloom,
    kHdrMenu,
    // Recon / bloom-chain trace only (never substituted):
    kDownScale4x4,
    kDownScale2x2,
    kGauss5x5,
    kStar,
    kKindCount
};

const char* const kKindNames[kKindCount] = { "lumInit", "lumFinal", "adapt", "colAdj", "bright", "bloom", "menu",
                                             "down4x4", "down2x2", "gauss5x5", "star" };

// DXBC checksum (bytes 4..20) of the shipped FRPG_Filter programs, verified against dsrfix.log binds.
constexpr const char* kKindHashes[kKindCount] = {
    "ff230612b5d9c2e5f1f8013345b6d72b", // FRPG_Fil_SampleLumInitial
    "3046ad5daff286c36dd855a334dfca20", // FRPG_Fil_SampleLumFinal
    "d8c03cc52b1a115bd59476a09c582f3b", // FRPG_Fil_CalcAdaptedLum_PBL
    "ac68bbadfa6bb64ba08b383cc33ac017", // FRPG_Fil_HDR_PBL_ColAdj (final tonemap)
    "f7e5e42bbef9ea66439359efea45365e", // FRPG_Fil_BrightPassFilter
    "dbab53bbed4e50a4ccee7144beac236d", // FRPG_Fil_Bloom
    "8873c22195001136752ab693e750eb32", // FRPG_Fil_HDR_Menu
    "d1165889a56e7d7290faf5cddd772611", // FRPG_Fil_DownScale4x4
    "64f20e6d7097aca79f4cc7e68b1d46dd", // FRPG_Fil_DownScale2x2
    "45a485d16b0a55821a1d327d12953a5a", // FRPG_Fil_GaussBlur5x5
    "2c1756fdf086f8898b989de22ee8343a", // FRPG_Fil_Star
};
// FRPG_Fil_Bloom's bytecode is byte-identical to FRPG_Fil_Sfx_Glow_Blur (same checksum): kBloom matches both. The
// bloom chain trace below tells them apart by the resources they write.

constexpr size_t kCbFloats = 72 * 4; // CB0[72] covers every register these passes read
constexpr uint32_t kReadbackDelay = 3; // presents between the copy and the staging map
constexpr uint32_t kRing = 4;

// Texel probes we read back.
enum Probe : int
{
    kProbeMeasured = 0, // CalcAdaptedLum t1: this frame's measured (geometric mean) luminance
    kProbePrevAdapted,  // CalcAdaptedLum t0: last frame's adapted value
    kProbeAdapted,      // ColAdj t5: the adapted value the tonemap uses
    kProbeCount
};
const char* const kProbeNames[kProbeCount] = { "measured", "prevAdapted", "adapted" };

struct StagingSlot
{
    ComPtr<ID3D11Texture2D> tex;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint32_t frame = 0;
    bool pending = false;
};

struct State
{
    LogFn log = nullptr;
    ConstantsFn constants = nullptr;
    std::filesystem::path ini;
    bool recon = false;
    double logSeconds = 1.0;

    std::mutex mutex;
    std::array<std::array<float, kCbFloats>, kKindCount> cb{};
    std::array<bool, kKindCount> cbValid{};
    std::array<std::string, kKindCount> resources;     // latest bound-resource description per kind
    std::array<std::string, kKindCount> loggedResources;
    std::array<std::array<StagingSlot, kRing>, kProbeCount> staging;
    std::array<uint32_t, kProbeCount> nextSlot{};
    std::array<float, kProbeCount> probeValue{};
    std::array<bool, kProbeCount> probeValid{};
    std::array<DXGI_FORMAT, kProbeCount> probeFormat{};
    std::string loggedColorMatrix;
    float exposureEV = 0.0f;
    float saturation = 1.0f; // [Tonemap] Saturation, display space after the ToneCorrect matrix (1 = vanilla)
    // Curve=1: GT7 substitute for the ColAdj program (shaders/tonemap/coladj.hlsl), b1 = TmParams.
    int curve = 0;
    float gt7PeakNits = 250.0f, gt7PaperWhiteNits = 250.0f, gt7Blend = 0.6f, gt7Gain = 1.0f;
    bool gt7MatchMidGrey = true;
    ComPtr<ID3D11PixelShader> gt7Ps;
    ComPtr<ID3D11Buffer> gt7Cb;
    bool gt7CreateFailed = false;
    float gt7Key = NAN, gt7Target = NAN, gt7SolvedGain = 1.0f; // last auto-gain solve (key, vanilla target)
    std::array<float, 16> gt7Curve{};                          // c54..c57 the solve used
    gt7::Params gt7Settings{};                                 // the GT7 settings the solve used
    // Curve=2: PTDE (coladj.hlsl PTDE_CURVE): exposure gain + hard clip in gamma space, no tone curve.
    float ptdeShoulder = 0.0f, ptdeBleach = 0.0f;
    ComPtr<ID3D11PixelShader> ptdePs, ptdeBloomPs;
    bool ptdeCreateFailed = false;
    // [Bloom] (Mode 0 DSR default / Mode 1 PTDE, sliders in both). See include/tonemap.h, include/bloom_model.h.
    int bloomMode = 0;
    float bloomStrength = 1.0f, bloomBias = 0.0f, bloomRadius = 1.0f, bloomRefW = 1024.0f, bloomRefH = 720.0f;
    float bloomNear = 1.0f, bloomFar = 1.0f; // NearStrength / FarStrength
    bloommodel::Settings bloom{};      // the same values, for bloom_model.h
    float bloomEngineMul = 0.0f;       // ini override of m_dbgBloomStrengthMultiplier; 0 = read it live
    // ToneMap row lookup (bloom_model.h): Mode 1 rewrites cb0 with the row's PTDE bloom values.
    bloommodel::Resolver resolver;
    bloommodel::Resolved resolved{};   // last ColAdj's result (the next bright pass uses it)
    std::array<float, 8> brightRegs{}; // c11, c71 of this frame's chained bright pass (game values)
    uint32_t brightRegsFrame = UINT32_MAX;
    uint8_t paramSet = 0;              // set of the last exactly matched row: 1 vanilla-bloom, 2 ptde-bloom, 3 both
    uint8_t loggedParamSet = 0;
    std::string loggedRow;
    ComPtr<ID3D11Buffer> brightSubCb;  // patched copy of the bright pass cb0
    UINT brightSubCbBytes = 0;
    float dbgBloomMul = NAN;           // live m_dbgBloomStrengthMultiplier (NAN = table not found)
    ComPtr<ID3D11PixelShader> brightPs, blurPs, colAdjBloomPs;
    ComPtr<ID3D11Buffer> brightCb, blurCb;
    bool bloomCreateFailed = false;
    // Exposure inputs cached from the last ColAdj draw (the bright pass runs before it and its cb0 lacks them).
    std::array<float, kCbFloats> colAdjCb{};
    bool colAdjCbValid = false;
    ComPtr<ID3D11ShaderResourceView> adaptedSrv; // ColAdj t5
    std::array<float, 16> midGainRegs{};         // c54..c57 the mid-grey gain was solved for
    float midGain = NAN;                         // G: vanilla curve(G * 0.18) = 0.18
    // Bloom chain trace result: the bright pass / bloom blur draws whose output reaches ColAdj t1.
    ComPtr<ID3D11Resource> chainBrightRt;
    std::vector<ComPtr<ID3D11Resource>> chainBlurRts;
    std::string chainDesc, loggedChainDesc;
    uint32_t chainFailures = 0;
    uint32_t chainFrame = 0;           // present index of the last ColAdj that confirmed the chain
    bool chainValid = false;
    ComPtr<ID3D11Buffer> subCb;        // DEFAULT copy of the ColAdj cb0, c54 rewritten
    UINT subCbBytes = 0;
    // [AutoExposure] (include/autoexp_model.h): adapt pass c54.x (speed / lock), ColAdj c56.zw (exposure limits).
    autoexp::Settings autoexp{};
    ComPtr<ID3D11Buffer> adaptSubCb;   // patched copy of the CalcAdaptedLum cb0
    UINT adaptSubCbBytes = 0;
    // Effective values of the last patched draws (game -> ours), and what the last "effective" line showed.
    float aeGameSpeed = NAN, aeTerm = NAN, aeGameMin = NAN, aeGameMax = NAN, aeMin = NAN, aeMax = NAN, aeKey = NAN;
    bool aeCollapsed = false;
    std::array<float, 7> aeLogged{};
    bool aeLoggedValid = false;
    std::chrono::steady_clock::time_point aeLastLog{};
    int driverCommandLists = -1;       // D3D11_FEATURE_THREADING; -1 = not queried
};

State g;
float BloomScale(); // Mode=1 composite weight scale (Strength / engine bloom multiplier); g.mutex held
std::array<std::array<uint8_t, 16>, kKindCount> g_hashes{};
std::atomic<uint32_t> g_present{ 0 };
std::array<std::atomic<uint32_t>, kKindCount> g_draws{};
std::array<std::atomic<bool>, kKindCount> g_armed{};
std::atomic<bool> g_enabled{ false };
std::atomic<float> g_scale{ 1.0f };        // 2^ExposureEV
std::atomic<uint32_t> g_subApplied{ 0 }, g_subNoSnapshot{ 0 }, g_subFailed{ 0 };
std::atomic<int> g_curve{ 0 };
std::atomic<float> g_saturation{ 1.0f };
std::atomic<uint32_t> g_gt7Applied{ 0 }, g_gt7Failed{ 0 };
std::atomic<uint32_t> g_ptdeApplied{ 0 }, g_ptdeFailed{ 0 }, g_ptdeNoSnapshot{ 0 };
std::atomic<uint32_t> g_statsDue{ 600 }; // present index of the next substitution-count line when Recon=0
std::atomic<int> g_bloomMode{ 0 };
std::atomic<bool> g_trace{ false };      // bloom chain trace on (Mode=1 or Recon)
std::atomic<uint32_t> g_bloomBright{ 0 }, g_bloomBlur{ 0 }, g_bloomColAdj{ 0 }, g_bloomSkipped{ 0 }, g_bloomFailed{ 0 };
// cb0 rewrites (bloom_model.h) and the row lookup, counted since the last log line.
std::atomic<uint32_t> g_cbBright{ 0 }, g_cbColAdj{ 0 }, g_cbFailed{ 0 }, g_noRow{ 0 };
std::array<std::atomic<uint32_t>, 4> g_how{}; // bloommodel::How
std::atomic<bool> g_bloomActive{ false };      // bloommodel::AnyActive (any [Bloom] substitution can happen)
std::atomic<bool> g_bloomTrace{ false };       // bloommodel::NeedsTrace
// [AutoExposure]: which rewrites can happen, and their counts since the last log line.
std::atomic<bool> g_aeAdapt{ false }, g_aeClamp{ false };
std::atomic<uint32_t> g_aeAdaptApplied{ 0 }, g_aeAdaptFailed{ 0 }, g_aeClampApplied{ 0 }, g_aeClampFailed{ 0 };

// b1 of the substitute, mirrors coladj.hlsl TonemapParams.
struct TmParams
{
    uint32_t curve;
    float gain, peak, outScale;
    float midPoint, toe, linearEnd, blend;
    float kA, kB, kC, peakUcs;
    float fadeStart, fadeEnd, pad0, pad1;
};
static_assert(sizeof(TmParams) == 64);
constexpr UINT kKeyRegister = 54;

// b1 of the Mode=1 bright pass (bright.hlsl BrightParams) and bloom blur (bloomblur.hlsl BlurParams).
struct BrightParams
{
    float key, minLum, maxLum, invMidGain;
    float bias, pad0, pad1, pad2;
};
static_assert(sizeof(BrightParams) == 32);
struct BlurParams
{
    float scaleX, scaleY, pad0, pad1;
};
static_assert(sizeof(BlurParams) == 16);

struct Binding
{
    ID3D11DeviceContext* context = nullptr;
    int kind = kNone;
    bool casColAdj = false; // [CAS]: ColAdj is bound on this context (tracked even when this module is idle)
};
thread_local Binding t_binding;

void Log(const std::string& s)
{
    if (g.log)
        g.log("[tonemap] " + s);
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

// m_dbgBloomStrengthMultiplier (retail debug var, default 0.16): the engine multiplies every bloom weight by it
// (captured bloomW = bloomMul/100 * 0.16). Read in-process from the exe's own m_dbg name table (RVA 0x1A2A160,
// stride 0x70, wchar name at +0, absolute pointer at +0x68), the same table dsr_dbgvars.py verifies. NAN when the
// table or the entry is not where this build has it (then the ini fallback 0.16 is used).
float ReadDbgBloomMul()
{
    const auto base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    if (!base)
        return NAN;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return NAN;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return NAN;
    const size_t image = nt->OptionalHeader.SizeOfImage;
    constexpr size_t kTable = 0x1A2A160, kStride = 0x70, kCount = 28, kVar = 0x1A2A134;
    if (kTable + kCount * kStride > image)
        return NAN;
    static const wchar_t kName[] = L"m_dbgBloomStrengthMultiplier";
    for (size_t i = 0; i < kCount; ++i)
    {
        const uint8_t* e = base + kTable + i * kStride;
        if (std::memcmp(e, kName, sizeof(kName)) != 0)
            continue;
        uint64_t ptr = 0;
        std::memcpy(&ptr, e + 0x68, sizeof(ptr));
        if (ptr != reinterpret_cast<uint64_t>(base) + kVar)
            return NAN;
        float v = NAN;
        std::memcpy(&v, base + kVar, sizeof(v));
        return v;
    }
    return NAN;
}

void ReadBloomIni()
{
    const wchar_t* f = g.ini.c_str();
    wchar_t buf[64]{};
    auto real = [&](const wchar_t* key, const wchar_t* def, double lo, double hi) {
        GetPrivateProfileStringW(L"Bloom", key, def, buf, 64, f);
        double v = std::wcstod(buf, nullptr);
        if (!std::isfinite(v))
            v = std::wcstod(def, nullptr);
        return static_cast<float>(std::clamp(v, lo, hi));
    };
    const int mode = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"Bloom", L"Mode", 0, f)), 0, 1);
    const float strength = real(L"Strength", L"1.0", 0.0, 10.0);
    const float bias = real(L"ThresholdBias", L"0.0", -1.0, 1.0);
    const float radius = real(L"Radius", L"1.0", 0.1, 4.0);
    const float nearS = real(L"NearStrength", L"1.0", 0.0, 10.0);
    const float farS = real(L"FarStrength", L"1.0", 0.0, 10.0);
    const float refW = real(L"RefWidth", L"1024", 64.0, 8192.0);
    const float refH = real(L"RefHeight", L"720", 64.0, 8192.0);
    const float engineMul = real(L"EngineMul", L"0", 0.0, 10.0);
    const float dbg = ReadDbgBloomMul();
    const bool dbgChanged = !(dbg == g.dbgBloomMul) && !(std::isnan(dbg) && std::isnan(g.dbgBloomMul));
    const bool changed = mode != g.bloomMode || strength != g.bloomStrength || bias != g.bloomBias ||
                         radius != g.bloomRadius || refW != g.bloomRefW || refH != g.bloomRefH ||
                         nearS != g.bloomNear || farS != g.bloomFar || engineMul != g.bloomEngineMul || dbgChanged;
    if (mode != g.bloomMode)
        g.resolver.Reset();
    g.bloomMode = mode;
    g.bloomStrength = strength;
    g.bloomBias = bias;
    g.bloomRadius = radius;
    g.bloomNear = nearS;
    g.bloomFar = farS;
    g.bloomRefW = refW;
    g.bloomRefH = refH;
    g.bloomEngineMul = engineMul;
    g.dbgBloomMul = dbg;
    g.bloom = bloommodel::Settings{ mode, strength, nearS, farS, bias, radius, refW, refH };
    g_bloomMode = mode;
    g_bloomActive = bloommodel::AnyActive(g.bloom);
    g_bloomTrace = bloommodel::NeedsTrace(g.bloom);
    if (changed)
    {
        std::ostringstream t;
        t << std::setprecision(4) << "bloom configured: Mode " << mode
          << (mode == 1 ? " (PTDE: bright pass on the exposed gamma image, display-space composite, the row's PTDE "
                          "bloom values)"
              : bloommodel::AnyActive(g.bloom) ? " (DSR default, sliders on the game's own passes)"
                                               : " (DSR default, neutral: no substitution)")
          << ", Strength " << strength << ", NearStrength " << nearS << ", FarStrength " << farS
          << ", ThresholdBias " << bias << (mode == 1 ? " (display units)" : " (scene units)") << ", Radius " << radius
          << ", Ref " << refW << "x" << refH << ", EngineMul " << engineMul << (engineMul > 0.0f ? "" : " (live)")
          << " | m_dbgBloomStrengthMultiplier "
          << (std::isnan(dbg) ? std::string("NOT FOUND (debug-var table mismatch)") : std::to_string(dbg));
        Log(t.str());
    }
}

// [AutoExposure] (include/autoexp_model.h). Called with g.mutex held.
void ReadAutoExposureIni()
{
    const wchar_t* f = g.ini.c_str();
    wchar_t buf[64]{};
    auto real = [&](const wchar_t* key, const wchar_t* def, double lo, double hi) {
        GetPrivateProfileStringW(L"AutoExposure", key, def, buf, 64, f);
        double v = std::wcstod(buf, nullptr);
        if (!std::isfinite(v))
            v = std::wcstod(def, nullptr);
        return static_cast<float>(std::clamp(v, lo, hi));
    };
    autoexp::Settings s;
    s.enabled = GetPrivateProfileIntW(L"AutoExposure", L"Enabled", 1, f) != 0;
    s.lock = GetPrivateProfileIntW(L"AutoExposure", L"Lock", 0, f) != 0;
    s.speed = real(L"AdaptSpeed", L"1.0", 0.05, 10.0);
    s.minEV = real(L"MinEV", L"-2", -4.0, 4.0);
    s.maxEV = real(L"MaxEV", L"2", -4.0, 4.0);
    static bool logged = false; // one line at start-up, then on change
    const bool changed = !(s == g.autoexp) || !logged;
    logged = true;
    g.autoexp = s;
    g_aeAdapt = autoexp::AdaptActive(s);
    g_aeClamp = autoexp::ClampActive(s);
    if (changed)
    {
        std::ostringstream t;
        t << std::setprecision(4) << "auto exposure configured: Enabled " << (s.enabled ? 1 : 0) << ", Lock "
          << (s.lock ? 1 : 0) << ", AdaptSpeed x" << s.speed << ", MinEV " << s.minEV << ", MaxEV " << s.maxEV
          << (autoexp::AnyActive(s) ? (std::string(" (rewrites:") + (g_aeAdapt.load() ? " adapt c54.x" : "") +
                                       (g_aeClamp.load() ? " colAdj c56.zw" : "") + ")")
                                    : std::string(" (neutral: no rewrite, the game's own adaptation)"));
        Log(t.str());
        g.aeLoggedValid = false; // show the effective values again, from the next patched draws
        g.aeGameSpeed = g.aeTerm = g.aeGameMin = g.aeGameMax = g.aeMin = g.aeMax = g.aeKey = NAN;
        g.aeCollapsed = false;
    }
}

void ReadIni()
{
    const wchar_t* f = g.ini.c_str();
    const bool recon = GetPrivateProfileIntW(L"Tonemap", L"Recon", 0, f) != 0;
    wchar_t buf[64]{};
    GetPrivateProfileStringW(L"Tonemap", L"LogSeconds", L"1.0", buf, 64, f);
    double secs = std::wcstod(buf, nullptr);
    if (!(secs > 0.05))
        secs = 1.0;
    GetPrivateProfileStringW(L"Tonemap", L"ExposureEV", L"0", buf, 64, f);
    double ev = std::wcstod(buf, nullptr);
    if (!std::isfinite(ev))
        ev = 0.0;
    ev = std::clamp(ev, -4.0, 4.0);
    auto real = [&](const wchar_t* key, const wchar_t* def, double lo, double hi) {
        GetPrivateProfileStringW(L"Tonemap", key, def, buf, 64, f);
        double v = std::wcstod(buf, nullptr);
        if (!std::isfinite(v))
            v = std::wcstod(def, nullptr);
        return static_cast<float>(std::clamp(v, lo, hi));
    };
    const int curve = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"Tonemap", L"Curve", 1, f)), 0, 2);
    const float peak = real(L"GT7PeakNits", L"393", 100.0, 10000.0);
    const float paper = real(L"GT7PaperWhiteNits", L"393", 50.0, 10000.0);
    const float blend = real(L"GT7Blend", L"1", 0.0, 1.0);
    const float gain = real(L"GT7Gain", L"1.0", 0.01, 100.0);
    const bool match = GetPrivateProfileIntW(L"Tonemap", L"GT7MatchMidGrey", 1, f) != 0;
    const float shoulder = real(L"PTDEShoulder", L"0.5", 0.0, 0.5);
    const float bleach = real(L"PTDEBleach", L"0", 0.0, 10.0);
    const float saturation = real(L"Saturation", L"1.15", 0.0, 2.0);
    const bool changed = recon != g.recon || secs != g.logSeconds || static_cast<float>(ev) != g.exposureEV ||
                         curve != g.curve || peak != g.gt7PeakNits || paper != g.gt7PaperWhiteNits ||
                         blend != g.gt7Blend || gain != g.gt7Gain || match != g.gt7MatchMidGrey ||
                         shoulder != g.ptdeShoulder || bleach != g.ptdeBleach ||
                         saturation != g.saturation;
    g.recon = recon;
    g.logSeconds = secs;
    g.exposureEV = static_cast<float>(ev);
    g.curve = curve;
    g.gt7PeakNits = peak;
    g.gt7PaperWhiteNits = paper;
    g.gt7Blend = blend;
    g.gt7Gain = gain;
    g.gt7MatchMidGrey = match;
    g.ptdeShoulder = shoulder;
    g.ptdeBleach = bleach;
    g.saturation = saturation;
    g_curve = curve;
    g_saturation = saturation;
    g_scale = ev == 0.0 ? 1.0f : static_cast<float>(std::exp2(ev));
    ReadBloomIni();
    ReadAutoExposureIni();
    g_enabled = recon || ev != 0.0 || curve != 0 || saturation != 1.0f || g_bloomActive.load() || g_aeAdapt.load() || g_aeClamp.load();
    g_trace = recon || g_bloomTrace.load();
    if (changed)
    {
        std::ostringstream t;
        t << "configured: Recon " << (recon ? 1 : 0) << ", LogSeconds " << secs << ", ExposureEV " << ev
          << " (x" << g_scale.load() << " on the game's exposure), Curve " << curve
          << (curve == 1   ? " (GT7 substitute for HDR_PBL_ColAdj)"
              : curve == 2 ? " (PTDE: gain + hard clip in gamma space, no curve)"
                           : saturation != 1.0f ? " (vanilla curve, substituted for Saturation)"
                                                : " (vanilla program, no substitution)")
          << ", Saturation " << saturation;
        if (curve == 2)
            t << ", PTDEShoulder " << shoulder << (shoulder > 0.0f ? " (soft knee)" : " (hard clip)") << ", PTDEBleach "
              << bleach << (bleach > 0.0f ? " (NOT PTDE: highlight spill to white)" : " (off)");
        if (curve == 1)
            t << ", GT7PeakNits " << peak << ", GT7PaperWhiteNits " << paper << ", GT7Blend " << blend
              << ", GT7MatchMidGrey " << (match ? 1 : 0) << ", GT7Gain " << gain << (match ? " (unused)" : "");
        Log(t.str());
        g_statsDue = g_present.load() + 600;
    }
}

std::string FormatName(DXGI_FORMAT f)
{
    switch (f)
    {
    case DXGI_FORMAT_R32_FLOAT: return "R32F";
    case DXGI_FORMAT_R16_FLOAT: return "R16F";
    case DXGI_FORMAT_R16G16_FLOAT: return "RG16F";
    case DXGI_FORMAT_R32G32_FLOAT: return "RG32F";
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return "RGBA16F";
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return "RGBA32F";
    case DXGI_FORMAT_R11G11B10_FLOAT: return "R11G11B10F";
    case DXGI_FORMAT_R8G8B8A8_UNORM: return "RGBA8";
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return "RGBA8_SRGB";
    case DXGI_FORMAT_B8G8R8A8_UNORM: return "BGRA8";
    case DXGI_FORMAT_R10G10B10A2_UNORM: return "RGB10A2";
    default: return "fmt" + std::to_string(static_cast<int>(f));
    }
}

bool Decodable(DXGI_FORMAT f)
{
    switch (f)
    {
    case DXGI_FORMAT_R32_FLOAT: case DXGI_FORMAT_R16_FLOAT: case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R32G32_FLOAT: case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM:
        return true;
    default:
        return false;
    }
}

// First channel of one texel (the luminance passes write x = y = z).
float DecodeTexel(DXGI_FORMAT f, const void* p)
{
    using namespace DirectX::PackedVector;
    switch (f)
    {
    case DXGI_FORMAT_R32_FLOAT: case DXGI_FORMAT_R32G32_FLOAT: case DXGI_FORMAT_R32G32B32A32_FLOAT:
        return *static_cast<const float*>(p);
    case DXGI_FORMAT_R16_FLOAT: case DXGI_FORMAT_R16G16_FLOAT: case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return XMConvertHalfToFloat(*static_cast<const HALF*>(p));
    case DXGI_FORMAT_R8G8B8A8_UNORM:
        return static_cast<const uint8_t*>(p)[0] / 255.0f;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
        return static_cast<const uint8_t*>(p)[2] / 255.0f;
    default:
        return NAN;
    }
}

bool TextureOf(ID3D11ShaderResourceView* view, ComPtr<ID3D11Texture2D>& tex, D3D11_TEXTURE2D_DESC& desc)
{
    if (!view)
        return false;
    ComPtr<ID3D11Resource> res;
    view->GetResource(&res);
    if (!res || FAILED(res.As(&tex)) || !tex)
        return false;
    tex->GetDesc(&desc);
    return true;
}

std::string Describe(ID3D11ShaderResourceView* view)
{
    ComPtr<ID3D11Texture2D> tex;
    D3D11_TEXTURE2D_DESC d{};
    if (!TextureOf(view, tex, d))
        return view ? "non-2D" : "-";
    std::ostringstream t;
    t << d.Width << "x" << d.Height << " " << FormatName(d.Format);
    if (d.MipLevels > 1)
        t << " mips" << d.MipLevels;
    return t.str();
}

std::string DescribeRtv(ID3D11RenderTargetView* view)
{
    if (!view)
        return "-";
    ComPtr<ID3D11Resource> res;
    view->GetResource(&res);
    ComPtr<ID3D11Texture2D> tex;
    if (!res || FAILED(res.As(&tex)) || !tex)
        return "non-2D";
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    std::ostringstream t;
    t << d.Width << "x" << d.Height << " " << FormatName(d.Format);
    return t.str();
}

// Records a copy of the centre texel of `view` (mip 0) into the probe's next staging slot. Called with g.mutex held.
void CaptureTexel(ID3D11DeviceContext* context, ID3D11ShaderResourceView* view, Probe probe)
{
    ComPtr<ID3D11Texture2D> src;
    D3D11_TEXTURE2D_DESC d{};
    if (!TextureOf(view, src, d) || d.SampleDesc.Count != 1 || !Decodable(d.Format))
        return;
    StagingSlot& slot = g.staging[probe][g.nextSlot[probe]];
    if (slot.pending)
        return; // ring full (readback lagging): skip this capture
    if (!slot.tex || slot.format != d.Format)
    {
        ComPtr<ID3D11Device> device;
        context->GetDevice(&device);
        D3D11_TEXTURE2D_DESC s{};
        s.Width = 1;
        s.Height = 1;
        s.MipLevels = 1;
        s.ArraySize = 1;
        s.Format = d.Format;
        s.SampleDesc.Count = 1;
        s.Usage = D3D11_USAGE_STAGING;
        s.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        slot.tex.Reset();
        if (!device || FAILED(device->CreateTexture2D(&s, nullptr, &slot.tex)))
            return;
        slot.format = d.Format;
    }
    D3D11_BOX box{};
    box.left = d.Width / 2;
    box.right = box.left + 1;
    box.top = d.Height / 2;
    box.bottom = box.top + 1;
    box.front = 0;
    box.back = 1;
    context->CopySubresourceRegion(slot.tex.Get(), 0, 0, 0, 0, src.Get(), 0, &box);
    slot.frame = g_present.load();
    slot.pending = true;
    g.nextSlot[probe] = (g.nextSlot[probe] + 1) % kRing;
}

void ReadStaging(ID3D11DeviceContext* immediate)
{
    const uint32_t now = g_present.load();
    for (int p = 0; p < kProbeCount; ++p)
        for (StagingSlot& slot : g.staging[p])
        {
            if (!slot.pending || now - slot.frame < kReadbackDelay)
                continue;
            D3D11_MAPPED_SUBRESOURCE m{};
            const HRESULT hr = immediate->Map(slot.tex.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
            if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
                continue;
            if (SUCCEEDED(hr))
            {
                g.probeValue[p] = DecodeTexel(slot.format, m.pData);
                g.probeValid[p] = true;
                g.probeFormat[p] = slot.format;
                immediate->Unmap(slot.tex.Get(), 0);
            }
            slot.pending = false;
        }
}

inline const float* Reg(const std::array<float, kCbFloats>& cb, int r) { return cb.data() + r * 4; }

// The vanilla HDR_PBL_ColAdj curve (asm reading), before saturate / gamma. x = exposed colour (one channel / lum).
float VanillaCurve(const std::array<float, kCbFloats>& cb, float x)
{
    const float* c54 = Reg(cb, 54);
    const float* c55 = Reg(cb, 55);
    const int mode = static_cast<int>(Reg(cb, 57)[0]);
    if (mode == 0)
    {
        const float A = c55[0], B = c55[1], C = c55[2], D = c55[3], E = c54[2], F = c54[3], W = c54[1];
        auto h = [&](float v) { return (v * (A * v + C * B) + D * E) / (v * (A * v + B) + D * F) - E / F; };
        return h(x) / h(W);
    }
    if (mode == 1)
        return x / (x + 1.0f);
    if (mode == 2)
        return x * (1.0f + x / (c54[1] * c54[1])) / (1.0f + x);
    return NAN;
}

std::string Vec(const float* v, int n = 4)
{
    std::ostringstream t;
    t << std::setprecision(4) << "(";
    for (int i = 0; i < n; ++i)
        t << (i ? "," : "") << v[i];
    t << ")";
    return t.str();
}

// Called with g.mutex held.
float MidGain(const std::array<float, kCbFloats>& cb);

// Called with g.mutex held.
void LogPtdeStats()
{
    if (g.curve != 2 && !g_ptdeApplied.load() && !g_ptdeFailed.load())
        return;
    std::ostringstream t;
    t << std::setprecision(4) << "PTDE curve " << (g.curve == 2 ? "on" : "off") << ": substituted "
      << g_ptdeApplied.exchange(0) << " ColAdj draws (no cb snapshot, last G kept " << g_ptdeNoSnapshot.exchange(0)
      << "), failed " << g_ptdeFailed.exchange(0) << " (since the last line) | g = sat(pow(E*x/G, 1/2.2)), G "
      << g.midGain << ", PTDEShoulder " << g.ptdeShoulder << ", PTDEBleach " << g.ptdeBleach;
    if (g.ptdeCreateFailed)
        t << " | SUBSTITUTE SHADER CREATION FAILED";
    Log(t.str());
}

// Called with g.mutex held.
void LogGt7Stats()
{
    if (g.curve != 1 && !g_gt7Applied.load() && !g_gt7Failed.load())
        return;
    std::ostringstream t;
    t << std::setprecision(4) << "GT7 curve " << (g.curve == 1 ? "on" : "off") << ": substituted " << g_gt7Applied.exchange(0)
      << " ColAdj draws, failed " << g_gt7Failed.exchange(0) << " (since the last line) | gain " << g.gt7SolvedGain;
    if (g.gt7MatchMidGrey)
        t << " (auto: GT7 grey at exposed key " << g.gt7Key << " = vanilla curve " << g.gt7Target << " linear)";
    else
        t << " (manual GT7Gain)";
    t << ", peak " << g.gt7PeakNits << " nits, paper white " << g.gt7PaperWhiteNits << " nits, blend " << g.gt7Blend;
    if (g.gt7CreateFailed)
        t << " | SUBSTITUTE SHADER CREATION FAILED";
    Log(t.str());
}

// Called with g.mutex held.
void LogBloomStats()
{
    if (g.chainDesc != g.loggedChainDesc)
    {
        Log("bloom chain: " + g.chainDesc);
        g.loggedChainDesc = g.chainDesc;
    }
    // ToneMap row lookup: which table row the bloom values in cb0 are, and which DrawParam set that says is installed.
    if (g.resolved.valid() && g.resolved.entry >= 0)
    {
        const auto& e = bloommodel::kBloomRows[g.resolved.entry];
        std::ostringstream r;
        r << std::setprecision(4) << "bloom row: " << bloommodel::kBloomRowFiles[e.file] << " row " << e.row
          << " | PTDE values begin " << g.resolved.p[0] << "/" << g.resolved.p[1] << " mul " << g.resolved.p[2] << "/"
          << g.resolved.p[3] << " dist " << g.resolved.p[4] << "/" << g.resolved.p[5];
        if (r.str() != g.loggedRow)
        {
            Log(r.str());
            g.loggedRow = r.str();
        }
    }
    if (g.paramSet != g.loggedParamSet && g.paramSet != 0)
    {
        g.loggedParamSet = g.paramSet;
        Log(g.paramSet == 2 ? "bloom: the installed ToneMapBank rows carry PTDE bloom values (staging_bloom). PTDE mode "
                              "uses them as they are; 'DSR default' is then NOT the vanilla bloom: install "
                              "drawparam_compare/staging_bloom_vanilla for it."
                            : "bloom: the installed ToneMapBank rows carry DSR's vanilla bloom values; PTDE mode "
                              "substitutes PTDE's per row.");
    }
    if (!g_bloomActive.load() && !g_bloomBright.load() && !g_bloomBlur.load() && !g_bloomColAdj.load() &&
        !g_cbBright.load() && !g_cbColAdj.load())
        return;
    {
        std::ostringstream r;
        r << "bloom row lookup: exact " << g_how[1].exchange(0) << ", blending " << g_how[2].exchange(0) << ", held "
          << g_how[3].exchange(0) << ", unknown " << g_how[0].exchange(0) << " | cb0 rewrites bright "
          << g_cbBright.exchange(0) << ", composite " << g_cbColAdj.exchange(0) << ", failed " << g_cbFailed.exchange(0)
          << ", PTDE passes skipped (no row) " << g_noRow.exchange(0);
        Log(r.str());
    }
    std::ostringstream t;
    t << std::setprecision(4) << "bloom Mode " << g.bloomMode << ": substituted bright " << g_bloomBright.exchange(0)
      << ", blur " << g_bloomBlur.exchange(0) << ", composite " << g_bloomColAdj.exchange(0) << ", vanilla fallbacks (bright: no ColAdj "
      << "snapshot yet; composite: no substituted bright pass this frame) " << g_bloomSkipped.exchange(0) << ", failed " << g_bloomFailed.exchange(0)
      << ", chain trace failures " << g.chainFailures << " | weight scale " << BloomScale() << " (Strength "
      << g.bloomStrength << " / engine mul " << (g.bloomEngineMul > 0.0f ? g.bloomEngineMul : g.dbgBloomMul)
      << "), mid-grey gain G " << g.midGain;
    if (g.colAdjCbValid)
        t << ", key " << Reg(g.colAdjCb, 54)[0] << " clamp [" << Reg(g.colAdjCb, 56)[2] << ","
          << Reg(g.colAdjCb, 56)[3] << "] bloomW near/far (engine) " << Reg(g.colAdjCb, 56)[0] << "/"
          << Reg(g.colAdjCb, 71)[1];
    if (g.bloomCreateFailed)
        t << " | PROGRAM CREATION FAILED";
    g.chainFailures = 0;
    Log(t.str());
}

// [AutoExposure]: the effective values when they change (at most every 2 s: area transitions blend the game's
// values every frame), and the rewrite counts with `stats`. Called with g.mutex held.
void LogAutoExposure(bool stats)
{
    const bool active = g_aeAdapt.load() || g_aeClamp.load();
    const std::array<float, 7> now = { g.aeGameSpeed, g.aeTerm, g.aeGameMin, g.aeGameMax, g.aeMin, g.aeMax, g.aeKey };
    auto same = [](float a, float b) { return a == b || (std::isnan(a) && std::isnan(b)); };
    bool changed = !g.aeLoggedValid;
    for (size_t i = 0; i < now.size() && !changed; ++i)
        changed = !same(now[i], g.aeLogged[i]);
    const auto t0 = std::chrono::steady_clock::now();
    const bool have = std::isfinite(g.aeGameSpeed) || std::isfinite(g.aeGameMin);
    const bool due = changed && have && (active || g.aeLoggedValid) &&
                     (!g.aeLoggedValid || std::chrono::duration<double>(t0 - g.aeLastLog).count() >= 2.0);
    const bool counts = g_aeAdaptApplied.load() || g_aeAdaptFailed.load() || g_aeClampApplied.load() ||
                        g_aeClampFailed.load();
    if (!due && !(stats && (active || counts)))
        return;
    std::ostringstream t;
    t << std::setprecision(4) << "auto exposure" << (active ? "" : " (neutral)") << ": ";
    if (std::isfinite(g.aeGameSpeed))
    {
        t << "adaptSpeed " << g.aeGameSpeed << " -> " << g.aeTerm << (g.autoexp.lock && g.autoexp.enabled ? " (LOCKED)" : "")
          << " = blend/frame " << autoexp::BlendPerFrame(g.aeGameSpeed) << " -> " << autoexp::BlendPerFrame(g.aeTerm)
          << ", half-life " << autoexp::HalfLifeFrames(g.aeGameSpeed) << " -> " << autoexp::HalfLifeFrames(g.aeTerm)
          << " frames";
    }
    else if (g_aeAdapt.load())
        t << "adapt pass not rewritten yet";
    else
        t << "adaptSpeed: the game's own";
    if (std::isfinite(g.aeGameMin))
    {
        const float k = std::isfinite(g.aeKey) ? g.aeKey : 1.0f;
        t << " | clamp [" << g.aeGameMin << "," << g.aeGameMax << "] -> [" << g.aeMin << "," << g.aeMax << "]"
          << (g.aeCollapsed ? " (MinEV/MaxEV crossed: fixed exposure)" : "") << " = exposure range "
          << autoexp::Exposure(k, 1e30f, g.aeGameMin, g.aeGameMax) << ".." << autoexp::Exposure(k, 0.0f, g.aeGameMin, g.aeGameMax)
          << " -> " << autoexp::Exposure(k, 1e30f, g.aeMin, g.aeMax) << ".." << autoexp::Exposure(k, 0.0f, g.aeMin, g.aeMax)
          << " (key " << k << ", before ExposureEV)";
    }
    else if (g_aeClamp.load())
        t << " | colAdj clamp not rewritten yet";
    t << " | rewrites adapt " << g_aeAdaptApplied.exchange(0) << " (failed " << g_aeAdaptFailed.exchange(0)
      << "), colAdj " << g_aeClampApplied.exchange(0) << " (failed " << g_aeClampFailed.exchange(0) << ")";
    Log(t.str());
    if (due)
    {
        g.aeLogged = now;
        g.aeLoggedValid = true;
        g.aeLastLog = t0;
    }
}

void LogFrame()
{
    const uint32_t frame = g_present.load();
    static uint32_t lastFrame = 0;
    const double frames = std::max(1u, frame - lastFrame);
    lastFrame = frame;
    std::ostringstream counts;
    counts << std::setprecision(3) << "frame " << frame << " draws/frame:";
    for (int k = 0; k < kKindCount; ++k)
        counts << " " << kKindNames[k] << " " << g_draws[k].exchange(0) / frames;
    Log(counts.str());
    if (g_scale.load() != 1.0f || g_subApplied.load() || g_subNoSnapshot.load() || g_subFailed.load())
    {
        std::ostringstream t;
        t << std::setprecision(4) << "ExposureEV " << g.exposureEV << " (x" << g_scale.load() << "): applied "
          << g_subApplied.exchange(0) << ", skipped no snapshot " << g_subNoSnapshot.exchange(0) << ", failed "
          << g_subFailed.exchange(0);
        Log(t.str());
    }
    LogGt7Stats();
    LogPtdeStats();
    LogBloomStats();
    LogAutoExposure(true);

    for (int k = 0; k < kKindCount; ++k)
        if (!g.resources[k].empty() && g.resources[k] != g.loggedResources[k])
        {
            Log(std::string(kKindNames[k]) + " resources: " + g.resources[k]);
            g.loggedResources[k] = g.resources[k];
        }

    auto probe = [&](Probe p) {
        std::ostringstream t;
        if (g.probeValid[p])
            t << std::setprecision(5) << g.probeValue[p] << " [" << FormatName(g.probeFormat[p]) << "]";
        else
            t << "n/a";
        return t.str();
    };

    if (g.cbValid[kColAdj])
    {
        const auto& cb = g.cb[kColAdj];
        const float* c54 = Reg(cb, 54);
        const float* c56 = Reg(cb, 56);
        const float key = c54[0];
        std::ostringstream t;
        t << std::setprecision(4) << "colAdj: curve " << Reg(cb, 57)[0] << " key " << key << " W " << c54[1]
          << " ABCD " << Vec(Reg(cb, 55)) << " EF " << Vec(c54 + 2, 2) << " clamp [" << c56[2] << "," << c56[3]
          << "] bloomW " << c56[0] << " farBloomW " << Reg(cb, 71)[1] << " shaftW " << c56[1] << " c57 "
          << Vec(Reg(cb, 57)) << " noise " << Reg(cb, 68)[0] << " | adapted " << probe(kProbeAdapted);
        if (g.probeValid[kProbeAdapted])
        {
            const float a = g.probeValue[kProbeAdapted];
            const float clamped = std::clamp(a, c56[2], c56[3]);
            const float E = key / (clamped + 1e-4f);
            const float unclamped = key / (a + 1e-4f);
            t << " -> E " << E << " (unclamped " << unclamped << ", " << (a < c56[2] ? "AT MIN" : a > c56[3] ? "AT MAX" : "in range")
              << ")";
            // Display value (after gamma 1/2.2, before colour adjust) for scene grey 0.18 and for the metered mean.
            auto disp = [&](float scene) {
                const float v = std::clamp(VanillaCurve(cb, E * scene), 0.0f, 1.0f);
                return std::pow(v, 1.0f / 2.2f);
            };
            t << " | display(scene 0.18) " << disp(0.18f) << " display(scene 1) " << disp(1.0f)
              << " curve(exposed 0.18) " << VanillaCurve(cb, 0.18f);
            if (g.probeValid[kProbeMeasured])
                t << " display(measured mean) " << disp(g.probeValue[kProbeMeasured]);
        }
        Log(t.str());
        std::ostringstream m;
        m << std::setprecision(4) << "colAdj colour matrix rows " << Vec(Reg(cb, 62)) << " " << Vec(Reg(cb, 63)) << " "
          << Vec(Reg(cb, 64)) << " cb71 " << Vec(Reg(cb, 71));
        if (m.str() != g.loggedColorMatrix)
        {
            Log(m.str());
            g.loggedColorMatrix = m.str();
        }
    }
    if (g.cbValid[kCalcAdaptedLum])
    {
        const auto& cb = g.cb[kCalcAdaptedLum];
        const float dt = Reg(cb, 54)[0];
        const float rate = 1.0f - std::exp2(-0.029146f * dt);
        std::ostringstream t;
        t << std::setprecision(5) << "adapt: c54 " << Vec(Reg(cb, 54)) << " blend/frame " << rate << " | measured "
          << probe(kProbeMeasured) << " prevAdapted " << probe(kProbePrevAdapted);
        Log(t.str());
    }
    if (g.cbValid[kSampleLumInitial])
    {
        const float* c56 = Reg(g.cb[kSampleLumInitial], 56);
        std::ostringstream t;
        t << std::setprecision(5) << "lumInit: c56 " << Vec(c56) << " colour scale z*w " << c56[2] * c56[3];
        Log(t.str());
    }
    if (g.cbValid[kBrightPass])
    {
        const auto& cb = g.cb[kBrightPass];
        std::ostringstream t;
        t << std::setprecision(5) << "bright: c8 " << Vec(Reg(cb, 8)) << " c11 " << Vec(Reg(cb, 11)) << " c71 "
          << Vec(Reg(cb, 71));
        Log(t.str());
    }
    if (g.cbValid[kBloom])
    {
        // The game's blur kernel (offsets c22..c36 in uv, weights c38..c52). May be FRPG_Fil_Sfx_Glow_Blur's (same
        // bytecode): the resources line for "bloom" says which render target it drew.
        const auto& cb = g.cb[kBloom];
        double sw = 0.0, m2 = 0.0;
        float sum[4]{};
        std::ostringstream o;
        o << std::setprecision(4);
        for (int i = 0; i < 15; ++i)
        {
            const float* off = Reg(cb, 22 + i);
            const float* w = Reg(cb, 38 + i);
            for (int c = 0; c < 4; ++c)
                sum[c] += w[c];
            sw += w[0];
            m2 += w[0] * (off[0] * off[0] + off[1] * off[1]);
            o << (i ? " " : "") << "(" << off[0] << "," << off[1] << ":" << w[0] << ")";
        }
        std::ostringstream t;
        t << std::setprecision(5) << "bloom kernel: weight sum " << Vec(sum) << " sigma(uv) "
          << (sw > 0.0 ? std::sqrt(m2 / sw) : 0.0) << " taps(offset:weight.x) " << o.str();
        Log(t.str());
    }
}
} // namespace

void Configure(const std::filesystem::path& root, LogFn log, ConstantsFn constants)
{
    g.log = log;
    g.constants = constants;
    g.ini = root / "dsr_tonemap.ini";
    for (int k = 0; k < kKindCount; ++k)
        g_hashes[k] = ParseHash(kKindHashes[k]);
    cas::Configure(root, log); // CAS sharpening (src/cas.cpp) runs after the ColAdj draw seen here
    std::lock_guard lock(g.mutex);
    ReadIni();
}

void OnPSSetShader(ID3D11DeviceContext* context, const std::array<uint8_t, 16>* hash)
{
    t_binding.context = context;
    t_binding.kind = kNone;
    if (!cas::InPass()) // the CAS pass's own binds (and its state restore) never arm it again
        t_binding.casColAdj = cas::Active() && hash && *hash == g_hashes[kColAdj]; // off: one atomic load
    if (!hash || !g_enabled.load(std::memory_order_relaxed))
        return;
    for (int k = 0; k < kKindCount; ++k)
        if (*hash == g_hashes[k])
        {
            t_binding.kind = k;
            return;
        }
}

namespace
{
void Recon(ID3D11DeviceContext* context, int kind)
{
    if (!g.recon || !g_armed[kind].exchange(false))
        return;

    ComPtr<ID3D11Buffer> cb0;
    context->PSGetConstantBuffers(0, 1, &cb0);
    std::array<float, kCbFloats> cb{};
    bool haveCb = false;
    if (cb0 && g.constants)
    {
        D3D11_BUFFER_DESC bd{};
        cb0->GetDesc(&bd);
        const size_t bytes = std::min<size_t>(bd.ByteWidth, sizeof(cb));
        haveCb = g.constants(cb0.Get(), cb.data(), bytes);
    }

    ID3D11ShaderResourceView* srv[6]{};
    context->PSGetShaderResources(0, 6, srv);
    ID3D11RenderTargetView* rtv = nullptr;
    context->OMGetRenderTargets(1, &rtv, nullptr);
    std::ostringstream res;
    for (int i = 0; i < 6; ++i)
        if (srv[i])
            res << "t" << i << " " << Describe(srv[i]) << "; ";
    res << "rt0 " << DescribeRtv(rtv) << "; cb0 " << (haveCb ? "snapshot" : "NO SNAPSHOT");

    {
        std::lock_guard lock(g.mutex);
        if (haveCb)
        {
            g.cb[kind] = cb;
            g.cbValid[kind] = true;
        }
        g.resources[kind] = res.str();
        if (kind == kCalcAdaptedLum)
        {
            CaptureTexel(context, srv[1], kProbeMeasured);
            CaptureTexel(context, srv[0], kProbePrevAdapted);
        }
        else if (kind == kColAdj)
            CaptureTexel(context, srv[5], kProbeAdapted);
    }
    for (auto* v : srv)
        if (v)
            v->Release();
    if (rtv)
        rtv->Release();
}


// CPU snapshot of the bound PS cb0 (the Map-hook copy). `bytes` = how much of it was read (0 = none).
bool ReadCb0(ID3D11DeviceContext* context, std::array<float, kCbFloats>& cb, UINT& bytes)
{
    bytes = 0;
    ComPtr<ID3D11Buffer> cb0;
    context->PSGetConstantBuffers(0, 1, &cb0);
    if (!cb0 || !g.constants)
        return false;
    D3D11_BUFFER_DESC bd{};
    cb0->GetDesc(&bd);
    const UINT n = std::min<UINT>(bd.ByteWidth, static_cast<UINT>(kCbFloats * sizeof(float)));
    if (!g.constants(cb0.Get(), cb.data(), n))
        return false;
    bytes = n;
    return true;
}

struct RegPatch
{
    UINT reg;
    float v[4];
};

// Binds a copy of the bound PS cb0 in which whole registers are replaced by CPU values (`patches`). Returns true when
// bound; `game` then holds a reference to the game's buffer for the restore. `sub` / `subBytes`: our buffer for this
// pass (one per pass kind).
bool BindPatchedCb0(ID3D11DeviceContext* context, ComPtr<ID3D11Buffer>& subCb, UINT& subCbBytes, const RegPatch* patches,
                    int count, ID3D11Buffer*& game)
{
    context->PSGetConstantBuffers(0, 1, &game);
    if (!game)
        return false;
    D3D11_BUFFER_DESC bd{};
    game->GetDesc(&bd);
    UINT need = 0;
    for (int i = 0; i < count; ++i)
        need = std::max(need, (patches[i].reg + 1) * 16);
    ComPtr<ID3D11DeviceContext1> context1;
    ID3D11Buffer* sub = nullptr;
    bool unsafeDeferredBox = false;
    if (bd.ByteWidth < need)
    {
        game->Release();
        game = nullptr;
        return false;
    }
    {
        std::lock_guard lock(g.mutex);
        ComPtr<ID3D11Device> device;
        context->GetDevice(&device);
        if (!subCb || subCbBytes != bd.ByteWidth)
        {
            D3D11_BUFFER_DESC d{};
            d.ByteWidth = bd.ByteWidth;
            d.Usage = D3D11_USAGE_DEFAULT;
            d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            subCb.Reset();
            if (!device || FAILED(device->CreateBuffer(&d, nullptr, &subCb)))
                subCb.Reset();
            subCbBytes = subCb ? bd.ByteWidth : 0;
        }
        if (g.driverCommandLists < 0 && device)
        {
            D3D11_FEATURE_DATA_THREADING th{};
            g.driverCommandLists =
                SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_THREADING, &th, sizeof(th))) && th.DriverCommandLists;
            Log(std::string("driver command lists: ") + (g.driverCommandLists ? "yes" : "no"));
        }
        sub = subCb.Get();
        // Without driver command lists, boxed UpdateSubresource on a deferred context is offset by the runtime (a
        // documented D3D11 quirk); rather than guess the workaround, skip the adjustment there.
        unsafeDeferredBox = g.driverCommandLists == 0 && context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED;
    }
    if (!sub || unsafeDeferredBox || FAILED(context->QueryInterface(IID_PPV_ARGS(&context1))))
    {
        game->Release();
        game = nullptr;
        return false;
    }
    // GPU copy of the game's live constants, then only the patched registers from the CPU (16-byte aligned boxes).
    context->CopyResource(sub, game);
    for (int i = 0; i < count; ++i)
    {
        D3D11_BOX box{ patches[i].reg * 16, 0, 0, (patches[i].reg + 1) * 16, 1, 1 };
        context1->UpdateSubresource1(sub, 0, &box, patches[i].v, 0, 0, 0);
    }
    context->PSSetConstantBuffers(0, 1, &sub);
    return true;
}
// Binds the GT7 ColAdj substitute and its b1 constants. The gain is solved from the game's own (unscaled) cb0, so
// ExposureEV stays a pure exposure shift on top. Returns true when substituted; `ps` / `b1` then hold the game's
// bindings (one reference each, either may be null) for the restore.

// Creates the Mode=1 programs and their b1 buffers once. Called with g.mutex held.
void EnsureBloomObjects(ID3D11DeviceContext* context)
{
    if (g.colAdjBloomPs || g.bloomCreateFailed)
        return;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    auto buffer = [&](UINT bytes, ComPtr<ID3D11Buffer>& out) {
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = bytes;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        return SUCCEEDED(device->CreateBuffer(&d, nullptr, &out));
    };
    const bool ok =
        device &&
        SUCCEEDED(device->CreatePixelShader(g_tmColAdjBloomPS, sizeof(g_tmColAdjBloomPS), nullptr, &g.colAdjBloomPs)) &&
        SUCCEEDED(device->CreatePixelShader(g_tmBrightPS, sizeof(g_tmBrightPS), nullptr, &g.brightPs)) &&
        SUCCEEDED(device->CreatePixelShader(g_tmBloomBlurPS, sizeof(g_tmBloomBlurPS), nullptr, &g.blurPs)) &&
        buffer(sizeof(BrightParams), g.brightCb) && buffer(sizeof(BlurParams), g.blurCb);
    if (!ok)
    {
        g.colAdjBloomPs.Reset();
        g.brightPs.Reset();
        g.blurPs.Reset();
        g.brightCb.Reset();
        g.blurCb.Reset();
        g.bloomCreateFailed = true;
    }
    Log(ok ? std::string("bloom Mode=1 programs created (composite, bright pass, blur)")
           : std::string("bloom Mode=1: shader / buffer creation FAILED, Mode=1 disabled"));
}

// G with VanillaCurve(G * 0.18) = 0.18 (display-linear), for the snapshot's curve. Called with g.mutex held.
float MidGain(const std::array<float, kCbFloats>& cb)
{
    std::array<float, 16> regs{};
    std::memcpy(regs.data(), Reg(cb, 54), sizeof(regs));
    if (regs == g.midGainRegs && std::isfinite(g.midGain))
        return g.midGain;
    double lo = 0.01, hi = 100.0;
    for (int i = 0; i < 60; ++i)
    {
        const double m = std::sqrt(lo * hi);
        const float v = VanillaCurve(cb, static_cast<float>(m * 0.18));
        if (!std::isfinite(v))
        {
            lo = hi = 1.0;
            break;
        }
        (v < 0.18f ? lo : hi) = m;
    }
    g.midGainRegs = regs;
    g.midGain = static_cast<float>(std::sqrt(lo * hi));
    return g.midGain;
}

float BloomScale()
{
    const float mul = g.bloomEngineMul > 0.0f ? g.bloomEngineMul
                      : (std::isfinite(g.dbgBloomMul) && g.dbgBloomMul > 0.0f) ? g.dbgBloomMul : 0.16f;
    return g.bloomStrength / mul;
}

// bloom = true: the PTDE_BLOOM permutation (Mode=1), for either curve (curve 0 = the vanilla curve code path).
bool SubstituteCurve(ID3D11DeviceContext* context, ID3D11PixelShader*& ps, ID3D11Buffer*& b1, int curve, bool bloom,
                     float bloomScale, float saturation)
{
    std::array<float, kCbFloats> cb{};
    bool haveCb = false;
    {
        ComPtr<ID3D11Buffer> cb0;
        context->PSGetConstantBuffers(0, 1, &cb0);
        D3D11_BUFFER_DESC bd{};
        if (cb0)
            cb0->GetDesc(&bd);
        constexpr UINT kNeed = 58 * 16; // through c57 (GT7 solve); through c71 when present (bloom log / far weight)
        const UINT bytes = std::min<UINT>(bd.ByteWidth, static_cast<UINT>(kCbFloats * sizeof(float)));
        haveCb = cb0 && g.constants && bd.ByteWidth >= kNeed && g.constants(cb0.Get(), cb.data(), bytes);
    }
    TmParams p{};
    ID3D11Buffer* ours = nullptr;
    ID3D11PixelShader* oursPs = nullptr;
    {
        std::lock_guard lock(g.mutex);
        if (!g.gt7Ps && !g.gt7CreateFailed)
        {
            ComPtr<ID3D11Device> device;
            context->GetDevice(&device);
            D3D11_BUFFER_DESC d{};
            d.ByteWidth = sizeof(TmParams);
            d.Usage = D3D11_USAGE_DEFAULT;
            d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            const bool ok = device &&
                            SUCCEEDED(device->CreatePixelShader(g_tmColAdjPS, sizeof(g_tmColAdjPS), nullptr, &g.gt7Ps)) &&
                            SUCCEEDED(device->CreateBuffer(&d, nullptr, &g.gt7Cb));
            if (!ok)
            {
                g.gt7Ps.Reset();
                g.gt7Cb.Reset();
                g.gt7CreateFailed = true;
            }
            Log(ok ? "GT7 ColAdj substitute created (" + std::to_string(sizeof(g_tmColAdjPS)) + " bytes)"
                   : std::string("GT7 ColAdj substitute: shader / buffer creation FAILED, Curve=1 disabled"));
        }
        if (bloom)
            EnsureBloomObjects(context);
        if (curve == 2 && !g.ptdePs && !g.ptdeCreateFailed)
        {
            ComPtr<ID3D11Device> device;
            context->GetDevice(&device);
            const bool ok =
                device &&
                SUCCEEDED(device->CreatePixelShader(g_tmColAdjPtdePS, sizeof(g_tmColAdjPtdePS), nullptr, &g.ptdePs)) &&
                SUCCEEDED(device->CreatePixelShader(g_tmColAdjPtdeBloomPS, sizeof(g_tmColAdjPtdeBloomPS), nullptr,
                                                    &g.ptdeBloomPs));
            if (!ok)
            {
                g.ptdePs.Reset();
                g.ptdeBloomPs.Reset();
                g.ptdeCreateFailed = true;
            }
            Log(ok ? std::string("PTDE ColAdj substitutes created (Curve=2, plain + Mode=1 composite)")
                   : std::string("PTDE ColAdj substitute: shader creation FAILED, Curve=2 disabled"));
        }
        if (!g.gt7Ps || (bloom && !g.colAdjBloomPs) || (curve == 2 && !g.ptdePs))
        {
            (curve == 2 ? g_ptdeFailed : bloom ? g_bloomFailed : g_gt7Failed).fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        if (curve == 2)
        {
            // G from the game's own (unscaled) curve registers; without a snapshot keep the last solve, else Hable W=4.
            float G = haveCb ? MidGain(cb) : g.midGain;
            if (!haveCb)
                g_ptdeNoSnapshot.fetch_add(1, std::memory_order_relaxed);
            if (!(std::isfinite(G) && G > 0.0f))
                G = 2.368f;
            p = TmParams{};
            p.curve = 2u;
            p.gain = 1.0f / G;
            p.peak = g.ptdeShoulder;
            p.outScale = g.ptdeBleach;
            p.pad0 = bloom ? bloomScale : 0.0f;
            ours = g.gt7Cb.Get();
            oursPs = bloom ? g.ptdeBloomPs.Get() : g.ptdePs.Get();
        }
        else if (curve == 0)
        {
            p = TmParams{};
            p.curve = 0u;
            p.pad0 = bloom ? bloomScale : 0.0f;
            ours = g.gt7Cb.Get();
            // curve 0: the bloom permutation, or the plain substitute (its gCurve 0 path is the vanilla curve) for Saturation
            oursPs = bloom ? g.colAdjBloomPs.Get() : g.gt7Ps.Get();
        }
        else
        {
        gt7::Params q = gt7::Make(g.gt7PeakNits, g.gt7PaperWhiteNits, g.gt7Blend, g.gt7Gain);
        if (g.gt7MatchMidGrey)
        {
            if (haveCb)
            {
                std::array<float, 16> curveRegs{};
                std::memcpy(curveRegs.data(), Reg(cb, 54), sizeof(curveRegs));
                const float key = Reg(cb, 54)[0];
                // Re-solve only when the map's curve / key or the GT7 settings change (~50 curve evaluations).
                const bool settings = q.peak != g.gt7Settings.peak || q.outScale != g.gt7Settings.outScale ||
                                      q.blend != g.gt7Settings.blend;
                if (curveRegs != g.gt7Curve || settings || g.gt7Key != key)
                {
                    const float target = std::clamp(VanillaCurve(cb, key), 0.0f, 1.0f);
                    const float gain = std::isfinite(target) ? gt7::SolveGain(q, key, target) : 1.0f;
                    g.gt7SolvedGain = std::isfinite(gain) && gain > 0.0f ? gain : 1.0f;
                    g.gt7Curve = curveRegs;
                    g.gt7Settings = q;
                    g.gt7Target = target;
                    g.gt7Key = key;
                }
            }
            q.gain = g.gt7SolvedGain; // no snapshot this draw: keep the last solve
        }
        else
            g.gt7SolvedGain = q.gain;
        p = { 1u, q.gain, q.peak, q.outScale, q.midPoint, q.toe, q.linearEnd, q.blend,
              q.kA, q.kB, q.kC, q.peakUcs, q.fadeStart, q.fadeEnd, bloom ? bloomScale : 0.0f, 0.0f };
        ours = g.gt7Cb.Get();
        oursPs = bloom ? g.colAdjBloomPs.Get() : g.gt7Ps.Get();
        }
    }
    p.pad1 = saturation - 1.0f; // coladj.hlsl gPad.y: 0 = vanilla (exact), else adj += gPad.y * (adj - luma)
    context->PSGetShader(&ps, nullptr, nullptr);
    context->PSGetConstantBuffers(1, 1, &b1);
    context->UpdateSubresource(ours, 0, nullptr, &p, 0, 0); // whole buffer: no deferred-context box quirk
    context->PSSetConstantBuffers(1, 1, &ours);
    context->PSSetShader(oursPs, nullptr, 0); // (the PSSetShader hook now sees an unknown program; restored after)
    if (curve == 1)
        g_gt7Applied.fetch_add(1, std::memory_order_relaxed);
    if (curve == 2)
        g_ptdeApplied.fetch_add(1, std::memory_order_relaxed);
    if (bloom)
        g_bloomColAdj.fetch_add(1, std::memory_order_relaxed);
    return true;
}

// ---- Bloom chain trace --------------------------------------------------------------------------------------------
// From a bright-pass draw to the next ColAdj draw on the same context, every draw records (render target 0, PS
// inputs t0..t3, program). At ColAdj the trace walks back from ColAdj's t1 (the bloom it composites) through the
// writers of the textures each step read, to the bright pass. The bright-pass and bloom-blur draws on that path are
// the ones Mode=1 substitutes (from the next frame on): FRPG_Fil_Bloom shares its bytecode with
// FRPG_Fil_Sfx_Glow_Blur, and some frames have a second bright-pass draw, so the hash alone does not identify them.
struct Edge
{
    ComPtr<ID3D11Resource> rt;
    std::array<ComPtr<ID3D11Resource>, 4> in;
    int kind = kNone;
    UINT w = 0, h = 0;
};
struct Trace
{
    ID3D11DeviceContext* context = nullptr;
    bool active = false;
    uint32_t startFrame = 0;
    bool brightSubstituted = false; // the Mode=1 bright pass drew in this window: the composite may go display-space
    std::vector<Edge> edges;
};
thread_local Trace t_trace;
constexpr size_t kMaxEdges = 256;    // the bright -> ColAdj window is expected to hold ~10 draws
constexpr uint32_t kChainLife = 2;   // presents a traced chain stays valid without a ColAdj reconfirming it

// Called with g.mutex held.
bool ChainFresh() { return g.chainValid && g_present.load() - g.chainFrame <= kChainLife; }

ComPtr<ID3D11Resource> ResourceOf(ID3D11View* view)
{
    ComPtr<ID3D11Resource> r;
    if (view)
        view->GetResource(&r);
    return r;
}

// Render target 0 of the current draw (resource + size).
ComPtr<ID3D11Resource> CurrentRt(ID3D11DeviceContext* context, UINT* w = nullptr, UINT* h = nullptr)
{
    ComPtr<ID3D11RenderTargetView> rtv;
    context->OMGetRenderTargets(1, &rtv, nullptr);
    ComPtr<ID3D11Resource> r = ResourceOf(rtv.Get());
    ComPtr<ID3D11Texture2D> tex;
    if (r && SUCCEEDED(r.As(&tex)) && tex)
    {
        D3D11_TEXTURE2D_DESC d{};
        tex->GetDesc(&d);
        if (w)
            *w = d.Width;
        if (h)
            *h = d.Height;
    }
    return r;
}

void TraceRecord(ID3D11DeviceContext* context, int kind)
{
    Edge e;
    e.kind = kind;
    e.rt = CurrentRt(context, &e.w, &e.h);
    ID3D11ShaderResourceView* srv[4]{};
    context->PSGetShaderResources(0, 4, srv);
    for (int i = 0; i < 4; ++i)
        if (srv[i])
        {
            e.in[i] = ResourceOf(srv[i]);
            srv[i]->Release();
        }
    t_trace.edges.push_back(std::move(e));
}

void TraceDraw(ID3D11DeviceContext* context, int kind)
{
    const uint32_t frame = g_present.load();
    if (kind == kBrightPass && (t_trace.context != context || !t_trace.active || t_trace.startFrame != frame))
    {
        // While a chain is known, only its own bright pass opens a window (keeps the per-draw queries off a second,
        // unrelated bright pass); with none known (start-up, expired), any bright pass does.
        bool start = true;
        {
            std::lock_guard lock(g.mutex);
            if (ChainFresh())
                start = CurrentRt(context).Get() == g.chainBrightRt.Get();
        }
        if (start || t_trace.context != context || t_trace.startFrame != frame)
        {
            t_trace.context = context;
            t_trace.active = start;
            t_trace.startFrame = frame;
            t_trace.brightSubstituted = false;
            t_trace.edges.clear();
        }
    }
    if (!t_trace.active || t_trace.context != context || kind == kColAdj)
        return;
    if (t_trace.edges.size() >= kMaxEdges)
    {
        t_trace.active = false;
        t_trace.edges.clear();
        return;
    }
    TraceRecord(context, kind);
}

std::string KindName(int kind) { return kind == kNone ? std::string("other") : std::string(kKindNames[kind]); }

// At the ColAdj draw: walk back from its t1. Updates the chain result (under g.mutex).
void TraceFinish(ID3D11DeviceContext* context)
{
    if (t_trace.context != context || !t_trace.active)
    {
        std::lock_guard lock(g.mutex);
        ++g.chainFailures;
        return;
    }
    t_trace.active = false;
    ComPtr<ID3D11ShaderResourceView> bloomSrv;
    context->PSGetShaderResources(1, 1, &bloomSrv);
    std::vector<ComPtr<ID3D11Resource>> needed;
    if (auto r = ResourceOf(bloomSrv.Get()))
        needed.push_back(r);
    std::vector<const Edge*> path; // reverse order
    const Edge* bright = nullptr;
    for (size_t i = t_trace.edges.size(); i-- > 0 && !needed.empty();)
    {
        const Edge& e = t_trace.edges[i];
        auto it = std::find_if(needed.begin(), needed.end(), [&](const auto& r) { return r.Get() == e.rt.Get(); });
        if (!e.rt || it == needed.end())
            continue;
        needed.erase(it);
        path.push_back(&e);
        if (e.kind == kBrightPass)
        {
            bright = &e;
            break;
        }
        // Known filter programs read t0 only (asm); an unknown program may combine several inputs.
        const size_t inputs = e.kind == kNone ? e.in.size() : 1;
        for (size_t k = 0; k < inputs; ++k)
        {
            const auto& in = e.in[k];
            if (in && std::none_of(needed.begin(), needed.end(), [&](const auto& r) { return r.Get() == in.Get(); }))
                needed.push_back(in);
        }
    }
    std::lock_guard lock(g.mutex);
    if (!bright)
    {
        ++g.chainFailures;
        t_trace.edges.clear();
        return;
    }
    std::ostringstream d;
    g.chainBlurRts.clear();
    for (size_t i = path.size(); i-- > 0;)
    {
        const Edge* e = path[i];
        d << KindName(e->kind) << " " << e->w << "x" << e->h << (i ? " -> " : "");
        if (e->kind == kBloom)
            g.chainBlurRts.push_back(e->rt);
    }
    d << " -> colAdj t1 (" << t_trace.edges.size() << " draws traced since the bright pass)";
    g.chainBrightRt = bright->rt;
    g.chainDesc = d.str();
    g.chainFrame = g_present.load();
    g.chainValid = true;
    t_trace.edges.clear();
}

// Mode=1, every ColAdj draw: the game's cb0 (exposure key / clamp / curve / bloom weights) and the adapted-luminance
// texture at t5, for the next bright pass (which runs before ColAdj and whose cb0 lacks them).
// Returns true when the snapshot covers c71 (the row lookup reads c54 / c56 / c71).
bool SnapshotColAdj(ID3D11DeviceContext* context)
{
    std::array<float, kCbFloats> cb{};
    bool haveCb = false;
    UINT bytes = 0;
    ComPtr<ID3D11Buffer> cb0;
    context->PSGetConstantBuffers(0, 1, &cb0);
    if (cb0 && g.constants)
    {
        D3D11_BUFFER_DESC bd{};
        cb0->GetDesc(&bd);
        bytes = std::min<UINT>(bd.ByteWidth, static_cast<UINT>(kCbFloats * sizeof(float)));
        haveCb = bytes >= 58 * 16 && g.constants(cb0.Get(), cb.data(), bytes);
    }
    ComPtr<ID3D11ShaderResourceView> t5;
    context->PSGetShaderResources(5, 1, &t5);
    std::lock_guard lock(g.mutex);
    if (haveCb)
    {
        g.colAdjCb = cb;
        g.colAdjCbValid = true;
    }
    if (t5)
        g.adaptedSrv = t5;
    return haveCb && bytes >= 72 * 16;
}

// Called with g.mutex held.
bool InChain(ID3D11Resource* rt, int kind)
{
    if (!rt || !ChainFresh())
        return false;
    if (kind == kBrightPass)
        return g.chainBrightRt.Get() == rt;
    return std::any_of(g.chainBlurRts.begin(), g.chainBlurRts.end(), [&](const auto& r) { return r.Get() == rt; });
}

// Mode=1 bright pass: binds bright.hlsl, its b1 and the adapted-luminance texture at t5. Returns true when bound;
// ps / b1 / t5 then hold the game's bindings for the restore.
bool SubstituteBright(ID3D11DeviceContext* context, ID3D11PixelShader*& ps, ID3D11Buffer*& b1,
                      ID3D11ShaderResourceView*& t5)
{
    BrightParams p{};
    ID3D11Buffer* ours = nullptr;
    ID3D11PixelShader* oursPs = nullptr;
    ComPtr<ID3D11ShaderResourceView> adapted;
    {
        std::lock_guard lock(g.mutex);
        EnsureBloomObjects(context);
        if (!g.brightPs || !g.colAdjCbValid || !g.adaptedSrv)
        {
            g_bloomSkipped.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        const auto& cb = g.colAdjCb;
        const float G = MidGain(cb);
        p.key = Reg(cb, 54)[0] * g_scale.load(std::memory_order_relaxed);
        // The composite's exposure limits ([AutoExposure] MinEV / MaxEV; the game's when neutral).
        const autoexp::Clamp lim = autoexp::MoveClamp(g.autoexp, Reg(cb, 56)[2], Reg(cb, 56)[3]);
        p.minLum = lim.minLum;
        p.maxLum = lim.maxLum;
        p.invMidGain = G > 0.0f && std::isfinite(G) ? 1.0f / G : 1.0f;
        p.bias = g.bloomBias;
        ours = g.brightCb.Get();
        oursPs = g.brightPs.Get();
        adapted = g.adaptedSrv;
    }
    context->PSGetShader(&ps, nullptr, nullptr);
    context->PSGetConstantBuffers(1, 1, &b1);
    context->PSGetShaderResources(5, 1, &t5);
    context->UpdateSubresource(ours, 0, nullptr, &p, 0, 0);
    context->PSSetConstantBuffers(1, 1, &ours);
    ID3D11ShaderResourceView* a = adapted.Get();
    context->PSSetShaderResources(5, 1, &a);
    context->PSSetShader(oursPs, nullptr, 0);
    g_bloomBright.fetch_add(1, std::memory_order_relaxed);
    if (t_trace.context == context && t_trace.active)
        t_trace.brightSubstituted = true;
    return true;
}

// Mode=1 bloom blur: bloomblur.hlsl with the width factor for this draw's render target size.
bool SubstituteBlur(ID3D11DeviceContext* context, UINT w, UINT h, ID3D11PixelShader*& ps, ID3D11Buffer*& b1)
{
    BlurParams p{};
    ID3D11Buffer* ours = nullptr;
    ID3D11PixelShader* oursPs = nullptr;
    {
        std::lock_guard lock(g.mutex);
        EnsureBloomObjects(context);
        if (!g.blurPs || !w || !h)
            return false;
        // Mode 1: x PTDE's on-screen width; Mode 0: x the game's own kernel.
        bloommodel::BlurScale(g.bloom, w, h, p.scaleX, p.scaleY);
        if (bloommodel::BlurIsIdentity(p.scaleX, p.scaleY))
            return false; // the game's own kernel already is the requested width
        ours = g.blurCb.Get();
        oursPs = g.blurPs.Get();
    }
    context->PSGetShader(&ps, nullptr, nullptr);
    context->PSGetConstantBuffers(1, 1, &b1);
    context->UpdateSubresource(ours, 0, nullptr, &p, 0, 0);
    context->PSSetConstantBuffers(1, 1, &ours);
    context->PSSetShader(oursPs, nullptr, 0);
    g_bloomBlur.fetch_add(1, std::memory_order_relaxed);
    return true;
}

// The engine bloom multiplier the Mode 1 composite divides out (EngineMul, else the live m_dbg value, else 0.16).
// Called with g.mutex held.
float EngineMul()
{
    return g.bloomEngineMul > 0.0f ? g.bloomEngineMul
           : (std::isfinite(g.dbgBloomMul) && g.dbgBloomMul > 0.0f) ? g.dbgBloomMul : 0.16f;
}

// Bloom-field signature of a bright-pass cb0 (c11 / c71 carry all six fields), for the identity test.
bloommodel::Sig BrightSig(const float* c11, const float* c71, float engineMul)
{
    const float c56[4] = { c11[1], 0.0f, 0.0f, 0.0f };
    const float c54[4] = {};
    return bloommodel::SigFromCb(c11, c54, c56, c71, engineMul);
}

// ColAdj, every draw while enabled: look up the ToneMap row from this frame's bloom values (ColAdj cb0 + the chained
// bright pass's c11). Called with g.mutex held; g.colAdjCb holds this draw's snapshot.
void ResolveRow()
{
    const float* c71 = Reg(g.colAdjCb, 71);
    const float* c11 = nullptr;
    if (g.brightRegsFrame == g_present.load() && std::memcmp(g.brightRegs.data() + 4, c71, 16) == 0)
        c11 = g.brightRegs.data();
    const bloommodel::Sig s =
        bloommodel::SigFromCb(c11, Reg(g.colAdjCb, 54), Reg(g.colAdjCb, 56), c71, EngineMul());
    g.resolved = g.resolver.Update(s);
    g_how[static_cast<int>(g.resolved.how)].fetch_add(1, std::memory_order_relaxed);
    if (g.resolved.how == bloommodel::How::Exact && (g.resolved.set == 1 || g.resolved.set == 2))
        g.paramSet = g.resolved.set; // a row whose bloom values differ between the two DrawParam sets
}

// Bright pass cb0 rewrite (bloom_model.h MakeBrightPatch): Mode 0 ThresholdBias, Mode 1 the row's PTDE values.
// Returns false when a rewrite was needed but could not be bound (or Mode 1 has no row); true otherwise, with
// `bound` = our buffer is bound and `game` holds the game's for the restore.
bool BrightCb0(ID3D11DeviceContext* context, ID3D11Buffer*& game, bool& bound)
{
    bound = false;
    std::array<float, kCbFloats> cb{};
    UINT bytes = 0;
    if (!ReadCb0(context, cb, bytes) || bytes < 72 * 16)
    {
        // Without the values there is nothing to rewrite from. Mode 1 on the PTDE DrawParams needs no rewrite
        // (as before this build); anything else skips.
        std::lock_guard lock(g.mutex);
        if (g.bloom.mode == 1 && g.paramSet == 2)
            return true;
        g_cbFailed.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    bloommodel::BrightPatch p;
    {
        std::lock_guard lock(g.mutex);
        std::memcpy(g.brightRegs.data(), Reg(cb, 11), 16);
        std::memcpy(g.brightRegs.data() + 4, Reg(cb, 71), 16);
        g.brightRegsFrame = g_present.load();
        const float mul = EngineMul();
        if (g.bloom.mode == 1 && !g.resolved.valid())
        {
            g_noRow.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        const bool identity = g.bloom.mode == 1 &&
                              bloommodel::IsIdentity(g.resolved, BrightSig(Reg(cb, 11), Reg(cb, 71), mul));
        p = bloommodel::MakeBrightPatch(g.bloom, Reg(cb, 11), Reg(cb, 71), &g.resolved, identity, mul);
    }
    if (!p.any)
        return true;
    RegPatch regs[2] = { { 11, {} }, { 71, {} } };
    std::memcpy(regs[0].v, p.c11, 16);
    std::memcpy(regs[1].v, p.c71, 16);
    if (!BindPatchedCb0(context, g.brightSubCb, g.brightSubCbBytes, regs, 2, game))
    {
        g_cbFailed.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    bound = true;
    g_cbBright.fetch_add(1, std::memory_order_relaxed);
    return true;
}

// [AutoExposure] adapt pass: binds a cb0 copy whose c54.x is the patched speed term (0 = locked). Returns true when
// bound; `game` then holds the game's buffer for the restore.
bool AdaptCb0(ID3D11DeviceContext* context, ID3D11Buffer*& game)
{
    std::array<float, kCbFloats> cb{};
    UINT bytes = 0;
    if (!ReadCb0(context, cb, bytes) || bytes < 55 * 16)
    {
        g_aeAdaptFailed.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    RegPatch reg{ 54, {} };
    std::memcpy(reg.v, Reg(cb, 54), 16);
    {
        std::lock_guard lock(g.mutex);
        if (!autoexp::AdaptActive(g.autoexp))
            return false;
        reg.v[0] = autoexp::SpeedTerm(g.autoexp, Reg(cb, 54)[0]);
        g.aeGameSpeed = Reg(cb, 54)[0];
        g.aeTerm = reg.v[0];
    }
    if (!BindPatchedCb0(context, g.adaptSubCb, g.adaptSubCbBytes, &reg, 1, game))
    {
        g_aeAdaptFailed.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    g_aeAdaptApplied.fetch_add(1, std::memory_order_relaxed);
    return true;
}
} // namespace

DrawScope::DrawScope(ID3D11DeviceContext* context)
{
    if (t_binding.casColAdj && t_binding.context == context && !cas::InPass())
    {
        casContext_ = context; // sharpen after this draw (destructor)
        t_binding.casColAdj = false;
    }
    if (!g_enabled.load(std::memory_order_relaxed))
        return;
    const int kind = t_binding.context == context ? t_binding.kind : kNone;
    const bool trace = g_trace.load(std::memory_order_relaxed);
    if (trace && (kind != kNone || (t_trace.active && t_trace.context == context)))
        TraceDraw(context, kind); // kNone: an unknown program inside the bloom chain window
    if (kind == kNone)
        return;
    g_draws[kind].fetch_add(1, std::memory_order_relaxed);
    Recon(context, kind); // before the substitution, so the log shows the game's own values
    if (kind == kCalcAdaptedLum)
    {
        // [AutoExposure] AdaptSpeed / Lock: the game's program with c54.x (adaptSpeed) rewritten.
        if (g_aeAdapt.load(std::memory_order_relaxed) && AdaptCb0(context, restore_))
        {
            context_ = context;
            substituted_ = true;
        }
        return;
    }
    const bool bloom = g_bloomMode.load(std::memory_order_relaxed) == 1;
    const bool bloomActive = g_bloomActive.load(std::memory_order_relaxed);
    if (kind == kBrightPass || kind == kBloom)
    {
        // Blur draws count only inside the bright-pass -> ColAdj window of this context (a pooled render target
        // can also be written by the SFX glow blur, which shares the program, elsewhere in the frame).
        if (!bloomActive || (kind == kBloom && !(t_trace.active && t_trace.context == context)))
            return;
        UINT w = 0, h = 0;
        ComPtr<ID3D11Resource> rt = CurrentRt(context, &w, &h);
        bool chained, mode0Bright, mode0Blur;
        {
            std::lock_guard lock(g.mutex);
            chained = InChain(rt.Get(), kind);
            mode0Bright = bloommodel::Mode0Bright(g.bloom);
            mode0Blur = bloommodel::Mode0Blur(g.bloom);
        }
        if (!chained)
            return;
        if (kind == kBloom)
        {
            if ((bloom || mode0Blur) && SubstituteBlur(context, w, h, restorePs_, restoreB1_))
            {
                context_ = context;
                curveSubstituted_ = true;
            }
            return;
        }
        if (!bloom)
        {
            // Mode 0: ThresholdBias rewrites c11.x / c71.x for the game's own bright pass.
            bool bound = false;
            if (mode0Bright && BrightCb0(context, restore_, bound) && bound)
            {
                context_ = context;
                substituted_ = true;
            }
            return;
        }
        // Mode 1: bright.hlsl, and cb0 with the row's PTDE values when the vanilla-bloom DrawParams are installed.
        if (!SubstituteBright(context, restorePs_, restoreB1_, restoreT5_))
            return;
        bool bound = false;
        if (!BrightCb0(context, restore_, bound))
        {
            // No row / no rewrite: undo, so this frame runs the vanilla chain (the composite then stays vanilla too).
            context->PSSetShaderResources(5, 1, &restoreT5_);
            context->PSSetConstantBuffers(1, 1, &restoreB1_);
            context->PSSetShader(restorePs_, nullptr, 0);
            for (IUnknown* u : { static_cast<IUnknown*>(restoreT5_), static_cast<IUnknown*>(restoreB1_),
                                 static_cast<IUnknown*>(restorePs_) })
                if (u)
                    u->Release();
            restoreT5_ = nullptr;
            restoreB1_ = nullptr;
            restorePs_ = nullptr;
            if (t_trace.context == context)
                t_trace.brightSubstituted = false;
            return;
        }
        context_ = context;
        curveSubstituted_ = true;
        t5Substituted_ = true;
        substituted_ = bound;
        return;
    }
    if (kind != kColAdj)
        return;
    // Display-space composite only on bloom the Mode=1 bright pass produced (this window, this context); otherwise
    // (first frames, trace lost, chain expired) this ColAdj stays vanilla / GT7 so the game's linear bloom is not
    // reinterpreted.
    const bool displayBloom = bloom && t_trace.context == context && t_trace.active && t_trace.brightSubstituted;
    if (trace)
        TraceFinish(context);
    // The next frame's bright pass needs this frame's exposure inputs; the row lookup needs the bloom values.
    const bool haveCb = SnapshotColAdj(context);
    if (haveCb)
    {
        std::lock_guard lock(g.mutex);
        ResolveRow();
    }
    if (bloom && !displayBloom)
        g_bloomSkipped.fetch_add(1, std::memory_order_relaxed);
    // Curve first: its auto-gain reads the game's unscaled key from the cb0 still bound.
    const int curve = g_curve.load(std::memory_order_relaxed);
    const float saturation = g_saturation.load(std::memory_order_relaxed);
    if (curve != 0 || displayBloom || saturation != 1.0f)
    {
        float bloomScale = 0.0f;
        if (displayBloom)
        {
            std::lock_guard lock(g.mutex);
            bloomScale = BloomScale();
        }
        if (SubstituteCurve(context, restorePs_, restoreB1_, curve, displayBloom, bloomScale, saturation))
        {
            context_ = context;
            curveSubstituted_ = true;
        }
    }
    // cb0 copy: ExposureEV (c54.x) and the bloom weights (c56.x / c71.y: Mode 0 sliders, Mode 1 the row's PTDE
    // weights and Near/FarStrength), in one buffer, from the snapshot of the game's cb0 taken above.
    const float scale = g_scale.load(std::memory_order_relaxed);
    RegPatch regs[3]{};
    int n = 0;
    bool ev = false, weights = false, clamp = false;
    {
        std::lock_guard lock(g.mutex);
        const auto& cb = g.colAdjCb;
        if (scale != 1.0f)
        {
            if (g.colAdjCbValid && haveCb)
            {
                regs[n].reg = kKeyRegister;
                std::memcpy(regs[n].v, Reg(cb, kKeyRegister), 16);
                regs[n++].v[0] *= scale;
                ev = true;
            }
            else
                g_subNoSnapshot.fetch_add(1, std::memory_order_relaxed);
        }
        if (bloomActive && haveCb)
        {
            const float mul = EngineMul();
            const bloommodel::Sig s = bloommodel::SigFromCb(nullptr, Reg(cb, 54), Reg(cb, 56), Reg(cb, 71), mul);
            const bool identity = bloommodel::IsIdentity(g.resolved, s);
            const auto p = bloommodel::MakeColAdjPatch(g.bloom, Reg(cb, 56), Reg(cb, 71), displayBloom, &g.resolved,
                                                       identity, mul);
            if (p.any)
            {
                regs[n].reg = 56;
                std::memcpy(regs[n++].v, p.c56, 16);
                regs[n].reg = 71;
                std::memcpy(regs[n++].v, p.c71, 16);
                weights = true;
            }
        }
        // [AutoExposure] MinEV / MaxEV: c56.zw (exposure limits), merged into the bloom c56 rewrite when there is one
        // (its zw are the game's).
        if (g_aeClamp.load(std::memory_order_relaxed) && autoexp::ClampActive(g.autoexp))
        {
            if (g.colAdjCbValid && haveCb)
            {
                RegPatch* r56 = nullptr;
                for (int i = 0; i < n; ++i)
                    if (regs[i].reg == 56)
                        r56 = &regs[i];
                if (!r56)
                {
                    r56 = &regs[n++];
                    r56->reg = 56;
                    std::memcpy(r56->v, Reg(cb, 56), 16);
                }
                const autoexp::Clamp lim = autoexp::MoveClamp(g.autoexp, Reg(cb, 56)[2], Reg(cb, 56)[3]);
                r56->v[2] = lim.minLum;
                r56->v[3] = lim.maxLum;
                g.aeGameMin = Reg(cb, 56)[2];
                g.aeGameMax = Reg(cb, 56)[3];
                g.aeMin = lim.minLum;
                g.aeMax = lim.maxLum;
                g.aeKey = Reg(cb, 54)[0];
                g.aeCollapsed = lim.collapsed;
                clamp = true;
            }
            else
                g_aeClampFailed.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (n > 0)
    {
        if (BindPatchedCb0(context, g.subCb, g.subCbBytes, regs, n, restore_))
        {
            context_ = context;
            substituted_ = true;
            if (ev)
                g_subApplied.fetch_add(1, std::memory_order_relaxed);
            if (weights)
                g_cbColAdj.fetch_add(1, std::memory_order_relaxed);
            if (clamp)
                g_aeClampApplied.fetch_add(1, std::memory_order_relaxed);
        }
        else
        {
            if (ev)
                g_subFailed.fetch_add(1, std::memory_order_relaxed);
            if (weights)
                g_cbFailed.fetch_add(1, std::memory_order_relaxed);
            if (clamp)
                g_aeClampFailed.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

DrawScope::~DrawScope()
{
    if (substituted_)
    {
        context_->PSSetConstantBuffers(0, 1, &restore_);
        restore_->Release();
    }
    if (t5Substituted_)
    {
        context_->PSSetShaderResources(5, 1, &restoreT5_);
        if (restoreT5_)
            restoreT5_->Release();
    }
    if (curveSubstituted_)
    {
        context_->PSSetConstantBuffers(1, 1, &restoreB1_);
        context_->PSSetShader(restorePs_, nullptr, 0); // through the hook: the binding is the game's program again
        if (restoreB1_)
            restoreB1_->Release();
        if (restorePs_)
            restorePs_->Release();
    }
    if (casContext_)
    {
        cas::AfterColAdj(casContext_); // after the game's ColAdj draw and our own restores: the final image
        t_binding.casColAdj = false;   // the restore above re-binds ColAdj through the hook: one pass per draw
    }
}

void OnPresent(ID3D11DeviceContext* immediate)
{
    const uint32_t frame = g_present.fetch_add(1) + 1;
    cas::OnPresent();
    using Clock = std::chrono::steady_clock;
    static Clock::time_point last = Clock::now();
    std::lock_guard lock(g.mutex);
    static IniStamp stamp; // under g.mutex
    if (frame % 120 == 0 && stamp.Changed(g.ini))
        ReadIni();
    if (!g.recon)
    {
        LogAutoExposure(false); // effective values on change
        // Substitution counts without recon: once ~10 s after a (re)configure, then every 3600 presents.
        if ((g.curve != 0 || g.exposureEV != 0.0f || g_bloomActive.load() || g_aeAdapt.load() || g_aeClamp.load()) &&
            static_cast<int32_t>(frame - g_statsDue.load()) >= 0)
        {
            g_statsDue = frame + 3600;
            if (g.exposureEV != 0.0f)
            {
                std::ostringstream t;
                t << std::setprecision(4) << "ExposureEV " << g.exposureEV << " (x" << g_scale.load() << "): applied "
                  << g_subApplied.exchange(0) << ", skipped no snapshot " << g_subNoSnapshot.exchange(0)
                  << ", failed " << g_subFailed.exchange(0) << " (since the last line)";
                Log(t.str());
            }
            LogGt7Stats();
            LogPtdeStats();
            LogBloomStats();
            LogAutoExposure(true);
        }
        return;
    }
    if (immediate)
        ReadStaging(immediate);
    const auto now = Clock::now();
    if (std::chrono::duration<double>(now - last).count() < g.logSeconds)
        return;
    last = now;
    LogFrame();
    for (auto& a : g_armed)
        a = true;
}
}
