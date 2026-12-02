// Volumetric fog: froxel inject / integrate / composite at the TAA point, lit by the map's own sun through the
// game's shadow atlas. Design, maths and resources: docs/vol-fog.md. Shaders: shaders/vol/*.hlsl (precompiled).
#include "vol_fog.h"

#include "vol/generated/g_volCompositePS.h"
#include "vol/generated/g_volFullVS.h"
#include "vol/generated/g_volGate0PS.h"
#include "vol/generated/g_volGate0VS.h"
#include "vol/generated/g_volInject.h"
#include "vol/generated/g_volIntegrate.h"
#include "vol/generated/g_volMeasure.h"

#include <DirectXMath.h>
#include <wrl/client.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <sstream>

namespace vol::fog
{
namespace
{
using Microsoft::WRL::ComPtr;
using DirectX::XMFLOAT4X4;

// ------------------------------------------------------------------------------------------------ settings
struct Settings
{
    bool fog = true, sun = true;
    // SunlessShadowW=1: ShadowColor.w > 0.01 on most cascaded draws also counts as sunless (old rule). Off by
    // default: Oolacile Sanctuary (a12) has a real sun with ShadowColor (0.72,0.72,0.72,0.072); the Tomb is caught
    // by its dummy straight-down ShadowLightDir anyway.
    bool sunlessShadowW = false;
    float density = 0.003f, heightFalloff = 0.04f, heightOffset = 0.0f, anisotropy = 0.4f;
    // Round 2 (docs/vol-fog.md section 7): Calibrate=1 makes SunIntensity a multiple of the measured sun unit
    // (sunlit minus shadowed surface luminance) and AmbientIntensity of the ambient unit (shadowed surface
    // luminance); Calibrate=0 = absolute (v1) units.
    bool calibrate = true;
    float sunIntensity = 0.75f, sunSaturation = 0.35f, ambientIntensity = 0.5f;
    float calibrationTime = 4.0f;
    bool sunColorAuto = true;
    // SunColor=auto (0): light bank EnvDifMapMulCol (what the lit shaders multiply the shadowed diffuse cube by:
    // the sun's colour), else white; scatter (1): LsSunColor; spclight (2): SpcLightCol (unused by the lit shaders).
    int sunColorSource = 0;
    float sunChroma = 1.0f; // SunChroma: 0 = white, 1 = the bank colour's full chroma, up to 2 = exaggerated
    // SunChromaMax: cap on the sun tint's saturation (HSV, (max-min)/max at unit luminance) after SunChroma.
    // Tints above it are pulled toward white until they reach it; tints below are untouched. 1 = no cap.
    float sunChromaMax = 1.0f;
    float sunColor[3] = { 1, 1, 1 };
    bool tintFromFog = true, useExposure = true;
    float maxDistance = 150.0f, farAmount = 1.0f;
    float farFadeStart = 0.0f, farFadeLength = 25.0f, farDensity = 0.25f, farFadeNoSun = 40.0f;
    float noise = 0.3f, noiseScale = 12.0f, wind[3] = { 0.6f, 0.0f, 0.25f };
    float history = 0.9f;
    float uncoveredSun = 0.15f, edgeFade = 0.1f;
    bool filter = true; // Filter: 1 = cubic B-spline upsampling of the froxel volume in the composite (x/y)
    bool jitter = true;
    int gridX = 320, gridY = 180, gridZ = 96;
    bool diagnostics = false;
    float jumpMeters = 40.0f;
};

LogFn g_log = nullptr;
Settings g_s;
std::atomic_bool g_fogEnabled = true;

void Log(const std::string& text)
{
    if (g_log)
        g_log("[vol] " + text);
}

float IniFloat(const std::filesystem::path& ini, const wchar_t* key, float fallback, float lo, float hi)
{
    wchar_t buf[64]{};
    GetPrivateProfileStringW(L"Vol", key, L"", buf, 64, ini.c_str());
    if (!buf[0])
        return fallback;
    wchar_t* end = nullptr;
    const float v = std::wcstof(buf, &end);
    return end != buf && std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}

int IniInt(const std::filesystem::path& ini, const wchar_t* key, int fallback, int lo, int hi)
{
    return std::clamp(static_cast<int>(GetPrivateProfileIntW(L"Vol", key, fallback, ini.c_str())), lo, hi);
}

// ------------------------------------------------------------------------------------------------ GPU state
constexpr float kZNear = 0.5f;
constexpr float kMaxHeightFactor = 4.0f;

#pragma pack(push, 4)
struct FogConstants  // shaders/vol/vol_cb.hlsl
{
    float invRows[4][4];
    float viewRow[4];
    float eye[4];
    float prevRows[4][4];
    float prevShift[4];
    float absOffset[4];
    float mtx[16][4];
    float clamp[4][4];
    float splits[4];
    float shadowFade[4];
    float sunDir[4];
    float sunColor[4];
    float ambient[4];
    float height[4];
    float noiseP[4];
    float grid[4];
    float range[4];
    float jitter[4];
    float screen[4];
    float mode[4];
    float gateColor[4];
    float gateParam[4];
    float farFade[4];     // x start (m), y 1/length, z far density factor (0,0,0 = no fade)
    float debugScale[4];  // x scene white for debug views (0 = 1)
};
#pragma pack(pop)
static_assert(sizeof(FogConstants) == 48 * 16, "VolFog cbuffer is 48 float4");

struct Volume
{
    ComPtr<ID3D11Texture3D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
};

struct Timers
{
    static constexpr int kRing = 8;
    ComPtr<ID3D11Query> disjoint[kRing];
    ComPtr<ID3D11Query> stamp[kRing][4];
    bool issued[kRing]{};
    int next = 0;
    double sum[3]{};
    uint32_t samples = 0;
};

struct State
{
    bool tried = false, ready = false;
    ComPtr<ID3D11ComputeShader> inject, integrate;
    ComPtr<ID3D11VertexShader> fullVs, gateVs;
    ComPtr<ID3D11PixelShader> composite, gatePs;
    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11SamplerState> linear;
    ComPtr<ID3D11BlendState> fogBlend, multiply, opaque;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11DepthStencilState> noDepth;
    Volume vol[3];  // inject ping-pong 0/1, integrated 2
    int gx = 0, gy = 0, gz = 0;
    int cur = 0;
    bool volFailed = false;
    ID3D11Texture2D* rtvTex = nullptr;
    ComPtr<ID3D11RenderTargetView> rtv;
    Timers timers;
    // history
    bool havePrev = false;
    float prevRows[4][4]{};
    float prevEye[3]{};
    bool havePrevDir = false;
    float prevDir[3]{};
    uint64_t frame = 0;
    LARGE_INTEGER lastTime{};
    bool haveTime = false;
    // smoothed inputs
    bool haveSmooth = false;
    float sunFactor = 0.0f;
    int sunTarget = -1, sunRaw = -1, sunRawFrames = 0;
    std::string sunReason;
    float smSun[3]{}, smAmb[3]{}, heightBase = 0.0f;
    double windOffset[3]{};
    double clock = 0.0;
    float lastExposure = 1.0f;
    float lastShadowColor[4]{}, lastLsSun[4]{}, lastFogCol[4]{};
    float lastSpcCol[4]{}, lastSpcVec[4]{}, lastEnvDif[4]{}, lastHemUp[4]{}, lastHemDown[4]{};
    const char* sunSource = "white";
    // stats (per 600 frames)
    uint32_t statFrames = 0, statMatched = 0, statMirror = 0, statNoCapture = 0, statSunOn = 0;
    float statMaxResidual = 0.0f;
    uint64_t colourLogFrame = 0, calibLogFrame = 0;
    // GATE-0 view ran instead of the fog: the next frame gap is "not evaluated", not a scene change.
    bool idle = false;
    // calibration readout (CSMeasure -> staging ring, read with DO_NOT_WAIT)
    ComPtr<ID3D11ComputeShader> measure;
    ComPtr<ID3D11Buffer> measureBuf;
    ComPtr<ID3D11UnorderedAccessView> measureUav;
    static constexpr int kMeasureRing = 4;
    ComPtr<ID3D11Buffer> staging[kMeasureRing];
    bool stagingIssued[kMeasureRing]{};
    int stagingNext = 0;
    bool measureFailed = false, measureLogged = false;
    ID3D11Texture2D* srvTex = nullptr;
    ComPtr<ID3D11ShaderResourceView> colorSrv;
    bool srvFailed = false;
    // Light-based calibration units (smoothed over CalibrationTime; a class with too few samples keeps its value;
    // a scene change keeps the old units and snaps each to the new scene's first valid measurement).
    bool haveSunUnit = false, haveAmbUnit = false, snapSunUnit = false, snapAmbUnit = false;
    float sunUnit = 0.0f, ambUnit = 0.0f;
    bool haveUnit = false;
    float unit = 0.0f;            // smoothed mean scene luminance (geometry): debug-view white only
    double unitClock = 0.0;       // g_st.clock at the last processed measurement
    float mScene = 0, mSceneAll = 0, mGeoFrac = 0, mFog = 0, mS50 = 0, mT50 = 0, mTDepth = 0;
    float mSun = 0, mShadow = 0, nSun = 0, nShadow = 0;
    bool haveMeasure = false;
    float reach = 0.0f;           // smoothed shadow reach (view z) along the centre ray
    float autoExposure = -1.0f;
} g_st;

bool CreatePipeline(ID3D11Device* device)
{
    g_st.tried = true;
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(FogConstants);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    D3D11_BLEND_DESC fog{};  // colour * srcAlpha(T) + src(S)
    fog.RenderTarget[0].BlendEnable = TRUE;
    fog.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    fog.RenderTarget[0].DestBlend = D3D11_BLEND_SRC_ALPHA;
    fog.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    fog.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    fog.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    fog.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    fog.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN |
        D3D11_COLOR_WRITE_ENABLE_BLUE;
    D3D11_BLEND_DESC mul{};
    mul.RenderTarget[0].BlendEnable = TRUE;
    mul.RenderTarget[0].SrcBlend = D3D11_BLEND_ZERO;
    mul.RenderTarget[0].DestBlend = D3D11_BLEND_SRC_COLOR;
    mul.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    mul.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    mul.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    mul.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    mul.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    D3D11_BLEND_DESC opq{};
    opq.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    D3D11_DEPTH_STENCIL_DESC dd{};  // depth test and write off
    const char* what = nullptr;
    if (FAILED(device->CreateComputeShader(g_volInject, sizeof(g_volInject), nullptr, &g_st.inject))) what = "CreateComputeShader(inject)";
    else if (FAILED(device->CreateComputeShader(g_volIntegrate, sizeof(g_volIntegrate), nullptr, &g_st.integrate))) what = "CreateComputeShader(integrate)";
    else if (FAILED(device->CreateVertexShader(g_volFullVS, sizeof(g_volFullVS), nullptr, &g_st.fullVs))) what = "CreateVertexShader(full)";
    else if (FAILED(device->CreatePixelShader(g_volCompositePS, sizeof(g_volCompositePS), nullptr, &g_st.composite))) what = "CreatePixelShader(composite)";
    else if (FAILED(device->CreateVertexShader(g_volGate0VS, sizeof(g_volGate0VS), nullptr, &g_st.gateVs))) what = "CreateVertexShader(gate0)";
    else if (FAILED(device->CreatePixelShader(g_volGate0PS, sizeof(g_volGate0PS), nullptr, &g_st.gatePs))) what = "CreatePixelShader(gate0)";
    else if (FAILED(device->CreateBuffer(&bd, nullptr, &g_st.cb))) what = "CreateBuffer";
    else if (FAILED(device->CreateSamplerState(&sd, &g_st.linear))) what = "CreateSamplerState";
    else if (FAILED(device->CreateBlendState(&fog, &g_st.fogBlend)) || FAILED(device->CreateBlendState(&mul, &g_st.multiply)) ||
        FAILED(device->CreateBlendState(&opq, &g_st.opaque))) what = "CreateBlendState";
    else if (FAILED(device->CreateRasterizerState(&rd, &g_st.raster))) what = "CreateRasterizerState";
    else if (FAILED(device->CreateDepthStencilState(&dd, &g_st.noDepth))) what = "CreateDepthStencilState";
    if (what)
    {
        Log(std::string("fog init failed: ") + what + " (fog and GATE-0 disabled for this session)");
        return false;
    }
    std::ostringstream t;
    t << "fog pipeline ready (precompiled shaders, feature level 0x" << std::hex << device->GetFeatureLevel() << ")";
    Log(t.str());
    g_st.ready = true;
    // Calibration readout: optional (without it Calibrate falls back to absolute units).
    D3D11_BUFFER_DESC mb{};
    mb.ByteWidth = 48;
    mb.Usage = D3D11_USAGE_DEFAULT;
    mb.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    mb.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    mb.StructureByteStride = 16;
    D3D11_BUFFER_DESC sb{};
    sb.ByteWidth = 48;
    sb.Usage = D3D11_USAGE_STAGING;
    sb.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    bool ok = SUCCEEDED(device->CreateComputeShader(g_volMeasure, sizeof(g_volMeasure), nullptr, &g_st.measure)) &&
        SUCCEEDED(device->CreateBuffer(&mb, nullptr, &g_st.measureBuf)) &&
        SUCCEEDED(device->CreateUnorderedAccessView(g_st.measureBuf.Get(), nullptr, &g_st.measureUav));
    for (auto& s : g_st.staging)
        ok = ok && SUCCEEDED(device->CreateBuffer(&sb, nullptr, &s));
    g_st.measureFailed = !ok;
    if (!ok)
        Log("fog calibration readout unavailable (resource creation failed): Calibrate uses absolute units");
    return true;
}

DXGI_FORMAT TypedFormat(DXGI_FORMAT f)
{
    switch (f)
    {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    default: return f;
    }
}

// SRV of the TAA colour for the calibration readout (cached per texture). Null if it is not SRV-bindable.
ID3D11ShaderResourceView* ColorSrv(ID3D11Device* device, ID3D11Texture2D* color, const D3D11_TEXTURE2D_DESC& desc)
{
    if (g_st.srvTex == color)
        return g_st.colorSrv.Get();
    g_st.colorSrv.Reset();
    g_st.srvTex = color;
    if (!(desc.BindFlags & D3D11_BIND_SHADER_RESOURCE))
        return nullptr;
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = TypedFormat(desc.Format);
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MipLevels = 1;
    if (FAILED(device->CreateShaderResourceView(color, &sd, &g_st.colorSrv)))
        g_st.colorSrv.Reset();
    return g_st.colorSrv.Get();
}

bool EnsureVolumes(ID3D11Device* device)
{
    if (g_st.vol[2].tex && g_st.gx == g_s.gridX && g_st.gy == g_s.gridY && g_st.gz == g_s.gridZ)
        return true;
    if (g_st.volFailed && g_st.gx == g_s.gridX && g_st.gy == g_s.gridY && g_st.gz == g_s.gridZ)
        return false;
    for (auto& v : g_st.vol) v = Volume{};
    g_st.gx = g_s.gridX; g_st.gy = g_s.gridY; g_st.gz = g_s.gridZ;
    g_st.havePrev = false;
    D3D11_TEXTURE3D_DESC td{};
    td.Width = static_cast<UINT>(g_st.gx);
    td.Height = static_cast<UINT>(g_st.gy);
    td.Depth = static_cast<UINT>(g_st.gz);
    td.MipLevels = 1;
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    for (auto& v : g_st.vol)
        if (FAILED(device->CreateTexture3D(&td, nullptr, &v.tex)) ||
            FAILED(device->CreateShaderResourceView(v.tex.Get(), nullptr, &v.srv)) ||
            FAILED(device->CreateUnorderedAccessView(v.tex.Get(), nullptr, &v.uav)))
        {
            for (auto& x : g_st.vol) x = Volume{};
            g_st.volFailed = true;
            Log("fog init failed: could not create the " + std::to_string(g_st.gx) + "x" + std::to_string(g_st.gy) + "x" +
                std::to_string(g_st.gz) + " RGBA16F volumes");
            return false;
        }
    g_st.volFailed = false;
    std::ostringstream t;
    t << std::setprecision(3) << "fog ready: grid " << g_st.gx << "x" << g_st.gy << "x" << g_st.gz << ", "
      << 3.0 * g_st.gx * g_st.gy * g_st.gz * 8.0 / (1024.0 * 1024.0) << " MB";
    Log(t.str());
    return true;
}

bool EnsureRtv(ID3D11Device* device, ID3D11Texture2D* color)
{
    if (g_st.rtvTex == color && g_st.rtv)
        return true;
    g_st.rtv.Reset();
    g_st.rtvTex = nullptr;
    if (FAILED(device->CreateRenderTargetView(color, nullptr, &g_st.rtv)))
        return false;
    g_st.rtvTex = color;
    return true;
}

bool EnsureTimers(ID3D11Device* device)
{
    if (g_st.timers.disjoint[0])
        return true;
    D3D11_QUERY_DESC dj{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
    D3D11_QUERY_DESC ts{ D3D11_QUERY_TIMESTAMP, 0 };
    for (int i = 0; i < Timers::kRing; ++i)
    {
        if (FAILED(device->CreateQuery(&dj, &g_st.timers.disjoint[i])))
            return false;
        for (auto& s : g_st.timers.stamp[i])
            if (FAILED(device->CreateQuery(&ts, &s)))
                return false;
    }
    return true;
}

// Reads back the oldest timer slot if ready (never flushes).
void CollectTimers(ID3D11DeviceContext* context, int slot)
{
    Timers& t = g_st.timers;
    if (!t.issued[slot])
        return;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
    if (context->GetData(t.disjoint[slot].Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
        return;
    UINT64 v[4]{};
    for (int i = 0; i < 4; ++i)
        if (context->GetData(t.stamp[slot][i].Get(), &v[i], sizeof(UINT64), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
            return;
    t.issued[slot] = false;
    if (dj.Disjoint || dj.Frequency == 0)
        return;
    for (int i = 0; i < 3; ++i)
        t.sum[i] += static_cast<double>(v[i + 1] - v[i]) * 1000.0 / static_cast<double>(dj.Frequency);
    ++t.samples;
}

// ------------------------------------------------------------------------------------------------ helpers
float Lum(const float* c) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }

// Pull a unit-luminance tint toward white (t' = 1 + (t - 1) k) so its HSV saturation is at most cap.
// Saturation of t' is k (mx - mn) / (1 + k (mx - 1)); solving for cap gives k below (denominator > 0 when s > cap).
void CapChroma(float* t, float cap)
{
    const float mx = std::max({ t[0], t[1], t[2] }), mn = std::min({ t[0], t[1], t[2] });
    if (cap >= 1.0f || mx <= 1e-6f || (mx - mn) / mx <= cap)
        return;
    const float k = cap / ((mx - mn) - cap * (mx - 1.0f));
    for (int i = 0; i < 3; ++i) t[i] = 1.0f + (t[i] - 1.0f) * k;
}

struct ViewData
{
    bool ok = false;
    float invRows[4][4]{};  // clip -> receiver (rows for column vectors)
    float vcRows[4][4]{};   // receiver -> clip
    float eye[3]{};
};

ViewData MakeView(const View& view)
{
    ViewData v;
    if (!view.clipToWorld || !view.eyeAbs)
        return v;
    XMFLOAT4X4 m;
    std::memcpy(&m, view.clipToWorld, 64);
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            v.invRows[j][i] = m.m[i][j];
    DirectX::XMVECTOR det;
    XMFLOAT4X4 w2c;
    DirectX::XMStoreFloat4x4(&w2c, DirectX::XMMatrixInverse(&det, DirectX::XMLoadFloat4x4(&m)));
    const float d = DirectX::XMVectorGetX(det);
    if (!std::isfinite(d) || d == 0.0f)
        return v;
    for (int r = 0; r < 4; ++r)
        for (int k = 0; k < 4; ++k)
            v.vcRows[r][k] = w2c.m[k][r];
    for (const auto& row : v.vcRows)
        for (float x : row)
            if (!std::isfinite(x))
                return v;
    // Eye = clip (0,0,1,0) through the inverse (the point with clip.w = 0 on the axis).
    const float ew = v.invRows[3][2];
    if (std::fabs(ew) > 1e-12f)
        for (int k = 0; k < 3; ++k)
            v.eye[k] = v.invRows[k][2] / ew;
    const float* vr = v.vcRows[3];
    const float len = std::sqrt(vr[0] * vr[0] + vr[1] * vr[1] + vr[2] * vr[2]);
    v.ok = len > 0.5f && len < 2.0f;
    return v;
}

void FillShadow(FogConstants& c, const Light& light)
{
    std::memcpy(c.mtx, light.mtx, sizeof(c.mtx));
    std::memcpy(c.clamp, light.clamp, sizeof(c.clamp));
    std::memcpy(c.splits, light.splits, sizeof(c.splits));
    c.shadowFade[0] = light.param[1];
    c.shadowFade[1] = light.param[2];
    c.shadowFade[2] = light.valid && light.atlas && light.cmp ? 1.0f : 0.0f;
    // One atlas texel in uv: the clamp rects are shrunk by it (2.5 for GATE-0) so filtered taps stay in-quadrant.
    UINT width = 4096;
    if (light.atlas)
    {
        ComPtr<ID3D11Resource> res;
        light.atlas->GetResource(&res);
        ComPtr<ID3D11Texture2D> tex;
        if (res && SUCCEEDED(res.As(&tex)))
        {
            D3D11_TEXTURE2D_DESC d{};
            tex->GetDesc(&d);
            if (d.Width > 0) width = d.Width;
        }
    }
    c.shadowFade[3] = 1.0f / static_cast<float>(width);
}

float Dot4(const float* a, const float* p) { return a[0] * p[0] + a[1] * p[1] + a[2] * p[2] + a[3]; }

// Shadow reach: the largest view depth (m) on the centre ray of the TAA camera that some cascade's inset rect
// covers (vol_common VolShadowCoordInset on the CPU), 0 if none. Needs FillCommon + FillShadow done on c.
float ShadowReach(const FogConstants& c, float maxZ)
{
    const float h[4] = { c.invRows[0][2] * 0.5f + c.invRows[0][3], c.invRows[1][2] * 0.5f + c.invRows[1][3],
        c.invRows[2][2] * 0.5f + c.invRows[2][3], c.invRows[3][2] * 0.5f + c.invRows[3][3] };
    if (!(std::fabs(h[3]) > 1e-12f))
        return 0.0f;
    const float dir[3] = { h[0] / h[3] - c.eye[0], h[1] / h[3] - c.eye[1], h[2] / h[3] - c.eye[2] };
    const float vr = c.viewRow[0] * dir[0] + c.viewRow[1] * dir[1] + c.viewRow[2] * dir[2];
    if (!(std::fabs(vr) > 1e-9f))
        return 0.0f;
    const float vzEye = Dot4(c.viewRow, c.eye);
    const float inset = c.shadowFade[3];
    constexpr int kSteps = 128;
    for (int s = kSteps; s >= 1; --s)
    {
        const float z = maxZ * static_cast<float>(s) / kSteps;
        const float t = (z - vzEye) / vr;
        const float p[3] = { c.eye[0] + dir[0] * t, c.eye[1] + dir[1] * t, c.eye[2] + dir[2] * t };
        // Like SunVisibility: the selected cascade c0 = VolCascade(z, Splits) and coarser ones only.
        int c0 = -1;
        for (float sp : c.splits) c0 += sp < z ? 1 : 0;
        if (c0 < 0)
            continue;
        for (int k = c0; k < 4; ++k)
        {
            const float w = Dot4(c.mtx[k * 4 + 3], p);
            if (!(w > 1e-6f))
                continue;
            const float u = Dot4(c.mtx[k * 4 + 0], p) / w, v = Dot4(c.mtx[k * 4 + 1], p) / w;
            const float* cl = c.clamp[k];
            if (u >= cl[0] + inset && v >= cl[1] + inset && u <= cl[2] - inset && v <= cl[3] - inset)
                return z;
        }
    }
    return 0.0f;
}

// Reads back finished calibration measurements (never waits). Updates the calibration unit.
void PollMeasure(ID3D11DeviceContext* context)
{
    for (int n = 0; n < State::kMeasureRing; ++n)
    {
        const int i = (g_st.stagingNext + n) % State::kMeasureRing;  // oldest first
        if (!g_st.stagingIssued[i])
            continue;
        D3D11_MAPPED_SUBRESOURCE map{};
        if (context->Map(g_st.staging[i].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &map) != S_OK)
            return;  // in order: later slots are not ready either
        float r[12];
        std::memcpy(r, map.pData, 48);
        context->Unmap(g_st.staging[i].Get(), 0);
        g_st.stagingIssued[i] = false;
        bool finite = true;
        for (float x : r) finite = finite && std::isfinite(x);
        if (!finite || r[3] < 1.0f)
            continue;
        const float nGeo = r[1], nAll = r[3];
        g_st.mSceneAll = r[2] / nAll;
        g_st.mGeoFrac = nGeo / nAll;
        // Mostly sky (< 3 % geometry): the all-pixel mean stands in.
        g_st.mScene = nGeo >= 64.0f ? r[0] / nGeo : g_st.mSceneAll;
        g_st.mFog = nGeo >= 1.0f ? r[4] / nGeo : 0.0f;
        g_st.mS50 = r[5] / nAll;
        g_st.mT50 = r[6] / nAll;
        g_st.mTDepth = nGeo >= 1.0f ? r[7] / nGeo : 1.0f;
        g_st.haveMeasure = true;
        const float scene = std::clamp(g_st.mScene, 1e-5f, 1e3f);
        const double el = std::max(g_st.clock - g_st.unitClock, 0.0);
        g_st.unitClock = g_st.clock;
        g_st.unit = g_st.haveUnit ? g_st.unit + (scene - g_st.unit) * static_cast<float>(1.0 - std::exp(-std::min(el, 10.0) / 1.0))
                                  : scene;
        g_st.haveUnit = true;
        // Light-based units (docs/vol-fog.md section 7): per class, at least kMinClass samples, else kept.
        constexpr float kMinClass = 64.0f;
        g_st.nSun = r[9];
        g_st.nShadow = r[11];
        g_st.mSun = r[9] > 0.0f ? r[8] / r[9] : 0.0f;
        g_st.mShadow = r[11] > 0.0f ? r[10] / r[11] : 0.0f;
        const float k = static_cast<float>(1.0 - std::exp(-std::min(el, 10.0) / g_s.calibrationTime));
        auto update = [&](float& u, bool& have, bool& snapU, float target) {
            target = std::clamp(target, 0.0f, 1e3f);
            u = !have || snapU ? target : u + (target - u) * k;
            have = true;
            snapU = false;
        };
        if (g_st.nShadow >= kMinClass)
        {
            update(g_st.ambUnit, g_st.haveAmbUnit, g_st.snapAmbUnit, g_st.mShadow);
            if (g_st.nSun >= kMinClass)
                update(g_st.sunUnit, g_st.haveSunUnit, g_st.snapSunUnit, g_st.mSun - g_st.mShadow);
        }
    }
}

void FillCommon(FogConstants& c, const ViewData& v, const D3D11_TEXTURE2D_DESC& desc, int mode)
{
    std::memcpy(c.invRows, v.invRows, sizeof(c.invRows));
    std::memcpy(c.viewRow, v.vcRows[3], sizeof(c.viewRow));
    std::memcpy(c.eye, v.eye, 12);
    c.screen[0] = static_cast<float>(desc.Width);
    c.screen[1] = static_cast<float>(desc.Height);
    c.screen[2] = 1.0f / static_cast<float>(desc.Width);
    c.screen[3] = 1.0f / static_cast<float>(desc.Height);
    c.mode[0] = static_cast<float>(mode);
    c.mode[1] = g_s.jitter ? 1.0f : 0.0f;
    c.mode[2] = g_s.edgeFade;
    c.mode[3] = g_s.filter ? 1.0f : 0.0f;
}

bool Upload(ID3D11DeviceContext* context, const FogConstants& c)
{
    D3D11_MAPPED_SUBRESOURCE map{};
    if (FAILED(context->Map(g_st.cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
        return false;
    std::memcpy(map.pData, &c, sizeof(c));
    context->Unmap(g_st.cb.Get(), 0);
    return true;
}

void SetFullscreen(ID3D11DeviceContext* context, const D3D11_TEXTURE2D_DESC& desc, ID3D11BlendState* blend,
    ID3D11VertexShader* vs, ID3D11PixelShader* ps)
{
    ID3D11RenderTargetView* rtv = g_st.rtv.Get();
    context->OMSetRenderTargets(1, &rtv, nullptr);
    const float factor[4] = { 1, 1, 1, 1 };
    context->OMSetBlendState(blend, factor, 0xffffffff);
    context->OMSetDepthStencilState(g_st.noDepth.Get(), 0);
    context->RSSetState(g_st.raster.Get());
    D3D11_VIEWPORT vp{ 0, 0, static_cast<float>(desc.Width), static_cast<float>(desc.Height), 0, 1 };
    context->RSSetViewports(1, &vp);
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs, nullptr, 0);
    context->GSSetShader(nullptr, nullptr, 0);
    context->HSSetShader(nullptr, nullptr, 0);
    context->DSSetShader(nullptr, nullptr, 0);
    context->PSSetShader(ps, nullptr, 0);
    ID3D11Buffer* cb = g_st.cb.Get();
    context->PSSetConstantBuffers(0, 1, &cb);
}

std::string F3(const float* v, int n = 3)
{
    std::ostringstream t;
    t << std::setprecision(4) << '(';
    for (int i = 0; i < n; ++i) t << (i ? "," : "") << v[i];
    t << ')';
    return t.str();
}

// Sun target: 1 = sun on. Rules: docs/vol-fog.md section 6.
int SunTarget(const Light& light, std::string& reason)
{
    if (!g_s.sun) { reason = "Sun=0"; return 0; }
    if (!light.valid) { reason = "no valid cascaded capture / atlas this frame"; return 0; }
    if (std::fabs(light.dir[0]) < 1e-4f && std::fabs(light.dir[2]) < 1e-4f && light.dir[1] < -0.999f)
    { reason = "dummy straight-down ShadowLightDir (sunless map)"; return 0; }
    // Frame-wide ShadowColor over every cascaded draw of the frame (one draw's value can be 0 while the rest
    // are not); falls back to the captured draw when the frame count is missing.
    const bool frame = light.frameCascaded > 0;
    const float rgbMax = frame ? light.frameShadowRgbMax
        : std::max({ light.shadowColor[0], light.shadowColor[1], light.shadowColor[2] });
    const bool wSet = frame ? light.frameShadowWFrac > 0.5f : light.shadowColor[3] > 0.01f;
    if (wSet && g_s.sunlessShadowW) { reason = "ShadowColor.w > 0 on most cascaded draws (sunless map)"; return 0; }
    if (rgbMax < 0.01f) { reason = "ShadowColor.rgb = 0 on every cascaded draw (menu / no shadows)"; return 0; }
    reason = "ShadowLightDir " + F3(light.dir);
    return 1;
}
} // namespace

// ================================================================================================ API
void Configure(LogFn log)
{
    g_log = log;
}

void LoadSettings(const std::filesystem::path& ini)
{
    Settings s;
    s.fog = IniInt(ini, L"Fog", 1, 0, 1) != 0;
    s.sun = IniInt(ini, L"Sun", 1, 0, 1) != 0;
    s.sunlessShadowW = IniInt(ini, L"SunlessShadowW", 0, 0, 1) != 0;
    s.density = IniFloat(ini, L"Density", s.density, 0.0f, 0.1f);
    s.heightFalloff = IniFloat(ini, L"HeightFalloff", s.heightFalloff, 0.0f, 1.0f);
    s.heightOffset = IniFloat(ini, L"HeightOffset", s.heightOffset, -200.0f, 200.0f);
    s.anisotropy = IniFloat(ini, L"Anisotropy", s.anisotropy, -0.9f, 0.9f);
    s.sunIntensity = IniFloat(ini, L"SunIntensity", s.sunIntensity, 0.0f, 20.0f);
    s.sunSaturation = IniFloat(ini, L"SunSaturation", s.sunSaturation, 0.0f, 1.0f);
    s.ambientIntensity = IniFloat(ini, L"AmbientIntensity", s.ambientIntensity, 0.0f, 20.0f);
    s.tintFromFog = IniInt(ini, L"TintFromFog", 1, 0, 1) != 0;
    s.useExposure = IniInt(ini, L"UseExposure", 1, 0, 1) != 0;
    s.maxDistance = IniFloat(ini, L"MaxDistance", s.maxDistance, 20.0f, 1000.0f);
    s.farAmount = IniFloat(ini, L"FarAmount", s.farAmount, 0.0f, 1.0f);
    s.calibrate = IniInt(ini, L"Calibrate", 1, 0, 1) != 0;
    s.calibrationTime = IniFloat(ini, L"CalibrationTime", s.calibrationTime, 0.5f, 60.0f);
    s.farFadeStart = IniFloat(ini, L"FarFadeStart", s.farFadeStart, 0.0f, 1000.0f);
    s.farFadeLength = IniFloat(ini, L"FarFadeLength", s.farFadeLength, 1.0f, 500.0f);
    s.farDensity = IniFloat(ini, L"FarDensity", s.farDensity, 0.0f, 1.0f);
    s.farFadeNoSun = IniFloat(ini, L"FarFadeNoSun", s.farFadeNoSun, 1.0f, 1000.0f);
    s.noise = IniFloat(ini, L"Noise", s.noise, 0.0f, 1.0f);
    s.noiseScale = IniFloat(ini, L"NoiseScale", s.noiseScale, 1.0f, 200.0f);
    s.wind[0] = IniFloat(ini, L"WindX", s.wind[0], -20.0f, 20.0f);
    s.wind[1] = IniFloat(ini, L"WindY", s.wind[1], -20.0f, 20.0f);
    s.wind[2] = IniFloat(ini, L"WindZ", s.wind[2], -20.0f, 20.0f);
    s.history = IniFloat(ini, L"History", s.history, 0.0f, 0.98f);
    s.uncoveredSun = IniFloat(ini, L"UncoveredSun", s.uncoveredSun, 0.0f, 1.0f);
    s.edgeFade = IniFloat(ini, L"EdgeFade", s.edgeFade, 0.01f, 0.5f);
    s.filter = IniInt(ini, L"Filter", 1, 0, 1) != 0;
    s.jitter = IniInt(ini, L"Jitter", 1, 0, 1) != 0;
    s.gridX = IniInt(ini, L"GridX", s.gridX, 32, 320);
    s.gridY = IniInt(ini, L"GridY", s.gridY, 16, 180);
    s.gridZ = IniInt(ini, L"GridZ", s.gridZ, 16, 128);
    s.diagnostics = IniInt(ini, L"Diagnostics", 0, 0, 1) != 0;
    s.jumpMeters = IniFloat(ini, L"JumpMeters", s.jumpMeters, 1.0f, 10000.0f);
    wchar_t buf[96]{};
    GetPrivateProfileStringW(L"Vol", L"SunColor", L"scatter", buf, 96, ini.c_str());
    s.sunColorSource = _wcsicmp(buf, L"scatter") == 0 ? 1 : _wcsicmp(buf, L"spclight") == 0 ? 2 : 0;
    s.sunChroma = IniFloat(ini, L"SunChroma", s.sunChroma, 0.0f, 2.0f);
    s.sunChromaMax = IniFloat(ini, L"SunChromaMax", s.sunChromaMax, 0.0f, 1.0f);
    float rgb[3]{};
    if (swscanf_s(buf, L"%f , %f , %f", &rgb[0], &rgb[1], &rgb[2]) == 3 && std::isfinite(rgb[0] + rgb[1] + rgb[2]) &&
        rgb[0] >= 0 && rgb[1] >= 0 && rgb[2] >= 0 && Lum(rgb) > 1e-4f)
    {
        s.sunColorAuto = false;
        for (int i = 0; i < 3; ++i) s.sunColor[i] = rgb[i] / Lum(rgb);
    }
    g_s = s;
    g_fogEnabled = s.fog;
    g_st.havePrev = false;
    std::ostringstream t;
    t << std::setprecision(4) << "fog settings: Fog " << s.fog << ", Sun " << s.sun << ", Density " << s.density
      << ", HeightFalloff " << s.heightFalloff << ", HeightOffset " << s.heightOffset << ", Anisotropy " << s.anisotropy
      << ", SunIntensity " << s.sunIntensity << ", SunSaturation " << s.sunSaturation << ", SunColor "
      << (s.sunColorAuto ? std::string(s.sunColorSource == 1 ? "scatter" : s.sunColorSource == 2 ? "spclight" : "auto") : F3(s.sunColor)) << ", SunChroma " << s.sunChroma << ", SunChromaMax " << s.sunChromaMax << ", AmbientIntensity " << s.ambientIntensity
      << ", TintFromFog " << s.tintFromFog << ", UseExposure " << s.useExposure << ", MaxDistance " << s.maxDistance
      << ", FarAmount " << s.farAmount << ", Calibrate " << s.calibrate << ", CalibrationTime " << s.calibrationTime << ", FarFadeStart " << s.farFadeStart
      << ", FarFadeLength " << s.farFadeLength << ", FarDensity " << s.farDensity << ", FarFadeNoSun "
      << s.farFadeNoSun << ", Noise " << s.noise << ", NoiseScale " << s.noiseScale << ", Wind "
      << F3(s.wind) << ", History " << s.history << ", UncoveredSun " << s.uncoveredSun << ", EdgeFade " << s.edgeFade << ", Filter " << s.filter << ", Jitter " << s.jitter << ", Grid " << s.gridX << "x" << s.gridY
      << "x" << s.gridZ << ", Diagnostics " << s.diagnostics;
    Log(t.str());
}

bool FogEnabled()
{
    return g_fogEnabled.load();
}

void Skipped()
{
    g_st.havePrev = false;
}

std::string DrawGate0(ID3D11DeviceContext* context, ID3D11Texture2D* color, const D3D11_TEXTURE2D_DESC& desc,
    ID3D11ShaderResourceView* depth, const View& view, const Light& light, int mode)
{
    g_st.havePrev = false;
    g_st.idle = true;  // the fog did not run: its next frame gap is not a scene change (no snap)
    if (!light.valid || !light.atlas || !light.cmp || !depth)
        return "no valid cascaded capture / shadow SRV / sampler / depth this frame";
    if (!(desc.BindFlags & D3D11_BIND_RENDER_TARGET))
        return "TAA colour is not render-target bindable";
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!g_st.tried) CreatePipeline(device.Get());
    if (!g_st.ready) return "pipeline creation failed";
    const ViewData v = MakeView(view);
    if (!v.ok) return "TAA camera matrix missing or singular";
    if (!EnsureRtv(device.Get(), color)) return "colour RTV creation failed";
    FogConstants c{};
    FillCommon(c, v, desc, mode);
    FillShadow(c, light);
    std::memcpy(c.gateColor, light.shadowColor, 16);
    c.gateParam[0] = light.powExp;
    if (!Upload(context, c)) return "constant upload failed";
    SetFullscreen(context, desc, mode == 2 ? g_st.opaque.Get() : g_st.multiply.Get(), g_st.gateVs.Get(), g_st.gatePs.Get());
    ID3D11ShaderResourceView* srvs[2] = { depth, light.atlas };
    context->PSSetShaderResources(0, 2, srvs);
    ID3D11SamplerState* smp = light.cmp;
    context->PSSetSamplers(0, 1, &smp);
    context->Draw(3, 0);
    ID3D11ShaderResourceView* none[2]{};
    context->PSSetShaderResources(0, 2, none);
    return {};
}

void Evaluate(ID3D11DeviceContext* context, ID3D11Texture2D* color, const D3D11_TEXTURE2D_DESC& desc,
    ID3D11ShaderResourceView* depth, const View& view, const Light& light, int mode, float captureResidual)
{
    if (!g_fogEnabled.load() || !context || !color || !depth)
        return;
    static int skipLogs = 0;
    auto skip = [&](const char* why) {
        g_st.havePrev = false;
        if (skipLogs++ < 6) Log(std::string("fog skipped: ") + why);
    };
    if (!(desc.BindFlags & D3D11_BIND_RENDER_TARGET))
        return skip("TAA colour is not render-target bindable");
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!g_st.tried) CreatePipeline(device.Get());
    if (!g_st.ready) return;
    const ViewData v = MakeView(view);
    if (!v.ok) return skip("TAA camera matrix missing or singular");
    if (!EnsureVolumes(device.Get())) return;
    if (!EnsureRtv(device.Get(), color)) return skip("colour RTV creation failed");

    // Time step (s), clamped; a long gap (effects off, loading, GATE-0 view) resets the history.
    LARGE_INTEGER now{}, freq{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    float dt = 1.0f / 60.0f;
    bool frameGap = false;
    if (g_st.haveTime)
    {
        const double gap = static_cast<double>(now.QuadPart - g_st.lastTime.QuadPart) / static_cast<double>(freq.QuadPart);
        frameGap = gap > 0.25;  // loading screen, warp, effects off: treated as a scene change (snap)
        dt = static_cast<float>(std::clamp(gap, 0.0, 0.1));
    }
    g_st.lastTime = now;
    g_st.haveTime = true;
    g_st.clock = std::fmod(g_st.clock + dt, 3600.0);
    ++g_st.frame;

    const float* eyeAbs = view.eyeAbs;
    // ---- history validity
    std::string resetReason;
    // A gap right after GATE-0 frames only means the fog was not evaluated (its history is already dropped):
    // not a scene change. A real warp still shows up as a camera jump or a sun direction change below.
    if (frameGap && !g_st.idle)
        resetReason = "frame gap > 0.25 s";
    g_st.idle = false;
    if (g_st.haveSmooth)  // prevEye is valid from the first completed frame on, whatever havePrev says
    {
        const float dx = eyeAbs[0] - g_st.prevEye[0], dy = eyeAbs[1] - g_st.prevEye[1], dz = eyeAbs[2] - g_st.prevEye[2];
        if (std::sqrt(dx * dx + dy * dy + dz * dz) > g_s.jumpMeters)
            resetReason += std::string(resetReason.empty() ? "" : ", ") + "camera jump";
    }
    if (light.valid && g_st.havePrevDir)
    {
        const float dp = light.dir[0] * g_st.prevDir[0] + light.dir[1] * g_st.prevDir[1] + light.dir[2] * g_st.prevDir[2];
        if (dp < 0.99996f)  // ~0.5 degrees
            resetReason += std::string(resetReason.empty() ? "" : ", ") + "sun direction changed";
    }
    const bool snap = !resetReason.empty() || !g_st.haveSmooth;
    if (!resetReason.empty())
    {
        Log("fog history reset (" + resetReason + ")");
        g_st.havePrev = false;
        // Keep the old scene's units until the new scene measures its own; each then snaps to its first valid
        // measurement (no blank frames, no fade-in from 0). Readbacks in flight belong to the old scene.
        g_st.snapSunUnit = g_st.snapAmbUnit = true;
        for (bool& b : g_st.stagingIssued) b = false;
    }
    // Calibration readout possible: resources, the immediate context (non-blocking Map) and an SRV of the colour.
    ID3D11ShaderResourceView* colorSrv = g_st.measureFailed ? nullptr : ColorSrv(device.Get(), color, desc);
    const bool measurable = colorSrv && context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE;
    if (!measurable && !g_st.measureLogged)
    {
        g_st.measureLogged = true;
        Log(std::string("fog calibration readout unavailable (") + (g_st.measureFailed ? "resources" :
            !colorSrv ? "TAA colour has no SRV" : "not the immediate context") + "): Calibrate uses absolute units");
    }
    if (measurable)
        PollMeasure(context);
    // Calibrated units whenever the readout works (units 0 only before the very first measurement of a class).
    const bool calibrated = g_s.calibrate && measurable;
    if (light.valid)
    {
        std::memcpy(g_st.prevDir, light.dir, 12);
        g_st.havePrevDir = true;
    }

    // ---- sun on/off, colours (smoothed; docs/vol-fog.md sections 6-7)
    std::string reason;
    // Hysteresis: the raw per-frame decision must hold for 15 frames before the target flips (snaps on reset).
    const int raw = SunTarget(light, reason);
    g_st.sunRawFrames = raw == g_st.sunRaw ? g_st.sunRawFrames + 1 : 1;
    g_st.sunRaw = raw;
    if (raw != g_st.sunTarget && (snap || g_st.sunTarget < 0 || g_st.sunRawFrames >= 15))
    {
        Log(std::string("fog sun ") + (raw ? "on (" : "off (") + reason + ")");
        g_st.sunTarget = raw;
    }
    const int target = g_st.sunTarget;
    const float rate = 4.0f * dt;
    g_st.sunFactor = snap ? static_cast<float>(target)
        : std::clamp(g_st.sunFactor + (target ? rate : -rate), 0.0f, 1.0f);
    float exposure = 1.0f;
    if (g_s.useExposure && light.hasExposure && std::isfinite(light.exposure) && light.exposure > 0.0f)
        exposure = std::clamp(light.exposure, 0.05f, 20.0f);
    if (light.valid)
    {
        g_st.lastExposure = exposure;
        // Strength from the frame-wide max, not one draw; held (not updated) while the 15-frame hysteresis keeps the
        // target against the raw decision, so a held sun does not fade toward a transient 0.
        if (raw == target)
        {
            std::memcpy(g_st.lastShadowColor, light.shadowColor, 16);
            if (light.frameCascaded > 0)
                g_st.lastShadowColor[0] = g_st.lastShadowColor[1] = g_st.lastShadowColor[2] = light.frameShadowRgbMax;
        }
        std::memcpy(g_st.lastLsSun, light.lsSun, 16);
        std::memcpy(g_st.lastFogCol, light.fogCol, 16);
    }
    else
        exposure = g_st.lastExposure;
    float tint[3] = { 1, 1, 1 };
    if (!g_s.sunColorAuto)
        std::memcpy(tint, g_s.sunColor, 12);
    else if (light.valid && light.hasBank)
    {
        std::memcpy(g_st.lastSpcCol, light.spcCol, 16);
        std::memcpy(g_st.lastSpcVec, light.spcVec, 16);
        std::memcpy(g_st.lastEnvDif, light.envDif, 16);
        std::memcpy(g_st.lastHemUp, light.hemUp, 16);
        std::memcpy(g_st.lastHemDown, light.hemDown, 16);
    }
    if (!g_s.sunColorAuto)
        g_st.sunSource = "ini";
    else if (g_s.sunColorSource == 0 || g_s.sunColorSource == 2)
    {
        // The map's light bank sun: lit family A = (EnvDifMapMulCol x diffuse cube x albedo) x shadow + hemi, so
        // EnvDifMapMulCol is the sun's colour (SpcLightCol is unused and grey in every map logged). Chroma scaled by
        // SunChroma at unit luminance; white if unset.
        const bool env = g_s.sunColorSource == 0;
        const float* sc = env ? g_st.lastEnvDif : g_st.lastSpcCol;
        const bool ok = std::isfinite(sc[0] + sc[1] + sc[2]) && sc[0] >= 0 && sc[1] >= 0 && sc[2] >= 0 && Lum(sc) > 1e-3f;
        g_st.sunSource = ok ? (env ? "light bank EnvDifMapMulCol" : "light bank SpcLightCol")
                            : (env ? "white (EnvDifMapMulCol unset)" : "white (SpcLightCol unset)");
        if (ok)
        {
            const float l = Lum(sc);
            for (int i = 0; i < 3; ++i) tint[i] = 1.0f + (sc[i] / l - 1.0f) * g_s.sunChroma;
            CapChroma(tint, g_s.sunChromaMax);
            const float l2 = std::max(Lum(tint), 1e-4f);
            for (float& x : tint) x = std::max(x / l2, 0.0f);
        }
    }
    else if (light.valid && light.hasLsSun && Lum(light.lsSun) > 1e-3f)
    {
        g_st.sunSource = "scatter LsSunColor";
        const float l = Lum(light.lsSun);
        for (int i = 0; i < 3; ++i) tint[i] = 1.0f + (light.lsSun[i] / l - 1.0f) * g_s.sunSaturation;
        CapChroma(tint, g_s.sunChromaMax);
        const float l2 = std::max(Lum(tint), 1e-4f);
        for (float& x : tint) x = std::max(x / l2, 0.0f);
    }
    const float* sc = g_st.lastShadowColor;
    const float strength = std::max({ sc[0], sc[1], sc[2] });
    float sunTarget3[3], ambTarget[3];
    const float* fogCol = light.valid && light.hasFogCol ? light.fogCol : g_st.lastFogCol;
    if (calibrated)
    {
        // Light-based (docs/vol-fog.md section 7; the game has no analytic sun radiance constant): sun =
        // SunIntensity x sunUnit (sunlit minus shadowed surface luminance) x ShadowColor strength; ambient =
        // AmbientIntensity x ambUnit (shadowed surface luminance), tinted by FogCol's chroma.
        float ambTint[3] = { 1, 1, 1 };
        if (g_s.tintFromFog && Lum(fogCol) > 1e-6f)
        {
            const float l = Lum(fogCol);
            for (int i = 0; i < 3; ++i) ambTint[i] = 1.0f + (fogCol[i] / l - 1.0f) * g_s.sunSaturation;
            const float l2 = std::max(Lum(ambTint), 1e-4f);
            for (float& x : ambTint) x = std::max(x / l2, 0.0f);
        }
        // No sunlit class measured yet (a launch or load in shade: fewer than kMinClass sunlit samples): use a
        // typical sun / ambient ratio instead of 0, so the shafts are there from the start (logs: 3..6 x ambient).
        constexpr float kSunFallback = 4.0f;
        const float sunUnit = g_st.haveSunUnit ? g_st.sunUnit : kSunFallback * g_st.ambUnit;
        for (int i = 0; i < 3; ++i)
        {
            sunTarget3[i] = tint[i] * g_s.sunIntensity * sunUnit * strength;
            ambTarget[i] = ambTint[i] * g_s.ambientIntensity * g_st.ambUnit;
        }
    }
    else
        for (int i = 0; i < 3; ++i)
        {
            sunTarget3[i] = tint[i] * g_s.sunIntensity * strength * exposure;
            ambTarget[i] = (g_s.tintFromFog ? fogCol[i] : 0.05f) * g_s.ambientIntensity * exposure;
        }
    for (int i = 0; i < 3; ++i)
    {
        if (!std::isfinite(sunTarget3[i]) || sunTarget3[i] < 0.0f) sunTarget3[i] = 0.0f;
        if (!std::isfinite(ambTarget[i]) || ambTarget[i] < 0.0f) ambTarget[i] = 0.0f;
    }
    const float a = snap ? 1.0f : 1.0f - std::exp(-dt / 0.5f);
    for (int i = 0; i < 3; ++i)
    {
        g_st.smSun[i] += (sunTarget3[i] - g_st.smSun[i]) * a;
        g_st.smAmb[i] += (ambTarget[i] - g_st.smAmb[i]) * a;
    }
    const float hb = eyeAbs[1] + g_s.heightOffset;
    g_st.heightBase = snap ? hb : g_st.heightBase + (hb - g_st.heightBase) * (1.0f - std::exp(-dt / 4.0f));
    g_st.haveSmooth = true;
    for (int i = 0; i < 3; ++i)
        g_st.windOffset[i] = std::fmod(g_st.windOffset[i] + static_cast<double>(g_s.wind[i]) * dt, 100000.0);

    // ---- constants
    FogConstants c{};
    FillCommon(c, v, desc, mode);
    const bool sunUsable = light.valid && light.atlas && light.cmp;
    if (sunUsable)
        FillShadow(c, light);
    const bool historyOk = g_st.havePrev && g_s.history > 0.0f;
    if (historyOk)
    {
        std::memcpy(c.prevRows, g_st.prevRows, sizeof(c.prevRows));
        for (int i = 0; i < 3; ++i) c.prevShift[i] = eyeAbs[i] - g_st.prevEye[i];
        c.prevShift[3] = g_s.history;
    }
    for (int i = 0; i < 3; ++i) c.absOffset[i] = eyeAbs[i] - v.eye[i];
    c.absOffset[3] = static_cast<float>(g_st.clock);
    if (sunUsable)
        for (int i = 0; i < 3; ++i) c.sunDir[i] = -light.dir[i];
    c.sunDir[3] = sunUsable ? g_st.sunFactor : 0.0f;
    std::memcpy(c.sunColor, g_st.smSun, 12);
    c.sunColor[3] = g_s.anisotropy;
    std::memcpy(c.ambient, g_st.smAmb, 12);
    c.ambient[3] = g_s.density;
    c.height[0] = g_st.heightBase;
    c.height[1] = g_s.heightFalloff;
    c.height[2] = kMaxHeightFactor;
    c.height[3] = g_s.noise;
    for (int i = 0; i < 3; ++i) c.noiseP[i] = static_cast<float>(g_st.windOffset[i]);
    c.noiseP[3] = 1.0f / g_s.noiseScale;
    c.grid[0] = static_cast<float>(g_st.gx);
    c.grid[1] = static_cast<float>(g_st.gy);
    c.grid[2] = static_cast<float>(g_st.gz);
    c.grid[3] = 1.0f / static_cast<float>(g_st.gz);
    c.range[0] = kZNear;
    c.range[1] = g_s.maxDistance;
    c.range[2] = g_s.farAmount;
    c.range[3] = g_s.uncoveredSun;
    // Far density fade (docs/vol-fog.md section 7): starts at the shadow reach on the centre ray (smoothed 0.5 s,
    // snaps on a scene change) or FarFadeStart when set; sunless / no capture: FarFadeNoSun.
    {
        float start = g_s.farFadeNoSun;
        if (sunUsable)
        {
            const float r = ShadowReach(c, g_s.maxDistance);
            if (r > 0.0f)
            {
                g_st.reach = snap || g_st.reach <= 0.0f ? r : g_st.reach + (r - g_st.reach) * (1.0f - std::exp(-dt / 0.5f));
                start = g_st.reach;
            }
        }
        if (g_s.farFadeStart > 0.0f)
            start = g_s.farFadeStart;
        c.farFade[0] = start;
        c.farFade[1] = 1.0f / g_s.farFadeLength;
        c.farFade[2] = g_s.farDensity;
    }
    c.debugScale[0] = g_st.haveUnit ? 2.0f * g_st.unit : 0.0f;
    // CSMeasure classes: by the sun visibility at each surface point while the sun is on, else all 'shadowed'.
    c.debugScale[1] = sunUsable && target == 1 ? 1.0f : 0.0f;
    if (g_s.jitter)
    {
        const double n = static_cast<double>(g_st.frame % 1024);
        c.jitter[0] = static_cast<float>(std::fmod(0.5 + 0.7548776662466927 * n, 1.0));
        c.jitter[1] = static_cast<float>(std::fmod(0.5 + 0.5698402909980532 * n, 1.0));
        c.jitter[2] = static_cast<float>(std::fmod(0.5 + 0.6180339887498949 * n, 1.0));
    }
    else
        c.jitter[0] = c.jitter[1] = c.jitter[2] = 0.5f;
    c.jitter[3] = static_cast<float>(g_st.frame % 1024);
    if (!Upload(context, c))
        return skip("constant upload failed");

    // ---- calibration readout (every 8th frame, outside the timers): this frame's colour before our composite and
    // last frame's integrated volume (1-frame lag on the fog figures, none on the scene luminance)
    if (measurable && g_st.frame % 8 == 0 && !g_st.stagingIssued[g_st.stagingNext])
    {
        ID3D11RenderTargetView* noRtv0[1]{};
        context->OMSetRenderTargets(1, noRtv0, nullptr);
        ID3D11ShaderResourceView* nul[4]{};
        context->PSSetShaderResources(0, 4, nul);
        context->CSSetShader(g_st.measure.Get(), nullptr, 0);
        ID3D11Buffer* mcb = g_st.cb.Get();
        context->CSSetConstantBuffers(0, 1, &mcb);
        ID3D11SamplerState* lin[2] = { sunUsable ? light.cmp : nullptr, g_st.linear.Get() };
        context->CSSetSamplers(0, 2, lin);
        ID3D11ShaderResourceView* srvs[4] = { depth, g_st.vol[2].srv.Get(), sunUsable ? light.atlas : nullptr, colorSrv };
        context->CSSetShaderResources(0, 4, srvs);
        ID3D11UnorderedAccessView* uav = g_st.measureUav.Get();
        context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
        context->Dispatch(1, 1, 1);
        ID3D11UnorderedAccessView* nu[1]{};
        context->CSSetUnorderedAccessViews(0, 1, nu, nullptr);
        context->CSSetShaderResources(0, 4, nul);
        context->CopyResource(g_st.staging[g_st.stagingNext].Get(), g_st.measureBuf.Get());
        g_st.stagingIssued[g_st.stagingNext] = true;
        g_st.stagingNext = (g_st.stagingNext + 1) % State::kMeasureRing;
    }

    // ---- timers
    bool timing = g_s.diagnostics && EnsureTimers(device.Get());
    int slot = 0;
    if (timing)
    {
        slot = g_st.timers.next;
        CollectTimers(context, slot);
        if (g_st.timers.issued[slot]) timing = false;  // still in flight: skip this frame
    }
    if (timing)
    {
        context->Begin(g_st.timers.disjoint[slot].Get());
        context->End(g_st.timers.stamp[slot][0].Get());
    }

    // ---- inject
    const int cur = g_st.cur, prev = cur ^ 1;
    ID3D11RenderTargetView* noRtv[1]{};
    context->OMSetRenderTargets(1, noRtv, nullptr);
    ID3D11ShaderResourceView* nullSrv[3]{};
    context->PSSetShaderResources(0, 3, nullSrv);
    ID3D11Buffer* cb = g_st.cb.Get();
    ID3D11SamplerState* samplers[2] = { sunUsable ? light.cmp : nullptr, g_st.linear.Get() };
    ID3D11UnorderedAccessView* nullUav[1]{};
    context->CSSetShader(g_st.inject.Get(), nullptr, 0);
    context->CSSetConstantBuffers(0, 1, &cb);
    context->CSSetSamplers(0, 2, samplers);
    {
        ID3D11ShaderResourceView* srvs[2] = { g_st.vol[prev].srv.Get(), sunUsable ? light.atlas : nullptr };
        context->CSSetShaderResources(0, 2, srvs);
        ID3D11UnorderedAccessView* uav = g_st.vol[cur].uav.Get();
        context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
        context->Dispatch(static_cast<UINT>((g_st.gx + 7) / 8), static_cast<UINT>((g_st.gy + 7) / 8), static_cast<UINT>(g_st.gz));
        context->CSSetUnorderedAccessViews(0, 1, nullUav, nullptr);
        context->CSSetShaderResources(0, 2, nullSrv);
    }
    if (timing) context->End(g_st.timers.stamp[slot][1].Get());
    // ---- integrate
    {
        context->CSSetShader(g_st.integrate.Get(), nullptr, 0);
        ID3D11ShaderResourceView* srv = g_st.vol[cur].srv.Get();
        context->CSSetShaderResources(0, 1, &srv);
        ID3D11UnorderedAccessView* uav = g_st.vol[2].uav.Get();
        context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
        context->Dispatch(static_cast<UINT>((g_st.gx + 7) / 8), static_cast<UINT>((g_st.gy + 7) / 8), 1);
        context->CSSetUnorderedAccessViews(0, 1, nullUav, nullptr);
        context->CSSetShaderResources(0, 1, nullSrv);
        context->CSSetShader(nullptr, nullptr, 0);
    }
    if (timing) context->End(g_st.timers.stamp[slot][2].Get());
    // ---- composite
    SetFullscreen(context, desc, g_st.fogBlend.Get(), g_st.fullVs.Get(), g_st.composite.Get());
    {
        ID3D11ShaderResourceView* srvs[3] = { depth, g_st.vol[2].srv.Get(), sunUsable ? light.atlas : nullptr };
        context->PSSetShaderResources(0, 3, srvs);
        context->PSSetSamplers(0, 2, samplers);
        context->Draw(3, 0);
        context->PSSetShaderResources(0, 3, nullSrv);
    }
    if (timing)
    {
        context->End(g_st.timers.stamp[slot][3].Get());
        context->End(g_st.timers.disjoint[slot].Get());
        g_st.timers.issued[slot] = true;
        g_st.timers.next = (slot + 1) % Timers::kRing;
    }

    // ---- history bookkeeping
    g_st.cur = prev;
    std::memcpy(g_st.prevRows, v.vcRows, sizeof(g_st.prevRows));
    std::memcpy(g_st.prevEye, eyeAbs, 12);
    g_st.havePrev = true;

    // ---- stats / logs
    ++g_st.statFrames;
    if (!light.valid) ++g_st.statNoCapture;
    else if (captureResidual >= 0.0f && captureResidual < 1e-3f) ++g_st.statMatched;
    else if (captureResidual >= 0.0f) ++g_st.statMirror;
    if (c.sunDir[3] > 0.5f) ++g_st.statSunOn;
    g_st.statMaxResidual = std::max(g_st.statMaxResidual, captureResidual);
    if (snap || g_st.frame - g_st.colourLogFrame >= 600)
    {
        g_st.colourLogFrame = g_st.frame;
        Log("fog colour: sun " + F3(g_st.smSun) + " x factor " + F3(&g_st.sunFactor, 1) + ", ambient " + F3(g_st.smAmb) +
            ", exposure " + F3(&exposure, 1) + (light.hasExposure ? "" : " (none)") + ", ShadowColor " +
            F3(g_st.lastShadowColor, 4) + ", LsSunColor " + F3(g_st.lastLsSun, 4) + ", FogCol " + F3(g_st.lastFogCol, 4) +
            "; sun colour from " + g_st.sunSource + "; bank: SpcLightCol " + F3(g_st.lastSpcCol, 4) + " SpcLightVec " +
            F3(g_st.lastSpcVec, 4) + " EnvDifMapMulCol " + F3(g_st.lastEnvDif, 4) + " HemAmbCol_u " + F3(g_st.lastHemUp, 4) +
            " _d " + F3(g_st.lastHemDown, 4) +
            ", height base " + F3(&g_st.heightBase, 1) + " (eye y " + F3(eyeAbs + 1, 1) + ")");
    }
    if (light.valid) g_st.autoExposure = light.autoExposure;
    // Calibration numbers (docs/vol-fog.md section 7): about every 2 s with Diagnostics, else every 10 s.
    if (g_st.haveMeasure && g_st.frame - g_st.calibLogFrame >= static_cast<uint64_t>(g_s.diagnostics ? 120 : 600))
    {
        g_st.calibLogFrame = g_st.frame;
        const float sc0 = std::max(g_st.mScene, 1e-9f);
        std::ostringstream t;
        t << std::setprecision(4) << "fog calib: sunUnit " << g_st.sunUnit << (g_st.haveSunUnit ? "" : " (none yet: using 4 x ambientUnit)")
          << ", ambientUnit " << g_st.ambUnit << (g_st.haveAmbUnit ? "" : " (none yet)") << (calibrated ? "" : " (not used)")
          << "; samples sunlit " << g_st.nSun << " (lum " << g_st.mSun << "), shadowed " << g_st.nShadow << " (lum "
          << g_st.mShadow << ")" << (c.debugScale[1] > 0.5f ? "" : " [sun off: all geometry = shadowed]")
          << ", scene lum " << g_st.mScene << " (geometry " << g_st.mGeoFrac * 100.0f << " % of 2048)"
          << "; fog at 50 m " << g_st.mS50 << " = " << g_st.mS50 / sc0 * 100.0f << " % of scene, T " << g_st.mT50
          << "; at depth " << g_st.mFog << " = " << g_st.mFog / sc0 * 100.0f << " %, T " << g_st.mTDepth
          << "; sun lum " << Lum(g_st.smSun) << " x factor " << g_st.sunFactor << ", ambient lum " << Lum(g_st.smAmb)
          << ", far fade from " << c.farFade[0] << " m; exposure cb0[88].x " << exposure << ", auto-exposure flag cb0[91].x "
          << g_st.autoExposure;
        Log(t.str());
    }
    if (g_st.statFrames >= 600)
    {
        std::ostringstream t;
        t << std::setprecision(4) << "fog frames: " << g_st.statFrames << ", capture matched TAA view " << g_st.statMatched
          << " (mirrored/other view " << g_st.statMirror << ", max residual " << g_st.statMaxResidual << "), no capture "
          << g_st.statNoCapture << ", sun on " << g_st.statSunOn;
        Log(t.str());
        if (g_s.diagnostics && g_st.timers.samples)
        {
            const double n = g_st.timers.samples;
            std::ostringstream q;
            q << std::fixed << std::setprecision(3) << "fog GPU ms: inject " << g_st.timers.sum[0] / n << ", integrate "
              << g_st.timers.sum[1] / n << ", composite " << g_st.timers.sum[2] / n << ", total "
              << (g_st.timers.sum[0] + g_st.timers.sum[1] + g_st.timers.sum[2]) / n << " (avg over "
              << g_st.timers.samples << ", grid " << g_st.gx << "x" << g_st.gy << "x" << g_st.gz << ", " << desc.Width
              << "x" << desc.Height << ", debug " << mode << ")";
            Log(q.str());
        }
        g_st.timers.sum[0] = g_st.timers.sum[1] = g_st.timers.sum[2] = 0.0;
        g_st.timers.samples = 0;
        g_st.statFrames = g_st.statMatched = g_st.statMirror = g_st.statNoCapture = g_st.statSunOn = 0;
        g_st.statMaxResidual = 0.0f;
    }
}
} // namespace vol::fog
