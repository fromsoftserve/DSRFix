#include "sssr.h"
#include "menu.h" // [menu] hotkeys are ignored while the menu is open
#include "d3d11_state.h"
#include "rc.h"
#include "ao.h"
#include "rc_merge.h"
#include "pcss.h"

#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <cwchar>

namespace sssr
{
namespace
{
using Microsoft::WRL::ComPtr;

constexpr UINT kMaxRt = D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;
// The patched shaders write SV_Target4. DSR binds at most RT0..RT3 (its main pass is RT0 R11G11B10 + RT1 B8G8R8A8),
// so slot 4 never collides with a game target.
constexpr UINT kSlot = 4;
// Unwritten pixels: a valid unit normal for FFX (a zero normal would normalise to NaN) and roughness 2, which no
// shader writes: FFX sees it as not glossy (no ray), the debug views show it as not written.
constexpr float kClear[4] = { 0.0f, 0.0f, 1.0f, 2.0f };
// Stage 4 composite (sssr_composite.py): the patched lit shaders also write SV_Target5 = (probe radiance rgb,
// composite weight) -- the FFX environment fallback -- and replace their probe radiance with last frame's SSSR
// history (t24: rgb radiance, a = view depth) through the reprojection constants at b13.
constexpr UINT kProbeSlot = 5;
constexpr UINT kHistSlot = 24;
constexpr UINT kHistCbSlot = 13;
constexpr float kProbeClear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
constexpr int kModeCompositeOff = 12;

struct ContextState
{
    bool main = false;     // the game's current targets are the main scene colour + depth
    bool opaque = true;    // the current blend state has RT0 blending off
    bool injected = false; // RT1 is bound on the hardware
    uint32_t histGen = 0;  // generation of the history bound at t24 / b13 (0 = none)
    UINT count = 0;
    ComPtr<ID3D11RenderTargetView> rtvs[kMaxRt];
    ComPtr<ID3D11DepthStencilView> dsv;
};

LogFn g_log = nullptr;
bool g_enabled = true;
std::atomic_int g_debug = 0;
int g_debugKey = VK_F2;
// Master runtime switch (ActiveKey, default F1): off = no trace, no composite (vanilla probe), no debug view.
std::atomic_bool g_active = true;
int g_activeKey = VK_F1;
UINT g_logLimit = 48;
bool g_trace = true;
ffx::Settings g_settings;
constexpr int kModes = 14;
constexpr int kModeMotionMask = 13;
constexpr const char* kModeNames[kModes] = { "off", "normals", "roughness", "coverage", "SSSR (denoised)",
    "normal check (world)", "normal check (view)", "raw trace", "hit distance", "denoiser sample count",
    "probe radiance (FFX fallback)", "composite weight", "composite OFF (A/B)", "dynamic-object mask" };
constexpr const char* kModeLegend[kModes] = { "",
    "G-buffer world normal; magenta = not written",
    "perceptual roughness, white = rough; magenta = not written",
    "green = G-buffer written, red = not written",
    "denoised SSSR radiance (after DLAA)",
    "green = normal agrees with depth (world), red = flipped",
    "green = normal agrees with depth (view), red = flipped",
    "raw trace, 1 ray per 2x2 quad (after DLAA)",
    "hit distance: red < 0.25 m, yellow ~1 m, green > 3 m, black = miss",
    "denoiser history: black = new / rejected, white = 32 frames",
    "probe radiance used where rays miss",
    "green = SSSR used, red = probe kept, black = no probe",
    "vanilla probe reflections (A/B against mode 0)",
    "game motion buffer: green = moving/animated object (brighter = faster), blue = static" };
// On-screen status (top right, drawn at Present): 0 never, 1 while a debug view is on or for a few seconds after
// an SSSR hotkey, 2 always.
int g_overlay = 1;
std::atomic_uint64_t g_lastKeyTick = 0;
// Modes drawn into the DLAA output (after its temporal accumulation) instead of its input.
bool IsPostMode(int mode)
{
    return mode == 4 || mode == 7 || mode == 8 || mode == 9;
}
bool g_denoise = true;
// Trace variants (VariantKey cycles): FFX stock, strict hits, strict + grazing clamp, mirror rays + strict.
constexpr UINT kVariantFlags[] = { 0, 1, 3, 5 };
constexpr const char* kVariantNames[] = { "FFX stock", "strict hits", "strict hits + grazing clamp",
    "mirror rays + strict hits" };
std::atomic_int g_variant = 3;
int g_variantKey = VK_F11;

std::mutex g_mutex;
std::unordered_map<ID3D11DeviceContext*, ContextState> g_ctx;
std::unordered_map<ID3D11BlendState*, bool> g_blendOpaque;
std::unordered_map<ID3D11BlendState*, ComPtr<ID3D11BlendState>> g_blendDerived;  // null = use as is
std::unordered_set<std::string> g_seen;
std::atomic_uint32_t g_logs = 0;
std::atomic_uint32_t g_injectedBinds = 0;
std::atomic_uint32_t g_blendRebinds = 0;

ComPtr<ID3D11Texture2D> g_rt1;
ComPtr<ID3D11RenderTargetView> g_rt1Rtv;
ComPtr<ID3D11ShaderResourceView> g_rt1Srv;
ComPtr<ID3D11Texture2D> g_probe;
ComPtr<ID3D11RenderTargetView> g_probeRtv;
ComPtr<ID3D11ShaderResourceView> g_probeSrv;
// Probe radiance converted to the scene colour's space (the FFX environment fallback): the lit shaders shade in a
// gamma space and finish with pow(x, CompositeGamma) * exposure, while hits read the finished scene colour.
ComPtr<ID3D11Texture2D> g_env;
ComPtr<ID3D11ShaderResourceView> g_envSrv;
ComPtr<ID3D11UnorderedAccessView> g_envUav;
// Roughness-blur intermediate (H pass) and result (V pass).
ComPtr<ID3D11Texture2D> g_blurTmp, g_blurOut;
ComPtr<ID3D11ShaderResourceView> g_blurTmpSrv, g_blurOutSrv;
ComPtr<ID3D11UnorderedAccessView> g_blurTmpUav, g_blurOutUav;
ComPtr<ID3D11ComputeShader> g_blurHCs, g_blurVCs;
ComPtr<ID3D11Buffer> g_blurCb;
bool g_filter = true;           // ER-style roughness blur instead of the FFX temporal denoiser (mirror rays only)
float g_filterSoftness = 1.0f;
int g_filterMaxRadius = 12;
// The reflection result of this frame (filtered, denoised or raw): what the pack and the debug views read.
ID3D11ShaderResourceView* g_result = nullptr;
bool g_filteredThisFrame = false;
// SSSR history for the lit shaders: written by CSPack at the evaluate point, read by the next frame's lit pass.
ComPtr<ID3D11Texture2D> g_hist;
ComPtr<ID3D11ShaderResourceView> g_histSrv;
ComPtr<ID3D11UnorderedAccessView> g_histUav;
ComPtr<ID3D11Buffer> g_histCb;
std::atomic_uint32_t g_histGen = 0;  // non-zero = valid history to bind; bumps when the resources change
uint32_t g_histGenNext = 1;
std::atomic_uint32_t g_histBinds = 0;
// GetTickCount64 of the last PackHistory: a history older than kHistMaxAgeMs (DLAA off, TAA pass skipped, menus) is
// never bound, so the lit shaders cannot keep sampling a frozen reflection.
std::atomic_uint64_t g_packTick = 0;
constexpr uint64_t kHistMaxAgeMs = 250;
bool g_composite = true;
float g_compTolerance = 0.03f;  // relative view-depth match for the reprojected history
float g_compFade = 0.05f;       // linear-roughness width of the fade below RoughnessThreshold
float g_compStrength = 1.0f;
float g_compGamma = 2.2f;     // the lit shaders' output pow (1 = no conversion, the pre-fix behaviour)
float g_compExposure = 1.0f;  // scene colour = pow(shading, gamma) * exposure
float g_compGain = 1.0f;      // multiplier on the substituted SSSR radiance (1 = physically matched)
bool g_traceCharacters = false;
bool g_fillDynamic = true; // [SSSR] FillDynamic: disocclusion fill of character pixels in the history (CSPack Fill)
int g_fillRadius = 160;    // [SSSR] FillRadius: px searched each way
bool g_compositeCharacters = false;  // false: no SSSR substituted on dynamic objects (vanilla probe)  // false: dynamic objects are invisible to rays (pass-through)
float g_compGlint = 2.0f;     // thin-highlight clamp: max luminance vs the 5x5 mean (0 = off)
std::atomic_uint64_t g_lastTraceTick = 0;  // GetTickCount64 of the last successful trace (overlay status)
ComPtr<ID3D11ComputeShader> g_envCs;
DirectX::XMFLOAT3 g_prevEye{};
bool g_hasPrevEye = false;
UINT g_width = 0, g_height = 0;
ID3D11Resource* g_lastSceneColor = nullptr; // identity only, never dereferenced
ID3D11Resource* g_lastSceneDepth = nullptr; // identity only

// Debug view (immediate/evaluate context only).
ComPtr<ID3D11VertexShader> g_vs;
ComPtr<ID3D11PixelShader> g_ps;
ComPtr<ID3D11Buffer> g_cb;
ComPtr<ID3D11RasterizerState> g_rs;
ID3D11Texture2D* g_colorTex = nullptr;
ComPtr<ID3D11RenderTargetView> g_colorRtv;
ComPtr<ID3D11ComputeShader> g_rawCs;
ComPtr<ID3D11ComputeShader> g_packCs;
ID3D11Texture2D* g_postTex = nullptr;
ComPtr<ID3D11UnorderedAccessView> g_postUav;
bool g_tracedThisFrame = false;
uint64_t g_frames = 0;
bool g_debugFailed = false;

constexpr char kDebugShader[] = R"(
Texture2D<float4> G : register(t0);
Texture2D<float4> R : register(t1);
Texture2D<float> D : register(t2);
Texture2D<float4> P : register(t3);
Texture2D<float2> M : register(t4);
cbuffer C : register(b0) { uint Mode; float Gain; float Glint; uint SkipDynamic; row_major float4x4 CW; float4 PZ; };
// World position (clipToWorld space) of a pixel from the depth buffer.
float3 WP(int2 p)
{
    uint w, h;
    D.GetDimensions(w, h);
    float2 uv = (p + 0.5) / float2(w, h);
    float4 r = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, D.Load(int3(p, 0)), 1), CW);
    return r.xyz / r.w;
}
float3 Eye()
{
    return CW[2].xyz / CW[2].w;
}
// Geometric normal from depth (shorter one-sided difference on each axis, so edges don't smear), facing the eye.
float3 GeoN(int2 p, float3 c)
{
    float3 dx1 = WP(p + int2(1, 0)) - c, dx0 = c - WP(p - int2(1, 0));
    float3 dy1 = WP(p + int2(0, 1)) - c, dy0 = c - WP(p - int2(0, 1));
    float3 dx = dot(dx1, dx1) < dot(dx0, dx0) ? dx1 : dx0;
    float3 dy = dot(dy1, dy1) < dot(dy0, dy0) ? dy1 : dy0;
    float3 n = normalize(cross(dx, dy));
    return dot(n, c - Eye()) > 0 ? -n : n;
}
float4 VS(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
float4 PS(float4 p : SV_Position) : SV_Target
{
    if (Mode == 4)
        return float4(R.Load(int3(p.xy, 0)).rgb, 1);
    if (Mode == 13)  // game object-motion buffer: x < 1 = per-object vector, else "reproject from depth" (static)
    {
        float2 m = M.Load(int3(p.xy, 0));
        if (m.x >= 1.0)
            return float4(0, 0, 0.3, 1);
        return float4(0, 0.35 + saturate(length(m) * 200.0), 0, 1);
    }
    if (Mode == 10)  // probe radiance the patched shaders wrote, in scene colour space (the FFX environment fallback)
        return float4(P.Load(int3(p.xy, 0)).rgb, 1);
    if (Mode == 11)  // composite weight: black = probe, green = SSSR substituted (red = written but no history match)
    {
        float4 q = P.Load(int3(p.xy, 0));
        bool probe = dot(q.rgb, q.rgb) > 0;
        return float4(probe && q.w <= 0 ? 0.6 : 0, q.w, 0, 1);
    }
    float4 g = G.Load(int3(p.xy, 0));
    bool written = g.w < 1.5;
    if (Mode >= 5)
    {
        // 5: G-buffer normal read as WORLD space, 6: read as VIEW space (x right, y up, z forward).
        // Green = agrees with the depth-derived normal, red = opposite, dark = perpendicular, magenta = not written.
        if (!written)
            return float4(1, 0, 1, 1);
        int2 ip = int2(p.xy);
        float3 c = WP(ip);
        float3 geo = GeoN(ip, c);
        float3 n = normalize(g.xyz);
        if (Mode == 6)
        {
            float3 r = normalize(CW[0].xyz), u = normalize(CW[1].xyz);
            float3 f = normalize(cross(r, u));
            if (dot(f, c - Eye()) < 0)
                f = -f;
            n = n.x * r + n.y * u + n.z * f;
        }
        float d = dot(n, geo);
        return float4(saturate(-d), saturate(d), 0, 1);
    }
    if (Mode == 3)
        return written ? float4(0, 1, 0, 1) : float4(1, 0, 0, 1);
    if (!written)
        return float4(1, 0, 1, 1);
    if (Mode == 1)
        return float4(saturate(normalize(g.xyz) * 0.5 + 0.5), 1);
    return float4(saturate(g.www), 1);
}
RWTexture2D<float4> O : register(u0);
[numthreads(8, 8, 1)]
void CSRaw(uint2 id : SV_DispatchThreadID)
{
    uint w, h;
    O.GetDimensions(w, h);
    if (id.x >= w || id.y >= h)
        return;
    float4 r = R.Load(int3(id, 0));
    if (Mode == 9)
    {
        // Denoiser history length: black = no history (new / rejected), white = 32 accumulated samples.
        O[id] = float4(saturate(r.xxx / 32.0), 1);
        return;
    }
    if (Mode == 8)
    {
        // Hit distance of the raw trace: black = miss / not traced, red < 0.25 m (self-hit), yellow ~1 m, green > 3 m.
        if (dot(r.rgb, r.rgb) <= 0)
        {
            O[id] = float4(0, 0, 0, 1);
            return;
        }
        float t = saturate((log2(max(r.a, 1e-3)) + 2) / (log2(3.0) + 2));  // 0.25 m .. 3 m on a log scale
        O[id] = float4(saturate(2 - 2 * t), saturate(2 * t), 0, 1);
        return;
    }
    O[id] = float4(r.rgb, 1);
}
// ER-style reflection filter for the deterministic (mirror-ray) trace, replacing the FFX temporal denoiser:
// a separable Gaussian whose sigma follows the reflection cone footprint (hit distance x roughness / view depth) plus a
// roughness term, weighted by depth and normal so it never blurs across edges. No history, so no disocclusion trails;
// DLAA smooths what is left over time. R = raw trace (rgb, a = world hit distance) for H, H's output (a = sigma) for V.
cbuffer B : register(b1) { float4 BP; };  // x softness, y max radius px, z roughness threshold (linear), w px per unit at z = 1
float ViewZ(float d)
{
    return PZ.y / (d - PZ.x);
}
bool Glossy(float4 g)
{
    return g.w < 1.5 && g.w * g.w < BP.z;
}
float4 Blur(uint2 id, int2 dir, bool first)
{
    uint w, h;
    O.GetDimensions(w, h);
    float4 g = G.Load(int3(id, 0));
    float4 c = R.Load(int3(id, 0));
    if (!Glossy(g))
        return float4(c.rgb, 0);
    float z = max(ViewZ(D.Load(int3(id, 0))), 1e-3);
    float sigma = c.a;
    if (first)
    {
        float foot = c.a * g.w * g.w / z * BP.w;  // cone footprint in pixels
        sigma = min(BP.x * (0.5 * foot + 8.0 * saturate((g.w - 0.1) / 0.35)), 0.5 * BP.y);
    }
    if (!(sigma >= 0.3))
        return float4(c.rgb, first ? max(sigma, 0) : sigma);
    int r = min((int)ceil(2.0 * sigma), (int)BP.y);
    float3 n = normalize(g.xyz);
    float3 sum = 0;
    float ws = 0;
    for (int i = -r; i <= r; ++i)
    {
        int2 q = clamp(int2(id) + dir * i, int2(0, 0), int2(w - 1, h - 1));
        float4 gq = G.Load(int3(q, 0));
        if (!Glossy(gq))
            continue;
        float zq = ViewZ(D.Load(int3(q, 0)));
        // Grout bevels: their normals differ from the flat tile, and they reflect the sunlit window as 1-px spikes.
        // A strict normal weight keeps them apart, and the 1/(1+luma) (Karis) weight stops a spike from being
        // smeared over its neighbours (slightly darkens high-contrast areas; smooth areas are unchanged).
        float3 s = max(R.Load(int3(q, 0)).rgb, 0);
        float wt = exp(-0.5 * i * i / (sigma * sigma)) * exp(-abs(zq - z) / (0.05 * z)) *
                   pow(saturate(dot(normalize(gq.xyz), n)), 64) / (1.0 + dot(s, float3(0.2126, 0.7152, 0.0722)));
        sum += s * wt;
        ws += wt;
    }
    return float4(ws > 0 ? sum / ws : c.rgb, sigma);
}
[numthreads(8, 8, 1)]
void CSBlurH(uint2 id : SV_DispatchThreadID)
{
    uint w, h;
    O.GetDimensions(w, h);
    if (id.x < w && id.y < h)
        O[id] = Blur(id, int2(1, 0), true);
}
[numthreads(8, 8, 1)]
void CSBlurV(uint2 id : SV_DispatchThreadID)
{
    uint w, h;
    O.GetDimensions(w, h);
    if (id.x < w && id.y < h)
        O[id] = Blur(id, int2(0, 1), false);
}
// Probe radiance (shading space) -> scene colour space, for the FFX environment fallback. PZ.z gamma, PZ.w exposure.
[numthreads(8, 8, 1)]
void CSEnv(uint2 id : SV_DispatchThreadID)
{
    uint w, h;
    O.GetDimensions(w, h);
    if (id.x >= w || id.y >= h)
        return;
    float4 q = P.Load(int3(id, 0));
    float3 c = pow(max(q.rgb, 0), PZ.z) * PZ.w;
    O[id] = float4(all(isfinite(c)) ? c : 0, q.w);
}
// History for the lit shaders: rgb = SSSR radiance converted back to shading space (pow(r / PZ.w, 1 / PZ.z)),
// a = view depth (PZ.x = m22, PZ.y = m32), 0 where unusable.
// Packed history value of one static pixel: rgb = reflection in the shaders' gamma space, a = view depth (0 = none).
float4 PackAt(int2 id, uint w, uint h)
{
    float3 r = R.Load(int3(id, 0)).rgb;
    if (Glint > 0)
    {
        // Thin-highlight clamp: 1-2 px lines (tile grout bevels catching a bright window) alias into sparkles under
        // jitter and reprojection; limit a pixel to Glint x the luminance of its 5x5 neighbourhood mean.
        float sum = 0;
        [unroll] for (int y = -2; y <= 2; ++y)
            [unroll] for (int x = -2; x <= 2; ++x)
            {
                int2 q = clamp(id + int2(x, y), int2(0, 0), int2(w - 1, h - 1));
                sum += dot(max(R.Load(int3(q, 0)).rgb, 0), float3(0.2126, 0.7152, 0.0722));
            }
        float lum = dot(max(r, 0), float3(0.2126, 0.7152, 0.0722));
        float cap = Glint * sum / 25.0;
        if (lum > cap && lum > 0)
            r *= cap / lum;
    }
    float d = D.Load(int3(id, 0));
    float z = d < 1 ? PZ.y / (d - PZ.x) : 0;
    r = pow(max(r, 0) / PZ.w, 1 / PZ.z) * Gain;
    bool ok = all(isfinite(r)) && isfinite(z) && z > 0;
    return ok ? float4(r, z) : 0;
}

bool IsStatic(int2 q)
{
    return M.Load(int3(q, 0)).x >= 1.0 && D.Load(int3(q, 0)) < 1;
}

// Walks from p along dir until a static pixel (<= radius px, 4 px steps refined to 1 px). Returns the distance or 0.
int Seek(int2 p, int2 dir, int radius, uint w, uint h)
{
    int found = 0;
    [loop] for (int s = 4; s <= radius; s += 4)
    {
        int2 q = p + dir * s;
        if (any(q < 0) || q.x >= int(w) || q.y >= int(h))
            break;
        if (IsStatic(q))
        {
            found = s;
            break;
        }
    }
    if (found == 0)
        return 0;
    [loop] for (int t = found - 3; t < found; ++t)
        if (IsStatic(p + dir * t))
            return t;
    return found;
}

// Disocclusion fill (SkipDynamic bits 8..23 = radius): a character pixel gets the reflection of the static floor/wall
// around it, interpolated across it (1/z linear in screen space = exact depth for a plane). Next frame, the floor
// pixels the character uncovers then find a matching history instead of dropping to the vanilla probe for a frame
// (the trailing outline on glossy floors). Where the filled depth would match the character itself (feet), the pixel
// stays 0, so characters keep their vanilla reflection.
float4 Fill(int2 p, uint w, uint h, int radius)
{
    float4 best = 0;
    float bestSpan = 1e9;
    const int2 dirs[2] = { int2(1, 0), int2(0, 1) };
    [unroll] for (int k = 0; k < 2; ++k)
    {
        int a = Seek(p, -dirs[k], radius, w, h), b = Seek(p, dirs[k], radius, w, h);
        float4 ha = a ? PackAt(p - dirs[k] * a, w, h) : 0, hb = b ? PackAt(p + dirs[k] * b, w, h) : 0;
        float4 v = 0;
        float span = 1e9;
        if (ha.a > 0 && hb.a > 0)
        {
            float t = a / float(a + b);
            v = float4(lerp(ha.rgb, hb.rgb, t), 1 / lerp(1 / ha.a, 1 / hb.a, t));
            span = a + b;
        }
        else if (ha.a > 0 || hb.a > 0)
        {
            v = ha.a > 0 ? ha : hb;
            span = 4 * (ha.a > 0 ? a : b) + radius;  // one-sided: prefer a two-sided axis
        }
        if (v.a > 0 && span < bestSpan)
        {
            best = v;
            bestSpan = span;
        }
    }
    if (best.a <= 0)
        return 0;
    float d = D.Load(int3(p, 0));
    float zc = d < 1 ? PZ.y / (d - PZ.x) : 0;
    if (zc > 0 && abs(best.a - zc) < 0.08 * zc)
        return 0;
    return best;
}

[numthreads(8, 8, 1)]
void CSPack(uint2 id : SV_DispatchThreadID)
{
    uint w, h;
    O.GetDimensions(w, h);
    if (id.x >= w || id.y >= h)
        return;
    // Characters / animated objects (game motion buffer x < 1): no own history, so the lit shaders keep their
    // vanilla probe reflection on them; optionally filled from the static surroundings (Fill).
    if ((SkipDynamic & 1) && M.Load(int3(id, 0)).x < 1.0)
    {
        int radius = int((SkipDynamic >> 8) & 0xFFFF);
        O[id] = radius > 0 ? Fill(int2(id), w, h, radius) : 0;
        return;
    }
    O[id] = PackAt(int2(id), w, h);
}
)";

void Log(const std::string& text)
{
    if (g_log)
        g_log("[sssr] " + text);
}

bool TexDesc(ID3D11View* view, D3D11_TEXTURE2D_DESC& desc, ID3D11Resource** resource = nullptr)
{
    if (!view)
        return false;
    ComPtr<ID3D11Resource> r;
    view->GetResource(&r);
    ComPtr<ID3D11Texture2D> t;
    if (!r || FAILED(r.As(&t)))
        return false;
    t->GetDesc(&desc);
    if (resource)
        *resource = r.Get();
    return true;
}

// Caller holds g_mutex.
bool EnsureRt1(ID3D11Device* device, UINT width, UINT height)
{
    if (g_rt1 && g_width == width && g_height == height)
        return true;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = width;
    d.Height = height;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
    if (!device || FAILED(device->CreateTexture2D(&d, nullptr, &tex)) ||
        FAILED(device->CreateRenderTargetView(tex.Get(), nullptr, &rtv)) ||
        FAILED(device->CreateShaderResourceView(tex.Get(), nullptr, &srv)))
    {
        static bool logged = false;
        if (!logged) { Log("RT1 allocation failed"); logged = true; }
        return false;
    }
    ComPtr<ID3D11Texture2D> ptex, htex;
    ComPtr<ID3D11RenderTargetView> prtv;
    ComPtr<ID3D11ShaderResourceView> psrv, hsrv, esrv;
    ComPtr<ID3D11UnorderedAccessView> huav, euav;
    ComPtr<ID3D11Texture2D> etex, btex, otex;
    ComPtr<ID3D11ShaderResourceView> bsrv, osrv;
    ComPtr<ID3D11UnorderedAccessView> buav, ouav;
    D3D11_TEXTURE2D_DESC hd = d;
    hd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(device->CreateTexture2D(&d, nullptr, &ptex)) ||
        FAILED(device->CreateRenderTargetView(ptex.Get(), nullptr, &prtv)) ||
        FAILED(device->CreateShaderResourceView(ptex.Get(), nullptr, &psrv)) ||
        FAILED(device->CreateTexture2D(&hd, nullptr, &htex)) ||
        FAILED(device->CreateShaderResourceView(htex.Get(), nullptr, &hsrv)) ||
        FAILED(device->CreateUnorderedAccessView(htex.Get(), nullptr, &huav)) ||
        FAILED(device->CreateTexture2D(&hd, nullptr, &etex)) ||
        FAILED(device->CreateShaderResourceView(etex.Get(), nullptr, &esrv)) ||
        FAILED(device->CreateUnorderedAccessView(etex.Get(), nullptr, &euav)) ||
        FAILED(device->CreateTexture2D(&hd, nullptr, &btex)) ||
        FAILED(device->CreateShaderResourceView(btex.Get(), nullptr, &bsrv)) ||
        FAILED(device->CreateUnorderedAccessView(btex.Get(), nullptr, &buav)) ||
        FAILED(device->CreateTexture2D(&hd, nullptr, &otex)) ||
        FAILED(device->CreateShaderResourceView(otex.Get(), nullptr, &osrv)) ||
        FAILED(device->CreateUnorderedAccessView(otex.Get(), nullptr, &ouav)))
    {
        static bool logged = false;
        if (!logged) { Log("probe / history allocation failed"); logged = true; }
        return false;
    }
    if (!g_histCb)
    {
        D3D11_BUFFER_DESC cb{};
        cb.ByteWidth = 112;
        cb.Usage = D3D11_USAGE_DEFAULT;
        cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(device->CreateBuffer(&cb, nullptr, &g_histCb)))
        {
            Log("history constant buffer allocation failed");
            return false;
        }
    }
    g_rt1 = tex; g_rt1Rtv = rtv; g_rt1Srv = srv;
    g_probe = ptex; g_probeRtv = prtv; g_probeSrv = psrv;
    g_hist = htex; g_histSrv = hsrv; g_histUav = huav;
    g_env = etex; g_envSrv = esrv; g_envUav = euav;
    g_blurTmp = btex; g_blurTmpSrv = bsrv; g_blurTmpUav = buav;
    g_blurOut = otex; g_blurOutSrv = osrv; g_blurOutUav = ouav;
    g_histGen = 0;  // nothing valid in the new history yet
    g_width = width; g_height = height;
    Log("RT1 G-buffer + RT5 probe + SSSR history created " + std::to_string(width) + "x" + std::to_string(height) +
        " RGBA16F");
    return true;
}

void Recon(UINT count, ID3D11RenderTargetView* const* list, ID3D11DepthStencilView* dsv, bool opaque, bool main)
{
    if (g_logs.load() >= g_logLimit)
        return;
    std::ostringstream t;
    for (UINT i = 0; i < count; ++i)
    {
        D3D11_TEXTURE2D_DESC d{};
        if (TexDesc(list[i], d))
            t << " RT" << i << " " << d.Width << "x" << d.Height << " fmt " << d.Format;
        else if (list[i])
            t << " RT" << i << " non-2D";
    }
    D3D11_TEXTURE2D_DESC dd{};
    if (TexDesc(dsv, dd))
        t << " | DSV " << dd.Width << "x" << dd.Height << " fmt " << dd.Format;
    if (!dsv && !count)
        return;
    t << " | blend " << (opaque ? "opaque" : "on") << (main ? " -> MAIN" : "");
    const std::string sig = t.str();
    {
        std::lock_guard lock(g_mutex);
        if (!g_seen.insert(sig).second)
            return;
    }
    if (g_logs.fetch_add(1) < g_logLimit)
        Log("bind" + sig);
}

bool EnsureDebug(ID3D11Device* device)
{
    if (g_ps)
        return true;
    if (g_debugFailed)
        return false;
    g_debugFailed = true;
    ComPtr<ID3DBlob> vs, ps, cs, pack, env, blurH, blurV, err;
    if (FAILED(D3DCompile(kDebugShader, sizeof(kDebugShader) - 1, "dsr_sssr_debug", nullptr, nullptr, "VS", "vs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vs, &err)) ||
        FAILED(D3DCompile(kDebugShader, sizeof(kDebugShader) - 1, "dsr_sssr_debug", nullptr, nullptr, "CSRaw", "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &cs, &err)) ||
        FAILED(D3DCompile(kDebugShader, sizeof(kDebugShader) - 1, "dsr_sssr_debug", nullptr, nullptr, "PS", "ps_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ps, &err)) ||
        FAILED(D3DCompile(kDebugShader, sizeof(kDebugShader) - 1, "dsr_sssr_debug", nullptr, nullptr, "CSPack", "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &pack, &err)) ||
        FAILED(D3DCompile(kDebugShader, sizeof(kDebugShader) - 1, "dsr_sssr_debug", nullptr, nullptr, "CSEnv", "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &env, &err)) ||
        FAILED(D3DCompile(kDebugShader, sizeof(kDebugShader) - 1, "dsr_sssr_debug", nullptr, nullptr, "CSBlurH", "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blurH, &err)) ||
        FAILED(D3DCompile(kDebugShader, sizeof(kDebugShader) - 1, "dsr_sssr_debug", nullptr, nullptr, "CSBlurV", "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blurV, &err)))
    {
        Log(std::string("debug shader compile failed: ") +
            (err ? static_cast<const char*>(err->GetBufferPointer()) : "?"));
        return false;
    }
    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = 96;
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    D3D11_RASTERIZER_DESC rs{};
    rs.FillMode = D3D11_FILL_SOLID;
    rs.CullMode = D3D11_CULL_NONE;
    rs.DepthClipEnable = TRUE;
    if (FAILED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &g_vs)) ||
        FAILED(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &g_ps)) ||
        FAILED(device->CreateComputeShader(cs->GetBufferPointer(), cs->GetBufferSize(), nullptr, &g_rawCs)) ||
        FAILED(device->CreateComputeShader(pack->GetBufferPointer(), pack->GetBufferSize(), nullptr, &g_packCs)) ||
        FAILED(device->CreateComputeShader(env->GetBufferPointer(), env->GetBufferSize(), nullptr, &g_envCs)) ||
        FAILED(device->CreateComputeShader(blurH->GetBufferPointer(), blurH->GetBufferSize(), nullptr, &g_blurHCs)) ||
        FAILED(device->CreateComputeShader(blurV->GetBufferPointer(), blurV->GetBufferSize(), nullptr, &g_blurVCs)) ||
        FAILED(device->CreateBuffer(&cb, nullptr, &g_blurCb)) ||
        FAILED(device->CreateBuffer(&cb, nullptr, &g_cb)) || FAILED(device->CreateRasterizerState(&rs, &g_rs)))
    {
        g_ps.Reset();
        Log("debug pipeline creation failed");
        return false;
    }
    g_debugFailed = false;
    return true;
}

void DrawDebug(ID3D11DeviceContext* context, ID3D11Texture2D* color, const D3D11_TEXTURE2D_DESC& desc,
    ID3D11ShaderResourceView* rt1, ID3D11ShaderResourceView* radiance, ID3D11ShaderResourceView* depth,
    ID3D11ShaderResourceView* probe, ID3D11ShaderResourceView* objectMotion, const ffx::Camera& camera, int mode)
{
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!EnsureDebug(device.Get()))
        return;
    if (color != g_colorTex)
    {
        g_colorRtv.Reset();
        g_colorTex = nullptr;
        if (!(desc.BindFlags & D3D11_BIND_RENDER_TARGET) ||
            FAILED(device->CreateRenderTargetView(color, nullptr, &g_colorRtv)))
        {
            static bool logged = false;
            if (!logged) { Log("TAA input colour is not render-targetable; no debug view"); logged = true; }
            return;
        }
        g_colorTex = color;
    }
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(context->Map(g_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
    {
        const uint32_t data[4] = { static_cast<uint32_t>(mode), 0, 0, 0 };
        memcpy(m.pData, data, sizeof(data));
        memcpy(static_cast<char*>(m.pData) + 16, &camera.clipToWorld, sizeof(camera.clipToWorld));
        context->Unmap(g_cb.Get(), 0);
    }
    ID3D11RenderTargetView* rtv = g_colorRtv.Get();
    context->OMSetRenderTargets(1, &rtv, nullptr);
    context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    context->OMSetDepthStencilState(nullptr, 0);  // no DSV bound
    const D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(desc.Width), static_cast<float>(desc.Height), 0.0f, 1.0f };
    context->RSSetViewports(1, &vp);
    context->RSSetState(g_rs.Get());
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(g_vs.Get(), nullptr, 0);
    context->HSSetShader(nullptr, nullptr, 0);
    context->DSSetShader(nullptr, nullptr, 0);
    context->GSSetShader(nullptr, nullptr, 0);
    context->PSSetShader(g_ps.Get(), nullptr, 0);
    ID3D11ShaderResourceView* srvs[5] = { rt1, radiance, depth, probe, objectMotion };
    context->PSSetShaderResources(0, 5, srvs);
    ID3D11Buffer* cb = g_cb.Get();
    context->PSSetConstantBuffers(0, 1, &cb);
    context->Draw(3, 0);
    ID3D11ShaderResourceView* none[5] = {};
    context->PSSetShaderResources(0, 5, none);
}

// After the trace: history = (denoised SSSR radiance, view depth) for the next frame's lit shaders, plus the constants
// that reproject a camera-relative world position of that frame into this frame's pixels (sssr_composite.py).
void PackHistory(ID3D11DeviceContext* context, ID3D11ShaderResourceView* depthSrv, ID3D11UnorderedAccessView* histUav,
    ID3D11Buffer* histCb, const ffx::Camera& camera, UINT w, UINT h, ID3D11ShaderResourceView* objectMotion)
{
    using namespace DirectX;
    ID3D11ShaderResourceView* radiance = g_result;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!radiance || !histUav || !histCb || !EnsureDebug(device.Get()) || !g_packCs)
    {
        g_histGen = 0;
        return;
    }
    const XMMATRIX clipToWorld = XMLoadFloat4x4(&camera.clipToWorld);
    XMVECTOR det;
    const XMMATRIX worldToClip = XMMatrixInverse(&det, clipToWorld);
    // The next frame's positions are relative to its own eye: predict its eye with this frame's camera velocity.
    XMFLOAT3 delta{};
    if (g_hasPrevEye)
        delta = { camera.position.x - g_prevEye.x, camera.position.y - g_prevEye.y, camera.position.z - g_prevEye.z };
    const float step = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
    if (!(step < 1.0f))  // camera cut / teleport / first frame: no prediction
        delta = {};
    g_prevEye = camera.position;
    g_hasPrevEye = true;
    const XMMATRIX next = XMMatrixTranslation(delta.x, delta.y, delta.z) * worldToClip;
    struct
    {
        float c0[4];
        XMFLOAT4X4 m;
        float c5[4];
        float c6[4];
    } k{};
    k.c0[0] = g_compTolerance;
    k.c0[1] = g_settings.roughnessThreshold;
    k.c0[2] = 1.0f / g_compFade;
    k.c0[3] = 1.0f;  // never 0: keeps core's camera-matrix matcher away from this buffer
    XMStoreFloat4x4(&k.m, next);
    k.c5[0] = 0.5f * static_cast<float>(w);
    k.c5[1] = -0.5f * static_cast<float>(h);
    k.c5[2] = 0.5f * static_cast<float>(w);
    k.c5[3] = 0.5f * static_cast<float>(h);
    k.c6[0] = g_compStrength;
    if (!std::isfinite(XMVectorGetX(det)) || XMVectorGetX(det) == 0.0f)
    {
        g_histGen = 0;
        return;
    }
    context->UpdateSubresource(histCb, 0, nullptr, &k, 0, 0);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(context->Map(g_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
    {
        std::memset(m.pData, 0, 96);
        const float pz[4] = { camera.projection.m[2][2], camera.projection.m[3][2], g_compGamma, g_compExposure };
        std::memcpy(static_cast<char*>(m.pData) + 80, pz, sizeof(pz));
        std::memcpy(static_cast<char*>(m.pData) + 4, &g_compGain, sizeof(float));
        std::memcpy(static_cast<char*>(m.pData) + 8, &g_compGlint, sizeof(float));
        const uint32_t skip = !g_compositeCharacters && objectMotion
            ? 1u | (g_fillDynamic ? static_cast<uint32_t>(g_fillRadius) << 8 : 0u) : 0u;
        std::memcpy(static_cast<char*>(m.pData) + 12, &skip, sizeof(skip));
        context->Unmap(g_cb.Get(), 0);
    }
    ID3D11Buffer* cb = g_cb.Get();
    context->CSSetConstantBuffers(0, 1, &cb);
    ID3D11ShaderResourceView* srvs[5] = { nullptr, radiance, depthSrv, nullptr, objectMotion };
    context->CSSetShader(g_packCs.Get(), nullptr, 0);
    context->CSSetShaderResources(0, 5, srvs);
    context->CSSetUnorderedAccessViews(0, 1, &histUav, nullptr);
    context->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
    ID3D11ShaderResourceView* noSrv[5] = {};
    ID3D11UnorderedAccessView* noUav = nullptr;
    context->CSSetShaderResources(0, 5, noSrv);
    context->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
    context->CSSetShader(nullptr, nullptr, 0);
    g_packTick = GetTickCount64();
    if (!g_histGen.load())
    {
        std::lock_guard lock(g_mutex);
        g_histGen = g_histGenNext++;
        if (!g_histGenNext)
            g_histGenNext = 1;
    }
    if (g_frames <= 3 || g_frames % 600 == 0)
    {
        std::ostringstream t;
        t << "history packed: eye step " << step << " m, predicted delta (" << delta.x << " " << delta.y << " "
          << delta.z << "), m22 " << camera.projection.m[2][2] << " m32 " << camera.projection.m[3][2];
        Log(t.str());
    }
}

// Probe radiance -> scene colour space for the FFX environment fallback. Returns the converted SRV, or null.
ID3D11ShaderResourceView* ConvertEnv(ID3D11DeviceContext* context, ID3D11ShaderResourceView* probeSrv,
    ID3D11ShaderResourceView* envSrv, ID3D11UnorderedAccessView* envUav, UINT w, UINT h)
{
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!probeSrv || !envSrv || !envUav || !EnsureDebug(device.Get()) || !g_envCs)
        return nullptr;
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(context->Map(g_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        return nullptr;
    std::memset(m.pData, 0, 96);
    const float pz[4] = { 0.0f, 0.0f, g_compGamma, g_compExposure };
    std::memcpy(static_cast<char*>(m.pData) + 80, pz, sizeof(pz));
    context->Unmap(g_cb.Get(), 0);
    ID3D11Buffer* cb = g_cb.Get();
    context->CSSetConstantBuffers(0, 1, &cb);
    ID3D11ShaderResourceView* srvs[4] = { nullptr, nullptr, nullptr, probeSrv };
    context->CSSetShader(g_envCs.Get(), nullptr, 0);
    context->CSSetShaderResources(0, 4, srvs);
    context->CSSetUnorderedAccessViews(0, 1, &envUav, nullptr);
    context->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
    ID3D11ShaderResourceView* noSrv[4] = {};
    ID3D11UnorderedAccessView* noUav = nullptr;
    context->CSSetShaderResources(0, 4, noSrv);
    context->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
    context->CSSetShader(nullptr, nullptr, 0);
    return envSrv;
}

constexpr char kOverlayShader[] = R"(
Texture2D<float> T : register(t0);
cbuffer O : register(b0) { float4 Rect; };
float4 VS(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
float4 PS(float4 p : SV_Position) : SV_Target
{
    float c = T.Load(int3(int2(p.xy - Rect.xy), 0));
    return float4(c.xxx, 0.62 + 0.38 * c);
}
)";

struct OverlayGpu
{
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11BlendState> blend;
    ComPtr<ID3D11RasterizerState> rs;
    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11ShaderResourceView> text;
    UINT w = 0, h = 0;
    std::wstring shown;
    UINT fontPx = 0;
    bool failed = false;
} g_ov;

std::wstring KeyName(int vk)
{
    if (vk >= VK_F1 && vk <= VK_F24)
        return L"F" + std::to_wstring(vk - VK_F1 + 1);
    wchar_t t[16];
    swprintf_s(t, L"0x%X", vk);
    return t;
}

std::wstring Widen(const char* text)
{
    std::wstring w;
    for (; *text; ++text)
        w += static_cast<wchar_t>(static_cast<unsigned char>(*text));
    return w;
}

std::wstring OverlayText()
{
    const int mode = g_debug.load();
    const bool on = g_active.load();
    std::wostringstream t;
    t.setf(std::ios::fixed);
    t.precision(2);
    t << L"SSSR   [" << KeyName(g_activeKey) << L"]  " << (on ? L"ON" : L"OFF (vanilla probe)") << L"\n";
    t << L"Debug  [" << KeyName(g_debugKey) << L"]  " << mode << L"/" << (kModes - 1) << L"  " << Widen(kModeNames[mode]) << L"\n";
    if (kModeLegend[mode][0])
        t << L"       " << Widen(kModeLegend[mode]) << L"\n";
    t << L"Rays   [" << KeyName(g_variantKey) << L"] " << Widen(kVariantNames[g_variant.load()])
      << (g_traceCharacters ? L", characters block rays" : L", rays pass through characters") << L"\n";
    t << L"Filter: " << (g_filteredThisFrame ? L"roughness blur (no temporal), softness " : L"FFX temporal denoiser")
      << (g_filteredThisFrame ? std::to_wstring(g_filterSoftness).substr(0, 4) : std::wstring()) << L"\n";
    t << L"Characters: " << (g_compositeCharacters ? L"SSSR applied" : L"vanilla (no SSSR)") << L"\n";
    t << L"Gain " << g_compGain << L"  Glint " << g_compGlint << L"  Samples/quad " << g_settings.samplesPerQuad << L"  Rough < "
      << g_settings.roughnessThreshold << L"  Composite " << (g_composite ? L"on" : L"off");
    if (on && GetTickCount64() - g_lastTraceTick.load() > 250)
        t << L"\nNot tracing (needs DLAA on)";
    if (const std::wstring rcText = rc::OverlayText(); !rcText.empty())
        t << L"\n" << rcText;
    return t.str();
}

// White text on black, rendered by GDI into an R8 coverage texture.
bool RenderOverlayText(ID3D11Device* device, const std::wstring& text, UINT fontPx)
{
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc)
        return false;
    HFONT font = CreateFontW(-static_cast<int>(fontPx), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
    HGDIOBJ oldFont = SelectObject(dc, font);
    RECT r{};
    DrawTextW(dc, text.c_str(), -1, &r, DT_CALCRECT | DT_NOPREFIX);
    const LONG pad = static_cast<LONG>(fontPx / 2);
    const UINT w = static_cast<UINT>(r.right + 2 * pad), h = static_cast<UINT>(r.bottom + 2 * pad);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = static_cast<LONG>(w);
    bi.bmiHeader.biHeight = -static_cast<LONG>(h);
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (bmp && bits)
    {
        HGDIOBJ oldBmp = SelectObject(dc, bmp);
        std::memset(bits, 0, static_cast<size_t>(w) * h * 4);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT dr{ pad, pad, static_cast<LONG>(w) - pad, static_cast<LONG>(h) - pad };
        DrawTextW(dc, text.c_str(), -1, &dr, DT_NOPREFIX);
        GdiFlush();
        std::vector<uint8_t> cov(static_cast<size_t>(w) * h);
        const auto* px = static_cast<const uint8_t*>(bits);
        for (size_t i = 0; i < cov.size(); ++i)
            cov[i] = std::max({ px[i * 4], px[i * 4 + 1], px[i * 4 + 2] });
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w;
        d.Height = h;
        d.MipLevels = 1;
        d.ArraySize = 1;
        d.Format = DXGI_FORMAT_R8_UNORM;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_IMMUTABLE;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{ cov.data(), w, 0 };
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> srv;
        if (SUCCEEDED(device->CreateTexture2D(&d, &init, &tex)) &&
            SUCCEEDED(device->CreateShaderResourceView(tex.Get(), nullptr, &srv)))
        {
            g_ov.text = srv;
            g_ov.w = w;
            g_ov.h = h;
            ok = true;
        }
        SelectObject(dc, oldBmp);
        DeleteObject(bmp);
    }
    SelectObject(dc, oldFont);
    DeleteObject(font);
    DeleteDC(dc);
    return ok;
}

bool EnsureOverlay(ID3D11Device* device)
{
    if (g_ov.ps)
        return true;
    if (g_ov.failed)
        return false;
    g_ov.failed = true;
    ComPtr<ID3DBlob> vs, ps, err;
    if (FAILED(D3DCompile(kOverlayShader, sizeof(kOverlayShader) - 1, "dsr_sssr_overlay", nullptr, nullptr, "VS",
            "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vs, &err)) ||
        FAILED(D3DCompile(kOverlayShader, sizeof(kOverlayShader) - 1, "dsr_sssr_overlay", nullptr, nullptr, "PS",
            "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ps, &err)))
    {
        Log(std::string("overlay shader compile failed: ") +
            (err ? static_cast<const char*>(err->GetBufferPointer()) : "?"));
        return false;
    }
    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    D3D11_BUFFER_DESC cd{};
    cd.ByteWidth = 16;
    cd.Usage = D3D11_USAGE_DYNAMIC;
    cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &g_ov.vs)) ||
        FAILED(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &g_ov.ps)) ||
        FAILED(device->CreateBlendState(&bd, &g_ov.blend)) || FAILED(device->CreateRasterizerState(&rd, &g_ov.rs)) ||
        FAILED(device->CreateBuffer(&cd, nullptr, &g_ov.cb)))
    {
        g_ov.ps.Reset();
        Log("overlay pipeline creation failed");
        return false;
    }
    g_ov.failed = false;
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
    default: return f;
    }
}

// Runs the two blur passes on the raw trace. Returns the filtered SRV, or null on failure.
ID3D11ShaderResourceView* BlurReflections(ID3D11DeviceContext* context, ID3D11ShaderResourceView* raw,
    ID3D11ShaderResourceView* gbuffer, ID3D11ShaderResourceView* depth, const ffx::Camera& camera, UINT w, UINT h,
    ID3D11UnorderedAccessView* tmpUav, ID3D11ShaderResourceView* tmpSrv, ID3D11UnorderedAccessView* outUav,
    ID3D11ShaderResourceView* outSrv)
{
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!raw || !gbuffer || !depth || !tmpUav || !tmpSrv || !outUav || !outSrv || !EnsureDebug(device.Get()) ||
        !g_blurHCs || !g_blurVCs)
        return nullptr;
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(context->Map(g_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        return nullptr;
    std::memset(m.pData, 0, 96);
    const float pz[4] = { camera.projection.m[2][2], camera.projection.m[3][2], g_compGamma, g_compExposure };
    std::memcpy(static_cast<char*>(m.pData) + 80, pz, sizeof(pz));
    context->Unmap(g_cb.Get(), 0);
    if (FAILED(context->Map(g_blurCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        return nullptr;
    std::memset(m.pData, 0, 96);
    const float bp[4] = { g_filterSoftness, static_cast<float>(g_filterMaxRadius), g_settings.roughnessThreshold,
        camera.projection.m[1][1] * 0.5f * static_cast<float>(h) };
    std::memcpy(m.pData, bp, sizeof(bp));
    context->Unmap(g_blurCb.Get(), 0);
    ID3D11Buffer* cbs[2] = { g_cb.Get(), g_blurCb.Get() };
    context->CSSetConstantBuffers(0, 2, cbs);
    ID3D11ShaderResourceView* none[3] = {};
    ID3D11UnorderedAccessView* noUav = nullptr;
    // H: raw -> tmp
    ID3D11ShaderResourceView* hs[3] = { gbuffer, raw, depth };
    context->CSSetShader(g_blurHCs.Get(), nullptr, 0);
    context->CSSetShaderResources(0, 3, hs);
    context->CSSetUnorderedAccessViews(0, 1, &tmpUav, nullptr);
    context->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
    context->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
    context->CSSetShaderResources(0, 3, none);
    // V: tmp -> out
    ID3D11ShaderResourceView* vs[3] = { gbuffer, tmpSrv, depth };
    context->CSSetShader(g_blurVCs.Get(), nullptr, 0);
    context->CSSetShaderResources(0, 3, vs);
    context->CSSetUnorderedAccessViews(0, 1, &outUav, nullptr);
    context->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
    context->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
    context->CSSetShaderResources(0, 3, none);
    ID3D11Buffer* noCb[2] = {};
    context->CSSetConstantBuffers(0, 2, noCb);
    context->CSSetShader(nullptr, nullptr, 0);
    return outSrv;
}

DWORD WINAPI HotkeyThread(void*)
{
    bool was = false, vwas = false, awas = false;
    for (;;)
    {
        Sleep(25);
        DWORD pid = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        const bool focused = pid == GetCurrentProcessId() && !menu::IsOpen();
        const bool adown = focused && (GetAsyncKeyState(g_activeKey) & 0x8000) != 0;
        if (adown && !awas)
        {
            const bool on = !g_active.load();
            g_active = on;
            g_lastKeyTick = GetTickCount64();
            Log(std::string("SSSR -> ") + (on ? "ON" : "OFF (vanilla probe, no trace)"));
        }
        awas = adown;
        const bool vdown = focused && (GetAsyncKeyState(g_variantKey) & 0x8000) != 0;
        if (vdown && !vwas)
        {
            const int v = (g_variant.load() + 1) % 4;
            g_variant = v;
            g_lastKeyTick = GetTickCount64();
            Log(std::string("trace variant -> ") + kVariantNames[v]);
        }
        vwas = vdown;
        const bool down = focused && (GetAsyncKeyState(g_debugKey) & 0x8000) != 0;
        if (down && !was)
        {
            const int mode = (g_debug.load() + 1) % kModes;
            g_debug = mode;
            g_lastKeyTick = GetTickCount64();
            Log(std::string("debug view -> ") + kModeNames[mode]);
        }
        was = down;
    }
}
}

void Configure(const std::filesystem::path& root, LogFn log)
{
    g_log = log;
    const auto ini = (root / "dsr_sssr.ini").wstring();
    g_enabled = GetPrivateProfileIntW(L"SSSR", L"Enabled", 1, ini.c_str()) != 0;
    g_debug = static_cast<int>(GetPrivateProfileIntW(L"SSSR", L"Debug", 0, ini.c_str()) % kModes);
    g_trace = GetPrivateProfileIntW(L"SSSR", L"Trace", 1, ini.c_str()) != 0;
    g_denoise = GetPrivateProfileIntW(L"SSSR", L"Denoise", 1, ini.c_str()) != 0;
    g_variant = static_cast<int>(GetPrivateProfileIntW(L"SSSR", L"TraceVariant", 3, ini.c_str()) % 4);
    g_variantKey = static_cast<int>(GetPrivateProfileIntW(L"SSSR", L"VariantKey", VK_F11, ini.c_str()));
    const auto readFloat = [&](const wchar_t* key, float fallback) {
        wchar_t text[64]{};
        GetPrivateProfileStringW(L"SSSR", key, L"", text, 64, ini.c_str());
        return text[0] ? static_cast<float>(_wtof(text)) : fallback;
    };
    g_settings.roughnessThreshold = readFloat(L"RoughnessThreshold", g_settings.roughnessThreshold);
    g_settings.depthBufferThickness = readFloat(L"DepthThickness", g_settings.depthBufferThickness);
    g_settings.maxTraversalIntersections =
        GetPrivateProfileIntW(L"SSSR", L"MaxIntersections", g_settings.maxTraversalIntersections, ini.c_str());
    g_settings.samplesPerQuad = GetPrivateProfileIntW(L"SSSR", L"SamplesPerQuad", g_settings.samplesPerQuad, ini.c_str());
    if (g_settings.samplesPerQuad != 2 && g_settings.samplesPerQuad != 4)
        g_settings.samplesPerQuad = 1;
    g_debugKey = static_cast<int>(GetPrivateProfileIntW(L"SSSR", L"DebugKey", VK_F2, ini.c_str()));
    g_active = GetPrivateProfileIntW(L"SSSR", L"Active", 1, ini.c_str()) != 0;
    g_activeKey = static_cast<int>(GetPrivateProfileIntW(L"SSSR", L"ActiveKey", VK_F1, ini.c_str()));
    g_overlay = static_cast<int>(GetPrivateProfileIntW(L"SSSR", L"Overlay", 1, ini.c_str()));
    g_logLimit = GetPrivateProfileIntW(L"SSSR", L"LogLimit", 48, ini.c_str());
    g_composite = GetPrivateProfileIntW(L"SSSR", L"Composite", 1, ini.c_str()) != 0;
    g_compTolerance = readFloat(L"CompositeDepthTolerance", g_compTolerance);
    g_compFade = std::max(readFloat(L"CompositeFade", g_compFade), 1e-4f);
    g_compStrength = std::clamp(readFloat(L"CompositeStrength", g_compStrength), 0.0f, 1.0f);
    g_compGamma = std::clamp(readFloat(L"CompositeGamma", g_compGamma), 0.1f, 10.0f);
    g_compExposure = std::max(readFloat(L"CompositeExposure", g_compExposure), 1e-4f);
    g_compGain = std::clamp(readFloat(L"CompositeGain", g_compGain), 0.0f, 16.0f);
    g_compGlint = std::clamp(readFloat(L"CompositeGlintClamp", g_compGlint), 0.0f, 64.0f);
    g_traceCharacters = GetPrivateProfileIntW(L"SSSR", L"TraceCharacters", 0, ini.c_str()) != 0;
    g_compositeCharacters = GetPrivateProfileIntW(L"SSSR", L"CompositeCharacters", 0, ini.c_str()) != 0;
    g_fillDynamic = GetPrivateProfileIntW(L"SSSR", L"FillDynamic", 1, ini.c_str()) != 0;
    g_fillRadius = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"SSSR", L"FillRadius", 160, ini.c_str())), 8, 1024);
    g_filter = GetPrivateProfileIntW(L"SSSR", L"Filter", 1, ini.c_str()) != 0;
    g_filterSoftness = std::clamp(readFloat(L"FilterSoftness", g_filterSoftness), 0.0f, 8.0f);
    g_filterMaxRadius = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"SSSR", L"FilterMaxRadius", 12, ini.c_str())), 1, 32);
    Log(std::string("configured: Enabled ") + (g_enabled ? "1" : "0") + ", Active " + (g_active.load() ? "1" : "0") +
        " (ActiveKey " + std::to_string(g_activeKey) + "), Denoise " + (g_denoise ? "1" : "0") + ", Debug " + std::to_string(g_debug.load()) +
        ", DebugKey " + std::to_string(g_debugKey) + ", TraceVariant " + std::to_string(g_variant.load()) + " (VariantKey " + std::to_string(g_variantKey) + "), Trace " + (g_trace ? "1" : "0") + ", RoughnessThreshold " +
        std::to_string(g_settings.roughnessThreshold) + ", DepthThickness " + std::to_string(g_settings.depthBufferThickness) +
        ", MaxIntersections " + std::to_string(g_settings.maxTraversalIntersections) + ", SamplesPerQuad " +
        std::to_string(g_settings.samplesPerQuad) + ", Composite " + (g_composite ? "1" : "0") + " (tolerance " +
        std::to_string(g_compTolerance) + ", fade " + std::to_string(g_compFade) + ", strength " +
        std::to_string(g_compStrength) + ", gamma " +
        std::to_string(g_compGamma) + ", exposure " + std::to_string(g_compExposure) + ", gain " +
        std::to_string(g_compGain) + ", glint clamp " +
        std::to_string(g_compGlint) + ", TraceCharacters " +
        (g_traceCharacters ? "1" : "0") + ", Filter " + (g_filter ? "1" : "0") + " (softness " +
        std::to_string(g_filterSoftness) + ", max radius " + std::to_string(g_filterMaxRadius) + "), CompositeCharacters " + (g_compositeCharacters ? "1" : "0") + ") (stage 4: G-buffer + FFX trace + denoiser + in-shader composite, needs DLAA on)");
    if (g_enabled)
        if (HANDLE thread = CreateThread(nullptr, 0, &HotkeyThread, nullptr, 0, nullptr))
            CloseHandle(thread);
}

UINT FilterTargets(ID3D11DeviceContext* context, UINT count, ID3D11RenderTargetView* const* rtvs,
    ID3D11DepthStencilView* dsv, ID3D11RenderTargetView** out)
{
    UINT n = std::min(count, kMaxRt);
    ID3D11RenderTargetView* ours;
    ID3D11RenderTargetView* oursProbe;
    {
        std::lock_guard lock(g_mutex);
        ours = g_rt1Rtv.Get();
        oursProbe = g_probeRtv.Get();
    }
    bool slotFree = true;
    for (UINT i = 0; i < n; ++i)
    {
        out[i] = rtvs && rtvs[i] != ours && rtvs[i] != oursProbe ? rtvs[i] : nullptr;
        if (i >= kSlot && out[i])
            slotFree = false;
    }
    bool main = false;
    D3D11_TEXTURE2D_DESC c{}, d{};
    ID3D11Resource* colorRes = nullptr;
    ID3D11Resource* depthRes = nullptr;
    if (dsv && n >= 1 && out[0] && slotFree && TexDesc(out[0], c, &colorRes) && TexDesc(dsv, d, &depthRes))
        main = c.Format == DXGI_FORMAT_R11G11B10_FLOAT && c.Width == d.Width && c.Height == d.Height &&
            c.SampleDesc.Count == 1 && d.SampleDesc.Count == 1 && c.Width >= 640;
    // RC composite inputs (docs/rc-merge.md section 5). Runs whether or not SSSR is enabled; a no-op when
    // [RCMerge] Enabled=0.
    rc::OnSceneTargets(context, main);
    // PCSS cb11 for the patched cascaded receivers (docs/pcss.md); a no-op when [Shadows] PCSS=0.
    pcss::OnSceneTargets(context, main);
    ao::OnSceneTargets(context, main); // family B AO at t28 (P3); a no-op while our AO is off
    if (!g_enabled)
        return n;

    bool opaque, inject;
    // Composite: bind last frame's SSSR history for the patched lit shaders during the main scene pass only, and
    // unbind it elsewhere (the same shaders may draw with other cameras).
    const bool fresh = GetTickCount64() - g_packTick.load() < kHistMaxAgeMs;
    const uint32_t gen = main && fresh && g_active.load() && g_composite && g_debug.load() != kModeCompositeOff ? g_histGen.load() : 0;
    bool rebindHist = false;
    ID3D11ShaderResourceView* histSrv = nullptr;
    ID3D11Buffer* histCb = nullptr;
    {
        std::lock_guard lock(g_mutex);
        ContextState& s = g_ctx[context];
        if (gen || s.histGen)
        {
            rebindHist = true;
            s.histGen = gen;
            if (gen)
            {
                histSrv = g_histSrv.Get();
                histCb = g_histCb.Get();
            }
        }
        s.main = main;
        s.count = main ? n : 0;
        for (UINT i = 0; i < kMaxRt; ++i)
            s.rtvs[i] = main && i < n ? out[i] : nullptr;
        s.dsv = main ? dsv : nullptr;
        opaque = s.opaque;
        inject = main && opaque;
        if (inject)
        {
            ComPtr<ID3D11Device> device;
            context->GetDevice(&device);
            inject = EnsureRt1(device.Get(), c.Width, c.Height);
        }
        s.injected = inject;
        if (inject)
        {
            for (UINT i = n; i < kSlot; ++i)
                out[i] = nullptr;
            out[kSlot] = g_rt1Rtv.Get();
            out[kProbeSlot] = g_probeRtv.Get();
            n = std::max(n, kProbeSlot + 1);
            g_lastSceneColor = colorRes;
            g_lastSceneDepth = depthRes;
        }
    }
    if (inject)
        g_injectedBinds.fetch_add(1);
    if (rebindHist)
    {
        // The SRV / CB stay alive while bound (D3D holds a reference); a resize bumps the generation and rebinds.
        context->PSSetShaderResources(kHistSlot, 1, &histSrv);
        context->PSSetConstantBuffers(kHistCbSlot, 1, &histCb);
        if (histSrv)
            g_histBinds.fetch_add(1);
    }
    Recon(std::min(count, kMaxRt), out, dsv, opaque, main);
    return n;
}

bool OnBlendState(ID3D11DeviceContext* context, ID3D11BlendState* state, UINT* count, ID3D11RenderTargetView** out,
    ID3D11DepthStencilView** dsv)
{
    if (!g_enabled)
        return false;
    bool opaque = true;
    if (state)
    {
        std::lock_guard lock(g_mutex);
        auto it = g_blendOpaque.find(state);
        if (it == g_blendOpaque.end())
        {
            D3D11_BLEND_DESC bd{};
            state->GetDesc(&bd);
            const bool o = !bd.RenderTarget[0].BlendEnable;
            it = g_blendOpaque.emplace(state, o).first;
            if (o && g_logs.load() < g_logLimit)
            {
                std::ostringstream t;
                t << "opaque blend state " << state << ": RT0 mask 0x" << std::hex
                  << int(bd.RenderTarget[0].RenderTargetWriteMask) << ", independent " << bd.IndependentBlendEnable
                  << ", RT1 blend " << bd.RenderTarget[1].BlendEnable << " mask 0x"
                  << int(bd.RenderTarget[1].RenderTargetWriteMask) << ", alpha-to-coverage " << bd.AlphaToCoverageEnable;
                g_logs.fetch_add(1);
                Log(t.str());
            }
        }
        opaque = it->second;
    }
    std::lock_guard lock(g_mutex);
    ContextState& s = g_ctx[context];
    s.opaque = opaque;
    const bool want = s.main && opaque && g_rt1Rtv;
    if (!s.main || want == s.injected)
        return false;
    for (UINT i = 0; i < kMaxRt; ++i)
        out[i] = i < s.count ? s.rtvs[i].Get() : nullptr;
    *count = s.count;
    if (want)
    {
        out[kSlot] = g_rt1Rtv.Get();
        out[kProbeSlot] = g_probeRtv.Get();
        *count = std::max(*count, kProbeSlot + 1);
    }
    *dsv = s.dsv.Get();
    s.injected = want;
    g_blendRebinds.fetch_add(1);
    if (want)
        g_injectedBinds.fetch_add(1);
    return true;
}

ID3D11BlendState* MapBlendState(ID3D11BlendState* state)
{
    if (!g_enabled || !state)
        return state;
    {
        std::lock_guard lock(g_mutex);
        const auto it = g_blendDerived.find(state);
        if (it != g_blendDerived.end())
            return it->second ? it->second.Get() : state;
    }
    D3D11_BLEND_DESC bd{};
    state->GetDesc(&bd);
    const bool opaque = !bd.RenderTarget[0].BlendEnable;
    // The G-buffer slot follows RT0 unless blending is independent; it must be written unblended with all 4 channels.
    // The probe slot (5) likewise.
    const D3D11_RENDER_TARGET_BLEND_DESC& g = bd.IndependentBlendEnable ? bd.RenderTarget[kSlot] : bd.RenderTarget[0];
    const D3D11_RENDER_TARGET_BLEND_DESC& g5 =
        bd.IndependentBlendEnable ? bd.RenderTarget[kProbeSlot] : bd.RenderTarget[0];
    ComPtr<ID3D11BlendState> derived;
    if (opaque && (g.BlendEnable || g.RenderTargetWriteMask != D3D11_COLOR_WRITE_ENABLE_ALL ||
                   g5.BlendEnable || g5.RenderTargetWriteMask != D3D11_COLOR_WRITE_ENABLE_ALL))
    {
        D3D11_BLEND_DESC nd = bd;
        if (!bd.IndependentBlendEnable)
            for (UINT i = 1; i < kMaxRt; ++i)
                nd.RenderTarget[i] = bd.RenderTarget[0];
        nd.IndependentBlendEnable = TRUE;
        for (const UINT slot : { kSlot, kProbeSlot })
        {
            nd.RenderTarget[slot] = {};
            nd.RenderTarget[slot].BlendEnable = FALSE;
            nd.RenderTarget[slot].SrcBlend = nd.RenderTarget[slot].SrcBlendAlpha = D3D11_BLEND_ONE;
            nd.RenderTarget[slot].DestBlend = nd.RenderTarget[slot].DestBlendAlpha = D3D11_BLEND_ZERO;
            nd.RenderTarget[slot].BlendOp = nd.RenderTarget[slot].BlendOpAlpha = D3D11_BLEND_OP_ADD;
            nd.RenderTarget[slot].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        }
        ComPtr<ID3D11Device> device;
        state->GetDevice(&device);
        if (!device || FAILED(device->CreateBlendState(&nd, &derived)))
            derived.Reset();
    }
    std::lock_guard lock(g_mutex);
    const auto it = g_blendDerived.find(state);
    if (it != g_blendDerived.end())  // another thread got there first
        return it->second ? it->second.Get() : state;
    g_blendDerived.emplace(state, derived);
    g_blendOpaque.emplace(state, opaque);
    if (derived)
    {
        g_blendDerived.emplace(derived.Get(), nullptr);
        g_blendOpaque.emplace(derived.Get(), opaque);
    }
    if (opaque && g_logs.load() < g_logLimit)
    {
        g_logs.fetch_add(1);
        std::ostringstream t;
        t << "opaque blend state " << state << ": RT0 mask 0x" << std::hex << int(bd.RenderTarget[0].RenderTargetWriteMask)
          << ", independent " << bd.IndependentBlendEnable << ", slot " << kSlot << " blend " << g.BlendEnable
          << " mask 0x" << int(g.RenderTargetWriteMask) << (derived ? " -> substituted (slot opaque, mask 0xf)" : "");
        Log(t.str());
    }
    return derived ? derived.Get() : state;
}

void OnClearState(ID3D11DeviceContext* context)
{
    std::lock_guard lock(g_mutex);
    g_ctx[context] = ContextState{};
}

void Evaluate(ID3D11DeviceContext* context, ID3D11Texture2D* color, const D3D11_TEXTURE2D_DESC& colorDesc,
    ID3D11ShaderResourceView* colorSrv, ID3D11Texture2D* depth, ID3D11ShaderResourceView* depthSrv,
    const ffx::Camera& camera, ID3D11Texture2D* motion, ID3D11ShaderResourceView* objectMotion)
{
    if (!g_enabled)
        return;
    ++g_frames;
    ComPtr<ID3D11RenderTargetView> rtv, probeRtv;
    ComPtr<ID3D11ShaderResourceView> srv, probeSrv, envSrv;
    ComPtr<ID3D11UnorderedAccessView> histUav, envUav, blurTmpUav, blurOutUav;
    ComPtr<ID3D11ShaderResourceView> blurTmpSrv, blurOutSrv;
    ComPtr<ID3D11Buffer> histCb;
    UINT w, h;
    ID3D11Resource* scene;
    ID3D11Resource* sceneDepth;
    {
        std::lock_guard lock(g_mutex);
        rtv = g_rt1Rtv; srv = g_rt1Srv; w = g_width; h = g_height;
        probeRtv = g_probeRtv; probeSrv = g_probeSrv; histUav = g_histUav; histCb = g_histCb;
        envSrv = g_envSrv; envUav = g_envUav;
        blurTmpSrv = g_blurTmpSrv; blurTmpUav = g_blurTmpUav; blurOutSrv = g_blurOutSrv; blurOutUav = g_blurOutUav;
        scene = g_lastSceneColor;
        sceneDepth = g_lastSceneDepth;
    }
    const uint32_t binds = g_injectedBinds.exchange(0);
    const uint32_t rebinds = g_blendRebinds.exchange(0);
    if (g_frames <= 3 || g_frames % 600 == 0)
    {
        std::ostringstream t;
        t << "frame " << g_frames << ": RT1 injected binds " << binds << " (blend rebinds " << rebinds
          << "), TAA colour " << colorDesc.Width << "x" << colorDesc.Height << " fmt " << colorDesc.Format
          << (scene == color ? " == " : " != ") << "last injected scene RT0, TAA depth"
          << (sceneDepth == static_cast<ID3D11Resource*>(depth) ? " == " : " != ") << "last injected DSV, debug "
          << g_debug.load() << ", history binds " << g_histBinds.exchange(0) << ", history gen " << g_histGen.load();
        Log(t.str());
    }
    if (!rtv)
        return;
    const int mode = g_debug.load();
    bool traced = false;
    g_tracedThisFrame = false;
    if (g_active.load() && g_trace && w == colorDesc.Width && h == colorDesc.Height)
    {
        ffx::Inputs in;
        in.color = colorSrv;
        in.depth = depthSrv;
        in.gbuffer = srv.Get();
        // per-pixel probe radiance from the composite-patched shaders (else 0), in scene colour space
        in.environment = ConvertEnv(context, probeSrv.Get(), envSrv.Get(), envUav.Get(), w, h);
        if (!in.environment)
            envSrv.Reset();
        in.width = w;
        in.height = h;
        in.camera = camera;
        in.motion = motion;
        in.objectMotion = g_traceCharacters ? nullptr : objectMotion;
        g_settings.dsrFlags = kVariantFlags[g_variant.load()];
        const bool blur = g_filter && (g_settings.dsrFlags & 4u) != 0;  // deterministic rays: filter, no temporal
        in.denoise = g_denoise && !blur;
        in.keepRaw = mode == 7 || mode == 8;
        ffx::Settings st = g_settings;
        if (blur)
            st.samplesPerQuad = 4;  // every glossy pixel gets its own ray: no quad copies to blur over
        traced = ffx::Trace(context, in, st, g_log);
        g_tracedThisFrame = traced;
        g_result = traced ? ffx::Radiance() : nullptr;
        g_filteredThisFrame = false;
        if (traced && blur)
            if (ID3D11ShaderResourceView* f = BlurReflections(context, ffx::Radiance(), srv.Get(), depthSrv, camera, w, h,
                    blurTmpUav.Get(), blurTmpSrv.Get(), blurOutUav.Get(), blurOutSrv.Get()))
            {
                g_result = f;
                g_filteredThisFrame = true;
            }
    }
    if (traced)
        g_lastTraceTick = GetTickCount64();
    if (traced && g_composite)
        PackHistory(context, depthSrv, histUav.Get(), histCb.Get(), camera, w, h, objectMotion);
    else
        g_histGen = 0;
    // Modes 4/7/8 are drawn after DLAA (DrawPost) so its temporal accumulation does not hide the SSSR result.
    if (g_active.load() && mode && mode != kModeCompositeOff && !IsPostMode(mode) && w == colorDesc.Width && h == colorDesc.Height)
        DrawDebug(context, color, colorDesc, srv.Get(), g_result, depthSrv,
            mode == 10 && envSrv && traced ? envSrv.Get() : probeSrv.Get(), objectMotion, camera, mode);
    context->ClearRenderTargetView(rtv.Get(), kClear);
    if (probeRtv)
        context->ClearRenderTargetView(probeRtv.Get(), kProbeClear);
}

ID3D11ShaderResourceView* GBuffer(UINT width, UINT height)
{
    std::lock_guard lock(g_mutex);
    return g_enabled && g_rt1Srv && g_width == width && g_height == height ? g_rt1Srv.Get() : nullptr;
}

// [dlaa-optional] Same condition as Evaluate's in.denoise (trace on, FFX denoiser, not the roughness blur).
// Read every frame: F1, the variant key and live ini reloads change it.
bool WantsFullMotion()
{
    if (!g_enabled || !g_active.load() || !g_trace || !g_denoise)
        return false;
    const bool blur = g_filter && (kVariantFlags[g_variant.load()] & 4u) != 0;
    return !blur;
}

void DrawPost(ID3D11DeviceContext* context, ID3D11Texture2D* output)
{
    const int mode = g_debug.load();
    ID3D11ShaderResourceView* source = mode == 4 ? g_result : mode == 9 ? ffx::SampleCount() : ffx::RawRadiance();
    if (!IsPostMode(mode) || !g_tracedThisFrame || !output || !source)
        return;
    g_tracedThisFrame = false;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!EnsureDebug(device.Get()))
        return;
    if (output != g_postTex)
    {
        g_postUav.Reset();
        g_postTex = nullptr;
        if (FAILED(device->CreateUnorderedAccessView(output, nullptr, &g_postUav)))
        {
            static bool logged = false;
            if (!logged) { Log("DLAA output has no UAV; raw radiance view unavailable"); logged = true; }
            return;
        }
        g_postTex = output;
    }
    D3D11_TEXTURE2D_DESC desc{};
    output->GetDesc(&desc);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(context->Map(g_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
    {
        std::memset(m.pData, 0, 96);
        *static_cast<uint32_t*>(m.pData) = static_cast<uint32_t>(mode);
        context->Unmap(g_cb.Get(), 0);
    }
    ID3D11Buffer* cb = g_cb.Get();
    context->CSSetConstantBuffers(0, 1, &cb);
    ID3D11ShaderResourceView* srvs[2] = { nullptr, source };
    ID3D11UnorderedAccessView* uav = g_postUav.Get();
    context->CSSetShader(g_rawCs.Get(), nullptr, 0);
    context->CSSetShaderResources(0, 2, srvs);
    context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    context->Dispatch((desc.Width + 7) / 8, (desc.Height + 7) / 8, 1);
    ID3D11ShaderResourceView* noSrv[2] = {};
    ID3D11UnorderedAccessView* noUav = nullptr;
    context->CSSetShaderResources(0, 2, noSrv);
    context->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
    context->CSSetShader(nullptr, nullptr, 0);
}

void OnPresent(IDXGISwapChain* swapChain)
{
    if (!g_enabled || !swapChain || g_overlay <= 0)
        return;
    if (g_overlay == 1 && g_debug.load() == 0 && GetTickCount64() - g_lastKeyTick.load() > 4000 && !rc::OverlayWanted())
        return;
    ComPtr<ID3D11Texture2D> backBuffer;
    if (FAILED(swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))))
        return;
    ComPtr<ID3D11Device> device;
    backBuffer->GetDevice(&device);
    if (!device || !EnsureOverlay(device.Get()))
        return;
    D3D11_TEXTURE2D_DESC bd{};
    backBuffer->GetDesc(&bd);
    D3D11_RENDER_TARGET_VIEW_DESC rvd{};
    rvd.Format = TypedFormat(bd.Format);
    rvd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11RenderTargetView> rtv;  // per frame: holding a back-buffer reference would block ResizeBuffers
    if (FAILED(device->CreateRenderTargetView(backBuffer.Get(), &rvd, &rtv)))
    {
        static bool logged = false;
        if (!logged) { Log("overlay: back buffer format " + std::to_string(bd.Format) + " not render-targetable"); logged = true; }
        return;
    }
    const UINT fontPx = std::max(14u, bd.Height * 20 / 1440);
    const std::wstring text = OverlayText();
    if (text != g_ov.shown || fontPx != g_ov.fontPx || !g_ov.text)
    {
        if (!RenderOverlayText(device.Get(), text, fontPx))
            return;
        g_ov.shown = text;
        g_ov.fontPx = fontPx;
    }
    const float margin = static_cast<float>(fontPx);
    const float x = std::max(0.0f, static_cast<float>(bd.Width) - static_cast<float>(g_ov.w) - margin);
    const float y = margin;
    ComPtr<ID3D11DeviceContext> context;
    device->GetImmediateContext(&context);
    static D3D11State saved;
    saved.Capture(context.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(context->Map(g_ov.cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
    {
        const float rect[4] = { x, y, static_cast<float>(g_ov.w), static_cast<float>(g_ov.h) };
        std::memcpy(m.pData, rect, sizeof(rect));
        context->Unmap(g_ov.cb.Get(), 0);
    }
    D3D11_VIEWPORT vp{ x, y, static_cast<float>(g_ov.w), static_cast<float>(g_ov.h), 0.0f, 1.0f };
    context->IASetInputLayout(nullptr);
    context->GSSetShader(nullptr, nullptr, 0);
    context->HSSetShader(nullptr, nullptr, 0);
    context->DSSetShader(nullptr, nullptr, 0);
    context->OMSetDepthStencilState(nullptr, 0);
    ID3D11RenderTargetView* rt = rtv.Get();
    context->OMSetRenderTargets(1, &rt, nullptr);
    context->OMSetBlendState(g_ov.blend.Get(), nullptr, 0xFFFFFFFF);
    context->RSSetState(g_ov.rs.Get());
    context->RSSetViewports(1, &vp);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(g_ov.vs.Get(), nullptr, 0);
    context->PSSetShader(g_ov.ps.Get(), nullptr, 0);
    ID3D11ShaderResourceView* srv = g_ov.text.Get();
    context->PSSetShaderResources(0, 1, &srv);
    ID3D11Buffer* cb = g_ov.cb.Get();
    context->PSSetConstantBuffers(0, 1, &cb);
    context->Draw(3, 0);
    saved.Restore(context.Get());
}
}
