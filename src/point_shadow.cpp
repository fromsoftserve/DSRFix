#include "point_shadow.h"
#include "sun_two_sided_gs.h"
#include "menu.h" // [menu] hotkeys are ignored while the menu is open
#include "light_recon.h"
#include "reflect.h"
#include "shadow_scale.h"
#include "prof.h"
#include "frametime.h"
#include "sun_cache.h"

#include <MinHook.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include "ini_stamp.h"

namespace pshadow
{
namespace
{
using Microsoft::WRL::ComPtr;

constexpr uint32_t kMagic = 0x564C4352; // 'RCLV': the RC tracer's light tag (rc_voxel.cpp), = pointshadow_patch.py
constexpr UINT kCubes = 8;              // one cube per tag channel (rcv::kTagChannels), TextureCubeArray slices 6c .. 6c+5
constexpr float kNear = 0.05f;          // must match pointshadow_patch.py NEAR
constexpr UINT kLightStride = 48;
constexpr UINT kSlotParams = 18, kSlotCube = 19;

const char kGeometryShader[] = R"(
cbuffer PointShadow : register(b0)
{
    float4 gLight[8]; // per channel: xyz camera-relative position, w radius (0 = channel unused this frame)
    float4 gProj[8];  // per channel: x A = R/(R-n), y B = -n*R/(R-n), z near
    float4 gOpt;      // x min caster distance (all 3 vertices closer -> dropped), y facing cull sign (0 off)
    uint4 gMap[2];    // GS instance -> tag channel (8 = none): only active channels get an instance (CompactGs)
};
#ifndef INSTANCES
#define INSTANCES 8
#endif
// The game's VS $Globals during the sun shadow pass: gVC_WorldViewClipMtx, clip[i] = dot(row[i], world).
// The caster VS (*_Dep / *_DepAlp) only outputs SV_Position (+ depth in TEXCOORD0.xy), so the world
// position is recovered from the clip position with the inverse of this matrix.
cbuffer GameVS : register(b1)
{
    float4 gVP[4];
};
struct VSOut { float4 pos : SV_Position; };

float4x4 Inverse(float4x4 m)
{
    float a00 = m[0][0], a01 = m[0][1], a02 = m[0][2], a03 = m[0][3];
    float a10 = m[1][0], a11 = m[1][1], a12 = m[1][2], a13 = m[1][3];
    float a20 = m[2][0], a21 = m[2][1], a22 = m[2][2], a23 = m[2][3];
    float a30 = m[3][0], a31 = m[3][1], a32 = m[3][2], a33 = m[3][3];
    float b00 = a00 * a11 - a01 * a10, b01 = a00 * a12 - a02 * a10, b02 = a00 * a13 - a03 * a10;
    float b03 = a01 * a12 - a02 * a11, b04 = a01 * a13 - a03 * a11, b05 = a02 * a13 - a03 * a12;
    float b06 = a20 * a31 - a21 * a30, b07 = a20 * a32 - a22 * a30, b08 = a20 * a33 - a23 * a30;
    float b09 = a21 * a32 - a22 * a31, b10 = a21 * a33 - a23 * a31, b11 = a22 * a33 - a23 * a32;
    float det = b00 * b11 - b01 * b10 + b02 * b09 + b03 * b08 - b04 * b07 + b05 * b06;
    float4x4 r;
    r[0] = float4(a11 * b11 - a12 * b10 + a13 * b09, a02 * b10 - a01 * b11 - a03 * b09,
                  a31 * b05 - a32 * b04 + a33 * b03, a22 * b04 - a21 * b05 - a23 * b03);
    r[1] = float4(a12 * b08 - a10 * b11 - a13 * b07, a00 * b11 - a02 * b08 + a03 * b07,
                  a32 * b02 - a30 * b05 - a33 * b01, a20 * b05 - a22 * b02 + a23 * b01);
    r[2] = float4(a10 * b10 - a11 * b08 + a13 * b06, a01 * b08 - a00 * b10 - a03 * b06,
                  a30 * b04 - a31 * b02 + a33 * b00, a21 * b02 - a20 * b04 - a23 * b00);
    r[3] = float4(a11 * b07 - a10 * b09 - a12 * b06, a00 * b09 - a01 * b07 + a02 * b06,
                  a31 * b01 - a30 * b03 - a32 * b00, a20 * b03 - a21 * b01 + a22 * b00);
    return r / det;
}

float3 World(float4x4 inv, float4 clip)
{
    float4 w = mul(inv, clip);
    return w.xyz / w.w;
}
struct GSOut { float4 pos : SV_Position; uint face : SV_RenderTargetArrayIndex; };

// D3D cube face f: clip x = sc, y = -tc, w = |major axis|; p = pixel - light.
float4 Face(float3 p, uint f, float4 proj)
{
    float3 q;
    if (f == 0)      q = float3(-p.z,  p.y,  p.x);
    else if (f == 1) q = float3( p.z,  p.y, -p.x);
    else if (f == 2) q = float3( p.x, -p.z,  p.y);
    else if (f == 3) q = float3( p.x,  p.z, -p.y);
    else if (f == 4) q = float3( p.x,  p.y,  p.z);
    else             q = float3(-p.x,  p.y, -p.z);
    return float4(q.x, q.y, proj.x * q.z + proj.y, q.z);
}

bool Outside(float4 a, float4 b, float4 c, float near)
{
    return (a.x >  a.w && b.x >  b.w && c.x >  c.w) || (a.x < -a.w && b.x < -b.w && c.x < -c.w) ||
           (a.y >  a.w && b.y >  b.w && c.y >  c.w) || (a.y < -a.w && b.y < -b.w && c.y < -c.w) ||
           (a.w < near && b.w < near && c.w < near);
}

// One instance per active cube (tag channel, via gMap): a replayed caster draw feeds every active cube.
[instance(INSTANCES)]
[maxvertexcount(18)]
void main(triangle VSOut v[3], uint inst : SV_GSInstanceID, inout TriangleStream<GSOut> stream)
{
    uint light = gMap[inst >> 2][inst & 3];
    if (light >= 8)
        return;
    float4 L = gLight[light];
    float4 proj = gProj[light];
    if (!(L.w > 0.0))
        return;
    float4x4 inv = Inverse(float4x4(gVP[0], gVP[1], gVP[2], gVP[3]));
    float3 p0 = World(inv, v[0].pos) - L.xyz;
    float3 p1 = World(inv, v[1].pos) - L.xyz;
    float3 p2 = World(inv, v[2].pos) - L.xyz;
    float3 lo = min(p0, min(p1, p2));
    float3 hi = max(p0, max(p1, p2));
    if (any(lo > L.w) || any(hi < -L.w))
        return;
    if (max(length(p0), max(length(p1), length(p2))) < gOpt.x)
        return;
    float3 n = cross(p1 - p0, p2 - p0);
    float len = length(n);
    float side = dot(n, p0);
    if (len > 1e-12 && abs(side) > L.w * len)
        return;
    if (gOpt.y != 0.0 && side * gOpt.y > 0.0)
        return;
    [unroll] for (uint f = 0; f < 6; ++f)
    {
        float4 c0 = Face(p0, f, proj), c1 = Face(p1, f, proj), c2 = Face(p2, f, proj);
        if (Outside(c0, c1, c2, proj.z))
            continue;
        GSOut o;
        o.face = light * 6u + f;
        o.pos = c0; stream.Append(o);
        o.pos = c1; stream.Append(o);
        o.pos = c2; stream.Append(o);
        stream.RestartStrip();
    }
}
)";


// SunTwoSided geometry shaders (back-face replay and the fused draw): include/sun_two_sided_gs.h.

struct GsConstants
{
    float light[kCubes][4];
    float proj[kCubes][4];
    float opt[4];
    uint32_t map[8]; // GS instance -> channel, 8 = none
};
static_assert(sizeof(GsConstants) % 16 == 0);

using PSSetShaderResourcesFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT,
    ID3D11ShaderResourceView* const*);

std::filesystem::path g_root;
LogFn g_log = nullptr;
CameraFn g_camera = nullptr;
bool g_enabled = false;
UINT g_size = 512;
UINT g_cascadeMask = 15;        // cascades replayed into the static cache (captures only)
UINT g_dynamicCascadeMask = 1;  // cascades replayed every frame for skinned casters (DynamicCascadeMask)
UINT g_logEvery = 600;
float g_minCaster = 0.0f, g_facing = 0.0f, g_maxDistance = 30.0f;

std::mutex g_mutex;
std::unordered_map<void*, PSSetShaderResourcesFn> g_psSetSrv;
std::unordered_map<void*, void*> g_trampolines;

ComPtr<ID3D11Device> g_device;
ComPtr<ID3D11DeviceContext> g_immediate;
// Double-buffered: shaders sample g_srv[g_front] while the frame's casters are drawn into the other array.
// Each is a TextureCubeArray of kCubes cubes (24 slices), cube c = tag channel c.
// Static cache (2026-11-22, perf: replaying every caster each frame cost 60 -> 35 fps): g_staticCube holds the map
// geometry (non-skinned casters) of each cube, captured in one frame when a light gets a channel and again every
// StaticRefresh frames. At Present the back array is reset to a copy of the cache; during the frame only skinned
// casters (characters) are replayed into it.
ComPtr<ID3D11Texture2D> g_cube[2];
ComPtr<ID3D11DepthStencilView> g_dsv[2];
ComPtr<ID3D11ShaderResourceView> g_srv[2];
std::atomic_int g_front = 0;
UINT g_spread = 1; // ini key kept for the log only (the cache replaced the spread window)
ComPtr<ID3D11Texture2D> g_staticCube;
ComPtr<ID3D11DepthStencilView> g_staticDsv;
std::array<ComPtr<ID3D11DepthStencilView>, kCubes> g_staticCubeDsv;
ComPtr<ID3D11Buffer> g_staticConstants;
std::atomic_uint g_captureMask = 0; // cubes whose static geometry is captured this frame (set at Present)
std::atomic_uint g_dynamicMask = 0; // cubes that get the skinned casters this frame (set in ProcessLights)
uint32_t g_captureOk = 0;           // channels of g_captureMask that had their light this frame (static constants)
uint32_t g_pendingCapture = 0;      // new lights seen in ProcessLights: captured next frame
struct CacheSlot
{
    bool valid = false;
    double abs[3]{};
    float radius = 0.0f;
    uint64_t capturedFrame = 0;     // 0 = never captured
    uint64_t readyFrame = UINT64_MAX; // first frame whose sampled (front) array holds this light's static geometry
    uint32_t stable = 0;            // consecutive frames at this position (a moving light is never captured)
    uint64_t lastAttempt = 0;       // frame of the last scheduled capture (cooldown)
    uint64_t lastSeen = 0;          // last frame this channel had its light (a refresh needs the light present)
};
constexpr uint32_t kStableFrames = 3;
constexpr uint64_t kCaptureCooldown = 30;
constexpr double kSameLight = 0.3; // m, as the tagger's hysteresis
uint64_t g_attempts = 0, g_noCamera = 0;
std::array<CacheSlot, kCubes> g_cache{};
UINT g_staticRefresh = 1800; // 2026-11-22: was 300 (each refresh is a one-frame spike of ~2000 caster replays)
std::atomic<DynamicCasterFn> g_dynamicFn = nullptr;
std::atomic_uint64_t g_staticReplays = 0, g_dynamicReplays = 0;
uint64_t g_captures = 0, g_refreshes = 0;
ComPtr<ID3D11GeometryShader> g_gs;
// 2026-11-22 perf (1 ms in the Burg): variants with 1..8 GS instances, picked by the number of active channels.
std::array<ComPtr<ID3D11GeometryShader>, kCubes> g_gsN;
std::atomic_uint g_dynCount{ kCubes }, g_staticCount{ kCubes }; // instances needed (max of this and last frame)
uint32_t g_lastDyn = 0, g_lastStatic = 0;
std::atomic_bool g_compactGs{ true };     // [PointShadow] CompactGs, live
std::atomic_bool g_copyActiveOnly{ true }; // [PointShadow] CopyActiveOnly, live
ComPtr<ID3D11Buffer> g_constants;
ComPtr<ID3D11RasterizerState> g_rasterizer;
ComPtr<ID3D11DepthStencilState> g_depthState;
bool g_ready = false;

// SunTwoSided (2026-11-22, user request): back faces of the game's sun shadow casters also cast. The game's draw stays
// as it is (CULL_BACK); each such draw is replayed once with a CULL_FRONT copy of its rasterizer state and the GS
// above, which drops triangles beyond SunTwoSidedMaxDistance from the camera (the sky dome). The first version
// swapped the game's state for a CULL_NONE copy and restored it after the pass: D3D11 returned the game's own
// CULL_NONE state for that description, the restore broke the game's draws with it and the screen froze.
// Draws with a game PS (alpha-tested) are skipped: their back faces would cast solid. Shift+F4 toggles.
std::atomic_bool g_sunTwoSided = true;
std::atomic<float> g_sunCut{ 500.0f };
// SunTwoSidedCascades (2026-11-22, perf: 1.9 ms in the Burg with all 4): atlas quadrants (bit = cascade, 0 = near)
// whose casters get the back-face replay. Live.
std::atomic_uint g_sunCascades{ 15 };
std::array<std::atomic_uint64_t, 4> g_sunReplaysByCascade{};
float g_sunCutUploaded = -1.0f;
ComPtr<ID3D11GeometryShader> g_sunGs;
// SunTwoSidedFused (2026-11-22, live): one draw with the game's rasterizer state and kSunFusedGeometryShader replaces
// the game's draw plus the back-face replay (same rasterized triangles, half the draw calls, no rasterizer-state
// changes).
//   0 = the two-draw replay.
//   1 = fused; the GS is bound for the draw and unbound right after it (two GS state changes per caster).
//   2 = fused; the GS STAYS bound from one two-sided caster to the next, so a run of casters costs no state change
//       at all (only GS b1 when the game switches to another constant buffer). Every draw passes OnDraw before it
//       is issued, and OnDraw unbinds the GS before any draw that is not a fused caster (FusedRestoreIfBound); the
//       test is the GS actually bound on the context, never a remembered flag.
std::atomic_uint g_sunFused = 0;
std::atomic_bool g_sunFusedKept = false; // mode 2 was used: draws check for a GS left bound
ComPtr<ID3D11GeometryShader> g_sunFusedGs;
std::atomic_uint64_t g_sunFusedDraws = 0, g_sunFusedBinds = 0;
// What the context had at GS b0/b1 before the fused GS was bound, and the constant buffer now at b1 (identity only:
// a bound buffer cannot be freed, so its address cannot be reused while it is bound).
struct FusedBind
{
    ID3D11DeviceContext* context = nullptr;
    ComPtr<ID3D11Buffer> saved[2];
    ID3D11Buffer* vsCb = nullptr;
};
thread_local FusedBind t_fusedBind;

bool FusedBound(ID3D11DeviceContext* context)
{
    if (!g_sunFusedKept.load(std::memory_order_relaxed) || !g_sunFusedGs)
        return false;
    ID3D11GeometryShader* gs = nullptr;
    UINT instances = 0;
    context->GSGetShader(&gs, nullptr, &instances);
    if (gs)
        gs->Release();
    return gs == g_sunFusedGs.Get();
}

// The fused GS is bound on `context` (caller checked): back to what was there before (no GS, the saved buffers).
void FusedRestore(ID3D11DeviceContext* context)
{
    ID3D11Buffer* buffers[2]{};
    if (t_fusedBind.context == context)
    {
        buffers[0] = t_fusedBind.saved[0].Get();
        buffers[1] = t_fusedBind.saved[1].Get();
    }
    context->GSSetShader(nullptr, nullptr, 0);
    context->GSSetConstantBuffers(0, 2, buffers);
    if (t_fusedBind.context == context)
        t_fusedBind = FusedBind{};
}

void FusedRestoreIfBound(ID3D11DeviceContext* context)
{
    if (FusedBound(context))
        FusedRestore(context);
}
ComPtr<ID3D11Buffer> g_sunCb;
struct FrontState
{
    ComPtr<ID3D11RasterizerState> game; // held: keeps the address unique
    ComPtr<ID3D11RasterizerState> front;
};
std::mutex g_rsMutex;
std::unordered_map<ID3D11RasterizerState*, FrontState> g_frontStates; // nullptr key = the default state
std::array<std::atomic_uint64_t, 4> g_sunCull{}; // sun shadow draws by the game's cull mode (index = D3D11_CULL_MODE)
std::atomic_uint64_t g_sunReplays = 0, g_sunSkippedPs = 0;
// Alpha-tested casters (game PS bound): replay once with the CULL_FRONT clone and the game's own PS (no GS, so no
// distance cut), so foliage cards and thin alpha geometry also cast from their back faces. [PointShadow] SunTwoSidedAlpha.
std::atomic_bool g_sunTwoSidedAlpha = true;
std::atomic_uint64_t g_sunAlphaReplays = 0;
std::atomic_bool g_sunDescLogged = false;
std::mutex g_sunDescMutex;
std::string g_sunDesc;

std::atomic_bool g_on = true;      // F4
std::atomic_bool g_debugZero = false; // F3: clear the cube to 0 (the tagged light must go fully dark)
std::atomic_uint64_t g_cubeBinds = 0;
ComPtr<ID3D11Texture2D> g_staging;
std::atomic_uint64_t g_replays = 0;
std::array<std::atomic_uint64_t, 4> g_replaysByCascade{};
uint64_t g_frame = 0, g_windowStart = 0;
uint64_t g_framesTagged = 0, g_bufferWrites = 0;

struct Pending
{
    ID3D11Resource* resource = nullptr;
    uint8_t* data = nullptr;
    UINT size = 0;
};
Pending g_pending; // immediate context only

// Extension callbacks (Split RC tracer); independent of g_enabled / g_ready.
std::atomic<CasterFn> g_casterFn = nullptr;
std::atomic<SceneDrawFn> g_sceneDrawFn = nullptr;
std::atomic<LightWriteFn> g_lightWriteFn = nullptr;

// One sample per status window of the game's shadow-pass VS constants (VP rows + gVC_CameraPos).
ConstantsFn g_constantSource = nullptr;
std::atomic_bool g_wantSample = true;
std::mutex g_sampleMutex;
struct Sample
{
    float data[20]{};
    int cascade = -1;
    bool valid = false;
};
Sample g_sample;

// Clip (0,0,0.5,1) -> world through the inverse VP: the centre of the cascade in the shadow pass's world space.
bool ClipToWorld(const float vp[16], const double clip[4], double out[3])
{
    double a[4][8]{};
    for (int r = 0; r < 4; ++r)
    {
        for (int c = 0; c < 4; ++c)
            a[r][c] = vp[r * 4 + c];
        a[r][4 + r] = 1.0;
    }
    for (int c = 0; c < 4; ++c)
    {
        int p = c;
        for (int r = c + 1; r < 4; ++r)
            if (std::abs(a[r][c]) > std::abs(a[p][c]))
                p = r;
        if (std::abs(a[p][c]) < 1e-20)
            return false;
        for (int k = 0; k < 8; ++k)
            std::swap(a[c][k], a[p][k]);
        const double d = a[c][c];
        for (int k = 0; k < 8; ++k)
            a[c][k] /= d;
        for (int r = 0; r < 4; ++r)
            if (r != c)
            {
                const double f = a[r][c];
                for (int k = 0; k < 8; ++k)
                    a[r][k] -= f * a[c][k];
            }
    }
    double w[4]{};
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            w[r] += a[r][4 + c] * clip[c];
    if (std::abs(w[3]) < 1e-20)
        return false;
    for (int k = 0; k < 3; ++k)
        out[k] = w[k] / w[3];
    return true;
}

struct Chosen
{
    int slot = -1;
    float rel[3]{};
    float radius = 0.0f;
    float color[3]{};
};
std::array<Chosen, kCubes> g_chosen{};
std::array<uint64_t, kCubes> g_framesByChannel{};
uint64_t g_untaggedFrames = 0, g_farSkips = 0;

void Log(const std::string& text)
{
    if (g_log)
        g_log("[pshadow] " + text);
}

std::string Hex(uint32_t v)
{
    std::ostringstream t;
    t << "0x" << std::hex << v;
    return t.str();
}

bool Hook(void* target, void* detour, void** original, const char* name)
{
    {
        std::lock_guard lock(g_mutex);
        const auto it = g_trampolines.find(target);
        if (it != g_trampolines.end())
        {
            *original = it->second;
            return true;
        }
    }
    const MH_STATUS created = MH_CreateHook(target, detour, original);
    if (created != MH_OK)
    {
        Log(std::string("MH_CreateHook failed for ") + name + ": " + MH_StatusToString(created));
        return false;
    }
    const MH_STATUS enabled = MH_EnableHook(target);
    if (enabled != MH_OK && enabled != MH_ERROR_ENABLED)
    {
        Log(std::string("MH_EnableHook failed for ") + name + ": " + MH_StatusToString(enabled));
        return false;
    }
    std::lock_guard lock(g_mutex);
    g_trampolines[target] = *original;
    return true;
}

PSSetShaderResourcesFn OriginalPSSetSrv(ID3D11DeviceContext* context)
{
    void* vtable = *reinterpret_cast<void***>(context);
    // Per-thread cache of found entries: g_psSetSrv only gains entries and a vtable's original never changes, so a
    // cached hit is always current (every SRV bind on every recording thread used to take g_mutex here).
    thread_local void* cachedVtable[2]{};
    thread_local PSSetShaderResourcesFn cachedFn[2]{};
    thread_local unsigned next = 0;
    for (int i = 0; i < 2; ++i)
        if (cachedVtable[i] == vtable)
            return cachedFn[i];
    PSSetShaderResourcesFn found = nullptr;
    {
        std::lock_guard lock(g_mutex);
        const auto it = g_psSetSrv.find(vtable);
        if (it != g_psSetSrv.end())
            found = it->second;
    }
    if (found)
    {
        cachedVtable[next] = vtable;
        cachedFn[next] = found;
        next ^= 1u;
    }
    return found;
}

void STDMETHODCALLTYPE PSSetShaderResourcesHook(ID3D11DeviceContext* context, UINT start, UINT count,
    ID3D11ShaderResourceView* const* views)
{
    const PSSetShaderResourcesFn original = OriginalPSSetSrv(context);
    if (!original)
        return;
    ID3D11ShaderResourceView* scratch[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT];
    views = reflect::FilterShaderResources(count, views, scratch); // swaps the planar reflection views (half res)
    original(context, start, count, views);
    lights::OnPSShaderResources(context, start, count, views);
    // Bind the cube whenever t18 gets a light buffer, unless the game itself put a view at t19 in this call.
    const bool gameSets19 = views && start <= kSlotCube && kSlotCube < start + count && views[kSlotCube - start];
    if (g_ready && views && start <= kSlotParams && kSlotParams < start + count && views[kSlotParams - start] &&
        !gameSets19)
    {
        ID3D11ShaderResourceView* cube = g_srv[g_front.load(std::memory_order_relaxed)].Get();
        original(context, kSlotCube, 1, &cube);
        g_cubeBinds.fetch_add(1, std::memory_order_relaxed);
    }
}

bool CreateResources()
{
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = g_size;
    td.MipLevels = 1;
    td.ArraySize = 6 * kCubes;
    td.Format = DXGI_FORMAT_R32_TYPELESS;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
    HRESULT hr = S_OK;
    for (int b = 0; b < 2; ++b)
    {
    hr = g_device->CreateTexture2D(&td, nullptr, &g_cube[b]);
    if (FAILED(hr)) { Log("cube texture creation failed " + Hex(hr)); return false; }

    D3D11_DEPTH_STENCIL_VIEW_DESC dd{};
    dd.Format = DXGI_FORMAT_D32_FLOAT;
    dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
    dd.Texture2DArray.ArraySize = 6 * kCubes;
    hr = g_device->CreateDepthStencilView(g_cube[b].Get(), &dd, &g_dsv[b]);
    if (FAILED(hr)) { Log("cube DSV creation failed " + Hex(hr)); return false; }

    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = DXGI_FORMAT_R32_FLOAT;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBEARRAY;
    sd.TextureCubeArray.MipLevels = 1;
    sd.TextureCubeArray.First2DArrayFace = 0;
    sd.TextureCubeArray.NumCubes = kCubes;
    hr = g_device->CreateShaderResourceView(g_cube[b].Get(), &sd, &g_srv[b]);
    if (FAILED(hr)) { Log("cube SRV creation failed " + Hex(hr)); return false; }
    }

    hr = g_device->CreateTexture2D(&td, nullptr, &g_staticCube);
    if (FAILED(hr)) { Log("static cube texture creation failed " + Hex(hr)); return false; }
    {
        D3D11_DEPTH_STENCIL_VIEW_DESC dd{};
        dd.Format = DXGI_FORMAT_D32_FLOAT;
        dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
        dd.Texture2DArray.ArraySize = 6 * kCubes;
        hr = g_device->CreateDepthStencilView(g_staticCube.Get(), &dd, &g_staticDsv);
        if (FAILED(hr)) { Log("static DSV creation failed " + Hex(hr)); return false; }
        for (UINT c = 0; c < kCubes; ++c)
        {
            dd.Texture2DArray.FirstArraySlice = 6 * c;
            dd.Texture2DArray.ArraySize = 6;
            hr = g_device->CreateDepthStencilView(g_staticCube.Get(), &dd, &g_staticCubeDsv[c]);
            if (FAILED(hr)) { Log("static cube DSV creation failed " + Hex(hr)); return false; }
        }
    }

    ComPtr<ID3DBlob> code, errors;
    hr = D3DCompile(kGeometryShader, sizeof(kGeometryShader) - 1, "dsr_point_shadow_gs", nullptr, nullptr, "main",
        "gs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
    if (FAILED(hr))
    {
        Log("GS compile failed: " + std::string(errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?"));
        return false;
    }
    hr = g_device->CreateGeometryShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_gs);
    if (FAILED(hr)) { Log("CreateGeometryShader failed " + Hex(hr)); return false; }
    for (UINT n = 1; n <= kCubes; ++n)
    {
        const std::string count = std::to_string(n);
        const D3D_SHADER_MACRO macros[] = { { "INSTANCES", count.c_str() }, { nullptr, nullptr } };
        ComPtr<ID3DBlob> nCode, nErrors;
        if (SUCCEEDED(D3DCompile(kGeometryShader, sizeof(kGeometryShader) - 1, "dsr_point_shadow_gs_n", macros, nullptr,
                "main", "gs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &nCode, &nErrors)))
            g_device->CreateGeometryShader(nCode->GetBufferPointer(), nCode->GetBufferSize(), nullptr, &g_gsN[n - 1]);
        if (!g_gsN[n - 1])
            Log("GS variant " + count + " failed (CompactGs falls back to 8 instances)");
    }
    {
        ComPtr<ID3DBlob> sunCode, sunErrors;
        hr = D3DCompile(kSunGeometryShader, sizeof(kSunGeometryShader) - 1, "dsr_sun_two_sided_gs", nullptr, nullptr,
            "main", "gs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &sunCode, &sunErrors);
        if (FAILED(hr) || FAILED(g_device->CreateGeometryShader(sunCode->GetBufferPointer(), sunCode->GetBufferSize(),
                              nullptr, &g_sunGs)))
        {
            Log("sun two-sided GS failed: " +
                std::string(sunErrors ? static_cast<const char*>(sunErrors->GetBufferPointer()) : "create"));
            g_sunGs.Reset();
        }
        ComPtr<ID3DBlob> fusedCode, fusedErrors;
        if (FAILED(D3DCompile(kSunFusedGeometryShader, sizeof(kSunFusedGeometryShader) - 1, "dsr_sun_two_sided_fused_gs",
                nullptr, nullptr, "main", "gs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &fusedCode, &fusedErrors)) ||
            FAILED(g_device->CreateGeometryShader(fusedCode->GetBufferPointer(), fusedCode->GetBufferSize(), nullptr,
                &g_sunFusedGs)))
        {
            Log("sun two-sided fused GS failed (SunTwoSidedFused falls back to the replay): " +
                std::string(fusedErrors ? static_cast<const char*>(fusedErrors->GetBufferPointer()) : "create"));
            g_sunFusedGs.Reset();
        }
        D3D11_BUFFER_DESC cd{};
        cd.ByteWidth = 16;
        cd.Usage = D3D11_USAGE_DEFAULT;
        cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        const float cut[4] = { g_sunCut.load(), 0.0f, 0.0f, 0.0f };
        D3D11_SUBRESOURCE_DATA init{ cut, 0, 0 };
        if (FAILED(g_device->CreateBuffer(&cd, &init, &g_sunCb)))
        {
            g_sunGs.Reset();
            g_sunFusedGs.Reset();
        }
        g_sunCutUploaded = cut[0];
    }

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(GsConstants);
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    hr = g_device->CreateBuffer(&bd, nullptr, &g_constants);
    if (FAILED(hr)) { Log("GS constant buffer creation failed " + Hex(hr)); return false; }
    hr = g_device->CreateBuffer(&bd, nullptr, &g_staticConstants);
    if (FAILED(hr)) { Log("GS static constant buffer creation failed " + Hex(hr)); return false; }

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    rd.SlopeScaledDepthBias = 1.5f;
    hr = g_device->CreateRasterizerState(&rd, &g_rasterizer);
    if (FAILED(hr)) { Log("rasterizer state creation failed " + Hex(hr)); return false; }

    D3D11_DEPTH_STENCIL_DESC ds{};
    ds.DepthEnable = TRUE;
    ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    ds.DepthFunc = D3D11_COMPARISON_LESS;
    hr = g_device->CreateDepthStencilState(&ds, &g_depthState);
    if (FAILED(hr)) { Log("depth state creation failed " + Hex(hr)); return false; }

    D3D11_TEXTURE2D_DESC st = td;
    st.Usage = D3D11_USAGE_STAGING;
    st.BindFlags = 0;
    st.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    st.MiscFlags = 0;
    if (FAILED(g_device->CreateTexture2D(&st, nullptr, &g_staging)))
        Log("staging texture creation failed: no cube readback in status lines");

    for (auto& d : g_dsv)
        g_immediate->ClearDepthStencilView(d.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    g_immediate->ClearDepthStencilView(g_staticDsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    return true;
}

// Per used cube: share of texels written (< 1.0) over its 6 faces and the minimum depth. Stalls; status lines only.
std::string CubeReadback()
{
    if (!g_staging)
        return " n/a";
    std::ostringstream t;
    t << std::setprecision(4);
    for (UINT cube = 0; cube < kCubes; ++cube)
    {
    if (g_chosen[cube].slot < 0)
        continue;
    uint64_t written = 0;
    float lo = 1.0f;
    for (UINT face = cube * 6; face < cube * 6 + 6; ++face)
    {
        g_immediate->CopySubresourceRegion(g_staging.Get(), face, 0, 0, 0, g_cube[g_front.load()].Get(), face, nullptr);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(g_immediate->Map(g_staging.Get(), face, D3D11_MAP_READ, 0, &m)))
            return t.str() + " map failed";
        for (UINT y = 0; y < g_size; ++y)
        {
            const auto* row = reinterpret_cast<const float*>(static_cast<const uint8_t*>(m.pData) + y * m.RowPitch);
            for (UINT x = 0; x < g_size; ++x)
            {
                written += row[x] < 1.0f;
                lo = std::min(lo, row[x]);
            }
        }
        g_immediate->Unmap(g_staging.Get(), face);
    }
    t << " c" << cube << ' ' << 100.0 * static_cast<double>(written) / (6.0 * g_size * g_size) << "% min " << lo;
    }
    return t.str();
}

// Runs after the RC tracer's tagger (rc_voxel.cpp OnLightWrite), which picks up to 4 lights (player light excluded,
// hysteresis by position) and writes byte 40 = channel, byte 44 = 'RCLV'. Cube c renders the light tagged c. Tags
// beyond MaxDistance, and all tags while F4 is off, are cleared so the shaders leave those lights unshadowed.
void ProcessLights(uint8_t* data, UINT size)
{
    const UINT count = size / kLightStride;
    std::array<Chosen, kCubes> chosen{};
    const bool on = g_on.load();
    for (UINT i = 0; i < count; ++i)
    {
        auto* f = reinterpret_cast<float*>(data + i * kLightStride);
        auto* u = reinterpret_cast<uint32_t*>(f);
        if (u[11] != kMagic)
            continue;
        const uint32_t ch = u[10];
        const float radius = f[7];
        const bool tooFar = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]) > g_maxDistance;
        if (!on || ch >= kCubes || chosen[ch].slot >= 0 || !(radius > kNear * 2.0f) || tooFar)
        {
            g_farSkips += tooFar;
            u[10] = 0;
            u[11] = 0;
            continue;
        }
        Chosen& c = chosen[ch];
        c.slot = static_cast<int>(i);
        std::memcpy(c.rel, f, sizeof(c.rel));
        std::memcpy(c.color, f + 4, sizeof(c.color));
        c.radius = radius;
    }
    float cam[3]{};
    const bool haveCam = g_camera && g_camera(cam);
    if (!haveCam)
    {
        // No absolute position: the cache cannot tell lights apart. Leave every light unshadowed this frame.
        ++g_noCamera;
        for (UINT c = 0; c < kCubes; ++c)
            if (chosen[c].slot >= 0)
            {
                auto* u = reinterpret_cast<uint32_t*>(data + chosen[c].slot * kLightStride);
                u[10] = 0;
                u[11] = 0;
            }
        g_dynamicMask = 0;
        g_captureOk = 0;
        ++g_untaggedFrames;
        ++g_bufferWrites;
        g_chosen = chosen;
        return;
    }
    GsConstants k{}, ks{};
    for (UINT i = 0; i < kCubes; ++i)
        k.map[i] = ks.map[i] = kCubes;
    const auto setLight = [](GsConstants& g, UINT c, const Chosen& ch) {
        const float r = ch.radius;
        std::memcpy(g.light[c], ch.rel, sizeof(ch.rel));
        g.light[c][3] = r;
        g.proj[c][0] = r / (r - kNear);
        g.proj[c][1] = -kNear * r / (r - kNear);
        g.proj[c][2] = kNear;
    };
    uint32_t dynamic = 0, captureOk = 0;
    const uint32_t capturing = g_captureMask.load();
    for (UINT c = 0; c < kCubes; ++c)
    {
        if (chosen[c].slot < 0)
            continue;
        ++g_framesByChannel[c];
        CacheSlot& slot = g_cache[c];
        double abs[3]{};
        for (int a = 0; a < 3; ++a)
            abs[a] = double(chosen[c].rel[a]) + cam[a];
        const double dx = abs[0] - slot.abs[0], dy = abs[1] - slot.abs[1], dz = abs[2] - slot.abs[2];
        if (!slot.valid || dx * dx + dy * dy + dz * dz > kSameLight * kSameLight ||
            std::abs(slot.radius - chosen[c].radius) > 1e-3f)
        {
            // A new (or moved) light on this channel: unshadowed until its static geometry is captured and sampled.
            slot = {};
            slot.valid = true;
            std::memcpy(slot.abs, abs, sizeof(abs));
            slot.radius = chosen[c].radius;
        }
        ++slot.stable;
        slot.lastSeen = g_frame;
        if (capturing & (1u << c))
            captureOk |= 1u << c;
        // Schedule a first capture once the light has held still; a failed attempt (light missing on the capture
        // frame) is retried only after the cooldown.
        if (slot.readyFrame == UINT64_MAX && !(capturing & (1u << c)) && slot.stable >= kStableFrames &&
            g_frame - slot.lastAttempt >= kCaptureCooldown)
        {
            g_pendingCapture |= 1u << c;
            slot.lastAttempt = g_frame;
            ++g_attempts;
        }
        // Static constants for this frame's captures and the next frame's (uploaded every frame, so a capture
        // reads a current position whether the game's shadow lists run before or after this upload).
        if ((capturing | g_pendingCapture) & (1u << c))
            setLight(ks, c, chosen[c]);
        if (g_frame < slot.readyFrame)
        {
            auto* u = reinterpret_cast<uint32_t*>(data + chosen[c].slot * kLightStride);
            u[10] = 0;
            u[11] = 0;
            continue;
        }
        setLight(k, c, chosen[c]);
        dynamic |= 1u << c;
    }
    {
        const bool compact = g_compactGs.load(std::memory_order_relaxed);
        const auto fill = [&](GsConstants& g) {
            uint32_t n = 0;
            for (UINT c = 0; c < kCubes; ++c)
                if (!compact || g.light[c][3] > 0.0f)
                    g.map[n++] = c;
            return n;
        };
        const uint32_t nd = fill(k), ns = fill(ks);
        // Lists recorded this frame may run against last frame's upload or this one: cover both.
        g_dynCount = std::max(nd, g_lastDyn);
        g_staticCount = std::max(ns, g_lastStatic);
        g_lastDyn = nd;
        g_lastStatic = ns;
    }
    k.opt[0] = ks.opt[0] = g_minCaster;
    k.opt[1] = ks.opt[1] = g_facing;
    g_immediate->UpdateSubresource(g_constants.Get(), 0, nullptr, &k, 0, 0);
    g_immediate->UpdateSubresource(g_staticConstants.Get(), 0, nullptr, &ks, 0, 0);
    g_captureOk = captureOk;
    if (dynamic)
        ++g_framesTagged;
    else
        ++g_untaggedFrames;
    g_dynamicMask = dynamic;
    ++g_bufferWrites;
    g_chosen = chosen;
}

// A sun shadow caster draw: replay its back faces (see g_sunTwoSided). The game's draw itself is not touched.
// true: the fused draw was issued, it replaces the game's own draw (the caller must not issue that one).
bool SunBackFaces(ID3D11DeviceContext* context, DrawThunk draw, void* user, UINT cascade)
{
    ID3D11RasterizerState* rs = nullptr;
    context->RSGetState(&rs);
    D3D11_RASTERIZER_DESC d{ D3D11_FILL_SOLID, D3D11_CULL_BACK, FALSE, 0, 0.0f, 0.0f, TRUE, FALSE, FALSE, FALSE };
    if (rs)
        rs->GetDesc(&d);
    g_sunCull[std::min<UINT>(d.CullMode, 3)].fetch_add(1, std::memory_order_relaxed);
    if (d.CullMode != D3D11_CULL_BACK || !g_sunTwoSided.load(std::memory_order_relaxed) || !g_sunGs ||
        !(g_sunCascades.load(std::memory_order_relaxed) & (1u << cascade)))
    {
        if (rs)
            rs->Release();
        return false;
    }
    if (!g_sunDescLogged.exchange(true))
    {
        std::ostringstream t;
        t << "game sun caster state: CullMode " << d.CullMode << " FrontCCW " << d.FrontCounterClockwise << " DepthBias "
          << d.DepthBias << " clamp " << d.DepthBiasClamp << " slope " << d.SlopeScaledDepthBias << " DepthClip "
          << d.DepthClipEnable;
        std::lock_guard lock(g_sunDescMutex);
        g_sunDesc = t.str();
    }
    ID3D11PixelShader* ps = nullptr;
    UINT psInstances = 0;
    context->PSGetShader(&ps, nullptr, &psInstances);
    ID3D11Buffer* vsCb = nullptr;
    context->VSGetConstantBuffers(0, 1, &vsCb);
    ID3D11GeometryShader* gs = nullptr;
    UINT gsInstances = 0;
    context->GSGetShader(&gs, nullptr, &gsInstances); // also for alpha casters: a fused GS kept bound must come off
    // Fused: only when the game has no GS of its own on this draw (it has none on its casters; the replay below keeps
    // a game GS on the game's draw, the fused draw could not). `kept`: the fused GS is still bound from the previous
    // caster (mode 2).
    const UINT fusedMode = g_sunFusedGs ? g_sunFused.load(std::memory_order_relaxed) : 0u;
    const bool kept = gs && gs == g_sunFusedGs.Get();
    const bool fused = !ps && vsCb && (!gs || kept) && fusedMode != 0;
    bool issued = false;
    if (fused)
    {
        prof::CpuTimer cpu(prof::Cpu::Fused);
        FusedBind& bind = t_fusedBind;
        if (!kept || bind.context != context)
        {
            if (!kept)
            {
                ID3D11Buffer* before[2]{};
                context->GSGetConstantBuffers(0, 2, before);
                bind.saved[0].Attach(before[0]);
                bind.saved[1].Attach(before[1]);
                context->GSSetShader(g_sunFusedGs.Get(), nullptr, 0);
                g_sunFusedBinds.fetch_add(1, std::memory_order_relaxed);
            }
            else // bound by another thread's use of this context: nothing of the game's to give back later
                bind.saved[0].Reset(), bind.saved[1].Reset();
            bind.context = context;
            bind.vsCb = nullptr;
            ID3D11Buffer* cut = g_sunCb.Get();
            context->GSSetConstantBuffers(0, 1, &cut);
        }
        if (bind.vsCb != vsCb)
        {
            context->GSSetConstantBuffers(1, 1, &vsCb);
            bind.vsCb = vsCb;
        }
        draw(user);
        if (fusedMode == 2)
            g_sunFusedKept.store(true, std::memory_order_relaxed);
        else
            FusedRestore(context);
        g_sunFusedDraws.fetch_add(1, std::memory_order_relaxed);
        g_sunReplaysByCascade[cascade & 3].fetch_add(1, std::memory_order_relaxed);
        issued = true;
    }
    else if (kept)
    {
        // Not a fused caster (alpha-tested, fused switched off, ...): the game's state back before anything else.
        FusedRestore(context);
        gs->Release();
        gs = nullptr;
    }
    ID3D11RasterizerState* front = nullptr;
    const bool alpha = ps && !gs && g_sunTwoSidedAlpha.load(std::memory_order_relaxed);
    if (!fused && ((!ps && vsCb) || alpha))
    {
        std::lock_guard lock(g_rsMutex);
        auto it = g_frontStates.find(rs);
        if (it == g_frontStates.end())
        {
            ComPtr<ID3D11Device> device;
            context->GetDevice(&device);
            D3D11_RASTERIZER_DESC nd = d;
            nd.CullMode = D3D11_CULL_FRONT; // may be a state the game also owns: harmless, we set and restore it
            FrontState f;
            f.game = rs;
            if (device && SUCCEEDED(device->CreateRasterizerState(&nd, &f.front)))
                it = g_frontStates.emplace(rs, std::move(f)).first;
        }
        if (it != g_frontStates.end())
            front = it->second.front.Get();
    }
    if (ps && !(alpha && front))
        g_sunSkippedPs.fetch_add(1, std::memory_order_relaxed);
    if (front && ps)
    {
        // Alpha-tested: the game's VS/PS/GS(none) as bound, front faces culled instead of back faces.
        prof::CpuTimer cpu(prof::Cpu::BackFace);
        context->RSSetState(front);
        {
            prof::ReplayScope scope(context, "sun alpha back-face replay", 1);
            draw(user);
        }
        context->RSSetState(rs);
        g_sunAlphaReplays.fetch_add(1, std::memory_order_relaxed);
        g_sunReplaysByCascade[cascade & 3].fetch_add(1, std::memory_order_relaxed);
    }
    else if (front)
    {
        prof::CpuTimer cpu(prof::Cpu::BackFace);
        ID3D11Buffer* gsCb[2]{};
        context->GSGetConstantBuffers(0, 2, gsCb);
        ID3D11Buffer* constants[2] = { g_sunCb.Get(), vsCb };
        context->RSSetState(front);
        context->GSSetShader(g_sunGs.Get(), nullptr, 0);
        context->GSSetConstantBuffers(0, 2, constants);
        {
            prof::ReplayScope scope(context, "sun back-face replay", 1);
            draw(user);
        }
        context->RSSetState(rs);
        context->GSSetShader(gs, nullptr, 0);
        context->GSSetConstantBuffers(0, 2, gsCb);
        for (auto* v : gsCb)
            if (v)
                v->Release();
        g_sunReplays.fetch_add(1, std::memory_order_relaxed);
        g_sunReplaysByCascade[cascade & 3].fetch_add(1, std::memory_order_relaxed);
    }
    if (gs)
        gs->Release();
    if (ps)
        ps->Release();
    if (vsCb)
        vsCb->Release();
    if (rs)
        rs->Release();
    return issued;
}

DWORD WINAPI HotkeyThread(void*)
{
    bool down = false, debugDown = false;
    for (;;)
    {
        Sleep(25);
        DWORD process = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &process);
        const bool focused = process == GetCurrentProcessId() && !menu::IsOpen();
        const bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
        const bool now = focused && (GetAsyncKeyState(VK_F4) & 0x8000) != 0;
        if (now && !down)
        {
            if (shift)
            {
                g_sunTwoSided = !g_sunTwoSided.load();
                Log(std::string("Shift+F4: two-sided sun shadow casters ") + (g_sunTwoSided.load() ? "ON" : "OFF"));
            }
            else
            {
                g_on = !g_on.load();
                Log(std::string("F4: point shadows ") + (g_on.load() ? "ON" : "OFF"));
            }
        }
        down = now;
        const bool debugNow = focused && (GetAsyncKeyState(VK_F3) & 0x8000) != 0;
        if (debugNow && !debugDown)
        {
            g_debugZero = !g_debugZero.load();
            Log(std::string("F3: debug cube clear to ") +
                (g_debugZero.load() ? "near 0 (the tagged lights should go fully dark)" : "1 (normal)"));
        }
        debugDown = debugNow;
    }
}
}

void Configure(const std::filesystem::path& root, LogFn log, CameraFn camera, ConstantsFn constants)
{
    g_constantSource = constants;
    g_root = root;
    g_log = log;
    g_camera = camera;
    const auto ini = (root / "dsr_pointshadow.ini").wstring();
    g_enabled = GetPrivateProfileIntW(L"PointShadow", L"Enabled", 0, ini.c_str()) != 0;
    g_size = std::clamp<UINT>(GetPrivateProfileIntW(L"PointShadow", L"Size", 512, ini.c_str()), 64, 4096);
    g_cascadeMask = GetPrivateProfileIntW(L"PointShadow", L"CascadeMask", 15, ini.c_str());
    // Default: the cascades CascadeMask has in common with cascade 0's quadrant, else CascadeMask itself.
    g_dynamicCascadeMask = GetPrivateProfileIntW(L"PointShadow", L"DynamicCascadeMask",
        (g_cascadeMask & 1u) ? 1u : g_cascadeMask, ini.c_str());
    g_logEvery = GetPrivateProfileIntW(L"PointShadow", L"LogEvery", 600, ini.c_str());
    g_spread = std::clamp<UINT>(GetPrivateProfileIntW(L"PointShadow", L"Spread", 1, ini.c_str()), 1, 8);
    g_sunTwoSided = GetPrivateProfileIntW(L"PointShadow", L"SunTwoSided", 1, ini.c_str()) != 0;
    wchar_t cutText[64]{};
    GetPrivateProfileStringW(L"PointShadow", L"SunTwoSidedMaxDistance", L"500", cutText, 64, ini.c_str());
    g_sunCut = static_cast<float>(_wtof(cutText));
    g_sunCascades = GetPrivateProfileIntW(L"PointShadow", L"SunTwoSidedCascades", 15, ini.c_str()) & 15u;
    g_sunFused = std::min<UINT>(GetPrivateProfileIntW(L"PointShadow", L"SunTwoSidedFused", 0, ini.c_str()), 2u);
    g_sunTwoSidedAlpha = GetPrivateProfileIntW(L"PointShadow", L"SunTwoSidedAlpha", 1, ini.c_str()) != 0;
    g_staticRefresh = GetPrivateProfileIntW(L"PointShadow", L"StaticRefresh", 1800, ini.c_str());
    wchar_t text[64]{};
    GetPrivateProfileStringW(L"PointShadow", L"MinCasterDistance", L"0.5", text, 64, ini.c_str());
    g_minCaster = static_cast<float>(_wtof(text));
    GetPrivateProfileStringW(L"PointShadow", L"FacingCull", L"0", text, 64, ini.c_str());
    g_facing = static_cast<float>(_wtof(text));
    GetPrivateProfileStringW(L"PointShadow", L"MaxDistance", L"0", text, 64, ini.c_str()); // 0 = cube shadows off (release default)
    g_maxDistance = static_cast<float>(_wtof(text));
    std::ostringstream t;
    t << "configured: Enabled " << g_enabled << ", Size " << g_size << ", CascadeMask " << g_cascadeMask
      << " (dynamic " << g_dynamicCascadeMask << ")"
      << ", lights = RC tracer tags (up to " << kCubes << "), MinCasterDistance " << g_minCaster
      << ", FacingCull " << g_facing << ", MaxDistance " << g_maxDistance << ", StaticRefresh " << g_staticRefresh
      << " frames (Spread " << g_spread << " ignored: static cache), SunTwoSided " << g_sunTwoSided.load()
      << " (back-face replay, cut " << g_sunCut.load() << " m, cascades " << g_sunCascades.load() << ", fused "
      << g_sunFused.load() << ", alpha casters " << g_sunTwoSidedAlpha.load() << ", live)";
    Log(t.str());
}

bool Enabled()
{
    return g_enabled;
}

void SetCasterCallback(CasterFn fn)
{
    g_casterFn = fn;
}

void SetSceneDrawCallback(SceneDrawFn fn)
{
    g_sceneDrawFn = fn;
}

void SetLightWriteCallback(LightWriteFn fn)
{
    g_lightWriteFn = fn;
}

void SetDynamicCasterCallback(DynamicCasterFn fn)
{
    g_dynamicFn = fn;
}

std::atomic<DeviceFn> g_deviceFn = nullptr;
std::atomic_bool g_deviceFnCalled = false;

void SetDeviceCallback(DeviceFn fn)
{
    g_deviceFn = fn;
}

bool SnapshotConstants(ID3D11Buffer* buffer, void* out, size_t bytes)
{
    return g_constantSource && buffer && g_constantSource(buffer, out, bytes);
}

std::filesystem::path Root()
{
    return g_root;
}

bool HookDevice(ID3D11Device* device, ID3D11DeviceContext* immediate)
{
    if (!g_immediate)
        g_immediate = immediate; // the light-write extension callback needs it even with point shadows off
    if (const DeviceFn deviceFn = g_deviceFn.load(); deviceFn && device && !g_deviceFnCalled.exchange(true))
        deviceFn(device);
    if (!g_enabled && !lights::Enabled())
        return HookContext(immediate); // the PS SRV hook also carries reflect::FilterShaderResources
    const MH_STATUS initialized = MH_Initialize();
    if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED)
        return false;
    g_device = device;
    g_immediate = immediate;
    if (g_enabled)
    {
        g_ready = CreateResources();
        Log(g_ready ? std::to_string(kCubes) + " cubes " + std::to_string(g_size) + "^2 and geometry shader ready; F4 toggles"
                    : "resource setup FAILED: point shadows disabled");
        if (g_ready)
            if (HANDLE thread = CreateThread(nullptr, 0, &HotkeyThread, nullptr, 0, nullptr))
                CloseHandle(thread);
    }
    return HookContext(immediate);
}

bool HookContext(ID3D11DeviceContext* context)
{
    // Installed even with point shadows off: reflect::FilterShaderResources rides on this hook (one MinHook per target).
    if (!context)
        return false;
    void** vtable = *reinterpret_cast<void***>(context);
    {
        std::lock_guard lock(g_mutex);
        if (g_psSetSrv.contains(vtable))
            return true;
    }
    PSSetShaderResourcesFn original = nullptr;
    if (!Hook(vtable[8], &PSSetShaderResourcesHook, reinterpret_cast<void**>(&original), "PSSetShaderResources"))
        return false;
    std::lock_guard lock(g_mutex);
    g_psSetSrv[vtable] = original;
    return true;
}

void OnMap(ID3D11DeviceContext* context, ID3D11Resource* resource, D3D11_MAP type,
    const D3D11_MAPPED_SUBRESOURCE* mapped)
{
    if ((!g_ready && !g_lightWriteFn.load()) || context != g_immediate.Get() || type != D3D11_MAP_WRITE_DISCARD ||
        !mapped || !mapped->pData)
        return;
    ComPtr<ID3D11Buffer> buffer;
    if (FAILED(resource->QueryInterface(IID_PPV_ARGS(&buffer))))
        return;
    D3D11_BUFFER_DESC d{};
    buffer->GetDesc(&d);
    if (!(d.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) || d.StructureByteStride != kLightStride ||
        !(d.BindFlags & D3D11_BIND_SHADER_RESOURCE))
        return;
    g_pending = { resource, static_cast<uint8_t*>(mapped->pData), d.ByteWidth };
}

void OnUnmap(ID3D11DeviceContext* context, ID3D11Resource* resource)
{
    const LightWriteFn lightWrite = g_lightWriteFn.load();
    if ((!g_ready && !lightWrite) || context != g_immediate.Get() || resource != g_pending.resource || !g_pending.data)
        return;
    // The tracer tags first; the cubes follow its tags.
    if (lightWrite)
        lightWrite(g_pending.data, g_pending.size);
    if (g_ready)
        ProcessLights(g_pending.data, g_pending.size);
    g_pending = {};
}

// Everything below the far-cascade check: replays that ride on the draw. They bind their own targets and put the
// game's back, which must not look like the end of a cascade to the cache (suncache::Guard).
// true: the sun two-sided fused draw already issued the game's draw (SunBackFaces).
static bool OnDrawReplays(ID3D11DeviceContext* context, DrawThunk draw, void* user, bool skipped, bool shadowBound,
    const D3D11_VIEWPORT& shadowVp);

bool OnDraw(ID3D11DeviceContext* context, DrawThunk draw, void* user)
{
    // Far-cascade cache (sun_cache.cpp): on reuse frames the game's draw and its back-face replay are dropped. The
    // RC voxel replay and the point-light cube captures still see the draw (they draw into their own targets).
    if (suncache::Guarded())
    {
        FusedRestoreIfBound(context); // the cache's passes set their own GS; never let them run with ours
        return false; // the cache's own full-screen passes are not casters
    }
    // One lookup for everything below (the modules used to ask three times per draw).
    D3D11_VIEWPORT shadowVp{};
    const bool shadowBound = shadow::ShadowBound(context, &shadowVp);
    if (shadowBound)
        prof::CpuCascadeDraw(context, (shadowVp.TopLeftX > 0.0f ? 1u : 0u) + (shadowVp.TopLeftY > 0.0f ? 2u : 0u));
    const bool skip = suncache::OnDraw(context, g_dynamicFn.load(std::memory_order_relaxed));
    suncache::Guard guard;
    const bool issued = OnDrawReplays(context, draw, user, skip, shadowBound, shadowVp);
    // SunTwoSidedFused=2 leaves its GS bound between casters. This draw is about to run with the game's own state
    // (not a caster, another pass, an alpha-tested caster): take the GS off first. A dropped draw needs nothing.
    if (!issued && !skip)
        FusedRestoreIfBound(context);
    return skip || issued;
}

static bool OnDrawReplays(ID3D11DeviceContext* context, DrawThunk draw, void* user, bool skipped, bool shadowBound,
    const D3D11_VIEWPORT& shadowVp)
{
    bool issued = false;
    if (!skipped && g_ready && shadowBound)
        issued = SunBackFaces(context, draw, user,
            (shadowVp.TopLeftX > 0.0f ? 1u : 0u) + (shadowVp.TopLeftY > 0.0f ? 2u : 0u));
    const CasterFn casterFn = g_casterFn.load(std::memory_order_relaxed);
    const SceneDrawFn sceneFn = g_sceneDrawFn.load(std::memory_order_relaxed);
    if (casterFn || sceneFn)
    {
        if (shadowBound)
        {
            if (casterFn)
            {
                CasterDraw d;
                d.context = context;
                d.draw = draw;
                d.user = user;
                d.cascade = (shadowVp.TopLeftX > 0.0f ? 1u : 0u) + (shadowVp.TopLeftY > 0.0f ? 2u : 0u);
                d.viewport = shadowVp;
                casterFn(d);
            }
        }
        else if (sceneFn)
            sceneFn(context);
    }
    if (!g_ready || (g_dynamicMask.load(std::memory_order_relaxed) == 0 && g_captureMask.load(std::memory_order_relaxed) == 0))
        return issued;
    if (!shadowBound)
        return issued;
    const D3D11_VIEWPORT vp = shadowVp;
    const UINT cascade = (vp.TopLeftX > 0.0f ? 1u : 0u) + (vp.TopLeftY > 0.0f ? 2u : 0u);
    // Characters go into this frame's array every frame; everything else only into the cache while it is captured.
    const DynamicCasterFn dynamicFn = g_dynamicFn.load(std::memory_order_relaxed);
    const bool dynamicDraw = !dynamicFn || dynamicFn(context);
    if (!((dynamicDraw ? g_dynamicCascadeMask : g_cascadeMask) & (1u << cascade)))
        return issued;
    if (dynamicDraw ? g_dynamicMask.load(std::memory_order_relaxed) == 0 : g_captureMask.load(std::memory_order_relaxed) == 0)
        return issued;

    ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    ID3D11DepthStencilView* dsv = nullptr;
    context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
    D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    UINT viewportCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    context->RSGetViewports(&viewportCount, viewports);
    ID3D11RasterizerState* rs = nullptr;
    context->RSGetState(&rs);
    ID3D11DepthStencilState* dss = nullptr;
    UINT stencilRef = 0;
    context->OMGetDepthStencilState(&dss, &stencilRef);
    ID3D11GeometryShader* gs = nullptr;
    UINT gsInstances = 0;
    context->GSGetShader(&gs, nullptr, &gsInstances);
    ID3D11Buffer* gsCb[2]{};
    context->GSGetConstantBuffers(0, 2, gsCb);
    ID3D11Buffer* vsCb = nullptr;
    context->VSGetConstantBuffers(0, 1, &vsCb);
    if (!vsCb)
    {
        for (auto* v : gsCb) if (v) v->Release();
        return issued;
    }
    if (g_constantSource && g_wantSample.exchange(false))
    {
        float bytes[20]{};
        if (g_constantSource(vsCb, bytes, sizeof(bytes)))
        {
            std::lock_guard lock(g_sampleMutex);
            std::memcpy(g_sample.data, bytes, sizeof(bytes));
            g_sample.cascade = static_cast<int>(cascade);
            g_sample.valid = true;
        }
        else
            g_wantSample = true;
    }
    ID3D11PixelShader* ps = nullptr;
    UINT psInstances = 0;
    context->PSGetShader(&ps, nullptr, &psInstances);
    ID3D11ShaderResourceView* t19 = nullptr;
    context->PSGetShaderResources(kSlotCube, 1, &t19);

    const D3D11_VIEWPORT cubeViewport{ 0.0f, 0.0f, static_cast<float>(g_size), static_cast<float>(g_size), 0.0f, 1.0f };
    ID3D11Buffer* constants[2] = { dynamicDraw ? g_constants.Get() : g_staticConstants.Get(), vsCb };
    context->OMSetRenderTargets(0, nullptr,
        dynamicDraw ? g_dsv[1 - g_front.load(std::memory_order_relaxed)].Get() : g_staticDsv.Get());
    context->RSSetViewports(1, &cubeViewport);
    context->RSSetState(g_rasterizer.Get());
    context->OMSetDepthStencilState(g_depthState.Get(), 0);
    {
        const UINT count = std::clamp<UINT>((dynamicDraw ? g_dynCount : g_staticCount).load(std::memory_order_relaxed), 1, kCubes);
        ID3D11GeometryShader* cubeGs = g_compactGs.load(std::memory_order_relaxed) && g_gsN[count - 1] ? g_gsN[count - 1].Get()
                                                                                                   : g_gs.Get();
        context->GSSetShader(cubeGs, nullptr, 0);
    }
    context->GSSetConstantBuffers(0, 2, constants);
    context->PSSetShader(nullptr, nullptr, 0);

    {
        prof::CpuTimer cpu(prof::Cpu::Pcube);
        prof::Scope scope(context, dynamicDraw ? "pcube replay dynamic" : "pcube replay static");
        ft::Count(dynamicDraw ? ft::Ev::PcubeDynamic : ft::Ev::PcubeStatic);
        draw(user);
    }
    g_replays.fetch_add(1, std::memory_order_relaxed);
    (dynamicDraw ? g_dynamicReplays : g_staticReplays).fetch_add(1, std::memory_order_relaxed);
    g_replaysByCascade[cascade].fetch_add(1, std::memory_order_relaxed);

    // Depth target first, then viewports: the shadow-scale hooks rescale viewports on DSV binds.
    context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
    context->RSSetViewports(viewportCount, viewports);
    context->RSSetState(rs);
    context->OMSetDepthStencilState(dss, stencilRef);
    context->GSSetShader(gs, nullptr, 0);
    context->GSSetConstantBuffers(0, 2, gsCb);
    context->PSSetShader(ps, nullptr, 0);
    if (t19)
    {
        // Binding the cube as DSV unbinds it as t19 on this context; put it back now the DSV is restored.
        if (const PSSetShaderResourcesFn original = OriginalPSSetSrv(context))
            original(context, kSlotCube, 1, &t19);
        t19->Release();
    }
    for (auto* v : rtvs) if (v) v->Release();
    if (dsv) dsv->Release();
    if (rs) rs->Release();
    if (dss) dss->Release();
    if (gs) gs->Release();
    for (auto* v : gsCb) if (v) v->Release();
    vsCb->Release();
    if (ps) ps->Release();
    return issued;
}

void OnPresent()
{
    if (!g_ready)
        return;
    // SunTwoSidedMaxDistance is live (re-read about every 2 s).
    static IniStamp stamp; // present thread only
    if (g_frame % 120 == 0 && stamp.Changed(g_root / "dsr_pointshadow.ini"))
    {
        wchar_t text[64]{};
        GetPrivateProfileStringW(L"PointShadow", L"SunTwoSidedMaxDistance", L"500", text, 64,
            (g_root / "dsr_pointshadow.ini").wstring().c_str());
        const float cut = static_cast<float>(_wtof(text));
        g_sunCut = cut;
        if (g_sunCb && cut != g_sunCutUploaded)
        {
            const float v[4] = { cut, 0.0f, 0.0f, 0.0f };
            g_immediate->UpdateSubresource(g_sunCb.Get(), 0, nullptr, v, 0, 0);
            Log("SunTwoSidedMaxDistance " + std::to_string(cut) + " m");
            g_sunCutUploaded = cut;
        }
        const UINT cascades = GetPrivateProfileIntW(L"PointShadow", L"SunTwoSidedCascades", 15,
            (g_root / "dsr_pointshadow.ini").wstring().c_str()) & 15u;
        if (cascades != g_sunCascades.exchange(cascades))
            Log("SunTwoSidedCascades " + std::to_string(cascades));
        const UINT fused = std::min<UINT>(GetPrivateProfileIntW(L"PointShadow", L"SunTwoSidedFused", 0,
            (g_root / "dsr_pointshadow.ini").wstring().c_str()), 2u);
        if (fused != g_sunFused.exchange(fused))
            Log("SunTwoSidedFused " + std::to_string(fused) +
                (fused == 0 ? " (back-face replay)" : fused == 1 ? " (one draw per two-sided caster)"
                                                                 : " (one draw per two-sided caster, GS kept bound)") +
                (fused && !g_sunFusedGs ? " [fused GS missing: replay stays]" : ""));
        const std::wstring ini = (g_root / "dsr_pointshadow.ini").wstring();
        const bool alphaCasters = GetPrivateProfileIntW(L"PointShadow", L"SunTwoSidedAlpha", 1, ini.c_str()) != 0;
        if (alphaCasters != g_sunTwoSidedAlpha.exchange(alphaCasters))
            Log(std::string("SunTwoSidedAlpha ") + (alphaCasters ? "1 (alpha-tested casters two-sided)" : "0"));
        const bool compact = GetPrivateProfileIntW(L"PointShadow", L"CompactGs", 1, ini.c_str()) != 0;
        const bool copyActive = GetPrivateProfileIntW(L"PointShadow", L"CopyActiveOnly", 1, ini.c_str()) != 0;
        if (compact != g_compactGs.exchange(compact))
            Log(std::string("CompactGs ") + (compact ? "1" : "0"));
        if (copyActive != g_copyActiveOnly.exchange(copyActive))
            Log(std::string("CopyActiveOnly ") + (copyActive ? "1" : "0"));
    }
    // The array drawn this frame becomes the sampled one; the other restarts from the static cache.
    const int back = 1 - g_front.load();
    g_front = back;
    if (g_debugZero.load()) // F3: just above 0 (a stored 0 reads as "cube not bound" = lit in the patched shaders)
        g_immediate->ClearDepthStencilView(g_dsv[1 - back].Get(), D3D11_CLEAR_DEPTH, 1e-6f, 0);
    else
    {
        prof::Scope scope(g_immediate.Get(), "pcube present copy");
        if (!g_copyActiveOnly.load(std::memory_order_relaxed))
            g_immediate->CopyResource(g_cube[1 - back].Get(), g_staticCube.Get());
        else
            for (UINT c = 0; c < kCubes; ++c)
                if (g_cache[c].valid) // channels never given a light are never sampled
                    for (UINT f = 0; f < 6; ++f)
                        g_immediate->CopySubresourceRegion(g_cube[1 - back].Get(), 6 * c + f, 0, 0, 0,
                            g_staticCube.Get(), 6 * c + f, nullptr);
    }
    // Captures that ran this frame: the copy above has them, the array sampled from frame g_frame + 2 on holds them.
    for (UINT c = 0; c < kCubes; ++c)
        if (g_captureOk & (1u << c))
        {
            CacheSlot& slot = g_cache[c];
            if (slot.readyFrame == UINT64_MAX)
                slot.readyFrame = g_frame + 2;
            slot.capturedFrame = g_frame;
            ++g_captures;
        }
    g_captureOk = 0;
    // Next frame's captures: new lights first, else at most one stale cube (refresh for moved map objects).
    uint32_t next = g_pendingCapture;
    g_pendingCapture = 0;
    if (!next && g_staticRefresh)
        for (UINT c = 0; c < kCubes; ++c)
        {
            const CacheSlot& slot = g_cache[c];
            // 2026-11-22 fix: only a light present now. A gone light's refresh never succeeded (no light on the
            // capture frame), so it retried every kCaptureCooldown frames forever: about 2000 caster replays each
            // time, 100 times per 600 frames with no light tagged at all (27 ms frames in the Burg).
            if (slot.valid && slot.capturedFrame && g_frame - slot.capturedFrame >= g_staticRefresh &&
                g_frame - slot.lastAttempt >= kCaptureCooldown && g_frame - slot.lastSeen <= 1)
            {
                next = 1u << c;
                g_cache[c].lastAttempt = g_frame;
                ++g_refreshes;
                break;
            }
        }
    // Cleared after the copy, so this frame's sampled array keeps the old geometry during a refresh.
    for (UINT c = 0; c < kCubes; ++c)
        if (next & (1u << c))
            g_immediate->ClearDepthStencilView(g_staticCubeDsv[c].Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    g_captureMask = next;
    ++g_frame;
    const bool report = g_logEvery && g_frame - g_windowStart >= g_logEvery;
    if (!report)
        return;
    const std::string cube = CubeReadback();
    const double frames = static_cast<double>(g_frame - g_windowStart);
    const std::array<Chosen, kCubes> chosen = g_chosen;
    std::ostringstream t;
    t << std::fixed << std::setprecision(2) << "status over " << g_frame - g_windowStart << " frames: "
      << (g_on.load() ? "ON" : "OFF (F4)") << ", light-buffer writes " << g_bufferWrites << ", frames with a tag "
      << g_framesTagged << ", without " << g_untaggedFrames << ", tags beyond MaxDistance " << g_farSkips
      << ", frames per channel";
    for (UINT ch = 0; ch < kCubes; ++ch)
        t << (ch ? '/' : ' ') << g_framesByChannel[ch];
    for (UINT ch = 0; ch < kCubes; ++ch)
    {
        const Chosen& c = chosen[ch];
        if (c.slot >= 0)
            t << "; c" << ch << " slot " << c.slot << " rel " << c.rel[0] << ' ' << c.rel[1] << ' ' << c.rel[2]
              << " R " << c.radius << " rgb " << c.color[0] << ' ' << c.color[1] << ' ' << c.color[2];
    }
    t << "; sun shadow draws by game cull mode none/front/back "
      << g_sunCull[D3D11_CULL_NONE].exchange(0) << '/' << g_sunCull[D3D11_CULL_FRONT].exchange(0) << '/'
      << g_sunCull[D3D11_CULL_BACK].exchange(0) << ", back-face replays " << g_sunReplays.exchange(0)
      << " + fused two-sided draws " << g_sunFusedDraws.exchange(0) << " with " << g_sunFusedBinds.exchange(0)
      << " GS binds (both by cascade " << g_sunReplaysByCascade[0].exchange(0) << "/"
      << g_sunReplaysByCascade[1].exchange(0) << "/" << g_sunReplaysByCascade[2].exchange(0) << "/"
      << g_sunReplaysByCascade[3].exchange(0) << ", mask " << g_sunCascades.load() << ")"
      << " + alpha-tested replays " << g_sunAlphaReplays.exchange(0)
      << " (skipped, game PS bound: " << g_sunSkippedPs.exchange(0) << "), cut " << g_sunCut.load() << " m"
      << (g_sunTwoSided.load() ? "" : " [OFF, Shift+F4]");
    t << "; replayed caster draws/frame " << static_cast<double>(g_replays.exchange(0)) / frames << " (dynamic "
      << static_cast<double>(g_dynamicReplays.exchange(0)) / frames << ", static captures " << g_captures
      << " of " << g_attempts << " first attempts + " << g_refreshes << " refreshes, " << g_staticReplays.exchange(0)
      << " static draws, frames without camera " << g_noCamera << "; cascades";
    g_captures = g_refreshes = g_attempts = g_noCamera = 0;
    for (auto& n : g_replaysByCascade)
        t << ' ' << static_cast<double>(n.exchange(0)) / frames;
    t << "); cube binds/frame " << static_cast<double>(g_cubeBinds.exchange(0)) / frames << "; cube" << cube
      << (g_debugZero.load() ? " [F3 debug clear 0]" : "");
    Log(t.str());
    Sample s;
    {
        std::lock_guard lock(g_sampleMutex);
        s = g_sample;
        g_sample.valid = false;
    }
    std::ostringstream u;
    u << std::fixed << std::setprecision(3);
    if (s.valid)
    {
        double centre[3]{};
        const double clip[4] = { 0.0, 0.0, 0.5, 1.0 };
        u << "shadow-pass VS cb0 (cascade " << s.cascade << "): VP rows";
        for (int i = 0; i < 16; ++i)
            u << (i % 4 ? " " : " | ") << s.data[i];
        u << " | CameraPos " << s.data[16] << ' ' << s.data[17] << ' ' << s.data[18];
        if (ClipToWorld(s.data, clip, centre))
            u << "; cascade centre in caster space " << centre[0] << ' ' << centre[1] << ' ' << centre[2];
        // Farthest corner of this cascade's clip box from the camera (caster space is camera-relative): a basis for
        // SunTwoSidedMaxDistance (casters inside the box must stay below the cut).
        double farCorner = 0.0;
        for (int corner = 0; corner < 8; ++corner)
        {
            const double cc[4] = { corner & 1 ? 1.0 : -1.0, corner & 2 ? 1.0 : -1.0, corner & 4 ? 1.0 : 0.0, 1.0 };
            double w[3]{};
            if (ClipToWorld(s.data, cc, w))
                farCorner = std::max(farCorner, std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]));
        }
        u << "; farthest clip-box corner " << farCorner << " m";
    }
    else
        u << "shadow-pass VS cb0: no CPU copy captured this window";
    Log(u.str());
    {
        std::lock_guard lock(g_sunDescMutex);
        if (!g_sunDesc.empty())
        {
            Log(g_sunDesc);
            g_sunDesc.clear();
        }
    }
    g_wantSample = true;
    g_windowStart = g_frame;
    g_framesTagged = g_bufferWrites = g_untaggedFrames = g_farSkips = 0;
    g_framesByChannel = {};
}
}
