#include "frametime.h"
#include "reflect.h"
#include "menu.h" // [menu] hotkeys are ignored while the menu is open
#include "reflect_internal.h"
#include "foliage.h" // [Foliage] forwarded: patched wind VS (cb5)

#include <MinHook.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <map>
#include <mutex>
#include <sstream>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace reflect
{
namespace
{
using Microsoft::WRL::ComPtr;
using Hash = std::array<uint8_t, 16>;

using CreateVertexShaderFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*,
    ID3D11VertexShader**);

// Water pixel shaders (DXBC hash = bytes 4..19), from the installed FRPG_FlverPBL_fpo_DX11 bundle on 2026-11-22
// plus the two whose original build differs. FRPG_Water_Reflect_* samples the planar reflection at t0.
struct NamedHash
{
    Hash hash;
    const char* name;
};
const NamedHash kWaterShaders[] = {
#include "reflect_water_hashes.inc"
};

LogFn g_log = nullptr;
ConstantsFn g_constants = nullptr;
CameraFn g_camera = nullptr;
bool g_recon = false;      // captures + reports
bool g_configured = false; // buffer/shader tracking (needed by the clip offset too)
UINT g_captureFrames = 2;
UINT g_firstCapture = 600;
UINT g_every = 3600;
int g_captureKey = VK_F12;

CreateVertexShaderFn g_createVertexShader = nullptr;

struct VsInfo
{
    Hash hash{};
    bool clip = false;
};
std::mutex g_vsMutex;
std::unordered_map<ID3D11VertexShader*, VsInfo> g_vs;

// Constant buffer contents as last written by the CPU. The game records on parallel deferred contexts, so the
// value that applies to a draw is the last write on THAT context (record order); the global copy is the fallback
// (a buffer written once at load on another context). Small buffers (ClipPlaneBuffer is 32 bytes) are tracked
// always; the first kLargePrefix bytes of larger ones (VS $Globals) only while capturing.
constexpr UINT kMaxSmallBuffer = 256;
constexpr UINT kLargePrefix = 1536; // VS c0-c30 and PS gFC_SAOParams (c90)
using CtxBuffer = std::pair<ID3D11DeviceContext*, ID3D11Buffer*>;
struct PairHash
{
    size_t operator()(const CtxBuffer& p) const
    {
        return std::hash<void*>()(p.first) * 31 ^ std::hash<void*>()(p.second);
    }
};
struct Mapping
{
    const void* data;
    UINT size;
    bool isSmall;
};
std::mutex g_cbMutex;
std::unordered_map<ID3D11Buffer*, std::vector<uint8_t>> g_cbGlobal;                 // isSmall only
std::unordered_map<CtxBuffer, std::vector<uint8_t>, PairHash> g_cbContext;          // isSmall, always
std::unordered_map<CtxBuffer, std::vector<uint8_t>, PairHash> g_cbContextLarge;     // prefix, while capturing
std::unordered_map<CtxBuffer, Mapping, PairHash> g_mapped;
// Entries of g_mapped per context shard (changed under g_cbMutex): OnUnmap runs for every Unmap of every thread and
// only has work when a map of its own context is pending, so it reads this before taking the lock (2026-11-23).
std::atomic<int> g_mappedCount[64];
size_t MappedShard(const ID3D11DeviceContext* context)
{
    return static_cast<size_t>(((reinterpret_cast<uintptr_t>(context) >> 4) * 0x9E3779B97F4A7C15ull) >> 58);
}

thread_local ID3D11DeviceContext* t_psContext = nullptr;
thread_local Hash t_psHash{};
thread_local bool t_psKnown = false;

std::atomic<uint32_t> g_frame{ 0 };
std::atomic<bool> g_capturing{ false };
std::atomic<uint32_t> g_captureEnd{ 0 };
std::atomic<bool> g_hotkeyRequest{ false };
uint32_t g_captureIndex = 0;

void Log(const std::string& line)
{
    if (g_log)
        g_log(line);
}

std::string HashString(const Hash& h)
{
    std::ostringstream s;
    s << std::hex << std::setfill('0');
    for (auto b : h)
        s << std::setw(2) << static_cast<int>(b);
    return s.str();
}

std::string F(float v, int precision = 3)
{
    std::ostringstream s;
    s << std::fixed << std::setprecision(precision) << v;
    return s.str();
}

const char* WaterName(const Hash& h)
{
    for (const auto& w : kWaterShaders)
        if (w.hash == h)
            return w.name;
    return nullptr;
}

bool ReadCb(ID3D11DeviceContext* context, ID3D11Buffer* buffer, void* out, size_t bytes)
{
    if (!buffer)
        return false;
    {
        std::lock_guard lock(g_cbMutex);
        for (auto* table : { &g_cbContext, &g_cbContextLarge })
        {
            const auto found = table->find({ context, buffer });
            if (found != table->end() && found->second.size() >= bytes)
            {
                std::memcpy(out, found->second.data(), bytes);
                return true;
            }
        }
        const auto found = g_cbGlobal.find(buffer);
        if (found != g_cbGlobal.end() && found->second.size() >= bytes)
        {
            std::memcpy(out, found->second.data(), bytes);
            return true;
        }
    }
    return g_constants && g_constants(buffer, out, bytes);
}

bool TextureDesc(ID3D11Resource* resource, D3D11_TEXTURE2D_DESC* desc)
{
    if (!resource)
        return false;
    D3D11_RESOURCE_DIMENSION dim{};
    resource->GetType(&dim);
    if (dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D)
        return false;
    static_cast<ID3D11Texture2D*>(resource)->GetDesc(desc);
    return true;
}

std::string DescString(const D3D11_TEXTURE2D_DESC& d)
{
    return std::to_string(d.Width) + "x" + std::to_string(d.Height) + " fmt " + std::to_string(d.Format) +
        (d.MipLevels > 1 ? " mips " + std::to_string(d.MipLevels) : "") +
        (d.SampleDesc.Count > 1 ? " msaa " + std::to_string(d.SampleDesc.Count) : "");
}

// ---------------------------------------------------------------- capture records
struct Snapshot
{
    bool have = false;
    bool haveGlobals = false;
    float vp[16]{};      // VS cb0 rows 0-3 (gVC_WorldViewClipMtx, clip_i = dot(row_i, p))
    float eye[4]{};      // gVC_CameraPos (c4)
    float world0[12]{};  // gVC_LocalWorldMtxArray[0] (c28-c30, row_major 3x4)
    bool haveClip = false;
    int32_t clipEnabled = 0;
    float clipPlane[4]{};
    D3D11_VIEWPORT viewport{};
    bool haveRaster = false;
    D3D11_CULL_MODE cull = D3D11_CULL_BACK;
    bool frontCcw = false;
    Hash ps{}, vs{};
    bool psKnown = false, vsKnown = false;
    bool havePsC90 = false;
    float psC90[4]{};          // PS cb0 c90 = gFC_SAOParams in the lit shaders (xy * SV_Position = AO uv, w = AO on)
    D3D11_TEXTURE2D_DESC t8{}; // AO texture
    bool haveT8 = false;
};

// World-space plane of a clip-space plane: dot(Pc, M p) = dot(sum_i Pc[i] * row_i, p). Normalised by |n|.
void WorldPlane(const Snapshot& s, float out[4])
{
    for (int j = 0; j < 4; ++j)
        out[j] = 0.0f;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            out[j] += s.clipPlane[i] * s.vp[i * 4 + j];
    const float len = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
    if (len > 1e-12f)
        for (int j = 0; j < 4; ++j)
            out[j] /= len;
}

void TakeSnapshot(ID3D11DeviceContext* context, Snapshot& s, const VsInfo* vs, ID3D11Buffer* clipBuffer)
{
    s.have = true;
    ComPtr<ID3D11Buffer> cb0;
    context->VSGetConstantBuffers(0, 1, &cb0);
    float globals[124]{}; // c0-c30
    if (cb0 && ReadCb(context, cb0.Get(), globals, sizeof(globals)))
    {
        s.haveGlobals = true;
        std::memcpy(s.vp, globals, sizeof(s.vp));
        std::memcpy(s.eye, globals + 16, sizeof(s.eye));
        std::memcpy(s.world0, globals + 112, sizeof(s.world0));
    }
    uint8_t bytes[32]{};
    if (clipBuffer && ReadCb(context, clipBuffer, bytes, sizeof(bytes)))
    {
        s.haveClip = true;
        std::memcpy(&s.clipEnabled, bytes, 4);
        std::memcpy(s.clipPlane, bytes + 16, 16);
    }
    UINT count = 1;
    context->RSGetViewports(&count, &s.viewport);
    ComPtr<ID3D11RasterizerState> raster;
    context->RSGetState(&raster);
    if (raster)
    {
        D3D11_RASTERIZER_DESC desc{};
        raster->GetDesc(&desc);
        s.cull = desc.CullMode;
        s.frontCcw = desc.FrontCounterClockwise != FALSE;
        s.haveRaster = true;
    }
    if (t_psContext == context && t_psKnown)
    {
        s.ps = t_psHash;
        s.psKnown = true;
    }
    ComPtr<ID3D11Buffer> psCb0;
    context->PSGetConstantBuffers(0, 1, &psCb0);
    float regs[91][4]{};
    if (psCb0 && ReadCb(context, psCb0.Get(), regs, sizeof(regs)))
    {
        std::memcpy(s.psC90, regs[90], sizeof(s.psC90));
        s.havePsC90 = true;
    }
    ComPtr<ID3D11ShaderResourceView> t8;
    context->PSGetShaderResources(8, 1, &t8);
    if (t8)
    {
        ComPtr<ID3D11Resource> r;
        t8->GetResource(&r);
        s.haveT8 = TextureDesc(r.Get(), &s.t8);
    }
    if (vs)
    {
        s.vs = vs->hash;
        s.vsKnown = true;
    }
}

std::string SnapshotString(const Snapshot& s)
{
    std::ostringstream t;
    if (s.haveGlobals)
    {
        t << "eye (" << F(s.eye[0]) << ' ' << F(s.eye[1]) << ' ' << F(s.eye[2]) << ") vp";
        for (int r = 0; r < 4; ++r)
            t << " r" << r << " (" << F(s.vp[r * 4], 5) << ' ' << F(s.vp[r * 4 + 1], 5) << ' '
              << F(s.vp[r * 4 + 2], 5) << ' ' << F(s.vp[r * 4 + 3], 5) << ')';
        t << " world0 t (" << F(s.world0[3]) << ' ' << F(s.world0[7]) << ' ' << F(s.world0[11]) << ')';
    }
    else
        t << "(VS cb0 unknown)";
    t << " viewport " << F(s.viewport.TopLeftX, 0) << ',' << F(s.viewport.TopLeftY, 0) << ' '
      << F(s.viewport.Width, 0) << 'x' << F(s.viewport.Height, 0);
    if (s.haveRaster)
        t << " cull " << (s.cull == D3D11_CULL_NONE ? "none" : s.cull == D3D11_CULL_FRONT ? "front" : "back")
          << (s.frontCcw ? " ccw" : " cw");
    if (s.psKnown)
        t << " ps " << HashString(s.ps);
    if (s.vsKnown)
        t << " vs " << HashString(s.vs);
    if (s.havePsC90)
        t << " ps c90 (" << F(s.psC90[0], 7) << ' ' << F(s.psC90[1], 7) << ' ' << F(s.psC90[2], 3) << ' '
          << F(s.psC90[3], 3) << ')';
    t << " t8 " << (s.haveT8 ? DescString(s.t8) : std::string("null"));
    if (s.haveClip)
    {
        t << " | ClipPlaneEnabled " << s.clipEnabled << " clip-space (" << F(s.clipPlane[0], 6) << ' '
          << F(s.clipPlane[1], 6) << ' ' << F(s.clipPlane[2], 6) << ' ' << F(s.clipPlane[3], 6) << ')';
        if (s.haveGlobals)
        {
            float w[4];
            WorldPlane(s, w);
            t << " world n (" << F(w[0], 4) << ' ' << F(w[1], 4) << ' ' << F(w[2], 4) << ") d " << F(w[3], 4);
            if (std::fabs(w[1]) > 0.5f)
                t << " -> plane y = " << F(-w[3] / w[1], 4) << " (VS world frame; keeps "
                  << (w[1] > 0 ? "above" : "below") << ')';
        }
    }
    return t.str();
}

struct DrawLine
{
    uint32_t index;
    Hash ps{}, vs{};
    bool psKnown, vsKnown;
    char clip; // 'E' enabled, 'D' disabled / null b2, '?' b2 contents unknown, 'N' VS without clip, 'U' unknown VS
    bool depthEnable = false, depthWrite = false;
    int depthFunc = 0;
    bool haveDepth = false;
    bool blend = false;
    float world0t[3]{};
    bool haveWorld = false;
};

struct BufferNote
{
    uint32_t draws = 0;
    UINT size = 0;
    int usage = -1;
};

struct Group
{
    uint32_t order = 0;
    D3D11_TEXTURE2D_DESC rt{}, ds{};
    bool hasRt = false, hasDs = false;
    uint32_t draws = 0, clipVs = 0, clipEnabled = 0, clipDisabled = 0, clipUnknown = 0, noClipVs = 0, unknownVs = 0;
    uint32_t cullNone = 0, cullFront = 0, cullBack = 0, frontCcw = 0;
    std::map<ID3D11Buffer*, BufferNote> clipBuffers;
    std::map<Hash, uint32_t> noClipPs, noClipVsHashes, allPs;
    std::map<ID3D11DeviceContext*, uint32_t> contexts;
    Snapshot firstClip, firstAny;
    std::vector<float> clipHeights;
    std::vector<DrawLine> lines; // first kLinesPerGroup draws
};
constexpr size_t kLinesPerGroup = 160;

struct WaterDraw
{
    uint32_t draws = 0;
    Snapshot first;
    ID3D11Resource* srv[4]{};
    D3D11_TEXTURE2D_DESC srvDesc[4]{};
    bool srvTex[4]{};
    float psRegs[8][4]{}; // PS cb0 c24-c31
    float psC90[4]{};
    bool havePs = false;
    ID3D11Resource* target = nullptr;
};

std::mutex g_captureMutex;
std::unordered_map<ID3D11Resource*, Group> g_groups;  // key: RT0 (else DSV) resource; valid only during a capture
std::map<std::string, WaterDraw> g_water;              // by shader name
std::map<std::pair<ID3D11Resource*, Hash>, uint32_t> g_t0Readers;
uint32_t g_groupOrder = 0;
uint32_t g_capturedDraws = 0;

void ResetCapture()
{
    g_groups.clear();
    g_water.clear();
    g_t0Readers.clear();
    g_groupOrder = 0;
    g_capturedDraws = 0;
}

template<typename K>
std::string TopList(const std::map<K, uint32_t>& counts, size_t limit)
{
    std::vector<std::pair<uint32_t, K>> v;
    for (const auto& [k, c] : counts)
        v.emplace_back(c, k);
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::ostringstream t;
    for (size_t i = 0; i < v.size() && i < limit; ++i)
    {
        if constexpr (std::is_same_v<K, Hash>)
        {
            t << ' ' << HashString(v[i].second);
            if (const char* w = WaterName(v[i].second))
                t << '[' << w << ']';
            t << ':' << v[i].first;
        }
        else
            t << ' ' << static_cast<const void*>(v[i].second) << ':' << v[i].first;
    }
    if (v.size() > limit)
        t << " (+" << v.size() - limit << " more)";
    return t.str();
}

std::string GroupRef(ID3D11Resource* resource)
{
    const auto found = g_groups.find(resource);
    return found == g_groups.end() ? std::string("not a captured target")
                                   : "target #" + std::to_string(found->second.order);
}

void Report()
{
    std::vector<std::pair<ID3D11Resource*, Group*>> groups;
    for (auto& [key, group] : g_groups)
        groups.emplace_back(key, &group);
    std::sort(groups.begin(), groups.end(),
        [](const auto& a, const auto& b) { return a.second->order < b.second->order; });

    std::ostringstream head;
    head << "[reflect] ===== capture " << g_captureIndex << " (frame " << g_frame.load() << ", " << g_captureFrames
         << " presents, " << g_capturedDraws << " draws, " << groups.size() << " targets)";
    float cam[3]{};
    if (g_camera && g_camera(cam))
        head << " core camera (" << F(cam[0]) << ' ' << F(cam[1]) << ' ' << F(cam[2]) << ')';
    head << " =====";
    Log(head.str());

    std::map<ID3D11Buffer*, BufferNote> clipBuffers;
    for (auto& [key, g] : groups)
        for (const auto& [b, n] : g->clipBuffers)
        {
            auto& total = clipBuffers[b];
            total.draws += n.draws;
            total.size = n.size;
            total.usage = n.usage;
        }
    for (const auto& [buffer, note] : clipBuffers)
    {
        std::ostringstream t;
        t << "[reflect] VS b2 buffer " << static_cast<const void*>(buffer) << " draws " << note.draws;
        if (buffer)
        {
            t << " size " << note.size << " usage " << note.usage;
            uint8_t bytes[32]{};
            bool known = false;
            {
                std::lock_guard lock(g_cbMutex);
                const auto found = g_cbGlobal.find(buffer);
                if (found != g_cbGlobal.end() && found->second.size() >= sizeof(bytes))
                {
                    std::memcpy(bytes, found->second.data(), sizeof(bytes));
                    known = true;
                }
            }
            if (known)
            {
                int32_t enabled = 0;
                float plane[4];
                std::memcpy(&enabled, bytes, 4);
                std::memcpy(plane, bytes + 16, 16);
                t << " last write (any context): enabled " << enabled << " plane (" << F(plane[0], 6) << ' '
                  << F(plane[1], 6) << ' ' << F(plane[2], 6) << ' ' << F(plane[3], 6) << ')';
            }
            else
                t << " contents unknown (never mapped/updated: immutable?)";
        }
        else
            t << " (null: Enabled reads 0)";
        Log(t.str());
    }

    std::map<ID3D11Resource*, bool> readByWater;
    for (const auto& [name, w] : g_water)
        for (auto* r : w.srv)
            if (r)
                readByWater[r] = true;

    for (auto& [key, g] : groups)
    {
        const bool interesting = g->clipEnabled > 0 || readByWater.count(key) > 0;
        if (g->draws < 2 && !interesting)
            continue;
        std::ostringstream t;
        t << "[reflect] target #" << g->order << ' ' << static_cast<const void*>(key) << " rt "
          << (g->hasRt ? DescString(g->rt) : std::string("none")) << " ds "
          << (g->hasDs ? DescString(g->ds) : std::string("none")) << " | draws " << g->draws << " clipVS " << g->clipVs
          << " (enabled " << g->clipEnabled << ", disabled " << g->clipDisabled << ", unknown " << g->clipUnknown
          << ") noClipVS " << g->noClipVs << " unknownVS " << g->unknownVs << " | cull none/front/back " << g->cullNone
          << '/' << g->cullFront << '/' << g->cullBack << " ccw " << g->frontCcw << " | contexts " << g->contexts.size()
          << (readByWater.count(key) ? " | READ BY WATER" : "");
        Log(t.str());
        if (g->firstClip.have)
            Log("[reflect]   first clip-enabled draw: " + SnapshotString(g->firstClip));
        if (g->firstAny.have && (interesting || !g->firstClip.have))
            Log("[reflect]   first draw: " + SnapshotString(g->firstAny));
        if (!g->clipHeights.empty())
        {
            std::ostringstream h;
            h << "[reflect]   distinct clip plane heights:";
            for (float y : g->clipHeights)
                h << ' ' << F(y, 4);
            Log(h.str());
        }
        if (g->clipEnabled || g->clipVs)
        {
            if (!g->noClipPs.empty())
                Log("[reflect]   unclippable draws, ps:" + TopList(g->noClipPs, 12));
            if (!g->noClipVsHashes.empty())
                Log("[reflect]   unclippable draws, vs:" + TopList(g->noClipVsHashes, 12));
        }
        Log("[reflect]   ps:" + TopList(g->allPs, 10));
        if (interesting)
            for (const auto& l : g->lines)
            {
                std::ostringstream d;
                d << "[reflect]   #" << g->order << " draw " << l.index << " clip " << l.clip;
                d << " ps " << (l.psKnown ? HashString(l.ps) : std::string("?"));
                if (l.psKnown)
                    if (const char* w = WaterName(l.ps))
                        d << '[' << w << ']';
                d << " vs " << (l.vsKnown ? HashString(l.vs) : std::string("?"));
                if (l.haveDepth)
                    d << " depth " << (l.depthEnable ? "on" : "off") << (l.depthWrite ? " write" : " nowrite")
                      << " func " << l.depthFunc;
                d << (l.blend ? " blend" : "");
                if (l.haveWorld)
                    d << " world0 t (" << F(l.world0t[0], 2) << ' ' << F(l.world0t[1], 2) << ' ' << F(l.world0t[2], 2)
                      << ')';
                Log(d.str());
            }
    }

    for (const auto& [name, w] : g_water)
    {
        std::ostringstream t;
        t << "[reflect] WATER " << name << " draws " << w.draws << " into " << GroupRef(w.target) << ':';
        for (int i = 0; i < 4; ++i)
        {
            t << " t" << i << '=';
            if (!w.srv[i])
                t << "null";
            else
                t << (w.srvTex[i] ? DescString(w.srvDesc[i]) : std::string("non-2D")) << " (" << GroupRef(w.srv[i])
                  << ')';
        }
        Log(t.str());
        std::ostringstream s;
        s << "[reflect]   " << SnapshotString(w.first);
        if (w.havePs)
        {
            s << " | ps c24-31.x";
            for (int i = 0; i < 8; ++i)
                s << ' ' << F(w.psRegs[i][0], 4);
            s << " c90 (" << F(w.psC90[0], 6) << ' ' << F(w.psC90[1], 6) << ')';
        }
        Log(s.str());
    }
    if (g_water.empty())
        Log("[reflect] no water pixel shader drawn in this capture");

    for (const auto& [key, count] : g_t0Readers)
    {
        const auto group = g_groups.find(key.first);
        if (group == g_groups.end() || group->second.clipEnabled == 0)
            continue;
        Log("[reflect] t0 reader of clip-enabled target #" + std::to_string(group->second.order) + ": ps " +
            HashString(key.second) + " draws " + std::to_string(count));
    }
    Log("[reflect] ===== end capture " + std::to_string(g_captureIndex) + " =====");
}

// ---------------------------------------------------------------- hooks
HRESULT STDMETHODCALLTYPE CreateVertexShaderHook(ID3D11Device* device, const void* bytecode, SIZE_T length,
    ID3D11ClassLinkage* linkage, ID3D11VertexShader** shader)
{
    const HRESULT result = g_createVertexShader(device, bytecode, length, linkage, shader);
    ft::Count(ft::Ev::VsCreate);
    if (SUCCEEDED(result) && shader && *shader && bytecode)
        foliage::OnCreateVertexShader(*shader, bytecode, length);
    if (SUCCEEDED(result) && shader && *shader && bytecode && length >= 20)
    {
        VsInfo info;
        const auto* bytes = static_cast<const uint8_t*>(bytecode);
        std::memcpy(info.hash.data(), bytes + 4, info.hash.size());
        static const char kClip[] = "SV_ClipDistance";
        info.clip = std::search(bytes, bytes + length, kClip, kClip + sizeof(kClip) - 1) != bytes + length;
        std::lock_guard lock(g_vsMutex);
        g_vs[*shader] = info;
    }
    return result;
}

DWORD WINAPI HotkeyThread(void*)
{
    bool was = false;
    for (;;)
    {
        Sleep(30);
        DWORD process = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &process);
        const bool focused = process == GetCurrentProcessId() && !menu::IsOpen();
        const bool now = focused && (GetAsyncKeyState(VK_SHIFT) & 0x8000) && (GetAsyncKeyState(g_captureKey) & 0x8000);
        if (now && !was)
            g_hotkeyRequest = true;
        was = now;
    }
}

bool SmallConstantBuffer(ID3D11Resource* resource, ID3D11Buffer** buffer, D3D11_BUFFER_DESC* desc)
{
    D3D11_RESOURCE_DIMENSION dim{};
    resource->GetType(&dim);
    if (dim != D3D11_RESOURCE_DIMENSION_BUFFER)
        return false;
    *buffer = static_cast<ID3D11Buffer*>(resource);
    (*buffer)->GetDesc(desc);
    return (desc->BindFlags & D3D11_BIND_CONSTANT_BUFFER) != 0;
}
}

bool ReadContextCb(ID3D11DeviceContext* context, ID3D11Buffer* buffer, void* out, size_t bytes)
{
    if (!buffer)
        return false;
    std::lock_guard lock(g_cbMutex);
    for (auto* table : { &g_cbContext, &g_cbContextLarge })
    {
        const auto found = table->find({ context, buffer });
        if (found != table->end() && found->second.size() >= bytes)
        {
            std::memcpy(out, found->second.data(), bytes);
            return true;
        }
    }
    return false;
}

bool ReadSmallCb(ID3D11DeviceContext* context, ID3D11Buffer* buffer, void* out, size_t bytes, bool* fromContext)
{
    if (!buffer)
        return false;
    std::lock_guard lock(g_cbMutex);
    const auto mine = g_cbContext.find({ context, buffer });
    if (mine != g_cbContext.end() && mine->second.size() >= bytes)
    {
        std::memcpy(out, mine->second.data(), bytes);
        *fromContext = true;
        return true;
    }
    const auto any = g_cbGlobal.find(buffer);
    if (any != g_cbGlobal.end() && any->second.size() >= bytes)
    {
        std::memcpy(out, any->second.data(), bytes);
        *fromContext = false;
        return true;
    }
    return false;
}

void DropContextLarge(ID3D11DeviceContext* context)
{
    std::lock_guard lock(g_cbMutex);
    for (auto it = g_cbContextLarge.begin(); it != g_cbContextLarge.end();)
        it = it->first.first == context ? g_cbContextLarge.erase(it) : std::next(it);
}

bool VertexShaderClips(ID3D11VertexShader* shader)
{
    std::lock_guard lock(g_vsMutex);
    const auto found = g_vs.find(shader);
    return found != g_vs.end() && found->second.clip;
}

bool CameraPosition(float out[3])
{
    return g_camera && g_camera(out);
}

void Configure(const std::filesystem::path& root, LogFn log, ConstantsFn constants, CameraFn camera)
{
    const std::wstring ini = (root / L"dsr_reflect.ini").wstring();
    ConfigureScale(root, log);
    ConfigureClip(ini.c_str(), log);
    g_log = log;
    g_constants = constants;
    g_camera = camera;
    g_captureFrames = std::clamp<UINT>(GetPrivateProfileIntW(L"Reflect", L"CaptureFrames", 2, ini.c_str()), 1, 30);
    g_firstCapture = GetPrivateProfileIntW(L"Reflect", L"FirstCapture", 600, ini.c_str());
    g_every = GetPrivateProfileIntW(L"Reflect", L"Every", 3600, ini.c_str());
    g_captureKey = static_cast<int>(GetPrivateProfileIntW(L"Reflect", L"CaptureKey", VK_F12, ini.c_str()));
    g_recon = GetPrivateProfileIntW(L"Reflect", L"Recon", 0, ini.c_str()) != 0;
    g_configured = true;
    Log("[reflect] recon " + std::string(g_recon ? "on" : "off") + ": capture " + std::to_string(g_captureFrames) +
        " presents at frame " + std::to_string(g_firstCapture) + ", every " + std::to_string(g_every) +
        ", Shift+vk " + std::to_string(g_captureKey) + ", " + std::to_string(std::size(kWaterShaders)) +
        " water shader hashes");
    if (g_recon)
        if (HANDLE thread = CreateThread(nullptr, 0, &HotkeyThread, nullptr, 0, nullptr))
            CloseHandle(thread);
}

bool HookDevice(ID3D11Device* device)
{
    if (!g_configured || !device)
        return false;
    if (g_createVertexShader)
        return true;
    void** vtable = *reinterpret_cast<void***>(device);
    if (MH_CreateHook(vtable[12], reinterpret_cast<void*>(&CreateVertexShaderHook),
            reinterpret_cast<void**>(&g_createVertexShader)) != MH_OK ||
        MH_EnableHook(vtable[12]) != MH_OK)
    {
        Log("[reflect] CreateVertexShader hook FAILED");
        return false;
    }
    Log("[reflect] CreateVertexShader hooked");
    return true;
}

void OnPSSetShader(ID3D11DeviceContext* context, const Hash* hash)
{
    t_psContext = context;
    t_psKnown = hash != nullptr;
    if (hash)
        t_psHash = *hash;
}

void OnMap(ID3D11DeviceContext* context, ID3D11Resource* resource, D3D11_MAP type, const D3D11_MAPPED_SUBRESOURCE* mapped)
{
    if (!g_configured || !resource || !mapped || !mapped->pData ||
        (type != D3D11_MAP_WRITE_DISCARD && type != D3D11_MAP_WRITE_NO_OVERWRITE && type != D3D11_MAP_WRITE))
        return;
    ID3D11Buffer* buffer = nullptr;
    D3D11_BUFFER_DESC desc{};
    if (!SmallConstantBuffer(resource, &buffer, &desc))
        return;
    const bool isSmall = desc.ByteWidth <= kMaxSmallBuffer;
    if (!isSmall && !g_capturing.load(std::memory_order_relaxed) && !ReflectionBound(context))
        return;
    std::lock_guard lock(g_cbMutex);
    const auto inserted = g_mapped.insert_or_assign(CtxBuffer{ context, buffer },
        Mapping{ mapped->pData, isSmall ? desc.ByteWidth : std::min(desc.ByteWidth, kLargePrefix), isSmall });
    if (inserted.second)
        g_mappedCount[MappedShard(context)].fetch_add(1, std::memory_order_relaxed);
}

void OnUnmap(ID3D11DeviceContext* context, ID3D11Resource* resource)
{
    if (!g_configured || !resource)
        return;
    if (g_mappedCount[MappedShard(context)].load(std::memory_order_relaxed) == 0)
        return; // no map of this context is pending
    std::lock_guard lock(g_cbMutex);
    if (g_mapped.empty())
        return;
    const CtxBuffer key{ context, static_cast<ID3D11Buffer*>(resource) };
    const auto found = g_mapped.find(key);
    if (found == g_mapped.end())
        return;
    const Mapping m = found->second;
    g_mapped.erase(found);
    g_mappedCount[MappedShard(context)].fetch_sub(1, std::memory_order_relaxed);
    const auto* src = static_cast<const uint8_t*>(m.data);
    if (m.isSmall)
    {
        g_cbGlobal[key.second].assign(src, src + m.size);
        g_cbContext[key].assign(src, src + m.size);
    }
    else
        g_cbContextLarge[key].assign(src, src + m.size);
}

void OnUpdateSubresource(ID3D11DeviceContext* context, ID3D11Resource* resource, const D3D11_BOX* box, const void* data)
{
    if (!g_configured || !resource || !data)
        return;
    ID3D11Buffer* buffer = nullptr;
    D3D11_BUFFER_DESC desc{};
    if (!SmallConstantBuffer(resource, &buffer, &desc))
        return;
    const bool isSmall = desc.ByteWidth <= kMaxSmallBuffer;
    if (!isSmall && !g_capturing.load(std::memory_order_relaxed) && !ReflectionBound(context))
        return;
    const UINT size = isSmall ? desc.ByteWidth : std::min(desc.ByteWidth, kLargePrefix);
    const UINT left = box ? box->left : 0;
    const UINT right = std::min(box ? box->right : desc.ByteWidth, size);
    if (left >= right)
        return;
    const auto* src = static_cast<const uint8_t*>(data);
    std::lock_guard lock(g_cbMutex);
    auto write = [&](std::vector<uint8_t>& bytes) {
        bytes.resize(size);
        std::memcpy(bytes.data() + left, src, right - left);
    };
    if (isSmall)
    {
        write(g_cbGlobal[buffer]);
        write(g_cbContext[{ context, buffer }]);
    }
    else
        write(g_cbContextLarge[{ context, buffer }]);
}

void OnDraw(ID3D11DeviceContext* context)
{
    if (!g_capturing.load(std::memory_order_relaxed))
        return;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11DepthStencilView> dsv;
    context->OMGetRenderTargets(1, &rtv, &dsv);
    ComPtr<ID3D11Resource> rt, ds;
    if (rtv)
        rtv->GetResource(&rt);
    if (dsv)
        dsv->GetResource(&ds);
    ID3D11Resource* key = rt ? rt.Get() : ds.Get();
    if (!key)
        return;
    ComPtr<ID3D11VertexShader> vs;
    context->VSGetShader(&vs, nullptr, nullptr);
    VsInfo vsInfo;
    bool vsKnown = false;
    if (vs)
    {
        std::lock_guard lock(g_vsMutex);
        const auto found = g_vs.find(vs.Get());
        if (found != g_vs.end())
        {
            vsInfo = found->second;
            vsKnown = true;
        }
    }
    const bool psKnown = t_psContext == context && t_psKnown;
    const Hash psHash = psKnown ? t_psHash : Hash{};
    const char* water = psKnown ? WaterName(psHash) : nullptr;

    ComPtr<ID3D11Buffer> clipBuffer;
    D3D11_BUFFER_DESC clipDesc{};
    char clip = vsKnown ? (vsInfo.clip ? 'D' : 'N') : 'U';
    int32_t enabled = 0;
    Snapshot clipSnap;
    if (vsKnown && vsInfo.clip)
    {
        context->VSGetConstantBuffers(2, 1, &clipBuffer);
        uint8_t bytes[32]{};
        if (clipBuffer)
        {
            clipBuffer->GetDesc(&clipDesc);
            if (!ReadCb(context, clipBuffer.Get(), bytes, sizeof(bytes)))
                clip = '?';
            else
            {
                std::memcpy(&enabled, bytes, 4);
                if (enabled == 1)
                    clip = 'E';
            }
        }
    }
    if (clip == 'E')
        TakeSnapshot(context, clipSnap, &vsInfo, clipBuffer.Get());

    DrawLine line{};
    line.psKnown = psKnown;
    line.ps = psHash;
    line.vsKnown = vsKnown;
    line.vs = vsInfo.hash;
    line.clip = clip;
    {
        ComPtr<ID3D11DepthStencilState> depth;
        UINT ref = 0;
        context->OMGetDepthStencilState(&depth, &ref);
        D3D11_DEPTH_STENCIL_DESC desc{ TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_LESS };
        if (depth)
            depth->GetDesc(&desc);
        line.haveDepth = true;
        line.depthEnable = desc.DepthEnable != FALSE;
        line.depthWrite = desc.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL;
        line.depthFunc = desc.DepthFunc;
        ComPtr<ID3D11BlendState> blend;
        float factor[4];
        UINT mask = 0;
        context->OMGetBlendState(&blend, factor, &mask);
        if (blend)
        {
            D3D11_BLEND_DESC b{};
            blend->GetDesc(&b);
            line.blend = b.RenderTarget[0].BlendEnable != FALSE;
        }
    }

    std::lock_guard lock(g_captureMutex);
    ++g_capturedDraws;
    auto [it, inserted] = g_groups.try_emplace(key);
    Group& g = it->second;
    if (inserted)
    {
        g.order = g_groupOrder++;
        g.hasRt = TextureDesc(rt.Get(), &g.rt);
        g.hasDs = TextureDesc(ds.Get(), &g.ds);
    }
    line.index = g.draws++;
    ++g.contexts[context];
    if (psKnown)
        ++g.allPs[psHash];
    switch (clip)
    {
    case 'U': ++g.unknownVs; break;
    case 'N':
        ++g.noClipVs;
        ++g.noClipVsHashes[vsInfo.hash];
        if (psKnown)
            ++g.noClipPs[psHash];
        break;
    default:
    {
        ++g.clipVs;
        auto& note = g.clipBuffers[clipBuffer.Get()];
        ++note.draws;
        note.size = clipDesc.ByteWidth;
        note.usage = clipBuffer ? static_cast<int>(clipDesc.Usage) : -1;
        if (clip == '?')
            ++g.clipUnknown;
        else if (clip == 'D')
            ++g.clipDisabled;
        else
        {
            ++g.clipEnabled;
            if (!g.firstClip.have)
                g.firstClip = clipSnap;
            if (clipSnap.haveGlobals)
            {
                float w[4];
                WorldPlane(clipSnap, w);
                if (std::fabs(w[1]) > 0.5f && g.clipHeights.size() < 16)
                {
                    const float y = -w[3] / w[1];
                    if (std::none_of(g.clipHeights.begin(), g.clipHeights.end(),
                            [&](float h) { return std::fabs(h - y) < 0.01f; }))
                        g.clipHeights.push_back(y);
                }
            }
        }
    }
    }
    if (!g.firstAny.have)
        TakeSnapshot(context, g.firstAny, vsKnown ? &vsInfo : nullptr, clipBuffer.Get());
    {
        ComPtr<ID3D11RasterizerState> raster;
        context->RSGetState(&raster);
        D3D11_RASTERIZER_DESC desc{};
        desc.CullMode = D3D11_CULL_BACK;
        if (raster)
            raster->GetDesc(&desc);
        (desc.CullMode == D3D11_CULL_NONE ? g.cullNone : desc.CullMode == D3D11_CULL_FRONT ? g.cullFront : g.cullBack)++;
        g.frontCcw += desc.FrontCounterClockwise ? 1 : 0;
    }
    if (g.lines.size() < kLinesPerGroup)
    {
        // world0 translation of this draw (only cheap when the per-context prefix is there).
        ComPtr<ID3D11Buffer> cb0;
        context->VSGetConstantBuffers(0, 1, &cb0);
        float globals[124]{};
        if (cb0 && ReadCb(context, cb0.Get(), globals, sizeof(globals)))
        {
            line.haveWorld = true;
            line.world0t[0] = globals[112 + 3];
            line.world0t[1] = globals[112 + 7];
            line.world0t[2] = globals[112 + 11];
        }
        g.lines.push_back(line);
    }

    ComPtr<ID3D11ShaderResourceView> views[4];
    context->PSGetShaderResources(0, 4, views[0].GetAddressOf());
    ComPtr<ID3D11Resource> t0;
    if (views[0])
        views[0]->GetResource(&t0);
    if (t0 && psKnown)
        ++g_t0Readers[{ t0.Get(), psHash }];

    if (water)
    {
        auto& w = g_water[water];
        if (w.draws++ == 0)
        {
            w.target = key;
            TakeSnapshot(context, w.first, vsKnown ? &vsInfo : nullptr, clipBuffer.Get());
            for (int i = 0; i < 4; ++i)
                if (views[i])
                {
                    ComPtr<ID3D11Resource> r;
                    views[i]->GetResource(&r);
                    w.srv[i] = r.Get();
                    w.srvTex[i] = TextureDesc(r.Get(), &w.srvDesc[i]);
                }
            ComPtr<ID3D11Buffer> psCb0;
            context->PSGetConstantBuffers(0, 1, &psCb0);
            float regs[91][4]{};
            if (psCb0 && ReadCb(context, psCb0.Get(), regs, sizeof(regs)))
            {
                std::memcpy(w.psRegs, regs[24], sizeof(w.psRegs));
                std::memcpy(w.psC90, regs[90], sizeof(w.psC90));
                w.havePs = true;
            }
        }
    }
}

void OnPresent()
{
    const uint32_t frame = ++g_frame;
    if (frame % 120 == 0)
        ReloadScale();
    OnPresentClip();
    if (!g_recon)
        return;
    if (g_capturing.load())
    {
        if (frame >= g_captureEnd.load())
        {
            g_capturing = false;
            std::lock_guard lock(g_captureMutex);
            Report();
            ResetCapture();
        }
        return;
    }
    const bool scheduled =
        frame == g_firstCapture || (g_every && frame > g_firstCapture && (frame - g_firstCapture) % g_every == 0);
    const bool hotkey = g_hotkeyRequest.exchange(false);
    if (scheduled || hotkey)
    {
        {
            std::lock_guard lock(g_captureMutex);
            ResetCapture();
        }
        ++g_captureIndex;
        g_captureEnd = frame + g_captureFrames;
        g_capturing = true;
        Log("[reflect] capturing " + std::to_string(g_captureFrames) + " presents (capture " +
            std::to_string(g_captureIndex) + (hotkey ? ", Shift+key)" : ", scheduled)"));
    }
}
}
