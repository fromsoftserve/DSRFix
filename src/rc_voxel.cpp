// Split RC tracer: voxel clipmap resources, settings, caster replay voxelizer, lit-pass sampling and light tagging.
// See docs/rc-tracer.md and include/rc_voxel.h.
#include "rc_voxel.h"
#include "foliage.h" // [Foliage] forwarded hook
#include "menu.h" // [menu] hotkeys are ignored while the menu is open
#include "rc_internal.h"
#include "rc_replay_budget.h"
#include "shadow_scale.h"
#include "prof.h"
#include "point_shadow.h"
#include "player_light.h"
#include "map_detect.h"
#include "ao.h"

#include "rc/generated/g_rcVoxelizeGS.h"
#include "rc/generated/g_rcVoxelizePS.h"

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <map>
#include <mutex>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace rcv
{
namespace
{
Settings g_settings;
std::atomic_int g_debugView = 0;

// --- Voxel resources and voxelizer pipeline (created on the immediate-context thread, read by recording threads
// only after g_replayReady is set with release ordering). ---
VoxelResources g_res;
ComPtr<ID3D11Device> g_device;
ComPtr<ID3D11GeometryShader> g_gs;
ComPtr<ID3D11PixelShader> g_ps;
ComPtr<ID3D11RasterizerState> g_raster;     // conservative when available
ComPtr<ID3D11RasterizerState> g_rasterThin; // centre-sampled (AlphaCasters=1)
std::atomic_bool g_replayReady = false;

// Live replay filter (Settings::replay / replaySpread / replayStride / cascadeMask), re-read by PublishFrame on the
// immediate-context thread, read by the recording threads.
std::atomic_bool g_liveReplay = true;
std::atomic_uint32_t g_liveSpread = 1, g_liveStride = 32, g_liveMask = 15;
// ReplayMaxPerFrame (live, 0 = off): rc_replay_budget.h. g_frameSeen counts the caster draws eligible this frame,
// g_effStride is the stride OnCaster uses (= g_liveStride while the budget is off).
std::atomic_uint32_t g_liveBudget = 0, g_effStride = 32, g_frameSeen = 0;
std::wstring g_liveIni;
// Per recording thread: caster draw index per cascade on the context it is recording, this frame.
struct StrideCounter
{
    ID3D11DeviceContext* context = nullptr;
    uint64_t frame = ~0ull;
    std::array<uint32_t, 4> index{};
};
thread_local StrideCounter t_stride;

// --- Frame state ---
std::atomic_uint64_t g_publishedFrame = 0;
bool g_haveFrame = false;
std::atomic<uint64_t> g_clipTick{ 0 }; // GetTickCount64 at the last BeginFrame (CurrentClipmap's freshness)
double g_cam[3]{}, g_camPrev[3]{};
std::array<std::array<int32_t, 3>, kMaxLevels> g_origin{};
std::mutex g_casterMutex;
CasterCamera g_casterCamera{};
struct ContextCamera
{
    std::array<ComPtr<ID3D11Buffer>, 2> cb; // [1] = thin-caster variant (cell.w = 1)
    uint64_t frame = ~0ull;
};
std::unordered_map<ID3D11DeviceContext*, ContextCamera> g_contextCameras;

// --- Statistics ---
std::array<std::atomic_uint64_t, 4> g_seen{}, g_replayed{};
std::atomic_uint64_t g_frameReplays = 0, g_maxFrameReplays = 0;
std::atomic_uint64_t g_skippedAlpha = 0, g_skippedVsCb = 0, g_skippedSkinned = 0, g_thin = 0, g_cameraUpdates = 0;

// --- Skinned input layouts (CreateInputLayout hook installed at device creation via pshadow::SetDeviceCallback) ---
using CreateInputLayoutFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_INPUT_ELEMENT_DESC*, UINT,
    const void*, SIZE_T, ID3D11InputLayout**);
CreateInputLayoutFn g_createInputLayout = nullptr;
std::mutex g_layoutMutex;
std::unordered_set<ID3D11InputLayout*> g_skinnedLayouts;
std::atomic_uint64_t g_layoutsSeen = 0, g_layoutsSkinned = 0;
std::atomic_bool g_layoutHook = false;

HRESULT STDMETHODCALLTYPE CreateInputLayoutHook(ID3D11Device* device, const D3D11_INPUT_ELEMENT_DESC* elements,
    UINT count, const void* bytecode, SIZE_T bytes, ID3D11InputLayout** layout)
{
    const HRESULT hr = g_createInputLayout(device, elements, count, bytecode, bytes, layout);
    if (SUCCEEDED(hr) && layout && *layout)
        foliage::OnCreateInputLayout(elements, count, *layout); // [Foliage] recon: what feeds TEXCOORD1
    if (SUCCEEDED(hr) && layout && *layout)
    {
        bool skinned = false;
        for (UINT i = 0; i < count && elements; ++i)
            if (elements[i].SemanticName && _stricmp(elements[i].SemanticName, "BLENDWEIGHT") == 0)
                skinned = true;
        g_layoutsSeen.fetch_add(1, std::memory_order_relaxed);
        std::lock_guard lock(g_layoutMutex);
        if (skinned)
        {
            g_skinnedLayouts.insert(*layout);
            g_layoutsSkinned.fetch_add(1, std::memory_order_relaxed);
        }
        else
            g_skinnedLayouts.erase(*layout); // address reuse after a skinned layout was released
    }
    return hr;
}

void OnDevice(ID3D11Device* device)
{
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED)
        return;
    void** vtable = *reinterpret_cast<void***>(device);
    if (MH_CreateHook(vtable[11], reinterpret_cast<void*>(&CreateInputLayoutHook),
            reinterpret_cast<void**>(&g_createInputLayout)) == MH_OK &&
        MH_EnableHook(vtable[11]) == MH_OK)
        g_layoutHook = true;
}

bool IsSkinned(ID3D11DeviceContext* context)
{
    ID3D11InputLayout* layout = nullptr;
    context->IAGetInputLayout(&layout);
    if (!layout)
        return false;
    bool skinned;
    {
        std::lock_guard lock(g_layoutMutex);
        skinned = g_skinnedLayouts.contains(layout);
    }
    layout->Release();
    return skinned;
}

// Caster draw signatures (one-time histogram).
struct Signature
{
    const void* vs = nullptr;
    UINT stride = 0;
    std::array<UINT, 4> cbBytes{};
    bool ps = false;
    bool skinned = false;
    bool operator<(const Signature& o) const
    {
        return std::tie(vs, stride, cbBytes, ps, skinned) < std::tie(o.vs, o.stride, o.cbBytes, o.ps, o.skinned);
    }
};
std::mutex g_sigMutex;
std::map<Signature, uint64_t> g_signatures;
std::atomic_bool g_sigOpen = true;
uint64_t g_sigStartFrame = 0;
std::string g_sigReport;

// --- Lit-pass sample (scene draw callback) ---
std::atomic_bool g_wantLit = true;
std::mutex g_litMutex;
LitSample g_lit;
std::array<ComPtr<ID3D11ShaderResourceView>, 3> g_lightViews;

// --- Lit-shadow tagging ---
struct Referenced
{
    double abs[3];
    float radius;
};
std::mutex g_tagMutex;
std::vector<Referenced> g_referenced;
struct Tagged
{
    bool used = false;
    double abs[3]{};
    uint32_t misses = 0;
};
std::array<Tagged, kTagChannels> g_tags{};
uint64_t g_tagWrites = 0, g_tagged = 0, g_playerSkips = 0;
// Flicker diagnosis: frames where a used channel found no candidate (its light goes untagged = unshadowed that
// frame), and frames where the referenced list was empty.
std::array<uint64_t, kTagChannels> g_tagDrops{};
uint64_t g_preempts = 0;
float g_playerSample[6]{}; // R, w, p32, cam distance, luminance, slot of the last disabled player light
uint64_t g_emptyReferenced = 0;
uint64_t g_playerDisabled = 0, g_playerSlot0Only = 0;
uint64_t g_playerAoTags = 0;

// The player-attached light (Settings::excludePlayerLight): its signature, or slot 0 with the p32 flag that is not
// the bonfire's, within 10 m of the camera.
bool IsPlayerLight(const float* f, UINT i, bool strict = false)
{
    const float radius = f[7];
    const double camDist = std::sqrt(double(f[0]) * f[0] + double(f[1]) * f[1] + double(f[2]) * f[2]);
    const bool sig = f[8] == 1.0f && std::abs(f[3] - 0.25f) < 1e-3f && std::abs(radius - 5.0f) < 1e-3f;
    const bool slot0 = i == 0 && f[8] == 1.0f && std::abs(f[3] - 0.2f) > 1e-3f;
    return camDist < 10.0 && (sig || (!strict && slot0));
}
struct TagInfo
{
    float radius = 0, w = 0, p32 = 0, camDist = 0;
    UINT slot = 0;
};
std::array<TagInfo, kTagChannels> g_tagInfo{};

void Log(const std::string& text)
{
    rc::LogLine("[rctrace] " + text);
}

std::wstring IniPath(const std::filesystem::path& root)
{
    return (root / "dsr_rc_trace.ini").wstring();
}

// [RCTrace] PlayerLightStrength (default 1 = vanilla, 0..4, live): scales the player light's RGB at the light-buffer
// write. Unlike the rest of this file's light editing it does not wait for LoadSettings: OnLightWrite reads the key
// itself every 2 s from the game folder pshadow::Configure got, so it works with GI off. Immediate context only.
// Hero placement (include/player_light.h PlaceLight), read with the strength below. Defaults: over the camera-side
// shoulder, above the head.
constexpr float kHeroBack = 0.8f, kHeroUp = 0.7f, kHeroSide = -0.16f;
playerlight::Placement g_place{ true, kHeroBack, kHeroUp, kHeroSide };
float g_placeAxis[2]{};
uint64_t g_placeDiag = 0;

constexpr uint64_t kPlayerStrengthPeriodMs = 2000;
constexpr uint32_t kPlayerStrengthReportReads = 15; // count line every 15 reads (~30 s) while writes were scaled
float g_playerStrength = 1.0f;
bool g_playerStrengthRead = false;
uint64_t g_playerStrengthTick = 0;
uint32_t g_playerStrengthReads = 0;
uint64_t g_playerScaled = 0, g_playerScaledWrites = 0; // since the last count line: lights, buffer writes

bool g_lightCensus = false;
uint64_t g_lightCensusTick = 0;

// Boss hero light (2026-11-28, O&S test; patch-tools/boss_light): the boss gets SpEffect 99001 from NpcParam, which
// attaches FFX 90006 (bonfire firelight) to its dummy 220 (chest, ~2.1 m up). That light sits inside the body and only
// lights the floor around it, so it gets the player's hero offset times BossLightScale, in the same camera frame.
// [RCTrace] BossLight=1 (default 0), BossLightScale (1.4, 0.5..3), BossLightStrength (colour x, 1, 0..4), live.
// Signature R 5, w 0.2, p32 1 = the bonfire's too: bonfires within 30 m of the camera move as well while it is on.
// Per-boss profiles by the light's own height above the player's feet before it is moved (dummy 220 sits higher on a
// taller boss: census 2026-11-28 Ornstein 2.94 m, Smough 3.6..3.8 m on the flat arena floor). Lights at or above
// BossLightTallAbove (m, default 3.3) use the keys with suffix _Tall, each falling back to the unsuffixed value.
// (An FFX clone with another radius as the tag never spawned in game.) BossLightDown (m, 0..1.5, after the scale)
// lowers the light. BossLightSaturation 0..1 (1 = firelight colour).
// Reach: the game builds its cluster light lists on the CPU from the FFX radius, so the shader radius can only shrink
// safely. patch-tools/boss_light/ffx_patch.py sets FFX 90006's radius to kBossFfxRadius (15 m); BossLightReach (m,
// 5..13: 15 minus the largest move) sets each boss light's real reach, with w = 1/R (the vanilla 5 m light has w 0.2).
// The colour is scaled so a point 1.5 m from the light gets what the vanilla 5 m light gave it: a longer reach widens
// the falloff instead of brightening the boss. Bonfires use FFX 90006 too: every R 15 light that is not a boss light
// (BossLight=0, or 30 m or more from the camera) goes back to the vanilla R 5, w 0.2.
// Facing (BossLightFacing=1, default): the light is placed in the boss's own frame, from dummy 220: BossLightFront m
// ahead of where the boss looks, BossLightUp m up, BossLightSide m to the side, mirrored to whichever side of the boss
// the camera is on (a 3/4 key light on the face the player sees). The boss is the nearest non-player character within
// 3 m horizontally of the light (mapdetect::CharacterPoses; a background scan finds them), its yaw from its position
// struct. forward = (sin a, cos a) in world x/z, a = yaw (negated if BossLightYawMirror=1) + BossLightYawOffset deg.
// No character or no yaw: the camera-frame placement above. The reach is cut to 15 m minus the move, so the light
// never reaches past the clusters the game built around the FFX's own position.
constexpr float kBossFfxRadius = 15.0f, kVanillaFfxRadius = 5.0f, kBossReachRef = 1.5f, kBossChrMatch = 3.0f;
struct BossProfile
{
    const wchar_t* suffix;
    float scale = 1.4f, strength = 1.0f, saturation = 0.4f, down = 0.0f, reach = 10.0f;
    float front = 1.2f, up = 0.4f, side = 0.8f;
};
// Tiers: normal, _Tall, _Huge, by NpcParam id (BossLightNpc*) or else by the light's height above the boss's own feet
// (BossLightTallAboveFeet / BossLightHugeAboveFeet). Defaults = the values tuned in game 2026-11-28 (O&S, Stray Demon);
// a key missing from the ini takes its tier's default here.
// suffix, scale, strength, saturation, down, reach, front, up, side
const BossProfile kBossDefaults[] = {
    { L"", 1.4f, 0.27f, 0.4f, 0.0f, 10.0f, 1.2f, 0.4f, 0.8f },
    { L"_Tall", 1.4f, 0.6f, 0.4f, 0.5f, 12.0f, 1.6f, 0.4f, 1.0f },
    { L"_Huge", 2.0f, 0.8f, 0.4f, 0.8f, 13.0f, 2.4f, 0.6f, 1.5f },
};
BossProfile g_boss[] = { kBossDefaults[0], kBossDefaults[1], kBossDefaults[2] };
const char* const kTierName[] = { "normal", "tall", "huge" };
float g_bossTallAbove = 3.3f;
// Matched bosses: tall/normal from the light's height above the boss's own feet, smoothed per character (sticky, so
// jumps and attacks do not flip the profile). Unmatched lights keep the height-above-player-feet rule.
// O&S test 2026-11-28 (two fights): Ornstein mean 2.02-2.12 m, Smough 2.56-2.83 m; single samples 1.2..4.8 (leaps).
float g_bossTallAboveFeet = 2.35f, g_bossHugeAboveFeet = 3.0f;
struct BossHeight
{
    float h = 0.0f;
    int tier = 0;
    int npcTier = -2; // -2 not looked up, -1 no listed NpcParam id in the ChrIns, else the tier its id is listed under
    int32_t npcId = 0;
    uint32_t npcOff = 0;
};
// Tier by NpcParam id (BossLightNpcNormal/_Tall/_Huge, comma lists), searched in the ChrIns, wins over the height
// rule: the Stray Demon's light sits 2.7-2.9 m above his feet in the fight, like Smough's (crouched pose).
std::vector<int32_t> g_bossNpcIds;
std::vector<int> g_bossNpcTier;
// FFX 90006 lights no character carries (bonfires): tracked by world position; once a heap scan that started after the
// light was first seen still finds no character for it, it gets the vanilla light and no more scans.
struct LoneLight
{
    float pos[3]{};
    uint64_t first = 0, last = 0;
    bool loose = false;
};
std::vector<LoneLight> g_loneLights;
std::unordered_map<uintptr_t, BossHeight> g_bossFeetHeight;
bool g_bossLight = false, g_bossFacing = true, g_bossYawMirror = false;
float g_bossYawOffset = 180.0f; // degrees
float g_bossAxis[2]{};
uint64_t g_bossLogTick = 0;
std::vector<mapdetect::ChrPose> g_bossChrs;
// Player yaw check: the yaw field next to the heading of the player's own movement (unlocked, they run where they face).
struct YawCheck
{
    bool have = false;
    float pos[3]{};
    uint64_t tick = 0, logTick = 0;
    float yaw = 0, heading = 0, speed = 0;
    bool sample = false;
} g_yawCheck;

// [RCTrace] LightCensus=1 (live, diagnostic): every 3 s, the light-buffer entries within 25 m of the camera, nearest
// first, so boss-attached lights (SpEffect light, FFX point light) can be told apart by signature.
void LogLightCensus(const uint8_t* data, UINT count)
{
    if (!g_lightCensus)
        return;
    const uint64_t now = GetTickCount64();
    if (now - g_lightCensusTick < 3000)
        return;
    g_lightCensusTick = now;
    std::vector<std::pair<float, UINT>> nearby;
    for (UINT i = 0; i < count; ++i)
    {
        const float* f = reinterpret_cast<const float*>(data + i * 48);
        if (!std::isfinite(f[0]) || !std::isfinite(f[1]) || !std::isfinite(f[2]) || f[7] <= 0.0f)
            continue;
        const float d = float(std::sqrt(double(f[0]) * f[0] + double(f[1]) * f[1] + double(f[2]) * f[2]));
        if (d < 25.0f)
            nearby.emplace_back(d, i);
    }
    std::sort(nearby.begin(), nearby.end());
    std::ostringstream t;
    t << std::fixed << std::setprecision(2) << "[lightcensus] " << count << " lights, " << nearby.size() << " within 25 m";
    for (size_t k = 0; k < nearby.size() && k < 12; ++k)
    {
        const float* f = reinterpret_cast<const float*>(data + nearby[k].second * 48);
        t << "\n  slot " << nearby[k].second << " d " << nearby[k].first << " pos " << f[0] << "," << f[1] << "," << f[2]
          << " R " << f[7] << " w " << f[3] << " p32 " << f[8] << " rgb " << f[4] << "," << f[5] << "," << f[6]
          << (IsPlayerLight(f, nearby[k].second) ? " PLAYER" : "");
    }
    rc::LogLine(t.str());
}

void RefreshPlayerStrength()
{
    const uint64_t now = GetTickCount64();
    if (g_playerStrengthRead && now - g_playerStrengthTick < kPlayerStrengthPeriodMs)
        return;
    g_playerStrengthTick = now;
    const std::filesystem::path root = pshadow::Root();
    if (root.empty())
        return; // before Configure: stays 1 (no change)
    wchar_t text[64]{};
    GetPrivateProfileStringW(L"RCTrace", L"PlayerLightStrength", L"", text, 64, IniPath(root).c_str());
    const float k = playerlight::ParseStrength(text);
    if (!g_playerStrengthRead || k != g_playerStrength)
    {
        std::ostringstream t;
        t << "[playerlight] strength " << k << " (dsr_rc_trace.ini [RCTrace] PlayerLightStrength, live)";
        rc::LogLine(t.str());
    }
    g_playerStrength = k;
    // Hero placement keys, same file and period.
    {
        const std::wstring ini = IniPath(root);
        playerlight::Placement p;
        p.enabled = GetPrivateProfileIntW(L"RCTrace", L"PlayerLightPlace", 1, ini.c_str()) != 0;
        wchar_t v[64]{};
        GetPrivateProfileStringW(L"RCTrace", L"PlayerLightBack", L"", v, 64, ini.c_str());
        p.back = playerlight::ParseOffset(v, kHeroBack);
        GetPrivateProfileStringW(L"RCTrace", L"PlayerLightUp", L"", v, 64, ini.c_str());
        p.up = playerlight::ParseOffset(v, kHeroUp);
        GetPrivateProfileStringW(L"RCTrace", L"PlayerLightSide", L"", v, 64, ini.c_str());
        p.side = playerlight::ParseOffset(v, kHeroSide);
        if (!g_playerStrengthRead || p.enabled != g_place.enabled || p.back != g_place.back || p.up != g_place.up ||
            p.side != g_place.side)
        {
            std::ostringstream t;
            t << "[playerlight] placement " << (p.enabled ? "on" : "off (vanilla position)") << ": back " << p.back
              << " m, up " << p.up << " m, side " << p.side
              << " m (dsr_rc_trace.ini [RCTrace] PlayerLightPlace/Back/Up/Side, live)";
            rc::LogLine(t.str());
        }
        g_place = p;
    }
    g_lightCensus = GetPrivateProfileIntW(L"RCTrace", L"LightCensus", 0, IniPath(root).c_str()) != 0;
    {
        const std::wstring ini = IniPath(root);
        const bool on = GetPrivateProfileIntW(L"RCTrace", L"BossLight", 1, ini.c_str()) != 0;
        auto num = [&](const std::wstring& key, float fallback, float lo, float hi) {
            wchar_t v[64]{};
            GetPrivateProfileStringW(L"RCTrace", key.c_str(), L"", v, 64, ini.c_str());
            if (!v[0])
                return fallback;
            const float x = std::wcstof(v, nullptr);
            return std::isfinite(x) ? std::clamp(x, lo, hi) : fallback;
        };
        const float tall = num(L"BossLightTallAbove", 3.3f, 0.0f, 20.0f);
        g_bossTallAboveFeet = num(L"BossLightTallAboveFeet", 2.35f, 0.0f, 20.0f);
        g_bossHugeAboveFeet = std::max(g_bossTallAboveFeet + 0.3f, num(L"BossLightHugeAboveFeet", 3.0f, 0.0f, 20.0f));
        {
            std::vector<int32_t> ids;
            std::vector<int> tiers;
            const wchar_t* keys[] = { L"BossLightNpcNormal", L"BossLightNpcTall", L"BossLightNpcHuge" };
            const wchar_t* defs[] = { L"527000,527100", L"236000,236001", L"223000" };
            for (int k = 0; k < 3; ++k)
            {
                wchar_t v[256]{};
                GetPrivateProfileStringW(L"RCTrace", keys[k], defs[k], v, 256, ini.c_str());
                for (wchar_t* q = v; *q;)
                {
                    wchar_t* e = nullptr;
                    const long id = std::wcstol(q, &e, 10);
                    if (e == q)
                    {
                        ++q;
                        continue;
                    }
                    if (id > 0)
                    {
                        ids.push_back(int32_t(id));
                        tiers.push_back(k);
                    }
                    q = e;
                }
            }
            if (ids != g_bossNpcIds || tiers != g_bossNpcTier)
            {
                g_bossNpcIds = std::move(ids);
                g_bossNpcTier = std::move(tiers);
                g_bossFeetHeight.clear(); // looked-up tiers are stale
            }
        }
        const bool facing = GetPrivateProfileIntW(L"RCTrace", L"BossLightFacing", 1, ini.c_str()) != 0;
        const bool mirror = GetPrivateProfileIntW(L"RCTrace", L"BossLightYawMirror", 0, ini.c_str()) != 0;
        const float yawOff = num(L"BossLightYawOffset", 180.0f, -360.0f, 360.0f);
        bool changed = !g_playerStrengthRead || on != g_bossLight || tall != g_bossTallAbove || facing != g_bossFacing ||
                       mirror != g_bossYawMirror || yawOff != g_bossYawOffset;
        g_bossTallAbove = tall;
        g_bossFacing = facing;
        g_bossYawMirror = mirror;
        g_bossYawOffset = yawOff;
        std::ostringstream t;
        t << "[bosslight] " << (on ? "on" : "off") << ", tall at >= " << tall << " m above player feet, facing "
          << (facing ? "on" : "off") << " (yaw " << (mirror ? "mirrored, " : "") << "offset " << yawOff << " deg)";
        for (size_t pi = 0; pi < std::size(g_boss); ++pi)
        {
            BossProfile q = g_boss[pi];
            const BossProfile& b = kBossDefaults[pi];
            const std::wstring sfx = q.suffix;
            q.scale = num(L"BossLightScale" + sfx, b.scale, 0.5f, 3.0f);
            q.strength = num(L"BossLightStrength" + sfx, b.strength, 0.0f, 4.0f);
            q.saturation = num(L"BossLightSaturation" + sfx, b.saturation, 0.0f, 1.0f);
            q.down = num(L"BossLightDown" + sfx, b.down, 0.0f, 1.5f);
            q.reach = num(L"BossLightReach" + sfx, b.reach, kVanillaFfxRadius, kBossFfxRadius - 2.0f);
            q.front = num(L"BossLightFront" + sfx, b.front, -4.0f, 4.0f);
            q.up = num(L"BossLightUp" + sfx, b.up, -3.0f, 4.0f);
            q.side = num(L"BossLightSide" + sfx, b.side, -4.0f, 4.0f);
            changed |= q.scale != g_boss[pi].scale || q.strength != g_boss[pi].strength ||
                       q.saturation != g_boss[pi].saturation || q.down != g_boss[pi].down ||
                       q.reach != g_boss[pi].reach || q.front != g_boss[pi].front || q.up != g_boss[pi].up ||
                       q.side != g_boss[pi].side;
            g_boss[pi] = q;
            t << "; " << kTierName[pi] << ": scale " << q.scale << ", strength " << q.strength
              << ", saturation " << q.saturation << ", down " << q.down << " m, reach " << q.reach << " m, front "
              << q.front << " up " << q.up << " side " << q.side << " m";
        }
        if (changed)
            rc::LogLine(t.str() + " (dsr_rc_trace.ini [RCTrace] BossLight*, suffix _Tall, live)");
        g_bossLight = on;
    }
    g_playerStrengthRead = true;
    if (++g_playerStrengthReads % kPlayerStrengthReportReads == 0 && g_playerScaledWrites > 0)
    {
        std::ostringstream t;
        t << "[playerlight] scaled " << g_playerScaled << " player lights in " << g_playerScaledWrites
          << " light-buffer writes over the last ~" << kPlayerStrengthReportReads * kPlayerStrengthPeriodMs / 1000
          << " s (strength " << k << ")";
        rc::LogLine(t.str());
        g_playerScaled = g_playerScaledWrites = 0;
    }
}

// Diagnostic, about every 10 s while GI runs (g_cam valid): where the game put its light relative to the player's
// world position, in the camera's horizontal frame (back = toward the camera). Logged before the move.
void LogVanillaPlacement(const float* f)
{
    float player[3];
    if (!mapdetect::PlayerWorldPosition(player))
        return;
    const double rel[3] = { f[0] + g_cam[0] - player[0], f[1] + g_cam[1] - player[1], f[2] + g_cam[2] - player[2] };
    const double h = std::sqrt(double(f[0]) * f[0] + double(f[2]) * f[2]);
    const double ax = h > 0.3 ? f[0] / h : 0.0, az = h > 0.3 ? f[2] / h : 1.0;
    std::ostringstream t;
    t << std::fixed << std::setprecision(2) << "[playerlight] vanilla light - player: world (" << rel[0] << ", "
      << rel[1] << ", " << rel[2] << ") m = back " << -(rel[0] * ax + rel[2] * az) << " up " << rel[1] << " side "
      << (rel[0] * az - rel[2] * ax) << " (camera " << h << " m away horizontally; R " << f[7] << ")";
    rc::LogLine(t.str());
}

// Runs first in OnLightWrite, GI on or off, so the disable, scale, tags and the GI tracer all see the moved light.
// IsPlayerLight still matches it afterwards (only its camDist < 10 m test reads the position).
void PlacePlayerLight(uint8_t* data, UINT count, bool camValid)
{
    RefreshPlayerStrength();
    bool logged = false;
    for (UINT i = 0; i < count; ++i)
    {
        auto* f = reinterpret_cast<float*>(data + i * 48);
        if (!std::isfinite(f[0]) || !std::isfinite(f[1]) || !std::isfinite(f[2]) || !IsPlayerLight(f, i))
            continue;
        if (camValid && !logged && ++g_placeDiag % 600 == 1)
        {
            LogVanillaPlacement(f);
            logged = true;
        }
        playerlight::PlaceLight(f, g_place, g_placeAxis);
    }
}

// FFX 90006 light with the patched radius (boss or bonfire). w is not checked: the game derives it from the radius.
bool IsFfx90006Light(const float* f, UINT i)
{
    return std::isfinite(f[0]) && std::isfinite(f[1]) && std::isfinite(f[2]) && f[8] == 1.0f &&
           std::abs(f[7] - kBossFfxRadius) < 1e-2f && !IsPlayerLight(f, i);
}

// Every call while BossLight=1: samples the player's yaw and movement; logs the latest fast-moving sample every 10 s.
void CheckPlayerYaw(uint64_t now)
{
    mapdetect::ChrPose me;
    if (!mapdetect::PlayerPose(me) || !std::isfinite(me.yaw))
    {
        g_yawCheck.have = false;
        return;
    }
    YawCheck& c = g_yawCheck;
    if (c.have && now - c.tick >= 100)
    {
        const float dx = me.pos[0] - c.pos[0], dz = me.pos[2] - c.pos[2];
        const float speed = std::sqrt(dx * dx + dz * dz) * 1000.0f / float(now - c.tick);
        if (speed > 2.0f && speed < 20.0f)
        {
            c.sample = true;
            c.yaw = me.yaw;
            c.heading = std::atan2(dx, dz);
            c.speed = speed;
        }
    }
    if (!c.have || now - c.tick >= 100)
    {
        std::memcpy(c.pos, me.pos, sizeof(c.pos));
        c.tick = now;
        c.have = true;
    }
    if (c.sample && now - c.logTick >= 10000)
    {
        c.logTick = now;
        c.sample = false;
        constexpr float deg = 57.29578f;
        auto wrap = [](float a) { return std::remainder(a, 360.0f); };
        std::ostringstream t;
        t << std::fixed << std::setprecision(1) << "[bosslight] yaw check: player yaw field " << c.yaw * deg
          << " deg, movement heading atan2(dx,dz) " << c.heading * deg << " deg at " << c.speed
          << " m/s; heading - yaw " << wrap((c.heading - c.yaw) * deg) << ", heading + yaw "
          << wrap((c.heading + c.yaw) * deg) << " (0 = no offset; constant = BossLightYawOffset, with "
          << "BossLightYawMirror=1 if the + column is the constant one)";
        rc::LogLine(t.str());
    }
}

// The boss whose dummy 220 carries this light: nearest scanned character within kBossChrMatch m horizontally.
const mapdetect::ChrPose* BossFor(const float* f)
{
    const mapdetect::ChrPose* best = nullptr;
    float bestD = kBossChrMatch * kBossChrMatch;
    for (const auto& c : g_bossChrs)
    {
        const float dx = float(f[0] + g_cam[0] - c.pos[0]), dz = float(f[2] + g_cam[2] - c.pos[2]);
        const float dy = float(f[1] + g_cam[1] - c.pos[1]);
        const float d = dx * dx + dz * dz;
        // Dummy 220 is >= ~2 m up; a bonfire's light sits at a sitter's feet. A character already matched as a boss
        // keeps matching when its light drops low (Stray Demon slam 2026-11-28: 0.36 m above his feet).
        const float minDy = g_bossFeetHeight.count(c.ins) ? -1.0f : 0.8f;
        if (d < bestD && dy > minDy && dy < 9.0f)
        {
            bestD = d;
            best = &c;
        }
    }
    return best;
}

// After PlacePlayerLight (reads g_place and the ini it refreshed). Runs with BossLight=0 too: bonfires need their
// vanilla radius back.
void PlaceBossLights(uint8_t* data, UINT count, bool camValid)
{
    const uint64_t now = GetTickCount64();
    const bool log = now - g_bossLogTick >= 10000;
    std::ostringstream t;
    int n = 0, restored = 0, faced = 0, lone = 0;
    std::erase_if(g_loneLights, [&](const LoneLight& l) { return now - l.last > 3000; });
    float player[3]{};
    const bool havePlayer = g_bossLight && camValid && mapdetect::PlayerWorldPosition(player);
    if (g_bossLight && camValid)
        CheckPlayerYaw(now);
    bool chrsRead = false;
    for (UINT i = 0; i < count; ++i)
    {
        auto* f = reinterpret_cast<float*>(data + i * 48);
        if (!IsFfx90006Light(f, i))
            continue;
        const float camDist = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
        if (!g_bossLight || camDist >= 30.0f)
        {
            f[7] = kVanillaFfxRadius;
            f[3] = 1.0f / kVanillaFfxRadius;
            ++restored;
            continue;
        }
        const float before[3] = { f[0], f[1], f[2] };
        const mapdetect::ChrPose* boss = nullptr;
        if (g_bossFacing && camValid)
        {
            if (!chrsRead)
            {
                mapdetect::CharacterPoses(g_bossChrs);
                chrsRead = true;
            }
            boss = BossFor(f);
            if (!boss)
            {
                const float w[3] = { float(f[0] + g_cam[0]), float(f[1] + g_cam[1]), float(f[2] + g_cam[2]) };
                LoneLight* e = nullptr;
                for (auto& l : g_loneLights)
                {
                    const float dx = l.pos[0] - w[0], dy = l.pos[1] - w[1], dz = l.pos[2] - w[2];
                    if (dx * dx + dy * dy + dz * dz < 1.0f)
                    {
                        e = &l;
                        break;
                    }
                }
                if (!e && g_loneLights.size() < 32)
                {
                    g_loneLights.push_back({});
                    e = &g_loneLights.back();
                    e->first = now;
                }
                if (e)
                {
                    std::memcpy(e->pos, w, sizeof(w));
                    e->last = now;
                    if (!e->loose && mapdetect::LastHeapScanStartMs() > e->first)
                        e->loose = true;
                    if (e->loose)
                    {
                        f[7] = kVanillaFfxRadius;
                        f[3] = 1.0f / kVanillaFfxRadius;
                        ++restored;
                        ++lone;
                        continue;
                    }
                }
                mapdetect::RequestCharacterScan(5000);
            }
        }
        // Without a player position (and no boss) every light takes the normal profile.
        float feetHeight = NAN;
        int tier = 0;
        if (boss)
        {
            const float hNow = float(f[1] + g_cam[1] - boss->pos[1]);
            // Slow average (~8 s at 60 fps) of samples clamped to threshold +-0.5 m, so leaps and slams barely move
            // it; +-0.1 m hysteresis.
            const float T = g_bossTallAboveFeet, H = g_bossHugeAboveFeet;
            const float hc = std::clamp(hNow, T - 0.5f, H + 0.5f);
            if (g_bossFeetHeight.size() > 64)
                g_bossFeetHeight.clear();
            auto [it, fresh] = g_bossFeetHeight.try_emplace(boss->ins);
            BossHeight& bh = it->second;
            if (fresh)
            {
                bh.h = hc;
                bh.tier = hc >= H ? 2 : hc >= T ? 1 : 0;
            }
            else
                bh.h += 0.002f * (hc - bh.h);
            // +-0.1 m hysteresis around each threshold.
            const int minTier = bh.h > H + 0.1f ? 2 : bh.h > T + 0.1f ? 1 : 0;
            const int maxTier = bh.h < T - 0.1f ? 0 : bh.h < H - 0.1f ? 1 : 2;
            bh.tier = std::clamp(bh.tier, minTier, maxTier);
            feetHeight = bh.h;
            tier = bh.tier;
            if (bh.npcTier == -2)
            {
                bh.npcTier = -1;
                if (mapdetect::FindChrInt32(boss->ins, g_bossNpcIds.data(), g_bossNpcIds.size(), bh.npcId, bh.npcOff))
                    for (size_t k = 0; k < g_bossNpcIds.size(); ++k)
                        if (g_bossNpcIds[k] == bh.npcId)
                            bh.npcTier = g_bossNpcTier[k];
            }
            if (bh.npcTier >= 0)
                tier = bh.npcTier;
        }
        else
            tier = havePlayer && float(f[1] + g_cam[1] - player[1]) >= g_bossTallAbove ? 1 : 0;
        const BossProfile& b = g_boss[tier];
        float yawUsed = NAN;
        if (boss && std::isfinite(boss->yaw))
        {
            const float a = (g_bossYawMirror ? -boss->yaw : boss->yaw) + g_bossYawOffset * 0.01745329f;
            const float fx = std::sin(a), fz = std::cos(a); // forward
            const float rx = fz, rz = -fx;                   // one horizontal perpendicular
            // Side toward the camera (at the origin of the camera-relative frame).
            const float sideSign = (-f[0] * rx - f[2] * rz) >= 0.0f ? 1.0f : -1.0f;
            f[0] += fx * b.front + rx * b.side * sideSign;
            f[2] += fz * b.front + rz * b.side * sideSign;
            f[1] += b.up;
            yawUsed = a;
            ++faced;
        }
        else
        {
            playerlight::Placement p = g_place;
            p.enabled = true;
            p.back *= b.scale;
            p.up *= b.scale;
            p.side *= b.scale;
            playerlight::PlaceLight(f, p, g_bossAxis);
        }
        f[1] -= b.down;
        {
            const float mx = f[0] - before[0], my = f[1] - before[1], mz = f[2] - before[2];
            const float moved = std::sqrt(mx * mx + my * my + mz * mz);
            f[7] = std::max(kVanillaFfxRadius, std::min(b.reach, kBossFfxRadius - moved));
            f[3] = 1.0f / f[7];
        }
        // FFX 90006 flickers (bonfire): replace its colour with a fixed one, its mean (census 2026-11-28) pulled toward
        // grey by BossLightSaturation, luminance kept, times BossLightStrength, times the reach compensation.
        {
            constexpr float base[3] = { 8.5f, 3.71f, 0.95f }; // FFX swings ~7.1..9.8 x (1, 0.437, 0.111)
            const float lum = 0.2126f * base[0] + 0.7152f * base[1] + 0.0722f * base[2];
            const float ratio = (1.0f - kBossReachRef / kVanillaFfxRadius) / (1.0f - kBossReachRef / f[7]);
            const float comp = ratio * ratio * ratio;
            for (int c = 0; c < 3; ++c)
                f[4 + c] = (lum + b.saturation * (base[c] - lum)) * b.strength * comp;
        }
        ++n;
        if (log && n <= 4)
        {
            t << std::fixed << std::setprecision(2) << "\n  slot " << i << " " << kTierName[tier] << " R " << f[7] << " cam-rel " << before[0] << "," << before[1]
              << "," << before[2] << " -> " << f[0] << "," << f[1] << "," << f[2];
            if (havePlayer)
                t << " (above player feet " << before[1] + g_cam[1] - player[1] << " -> " << f[1] + g_cam[1] - player[1]
                  << " m)";
            t << " rgb " << f[4] << "," << f[5] << "," << f[6];
            if (boss)
                t << " boss chr " << std::hex << boss->ins << std::dec << " at " << boss->pos[0] << "," << boss->pos[1]
                  << "," << boss->pos[2] << " yaw field " << boss->yaw * 57.29578f << " deg";
            if (boss)
                t << " light above boss feet " << before[1] + g_cam[1] - boss->pos[1] << " (smoothed " << feetHeight
                  << ", tall at " << g_bossTallAboveFeet << ", huge at " << g_bossHugeAboveFeet << ")";
            if (boss)
            {
                const auto it = g_bossFeetHeight.find(boss->ins);
                if (it != g_bossFeetHeight.end() && it->second.npcTier >= 0)
                    t << " NpcParam " << it->second.npcId << " at ChrIns+0x" << std::hex << it->second.npcOff << std::dec
                      << " -> " << kTierName[it->second.npcTier];
                else
                    t << " no listed NpcParam id in the ChrIns: tier by height";
            }
            if (boss && havePlayer)
                t << " (bearing to player atan2(dx,dz) "
                  << std::atan2(player[0] - boss->pos[0], player[2] - boss->pos[2]) * 57.29578f << " deg)";
            if (boss)
                t
                  << (std::isfinite(yawUsed) ? " -> facing placement" : " (yaw invalid: camera placement)");
            else if (g_bossFacing)
            {
                t << " no character within " << kBossChrMatch << " m (" << g_bossChrs.size()
                  << " known): camera placement; light world " << before[0] + g_cam[0] << "," << before[1] + g_cam[1]
                  << "," << before[2] + g_cam[2];
                // Nearest three characters by horizontal distance, to see why none matched.
                std::vector<std::pair<float, size_t>> closest;
                for (size_t ci = 0; ci < g_bossChrs.size(); ++ci)
                {
                    const auto& c = g_bossChrs[ci];
                    const float dx = float(before[0] + g_cam[0] - c.pos[0]), dz = float(before[2] + g_cam[2] - c.pos[2]);
                    closest.emplace_back(std::sqrt(dx * dx + dz * dz), ci);
                }
                std::sort(closest.begin(), closest.end());
                for (size_t k = 0; k < closest.size() && k < 3; ++k)
                {
                    const auto& c = g_bossChrs[closest[k].second];
                    t << "; chr " << std::hex << c.ins << std::dec << " " << closest[k].first << " m at " << c.pos[0] << ","
                      << c.pos[1] << "," << c.pos[2];
                }
            }
        }
    }
    if (log && n + restored > 0)
    {
        g_bossLogTick = now;
        std::ostringstream h;
        h << "[bosslight] " << n << " boss lights moved (" << faced << " by boss facing), " << restored
          << " other FFX 90006 lights (" << lone << " with no character after a heap scan) back to R "
          << kVanillaFfxRadius << " (player offset back " << g_place.back << " up " << g_place.up << " side "
          << g_place.side << " m x each profile's scale)";
        rc::LogLine(h.str() + t.str());
    }
}

// Scales every entry IsPlayerLight matches (same slot-0 rule as DisablePlayerLight). Runs after the disable pass and
// before the tags; the tags and IsPlayerLight do not read the colour. Strength 1: no write at all (byte-identical).
void ScalePlayerLight(uint8_t* data, UINT count, bool disabled)
{
    RefreshPlayerStrength();
    const float k = g_playerStrength;
    if (k == 1.0f || disabled)
        return; // disabled: DisablePlayerLight already zeroed it, nothing to scale
    bool any = false;
    for (UINT i = 0; i < count; ++i)
    {
        auto* f = reinterpret_cast<float*>(data + i * 48);
        if (!std::isfinite(f[0]) || !std::isfinite(f[1]) || !std::isfinite(f[2]) || !IsPlayerLight(f, i))
            continue;
        if (playerlight::ScaleColour(f, k))
        {
            ++g_playerScaled;
            any = true;
        }
    }
    g_playerScaledWrites += any;
}

DWORD WINAPI HotkeyThread(void*)
{
    bool was = false;
    for (;;)
    {
        Sleep(25);
        DWORD pid = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        const bool down = pid == GetCurrentProcessId() && !menu::IsOpen() && (GetAsyncKeyState(g_settings.debugKey) & 0x8000) != 0;
        if (down && !was)
        {
            const int view = (g_debugView.load() + 1) % kDebugViews;
            g_debugView = view;
            Log("debug view " + std::to_string(view));
        }
        was = down;
    }
}

// --- Caster replay ---

ID3D11Buffer* CasterCameraFor(ID3D11DeviceContext* context, uint64_t frame, bool thin)
{
    std::lock_guard lock(g_casterMutex);
    ContextCamera& c = g_contextCameras[context];
    if (!c.cb[0])
    {
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = sizeof(CasterCamera);
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (!g_device || FAILED(g_device->CreateBuffer(&d, nullptr, &c.cb[0])) ||
            FAILED(g_device->CreateBuffer(&d, nullptr, &c.cb[1])))
        {
            c.cb[0].Reset();
            return nullptr;
        }
    }
    if (c.frame != frame)
    {
        CasterCamera thinCamera = g_casterCamera;
        thinCamera.cell[3] = 1;
        context->UpdateSubresource(c.cb[0].Get(), 0, nullptr, &g_casterCamera, 0, 0);
        context->UpdateSubresource(c.cb[1].Get(), 0, nullptr, &thinCamera, 0, 0);
        c.frame = frame;
        g_cameraUpdates.fetch_add(1, std::memory_order_relaxed);
    }
    return c.cb[thin ? 1 : 0].Get();
}

void RecordSignature(ID3D11DeviceContext* context, bool hasPs, bool skinned, const std::array<UINT, 4>& cbBytes)
{
    Signature s;
    s.skinned = skinned;
    ID3D11VertexShader* vs = nullptr;
    UINT instances = 0;
    context->VSGetShader(&vs, nullptr, &instances);
    s.vs = vs;
    if (vs)
        vs->Release();
    ID3D11Buffer* vb = nullptr;
    UINT stride = 0, offset = 0;
    context->IAGetVertexBuffers(0, 1, &vb, &stride, &offset);
    if (vb)
        vb->Release();
    s.stride = stride;
    s.cbBytes = cbBytes;
    s.ps = hasPs;
    std::lock_guard lock(g_sigMutex);
    if (g_signatures.size() < 256 || g_signatures.contains(s))
        ++g_signatures[s];
}

void OnCaster(const pshadow::CasterDraw& d)
{
    if (!g_replayReady.load(std::memory_order_acquire) || !d.context || !d.draw)
        return;
    const Settings& s = g_settings;
    const uint64_t frame = g_publishedFrame.load(std::memory_order_relaxed);
    const UINT cascade = d.cascade & 3u;
    g_seen[cascade].fetch_add(1, std::memory_order_relaxed);
    if (!g_liveReplay.load(std::memory_order_relaxed))
        return;
    const uint32_t spread = std::max(g_liveSpread.load(std::memory_order_relaxed), 1u);
    const uint32_t stride = std::max(g_effStride.load(std::memory_order_relaxed), 1u);
    if (!(g_liveMask.load(std::memory_order_relaxed) & (1u << cascade)) || cascade % spread != frame % spread)
        return;
    g_frameSeen.fetch_add(1, std::memory_order_relaxed);
    if (t_stride.context != d.context || t_stride.frame != frame)
        t_stride = { d.context, frame, {} };
    const uint32_t index = t_stride.index[cascade]++;
    if ((index + frame / spread) % stride != 0)
        return;
    ID3D11DeviceContext* ctx = d.context;
    const bool signature = g_sigOpen.load(std::memory_order_relaxed);

    bool hasPs = false;
    {
        ID3D11PixelShader* ps = nullptr;
        UINT n = 0;
        ctx->PSGetShader(&ps, nullptr, &n);
        hasPs = ps != nullptr;
        if (ps)
            ps->Release();
    }
    const bool skinned = (s.skipSkinned || signature) && IsSkinned(ctx);
    std::array<UINT, 4> cbBytes{};
    if (s.skipVsCbSlot >= 0 || signature)
    {
        ID3D11Buffer* cbs[4]{};
        ctx->VSGetConstantBuffers(0, 4, cbs);
        for (int i = 0; i < 4; ++i)
            if (cbs[i])
            {
                D3D11_BUFFER_DESC bd{};
                cbs[i]->GetDesc(&bd);
                cbBytes[i] = bd.ByteWidth;
                cbs[i]->Release();
            }
    }
    if (signature)
        RecordSignature(ctx, hasPs, skinned, cbBytes);
    // Characters (skinned) never enter the occupancy: they move, and they must not occlude their own rays.
    if (s.skipSkinned && skinned)
    {
        g_skippedSkinned.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (s.alphaCasters == 0 && hasPs)
    {
        g_skippedAlpha.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const bool thin = s.alphaCasters == 1 && hasPs && g_rasterThin;
    if (s.skipVsCbSlot >= 0 && s.skipVsCbSlot < 4 && cbBytes[s.skipVsCbSlot] >= s.skipVsCbMinBytes &&
        cbBytes[s.skipVsCbSlot] > 0)
    {
        g_skippedVsCb.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    prof::CpuTimer cpu(prof::Cpu::RcReplay);
    ID3D11Buffer* camera = CasterCameraFor(ctx, frame, thin);
    if (!camera)
        return;
    ID3D11Buffer* gameVs = nullptr;
    ctx->VSGetConstantBuffers(0, 1, &gameVs);
    if (!gameVs)
        return;

    // Save what we change (pshadow order: targets, then viewports, on restore).
    ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    ID3D11DepthStencilView* dsv = nullptr;
    ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
    // Targets and viewports through the unhooked calls (shadow_scale.h): the hardware viewports as they are (scaled
    // while the atlas is bound), put back as they were. Through the hooks each replay cost five locked filter passes
    // (in game 4.3 us of CPU per replay, 2026-11-23).
    D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    UINT viewportCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    shadow::RawGetViewports(ctx, &viewportCount, viewports);
    ID3D11RasterizerState* rs = nullptr;
    ctx->RSGetState(&rs);
    ID3D11GeometryShader* gs = nullptr;
    UINT gsInstances = 0;
    ctx->GSGetShader(&gs, nullptr, &gsInstances);
    ID3D11Buffer* gsCb[3]{};
    ctx->GSGetConstantBuffers(0, 3, gsCb);
    ID3D11PixelShader* ps = nullptr;
    UINT psInstances = 0;
    ctx->PSGetShader(&ps, nullptr, &psInstances);
    ID3D11Buffer* psCb2 = nullptr;
    ctx->PSGetConstantBuffers(2, 1, &psCb2);

    // u0 occupancy, u1 radiance/aux (the PS tags deposits as replayed so carve leaves them alone).
    ID3D11UnorderedAccessView* uavs[2] = { g_res.occUav.Get(), g_res.radUav.Get() };
    shadow::RawSetUavTargets(ctx, 2, uavs);
    const D3D11_VIEWPORT grid{ 0.0f, 0.0f, float(kRes), float(kRes), 0.0f, 1.0f };
    shadow::RawSetViewports(ctx, 1, &grid);
    ctx->RSSetState(thin ? g_rasterThin.Get() : g_raster.Get());
    ID3D11Buffer* cbs[3] = { camera, gameVs, g_res.constants.Get() };
    ctx->GSSetShader(g_gs.Get(), nullptr, 0);
    ctx->GSSetConstantBuffers(0, 3, cbs);
    ctx->PSSetShader(g_ps.Get(), nullptr, 0);
    ID3D11Buffer* voxCb = g_res.constants.Get();
    ctx->PSSetConstantBuffers(2, 1, &voxCb);

    {
        prof::ReplayScope scope(ctx, "rc voxel replay", 0);
        d.draw(d.user);
    }
    g_replayed[cascade].fetch_add(1, std::memory_order_relaxed);
    g_frameReplays.fetch_add(1, std::memory_order_relaxed);
    if (thin)
        g_thin.fetch_add(1, std::memory_order_relaxed);

    ID3D11UnorderedAccessView* noUav[2] = {};
    shadow::RawSetUavTargets(ctx, 2, noUav);
    shadow::RawSetTargets(ctx, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
    shadow::RawSetViewports(ctx, viewportCount, viewports);
    ctx->RSSetState(rs);
    ctx->GSSetShader(gs, nullptr, 0);
    ctx->GSSetConstantBuffers(0, 3, gsCb);
    ctx->PSSetShader(ps, nullptr, 0);
    ctx->PSSetConstantBuffers(2, 1, &psCb2);
    for (auto* v : rtvs) if (v) v->Release();
    if (dsv) dsv->Release();
    if (rs) rs->Release();
    if (gs) gs->Release();
    for (auto* b : gsCb) if (b) b->Release();
    if (ps) ps->Release();
    if (psCb2) psCb2->Release();
    gameVs->Release();
}

// --- Lit-pass sampling ---

bool IsStructured(ID3D11ShaderResourceView* view, UINT stride)
{
    if (!view)
        return false;
    ComPtr<ID3D11Resource> r;
    view->GetResource(&r);
    ComPtr<ID3D11Buffer> b;
    if (!r || FAILED(r.As(&b)))
        return false;
    D3D11_BUFFER_DESC d{};
    b->GetDesc(&d);
    return (d.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) && d.StructureByteStride == stride;
}

void OnSceneDraw(ID3D11DeviceContext* context)
{
    if (!g_wantLit.load(std::memory_order_relaxed) || !context)
        return;
    ID3D11ShaderResourceView* views[3]{};
    context->PSGetShaderResources(16, 3, views);
    const bool lit = IsStructured(views[0], 4) && IsStructured(views[1], 4) && IsStructured(views[2], 48);
    // One attempt per arming (PublishFrame re-arms every SampleEvery frames), so a missing CPU copy of the cbuffer
    // costs one snapshot per interval rather than one per draw.
    if (lit && g_wantLit.exchange(false))
    {
        // Lit PS $Globals: gFC_LsSunColor cb0[19], gFC_ShadowLightDir cb0[73], exposure cb0[88].x.
        float c[89 * 4]{};
        ID3D11Buffer* cb = nullptr;
        context->PSGetConstantBuffers(0, 1, &cb);
        const bool got = cb && pshadow::SnapshotConstants(cb, c, sizeof(c));
        if (cb)
            cb->Release();
        std::lock_guard lock(g_litMutex);
        for (int i = 0; i < 3; ++i)
            g_lightViews[i] = views[i];
        if (got)
        {
            const float* dir = c + 73 * 4;
            const float len = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
            if (std::isfinite(len) && len > 0.5f && len < 2.0f)
            {
                g_lit.valid = true;
                for (int i = 0; i < 3; ++i)
                    g_lit.shadowLightDir[i] = dir[i] / len;
                g_lit.exposure = std::isfinite(c[88 * 4]) && c[88 * 4] > 0.0f ? c[88 * 4] : 1.0f;
                std::memcpy(g_lit.lsSunColor, c + 19 * 4, sizeof(g_lit.lsSunColor));
                g_lit.frame = g_publishedFrame.load();
            }
        }
    }
    for (auto* v : views)
        if (v)
            v->Release();
}

// --- Light tagging at the lightParamBuffer Unmap (immediate context) ---

// Player light AO tag (patch_shaders.py --player-ao, playerao_patch.py): byte 44 = 'PLAO', byte 40 = unorm16 diffuse
// strength | unorm16 specular strength << 16 ([AO] PlayerLight / PlayerLightSpec). Written last, on every light
// IsPlayerLight matches (the RCLV tagger skips those, so no channel tag is lost). Not written when both are 0.
void TagPlayerLight(uint8_t* data, UINT count)
{
    float diffuse = 0.0f, specular = 0.0f;
    ao::PlayerLightStrength(diffuse, specular);
    if (!(diffuse > 0.0f) && !(specular > 0.0f))
        return;
    const auto unorm = [](float v) { return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 65535.0f)); };
    const uint32_t packed = unorm(diffuse) | (unorm(specular) << 16);
    for (UINT i = 0; i < count; ++i)
    {
        auto* f = reinterpret_cast<float*>(data + i * 48);
        if (!std::isfinite(f[0]) || !std::isfinite(f[1]) || !std::isfinite(f[2]) || !IsPlayerLight(f, i))
            continue;
        auto* u = reinterpret_cast<uint32_t*>(f);
        if (u[11] == kLightTagMagic)
            continue; // ExcludePlayerLight=0 let the tagger give it a shadow channel: keep that
        u[10] = packed;
        u[11] = kPlayerAoMagic;
        ++g_playerAoTags;
    }
}

void OnLightWrite(uint8_t* data, UINT bytes)
{
    const Settings& s = g_settings;
    if (!data)
        return;
    const UINT count = bytes / 48;
    LogLightCensus(data, count); // before placement and scaling: what the game wrote
    PlacePlayerLight(data, count, s.loaded && g_haveFrame);
    PlaceBossLights(data, count, s.loaded && g_haveFrame);
    if (!s.loaded)
    {
        // GI tracer not loaded (GI off or not run yet): only the brightness scale, which does not depend on it.
        ScalePlayerLight(data, count, false);
        return;
    }
    std::lock_guard lock(g_tagMutex);
    // DisablePlayerLight: zero its colour before any shader (game or tracer) reads the buffer.
    if (s.disablePlayerLight)
        for (UINT i = 0; i < count; ++i)
        {
            auto* f = reinterpret_cast<float*>(data + i * 48);
            if (!std::isfinite(f[0]) || !std::isfinite(f[1]) || !std::isfinite(f[2]))
                continue;
            // 2026-11-22: the strict signature (R 5, w 0.25) never matched in the Depths, the slot-0 rule matched every
            // frame, so both disable it. The report logs what was zeroed (check it is not a map light).
            if (IsPlayerLight(f, i))
            {
                if (!IsPlayerLight(f, i, true))
                    ++g_playerSlot0Only;
                const float d = float(std::sqrt(double(f[0]) * f[0] + double(f[1]) * f[1] + double(f[2]) * f[2]));
                const float lum = 0.2126f * f[4] + 0.7152f * f[5] + 0.0722f * f[6];
                const float sample[6] = { f[7], f[3], f[8], d, lum, float(i) };
                std::memcpy(g_playerSample, sample, sizeof(sample));
                f[4] = f[5] = f[6] = 0.0f;
                ++g_playerDisabled;
            }
        }
    ScalePlayerLight(data, count, s.disablePlayerLight);
    if (!Tagging(s))
    {
        // No channel tags this frame: clear bytes 40..47 everywhere (slots are re-used, so stale bytes from an earlier
        // frame could otherwise carry a tag onto another light), then the player light AO tag.
        for (UINT i = 0; i < count; ++i)
        {
            auto* u = reinterpret_cast<uint32_t*>(data + i * 48);
            u[10] = 0;
            u[11] = 0;
        }
        TagPlayerLight(data, count);
        return;
    }
    ++g_tagWrites;
    struct Candidate
    {
        UINT slot;
        double abs[3];
        float score;
        bool referenced; // in the tracer's light list a few frames ago; only those can claim a free channel
    };
    std::vector<Candidate> candidates;
    if (g_referenced.empty())
        ++g_emptyReferenced;
    for (UINT i = 0; i < count; ++i)
    {
        auto* f = reinterpret_cast<float*>(data + i * 48);
        auto* u = reinterpret_cast<uint32_t*>(f);
        u[10] = 0;
        u[11] = 0;
        const float radius = f[7];
        if (!(radius > 0.5f && radius < 100.0f) || !std::isfinite(f[0]) || !std::isfinite(f[1]) || !std::isfinite(f[2]))
            continue;
        const double abs[3] = { f[0] + g_cam[0], f[1] + g_cam[1], f[2] + g_cam[2] };
        const double camDist = std::sqrt(double(f[0]) * f[0] + double(f[1]) * f[1] + double(f[2]) * f[2]);
        if (camDist > radius + 30.0)
            continue; // too far to matter (2026-11-22: no near cut: the player light has its own test, and a torch
                      // the camera was pushed against lost its shadows)
        // The player light (see Settings::excludePlayerLight): its signature, or slot 0 with the p32 flag that is not
        // the bonfire's, within 10 m of the camera.
        if (s.excludePlayerLight && IsPlayerLight(f, i))
        {
            ++g_playerSkips;
            continue;
        }
        bool referenced = false;
        for (const Referenced& r : g_referenced)
        {
            const double dx = r.abs[0] - abs[0], dy = r.abs[1] - abs[1], dz = r.abs[2] - abs[2];
            if (dx * dx + dy * dy + dz * dz < 0.3 * 0.3 && std::abs(r.radius - radius) < 0.01f)
            {
                referenced = true;
                break;
            }
        }
        // Unreferenced lights still keep a channel they already hold (the list is a few frames old and a light can
        // drop out of it for a frame: that was a tag gap = an unshadowed frame).
        const float lum = 0.2126f * f[4] + 0.7152f * f[5] + 0.0722f * f[6];
        candidates.push_back({ i, { abs[0], abs[1], abs[2] }, lum * radius / float(std::max(camDist, 1.0)), referenced });
    }
    std::array<int, kTagChannels> slotOf;
    slotOf.fill(-1);
    std::vector<bool> taken(candidates.size(), false);
    // Hysteresis: a channel keeps its light while a candidate is within 0.3 m of its last position.
    for (int c = 0; c < kTagChannels; ++c)
    {
        if (!g_tags[c].used)
            continue;
        int best = -1;
        double bestD = 0.3 * 0.3;
        for (size_t k = 0; k < candidates.size(); ++k)
        {
            if (taken[k])
                continue;
            const double dx = candidates[k].abs[0] - g_tags[c].abs[0], dy = candidates[k].abs[1] - g_tags[c].abs[1],
                         dz = candidates[k].abs[2] - g_tags[c].abs[2];
            const double dd = dx * dx + dy * dy + dz * dz;
            if (dd < bestD)
            {
                bestD = dd;
                best = static_cast<int>(k);
            }
        }
        if (best >= 0)
        {
            taken[best] = true;
            slotOf[c] = best;
            g_tags[c].misses = 0;
        }
        else
        {
            ++g_tagDrops[c];
            if (++g_tags[c].misses > 30)
                g_tags[c].used = false;
        }
    }
    for (int c = 0; c < kTagChannels; ++c)
    {
        if (g_tags[c].used)
            continue;
        int best = -1;
        for (size_t k = 0; k < candidates.size(); ++k)
            if (!taken[k] && candidates[k].referenced && (best < 0 || candidates[k].score > candidates[best].score))
                best = static_cast<int>(k);
        if (best < 0)
            break;
        taken[best] = true;
        slotOf[c] = best;
        g_tags[c].used = true;
        g_tags[c].misses = 0;
    }
    // Preemption (at most one per frame: each switch costs the cube shadows a capture): the strongest untagged
    // referenced light takes the channel of the weakest held one when it scores 1.5x higher. A held light missing
    // this frame scores 0. Without this a far light kept its channel while nearer ones stayed unshadowed.
    {
        int best = -1;
        for (size_t k = 0; k < candidates.size(); ++k)
            if (!taken[k] && candidates[k].referenced && (best < 0 || candidates[k].score > candidates[best].score))
                best = static_cast<int>(k);
        int weakest = -1;
        float weakestScore = 0.0f;
        for (int c = 0; c < kTagChannels; ++c)
        {
            if (!g_tags[c].used)
                continue;
            const float sc = slotOf[c] >= 0 ? candidates[slotOf[c]].score : 0.0f;
            if (weakest < 0 || sc < weakestScore)
            {
                weakest = c;
                weakestScore = sc;
            }
        }
        if (best >= 0 && weakest >= 0 && candidates[best].score > 1.5f * weakestScore)
        {
            if (slotOf[weakest] >= 0)
                taken[slotOf[weakest]] = false;
            taken[best] = true;
            slotOf[weakest] = best;
            g_tags[weakest].misses = 0;
            ++g_preempts;
        }
    }
    for (int c = 0; c < kTagChannels; ++c)
    {
        if (slotOf[c] < 0)
            continue;
        const Candidate& k = candidates[slotOf[c]];
        std::memcpy(g_tags[c].abs, k.abs, sizeof(k.abs));
        auto* u = reinterpret_cast<uint32_t*>(data + k.slot * 48);
        u[10] = static_cast<uint32_t>(c);
        u[11] = kLightTagMagic;
        const float* f = reinterpret_cast<const float*>(data + k.slot * 48);
        g_tagInfo[c] = { f[7], f[3], f[8], float(std::sqrt(double(f[0]) * f[0] + double(f[1]) * f[1] + double(f[2]) * f[2])), k.slot };
        ++g_tagged;
    }
    TagPlayerLight(data, count);
}

const bool g_registered = [] {
    pshadow::SetCasterCallback(&OnCaster);
    pshadow::SetSceneDrawCallback(&OnSceneDraw);
    pshadow::SetLightWriteCallback(&OnLightWrite);
    pshadow::SetDynamicCasterCallback(&IsSkinned);
    pshadow::SetDeviceCallback(&OnDevice);
    return true;
}();

float ReadFloat(const std::wstring& ini, const wchar_t* key, float fallback)
{
    wchar_t text[64]{};
    GetPrivateProfileStringW(L"RCTrace", key, L"", text, 64, ini.c_str());
    return text[0] ? static_cast<float>(_wtof(text)) : fallback;
}
int ReadInt(const std::wstring& ini, const wchar_t* key, int fallback)
{
    return static_cast<int>(GetPrivateProfileIntW(L"RCTrace", key, fallback, ini.c_str()));
}
void ReadVec3(const std::wstring& ini, const wchar_t* key, float out[3])
{
    wchar_t text[128]{};
    GetPrivateProfileStringW(L"RCTrace", key, L"", text, 128, ini.c_str());
    if (!text[0])
        return;
    float v[3]{};
    if (swscanf_s(text, L"%f , %f , %f", &v[0], &v[1], &v[2]) == 3 || swscanf_s(text, L"%f %f %f", &v[0], &v[1], &v[2]) == 3)
        std::memcpy(out, v, sizeof(v));
}
} // namespace

void LogLine(const std::string& text)
{
    Log(text);
}

const Settings& LoadSettings(const std::filesystem::path& root)
{
    if (g_settings.loaded)
        return g_settings;
    const std::wstring ini = IniPath(root);
    Settings s;
    s.enabled = ReadInt(ini, L"Enabled", 1) != 0;
    s.voxels = ReadInt(ini, L"Voxels", 1) != 0;
    s.levels = static_cast<uint32_t>(std::clamp(ReadInt(ini, L"Levels", 4), 3, 4));
    const float size = ReadFloat(ini, L"VoxelSize", 0.25f);
    s.voxelSize = std::clamp(std::exp2(std::round(std::log2(std::max(size, 1.0f / 64.0f) * 64.0f))) / 64.0f,
        1.0f / 16.0f, 2.0f); // power-of-two multiple of 1/64 m
    s.replay = ReadInt(ini, L"Replay", 1) != 0;
    s.replaySpread = static_cast<uint32_t>(std::clamp(ReadInt(ini, L"ReplaySpread", 1), 1, 8));
    s.replayStride = static_cast<uint32_t>(std::clamp(ReadInt(ini, L"ReplayStride", 32), 1, 256));
    s.cascadeMask = static_cast<uint32_t>(ReadInt(ini, L"CascadeMask", 15)) & 15u;
    s.alphaCasters = std::clamp(ReadInt(ini, L"AlphaCasters", 0), 0, 2);
    s.skipSkinned = ReadInt(ini, L"SkipSkinned", 1) != 0;
    s.skipVsCbSlot = std::clamp(ReadInt(ini, L"SkipVsCbSlot", -1), -1, 3);
    s.skipVsCbMinBytes = static_cast<uint32_t>(std::max(ReadInt(ini, L"SkipVsCbMinBytes", 0), 0));
    s.casterCameraLead = std::clamp(ReadFloat(ini, L"CasterCameraLead", 0.0f), -2.0f, 2.0f);
    s.conservative = ReadInt(ini, L"Conservative", 1) != 0;
    s.inject = ReadInt(ini, L"Inject", 1) != 0;
    s.injectOccupancy = ReadInt(ini, L"InjectOccupancy", 1) != 0;
    s.injectOccMinDistance = std::clamp(ReadFloat(ini, L"InjectOccupancyMinDistance", 40.0f), 0.0f, 1000.0f);
    s.injectAlpha = std::clamp(ReadFloat(ini, L"InjectAlpha", 0.1f), 0.01f, 1.0f);
    s.updateFrames = static_cast<uint32_t>(std::clamp(ReadInt(ini, L"UpdateFrames", 32), 1, 1024));
    s.carve = ReadInt(ini, L"Carve", 1) != 0;
    s.carveMargin = std::clamp(ReadFloat(ini, L"CarveMargin", 0.05f), 0.0f, 10.0f);
    s.carveMarginScale = std::clamp(ReadFloat(ini, L"CarveMarginScale", 0.02f), 0.0f, 1.0f);
    s.resetDistance = std::max(ReadFloat(ini, L"ResetDistance", 50.0f), 1.0f);
    s.charactersPass = ReadInt(ini, L"CharactersPass", 1) != 0;
    s.hizIterations = static_cast<uint32_t>(std::clamp(ReadInt(ini, L"HiZIterations", 64), 8, 512));
    s.thicknessMin = std::clamp(ReadFloat(ini, L"ThicknessMin", 0.15f), 0.0f, 100.0f);
    s.thicknessScale = std::clamp(ReadFloat(ini, L"ThicknessScale", 0.03f), 0.0f, 10.0f);
    s.minTMin = std::clamp(ReadFloat(ini, L"MinTMin", 0.02f), 0.0f, 10.0f);
    s.backoffExtra = std::clamp(ReadFloat(ini, L"BackoffExtra", 0.0f), 0.0f, 10.0f);
    s.voxelSteps = static_cast<uint32_t>(std::clamp(ReadInt(ini, L"VoxelSteps", 96), 8, 1024));
    s.coneRatio = std::clamp(ReadFloat(ini, L"ConeRatio", 0.08f), 0.0f, 1.0f);
    s.selfSkip = std::clamp(ReadFloat(ini, L"SelfSkip", 1.5f), 0.0f, 8.0f);
    s.normalOffset = std::clamp(ReadFloat(ini, L"NormalOffset", 1.5f), 0.0f, 8.0f);
    s.shadowCone = std::clamp(ReadFloat(ini, L"ShadowCone", 0.02f), 0.0f, 1.0f);
    s.lightClearRadius = std::clamp(ReadFloat(ini, L"LightClearRadius", 0.75f), 0.0f, 10.0f);
    s.outsideIsExit = ReadInt(ini, L"OutsideIsExit", 0) != 0;
    s.verifyScreenMiss = ReadInt(ini, L"VerifyScreenMiss", 0) != 0;
    s.shadowSteps = static_cast<uint32_t>(std::clamp(ReadInt(ini, L"ShadowSteps", 48), 4, 512));
    s.maxLightsPerHit = static_cast<uint32_t>(std::clamp(ReadInt(ini, L"MaxLightsPerHit", 4), 0, 64));
    s.sun = ReadInt(ini, L"Sun", 1) != 0;
    ReadVec3(ini, L"SunColor", s.sunColor);
    s.sunIntensity = std::max(ReadFloat(ini, L"SunIntensity", 1.0f), 0.0f);
    float dir[3]{};
    ReadVec3(ini, L"SunDir", dir);
    const float dl = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    if (dl > 0.1f)
    {
        s.sunDirOverride = true;
        for (int i = 0; i < 3; ++i)
            s.sunDir[i] = dir[i] / dl;
    }
    s.pointLights = ReadInt(ini, L"PointLights", 1) != 0;
    s.unseenAlbedo = std::clamp(ReadFloat(ini, L"UnseenAlbedo", 0.35f), 0.0f, 1.0f);
    s.ambient = std::max(ReadFloat(ini, L"Ambient", 0.05f), 0.0f);
    s.exposure = std::max(ReadFloat(ini, L"Exposure", 1.0f), 0.0f);
    s.gamma = std::clamp(ReadFloat(ini, L"Gamma", 2.2f), 1.0f, 3.0f);
    ReadVec3(ini, L"SkyColor", s.sky);
    s.litShadows = ReadInt(ini, L"LitShadows", 0) != 0;
    s.excludePlayerLight = ReadInt(ini, L"ExcludePlayerLight", 1) != 0;
    s.disablePlayerLight = ReadInt(ini, L"DisablePlayerLight", 0) != 0;
    s.sunCacheSteps = static_cast<uint32_t>(std::clamp(ReadInt(ini, L"SunCacheSteps", 48), 4, 512));
    s.sunCacheCone = std::clamp(ReadFloat(ini, L"SunCacheCone", 0.06f), 0.0f, 1.0f);
    s.leadSkip = static_cast<uint32_t>(std::clamp(ReadInt(ini, L"LeadSkip", 2), 0, 8));
    s.depositUpper = ReadInt(ini, L"DepositUpper", 1) != 0;
    s.lodOverlap = std::clamp(ReadFloat(ini, L"LodOverlap", 1.0f), 0.0f, 1.0f);
    // [RC] Diagnostics lives in the probe core's dsr_rc.ini, not this module's dsr_rc_trace.ini
    s.diagnostics = GetPrivateProfileIntW(L"RC", L"Diagnostics", 0, (root / "dsr_rc.ini").wstring().c_str()) != 0;
    s.traceStats = s.diagnostics ? static_cast<uint32_t>(std::clamp(ReadInt(ini, L"TraceStats", 0), 0, 100000)) : 0u;
    s.litShadowSteps = static_cast<uint32_t>(std::clamp(ReadInt(ini, L"LitShadowSteps", 96), 4, 512));
    s.debug = std::clamp(ReadInt(ini, L"Debug", 0), 0, kDebugViews - 1);
    s.debugKey = ReadInt(ini, L"DebugKey", VK_PRIOR); // Page Up; Insert is the probe-core debug key
    s.debugLevel = static_cast<uint32_t>(std::clamp(ReadInt(ini, L"DebugLevel", 0), 0, 3));
    s.sampleEvery = static_cast<uint32_t>(std::clamp(ReadInt(ini, L"SampleEvery", 60), 1, 100000));
    s.logInterval = static_cast<uint32_t>(std::clamp(ReadInt(ini, L"LogInterval", 240), 1, 100000));
    s.loaded = true;
    g_settings = s;
    g_liveIni = ini;
    g_liveReplay = s.replay;
    g_liveSpread = s.replaySpread;
    g_liveStride = s.replayStride;
    g_liveMask = s.cascadeMask;
    g_liveBudget = static_cast<uint32_t>(std::clamp(ReadInt(ini, L"ReplayMaxPerFrame", 0), 0, 100000));
    g_effStride = s.replayStride;
    g_debugView = s.debug;
    std::ostringstream t;
    t << "configured: Enabled " << s.enabled << ", Voxels " << s.voxels << " (" << s.levels << " x 128^3, "
      << s.voxelSize << " m), Replay " << s.replay << " spread " << s.replaySpread << " stride " << s.replayStride << " mask " << s.cascadeMask
      << " max per frame " << g_liveBudget.load() << " (live)"
      << ", AlphaCasters " << s.alphaCasters << ", SkipSkinned " << s.skipSkinned << " (layout hook "
      << (g_layoutHook ? "on" : "OFF") << "), SkipVsCb " << s.skipVsCbSlot << "/" << s.skipVsCbMinBytes
      << ", Inject " << s.inject << ", Carve " << s.carve << ", UpdateFrames " << s.updateFrames << ", HiZ "
      << s.hizIterations << ", thickness " << s.thicknessMin << "+" << s.thicknessScale << "z, VoxelSteps "
      << s.voxelSteps << ", cone " << s.coneRatio << ", self skip " << s.selfSkip << " normal offset " << s.normalOffset
      << ", shadow cone " << s.shadowCone << ", light clear " << s.lightClearRadius << " m, inject occupancy beyond "
      << s.injectOccMinDistance << " m, lead skip " << s.leadSkip << ", shadow steps " << s.shadowSteps << " (sun cache "
      << s.sunCacheSteps << " cone " << s.sunCacheCone << ", debug/lit " << s.litShadowSteps << "), TraceStats "
      << s.traceStats << ", DepositUpper " << s.depositUpper << " (overlap " << s.lodOverlap << "), Sun " << s.sun << (s.sunDirOverride ? " (dir override)" : "")
      << ", PointLights " << s.pointLights << ", LitShadows " << s.litShadows << " (ExcludePlayerLight " << s.excludePlayerLight << ", DisablePlayerLight " << s.disablePlayerLight << ")" << ", Debug " << s.debug
      << " (key 0x" << std::hex << s.debugKey << std::dec << ")";
    Log(t.str());
    if (HANDLE thread = CreateThread(nullptr, 0, &HotkeyThread, nullptr, 0, nullptr))
        CloseHandle(thread);
    return g_settings;
}

const Settings& CurrentSettings()
{
    return g_settings;
}

int DebugView()
{
    return g_debugView.load();
}

LitSample LatestLitSample()
{
    std::lock_guard lock(g_litMutex);
    return g_lit;
}

bool GameLightViews(std::array<ComPtr<ID3D11ShaderResourceView>, 3>& out)
{
    std::lock_guard lock(g_litMutex);
    out = g_lightViews;
    return out[0] && out[1] && out[2];
}

bool EnsureResources(ID3D11Device* device, const Settings& s)
{
    if (g_res.occBuffer && g_res.levels == s.levels && g_res.voxelSize == s.voxelSize)
        return true;
    g_replayReady = false;
    g_device = device;
    VoxelResources r;
    rc::RawBuffer occ, rad;
    if (!rc::CreateRaw(device, s.levels * kLevelWords * 4, occ) ||
        !rc::CreateRaw(device, s.levels * kLevelVoxels * 8, rad))
    {
        Log("voxel buffer creation failed (" + std::to_string(s.levels * kLevelVoxels * 8 >> 20) + " MiB radiance)");
        return false;
    }
    r.occBuffer = occ.buffer;
    r.occSrv = occ.srv;
    r.occUav = occ.uav;
    r.radBuffer = rad.buffer;
    r.radSrv = rad.srv;
    r.radUav = rad.uav;
    D3D11_BUFFER_DESC cd{};
    cd.ByteWidth = sizeof(VoxelConstants);
    cd.Usage = D3D11_USAGE_DEFAULT;
    cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(device->CreateBuffer(&cd, nullptr, &r.constants)))
        return false;
    if (!g_gs && (FAILED(device->CreateGeometryShader(g_rcVoxelizeGS, sizeof(g_rcVoxelizeGS), nullptr, &g_gs)) ||
                  FAILED(device->CreatePixelShader(g_rcVoxelizePS, sizeof(g_rcVoxelizePS), nullptr, &g_ps))))
    {
        Log("voxelizer shader creation failed");
        return false;
    }
    // Conservative rasterization (thin walls never drop voxels) when the device exposes it; otherwise the GS dilates
    // each triangle by half a pixel diagonal (11_0 path, MaxFeatureLevel=0).
    g_raster.Reset();
    r.featureLevel = device->GetFeatureLevel();
    D3D11_FEATURE_DATA_D3D11_OPTIONS2 options2{};
    ComPtr<ID3D11Device3> device3;
    const bool conservativeCap = s.conservative && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device3))) &&
        SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &options2, sizeof(options2))) &&
        options2.ConservativeRasterizationTier >= D3D11_CONSERVATIVE_RASTERIZATION_TIER_1;
    if (conservativeCap)
    {
        D3D11_RASTERIZER_DESC2 rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = FALSE;
        rd.ConservativeRaster = D3D11_CONSERVATIVE_RASTERIZATION_MODE_ON;
        ComPtr<ID3D11RasterizerState2> state;
        if (SUCCEEDED(device3->CreateRasterizerState2(&rd, &state)))
        {
            g_raster = state;
            r.conservative = true;
        }
    }
    {
        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = FALSE;
        g_rasterThin.Reset();
        if (FAILED(device->CreateRasterizerState(&rd, &g_rasterThin)))
            return false;
        if (!g_raster)
            g_raster = g_rasterThin;
    }
    r.levels = s.levels;
    r.voxelSize = s.voxelSize;
    g_res = r;
    g_haveFrame = false;
    {
        std::lock_guard lock(g_casterMutex);
        g_contextCameras.clear();
    }
    std::ostringstream t;
    t << "voxel clipmap " << s.levels << " x 128^3, " << s.voxelSize << " m: occupancy "
      << (s.levels * kLevelWords * 4 >> 10) << " KiB, radiance " << (s.levels * kLevelVoxels * 8 >> 20) << " MiB; feature level 0x" << std::hex << r.featureLevel << std::dec
      << ", conservative raster " << (r.conservative ? "on (tier " + std::to_string(options2.ConservativeRasterizationTier) + ")" : "off (GS dilation)");
    Log(t.str());
    return true;
}

VoxelResources& Resources()
{
    return g_res;
}

FrameScroll BeginFrame(const double camAbs[3], uint64_t frame, VoxelConstants& out)
{
    const Settings& s = g_settings;
    FrameScroll result;
    double jump = 0.0;
    for (int i = 0; i < 3; ++i)
        jump = std::max(jump, std::abs(camAbs[i] - g_cam[i]));
    result.reset = !g_haveFrame || jump > s.resetDistance;
    std::array<std::array<int32_t, 3>, kMaxLevels> origin{};
    for (uint32_t level = 0; level < s.levels; ++level)
    {
        const double size = double(s.voxelSize) * double(1u << level);
        for (int i = 0; i < 3; ++i)
        {
            const double cell = std::floor(camAbs[i] / size);
            origin[level][i] = static_cast<int32_t>(std::floor(cell / kSnap) * kSnap) - int32_t(kRes / 2);
            out.origin[level][i] = origin[level][i];
            out.oldOrigin[level][i] = result.reset ? origin[level][i] : g_origin[level][i];
            out.originRel[level][i] = static_cast<float>(double(origin[level][i]) * size - camAbs[i]);
        }
        out.origin[level][3] = int32_t(kRes);
        out.oldOrigin[level][3] = int32_t(kRes);
        out.originRel[level][3] = static_cast<float>(size);
        if (!result.reset && origin[level] != g_origin[level])
            ++result.moved;
    }
    out.size[0] = s.voxelSize;
    out.size[1] = float(s.levels);
    out.size[2] = result.reset ? 1.0f : 0.0f;
    out.size[3] = g_res.conservative ? 1.0f : 0.0f;
    if (g_haveFrame)
        std::memcpy(g_camPrev, g_cam, sizeof(g_cam));
    else
        std::memcpy(g_camPrev, camAbs, sizeof(g_cam));
    std::memcpy(g_cam, camAbs, sizeof(g_cam));
    g_origin = origin;
    g_haveFrame = true;
    g_clipTick.store(GetTickCount64(), std::memory_order_relaxed);
    (void)frame;
    return result;
}

bool CurrentClipmap(ClipmapState& out)
{
    const Settings& s = g_settings;
    // The grid is only kept current while RC runs: BeginFrame within the last 500 ms (GI off from the menu freezes it).
    const uint64_t tick = g_clipTick.load(std::memory_order_relaxed);
    if (!g_haveFrame || !s.enabled || !s.voxels || !g_res.occSrv || s.levels == 0 || !tick ||
        GetTickCount64() - tick > 500)
        return false;
    out.levels = std::min<uint32_t>(s.levels, kMaxLevels);
    out.voxelSize = s.voxelSize;
    for (uint32_t l = 0; l < kMaxLevels; ++l)
        for (int i = 0; i < 3; ++i)
            out.origin[l][i] = g_origin[l][i];
    return true;
}

void PublishFrame(uint64_t frame)
{
    const Settings& s = g_settings;
    CasterCamera c{};
    for (int i = 0; i < 3; ++i)
    {
        const double cam = g_cam[i] + double(s.casterCameraLead) * (g_cam[i] - g_camPrev[i]);
        const double u = cam / double(s.voxelSize);
        const double cell = std::floor(u);
        c.cell[i] = static_cast<int32_t>(cell);
        c.frac[i] = static_cast<float>(std::clamp(u - cell, 0.0, 0.9999999));
    }
    {
        std::lock_guard lock(g_casterMutex);
        g_casterCamera = c;
    }
    {
        const uint64_t n = g_frameReplays.exchange(0);
        uint64_t m = g_maxFrameReplays.load();
        while (n > m && !g_maxFrameReplays.compare_exchange_weak(m, n)) {}
    }
    // ReplayMaxPerFrame: next frame's stride from this frame's eligible draws (rc_replay_budget.h).
    g_effStride.store(ReplayStrideFor(g_liveStride.load(), g_liveBudget.load(), g_frameSeen.exchange(0),
        g_effStride.load()), std::memory_order_relaxed);
    g_publishedFrame.store(frame, std::memory_order_relaxed);
    if (s.sampleEvery && frame % s.sampleEvery == 0)
        g_wantLit = true;
    if (g_sigOpen.load() && g_sigStartFrame == 0)
        g_sigStartFrame = frame;
    if (g_sigOpen.load() && frame >= g_sigStartFrame + 600)
    {
        g_sigOpen = false;
        std::lock_guard lock(g_sigMutex);
        std::vector<std::pair<uint64_t, Signature>> sorted;
        for (const auto& [sig, n] : g_signatures)
            sorted.push_back({ n, sig });
        std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::ostringstream t;
        t << "caster draw signatures over 600 frames (replayed cascades only; " << sorted.size() << " kinds):";
        for (size_t i = 0; i < sorted.size() && i < 24; ++i)
        {
            const Signature& g = sorted[i].second;
            t << "\n    " << sorted[i].first << " draws: VS " << g.vs << " stride " << g.stride << " VS cb bytes "
              << g.cbBytes[0] << "/" << g.cbBytes[1] << "/" << g.cbBytes[2] << "/" << g.cbBytes[3]
              << (g.ps ? " +PS (alpha-tested?)" : " no PS") << (g.skinned ? " SKINNED" : "");
        }
        g_sigReport = t.str();
        Log(g_sigReport);
    }
    if (frame % 120 == 0 && !g_liveIni.empty())
    {
        const wchar_t* ini = g_liveIni.c_str();
        const bool replay = GetPrivateProfileIntW(L"RCTrace", L"Replay", 1, ini) != 0;
        const uint32_t spread = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"RCTrace", L"ReplaySpread", 1, ini)), 1, 8);
        const uint32_t stride = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"RCTrace", L"ReplayStride", 32, ini)), 1, 256);
        const uint32_t mask = GetPrivateProfileIntW(L"RCTrace", L"CascadeMask", 15, ini) & 15u;
        const uint32_t budget = static_cast<uint32_t>(std::clamp(
            static_cast<int>(GetPrivateProfileIntW(L"RCTrace", L"ReplayMaxPerFrame", 0, ini)), 0, 100000));
        if (replay != g_liveReplay.load() || spread != g_liveSpread.load() || stride != g_liveStride.load() ||
            mask != g_liveMask.load() || budget != g_liveBudget.load())
        {
            g_liveBudget = budget;
            g_liveReplay = replay;
            g_liveSpread = spread;
            g_liveStride = stride;
            g_liveMask = mask;
            std::ostringstream t;
            t << "replay (live): Replay " << replay << " spread " << spread << " stride " << stride << " mask " << mask
              << " max per frame " << budget << (budget ? " (stride grows with the draw count)" : " (off)");
            Log(t.str());
        }
    }
    // Resources ready; the replay itself is switched by g_liveReplay (OnCaster).
    if (s.voxels)
        g_replayReady.store(true, std::memory_order_release);
}

ReplayStats TakeReplayStats()
{
    ReplayStats r;
    for (int i = 0; i < 4; ++i)
    {
        r.seen[i] = g_seen[i].exchange(0);
        r.replayed[i] = g_replayed[i].exchange(0);
    }
    r.skippedAlpha = g_skippedAlpha.exchange(0);
    r.skippedSkinned = g_skippedSkinned.exchange(0);
    r.thin = g_thin.exchange(0);
    r.layoutsSeen = g_layoutsSeen.load();
    r.layoutsSkinned = g_layoutsSkinned.load();
    r.layoutHook = g_layoutHook.load();
    r.skippedVsCb = g_skippedVsCb.exchange(0);
    r.cameraUpdates = g_cameraUpdates.exchange(0);
    r.maxPerFrame = g_maxFrameReplays.exchange(0);
    r.stride = g_effStride.load();
    return r;
}

std::string SignatureReport()
{
    std::lock_guard lock(g_sigMutex);
    return g_sigReport;
}

bool Tagging(const Settings& s)
{
    return s.litShadows || pshadow::Enabled();
}

void SetReferencedLights(const float* entries, uint32_t count, const double camAbs[3])
{
    std::lock_guard lock(g_tagMutex);
    g_referenced.clear();
    for (uint32_t i = 0; i < count && i < kLightListMax; ++i)
    {
        const float* e = entries + i * 12;
        Referenced r{};
        for (int k = 0; k < 3; ++k)
            r.abs[k] = double(e[k]) + camAbs[k];
        r.radius = e[7];
        g_referenced.push_back(r);
    }
}

std::string TagReport()
{
    std::lock_guard lock(g_tagMutex);
    std::ostringstream t;
    int used = 0;
    for (const Tagged& g : g_tags)
        used += g.used;
    t << "lit-shadow tags: " << used << " channels, referenced " << g_referenced.size() << ", buffer writes "
      << g_tagWrites << ", tags written " << g_tagged << ", player light skipped " << g_playerSkips
      << ", player light disabled " << g_playerDisabled << " (by the slot-0 rule " << g_playerSlot0Only << "; last R "
      << g_playerSample[0] << " w " << g_playerSample[1] << " p32 " << g_playerSample[2] << " cam " << g_playerSample[3]
      << " m lum " << g_playerSample[4] << " slot " << g_playerSample[5] << "), preemptions " << g_preempts
      << ", empty referenced " << g_emptyReferenced << ", drops " << g_tagDrops[0] << "/" << g_tagDrops[1] << "/"
      << g_tagDrops[2] << "/" << g_tagDrops[3] << "/" << g_tagDrops[4] << "/" << g_tagDrops[5] << "/" << g_tagDrops[6]
      << "/" << g_tagDrops[7] << ", player light AO tags " << g_playerAoTags;
    for (int c = 0; c < kTagChannels; ++c)
        if (g_tags[c].used)
            t << "; ch" << c << " slot " << g_tagInfo[c].slot << " R " << g_tagInfo[c].radius << " w " << g_tagInfo[c].w
              << " p32 " << g_tagInfo[c].p32 << " cam " << g_tagInfo[c].camDist << " m";
    g_tagWrites = g_tagged = g_playerSkips = g_emptyReferenced = g_playerDisabled = g_playerSlot0Only = g_preempts = 0;
    g_playerAoTags = 0;
    g_tagDrops = {};
    return t.str();
}

std::string PlayerAoReport()
{
    std::lock_guard lock(g_tagMutex);
    float diffuse = 0.0f, specular = 0.0f;
    ao::PlayerLightStrength(diffuse, specular);
    std::ostringstream t;
    t << "player light AO: tags " << g_playerAoTags << " (PlayerLight " << diffuse << ", PlayerLightSpec " << specular
      << "), player light disabled " << g_playerDisabled;
    g_playerAoTags = 0;
    return t.str();
}
// The bound input layout has bone indices / weights (playerlit's log split; the CreateInputLayout hook must be on).
bool IsSkinnedDraw(ID3D11DeviceContext* context)
{
    return IsSkinned(context);
}
} // namespace rcv
