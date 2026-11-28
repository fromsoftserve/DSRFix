// Volumetrics: recon probe (capture of the sun's shadow constants, log), hotkey / ini, and the entry point of the
// fog and the GATE-0 view (src/vol_fog.cpp). See docs/vol-contract.md and docs/vol-fog.md.
#include "vol.h"
#include "menu.h" // [menu] hotkeys are ignored while the menu is open
#include "vol_fog.h"
#include "vol_shader_table.h"
#include "shadow_scale.h"

#include <DirectXMath.h>
#include <wrl/client.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <mutex>
#include <shared_mutex>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace vol
{
namespace
{
using Microsoft::WRL::ComPtr;

// ------------------------------------------------------------------------------------------------ settings
struct Settings
{
    bool enabled = true;
    int debug = 0;
    int debugKey = VK_DELETE;
    int burstFrames = 6;
    int periodFrames = 1800;
    float jumpMeters = 40.0f;
    int loadGapFrames = 20;
};

// Debug: 0 off, 1..3 GATE-0 (red shadow, visibility, cascades), 4 fog only, 5 transmittance, 6 sun visibility in
// the volume (docs/vol-fog.md section 10).
constexpr int kDebugModes = 7;

std::filesystem::path g_ini;
LogFn g_log = nullptr;
ConstantsFn g_constants = nullptr;
Settings g_s;
std::atomic_bool g_enabled = false;
std::atomic_int g_debug = 0;
FILETIME g_iniTime{};

void Log(const std::string& text)
{
    if (g_log)
        g_log("[vol] " + text);
}

int IniInt(const wchar_t* key, int fallback)
{
    return static_cast<int>(GetPrivateProfileIntW(L"Vol", key, fallback, g_ini.c_str()));
}

float IniFloat(const wchar_t* key, float fallback)
{
    wchar_t buf[64]{};
    GetPrivateProfileStringW(L"Vol", key, L"", buf, 64, g_ini.c_str());
    if (!buf[0])
        return fallback;
    wchar_t* end = nullptr;
    const float v = std::wcstof(buf, &end);
    return end != buf && std::isfinite(v) ? v : fallback;
}

bool IniChanged()
{
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(g_ini.c_str(), GetFileExInfoStandard, &a))
        return false;
    if (CompareFileTime(&a.ftLastWriteTime, &g_iniTime) == 0)
        return false;
    g_iniTime = a.ftLastWriteTime;
    return true;
}

void LoadSettings(const char* why)
{
    Settings s;
    s.enabled = IniInt(L"Enabled", 1) != 0;
    s.debug = std::clamp(IniInt(L"Debug", 0), 0, kDebugModes - 1);
    s.debugKey = IniInt(L"DebugKey", VK_DELETE);
    s.burstFrames = std::clamp(IniInt(L"BurstFrames", 6), 1, 64);
    s.periodFrames = std::max(0, IniInt(L"PeriodFrames", 1800));
    s.jumpMeters = std::max(1.0f, IniFloat(L"JumpMeters", 40.0f));
    s.loadGapFrames = std::clamp(IniInt(L"LoadGapFrames", 20), 2, 1000);
    g_s = s;
    g_enabled = s.enabled;
    g_debug = s.debug;
    std::ostringstream t;
    t << why << ": Enabled " << s.enabled << ", Debug " << s.debug << ", DebugKey 0x" << std::hex << s.debugKey
      << std::dec << ", BurstFrames " << s.burstFrames << ", PeriodFrames " << s.periodFrames << ", JumpMeters "
      << s.jumpMeters << ", LoadGapFrames " << s.loadGapFrames << " (fog and Debug views need effects on)";
    Log(t.str());
    fog::LoadSettings(g_ini);
}

// ------------------------------------------------------------------------------------------------ shaders
enum Kind : uint8_t { kOther, kLit, kTaa, kLightShaft, kFilter, kSfx };
enum Sem : int { sDir, sParam, sColor, sSplits, sMtx, sClamp, sVc, sFogCol, sLsSun, sLsDir, sDirVec, sDirCol,
    sDirCount, sPow, sTone, sCount };
// Variable names in the two lit $Globals layouts (docs/vol-contract.md §2). Family A: named gFC_*; family B:
// generic DL_FREG_nnn names (fixed offsets). DirLightVec/Col keep their names in both.
const char* const kNamesA[sCount] = { "gFC_ShadowLightDir", "gFC_ShadowMapParam", "gFC_ShadowColor",
    "gFC_ShadowStartDist", "gFC_ShadowMapMtxArray", "gFC_ShadowMapClamp", "gFC_WorldViewClipMtx", "gFC_FogCol",
    "gFC_LsSunColor", "gFC_LsLightDir", "gFC_DirLightVec", "gFC_DirLightCol", nullptr, "gFC_DebugPointLightParams",
    "gFC_ToneCorrectParams" };
const char* const kNamesB[sCount] = { "DL_FREG_175", "DL_FREG_121", "DL_FREG_122", "DL_FREG_123", "DL_FREG_140A",
    "DL_FREG_157A", "DL_FREG_165", "DL_FREG_103", "DL_FREG_110", "DL_FREG_111", "gFC_DirLightVec", "gFC_DirLightCol",
    "DL_FREG_198", "DL_FREG_186", nullptr };
const char* const kSemNames[sCount] = { "dir", "param", "color", "splits", "mtx", "clamp", "vc", "fogCol", "lsSun",
    "lsDir", "dirVec", "dirCol", "dirCount", "pow", "tone" };

struct ShaderInfo
{
    Kind kind = kOther;
    char family = 0;     // 'A', 'B' for lit forward FLVER programs
    int off[sCount];     // byte offset in $Globals, -1 absent
    bool used[sCount];
    bool t7 = false;     // binds a texture at t7 (shadow map)
    bool cascaded = false;
    bool legacyCsd = false;
    uint32_t cbBytes = 0;
    const char* name = nullptr;
};

std::shared_mutex g_shaderMutex;
std::unordered_map<ID3D11PixelShader*, ShaderInfo> g_shaders;
std::atomic_uint32_t g_classified[6]{};
std::atomic_uint32_t g_famA = 0, g_famB = 0, g_famCascA = 0, g_famCascB = 0, g_offsetMismatch = 0;

uint32_t U32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }

// Minimal DXBC RDEF reader: $Globals variables (name, offset, used flag) and texture bind points.
void Reflect(const uint8_t* blob, size_t size, ShaderInfo& info)
{
    for (int i = 0; i < sCount; ++i) { info.off[i] = -1; info.used[i] = false; }
    if (size < 32 || std::memcmp(blob, "DXBC", 4) != 0)
        return;
    const uint32_t chunks = U32(blob + 28);
    const uint8_t* rdef = nullptr;
    size_t rsize = 0;
    for (uint32_t c = 0; c < chunks && 32 + 4 * c + 4 <= size; ++c)
    {
        const uint32_t o = U32(blob + 32 + 4 * c);
        if (o + 8 > size)
            return;
        if (std::memcmp(blob + o, "RDEF", 4) == 0)
        {
            rsize = U32(blob + o + 4);
            rdef = blob + o + 8;
            if (o + 8 + rsize > size)
                return;
        }
    }
    if (!rdef || rsize < 28)
        return;
    auto str = [&](uint32_t off) -> const char* {
        if (off >= rsize) return "";
        const void* end = std::memchr(rdef + off, 0, rsize - off);
        return end ? reinterpret_cast<const char*>(rdef + off) : "";
    };
    const uint32_t cbCount = U32(rdef), cbOff = U32(rdef + 4), bindCount = U32(rdef + 8), bindOff = U32(rdef + 12);
    for (uint32_t b = 0; b < bindCount && bindOff + 32 * (b + 1) <= rsize; ++b)
    {
        const uint8_t* d = rdef + bindOff + 32 * b;
        if (U32(d + 4) == 2 /*D3D_SIT_TEXTURE*/ && U32(d + 20) == 7)
            info.t7 = true;
    }
    std::unordered_map<std::string, std::pair<int, bool>> vars;
    for (uint32_t c = 0; c < cbCount && cbOff + 24 * (c + 1) <= rsize; ++c)
    {
        const uint8_t* d = rdef + cbOff + 24 * c;
        if (std::strcmp(str(U32(d)), "$Globals") != 0)
            continue;
        const uint32_t varCount = U32(d + 4), varOff = U32(d + 8);
        info.cbBytes = U32(d + 12);
        // SM5 (RD11) variable descriptors are 40 bytes: name, offset, size, flags (2 = used), type, default,
        // texture start/size, sampler start/size.
        for (uint32_t v = 0; v < varCount && varOff + 40 * (v + 1) <= rsize; ++v)
        {
            const uint8_t* e = rdef + varOff + 40 * v;
            vars[str(U32(e))] = { static_cast<int>(U32(e + 4)), (U32(e + 12) & 2) != 0 };
        }
    }
    const bool a = vars.contains("gFC_ShadowLightDir") || vars.contains("gFC_FogCol");
    const bool b = !a && (vars.contains("DL_FREG_175") || vars.contains("DL_FREG_103") || vars.contains("DL_FREG_140A"));
    if (!a && !b)
        return;
    info.kind = kLit;
    info.family = a ? 'A' : 'B';
    const char* const* names = a ? kNamesA : kNamesB;
    for (int i = 0; i < sCount; ++i)
    {
        if (!names[i])
            continue;
        const auto f = vars.find(names[i]);
        if (f == vars.end())
            continue;
        info.off[i] = f->second.first;
        info.used[i] = f->second.second;
    }
    // Expected offsets (static analysis); a mismatch is counted and logged, the reflected offset still wins.
    if ((a && info.off[sDir] >= 0 && info.off[sDir] != 73 * 16) || (b && info.off[sDir] >= 0 && info.off[sDir] != 175 * 16))
        ++g_offsetMismatch;
    info.cascaded = info.used[sMtx] && info.used[sSplits] && info.used[sClamp] && info.t7;
    // Legacy family-B HemDir3 programs: the same registers declared as DL_FREG_140/144/148/152 (unrolled select)
    // and an RGB-packed depth read of t7 (no comparison sampler). Counted, never captured.
    const auto legacy = vars.find("DL_FREG_140");
    info.legacyCsd = b && !info.cascaded && legacy != vars.end() && legacy->second.second && info.used[sSplits] && info.t7;
}

// ------------------------------------------------------------------------------------------------ captures
struct Vec4Set
{
    struct E { std::array<float, 4> v; uint32_t n; };
    std::vector<E> e;
    uint32_t overflow = 0;
    void Add(const float* v, uint32_t n = 1, float tol = 2e-3f)
    {
        for (auto& x : e)
        {
            bool same = true;
            for (int i = 0; i < 4 && same; ++i)
                same = std::fabs(x.v[i] - v[i]) <= tol * std::max(1.0f, std::fabs(v[i]));
            if (same) { x.n += n; return; }
        }
        if (e.size() < 6) e.push_back({ { v[0], v[1], v[2], v[3] }, n });
        else overflow += n;
    }
    void Merge(const Vec4Set& o) { for (auto& x : o.e) Add(x.v.data(), x.n); overflow += o.overflow; }
    std::string Str(int comps = 4) const
    {
        if (e.empty()) return "{}";
        std::ostringstream t;
        t << std::setprecision(4) << '{';
        for (size_t i = 0; i < e.size(); ++i)
        {
            t << (i ? "; " : "") << '(';
            for (int c = 0; c < comps; ++c) t << (c ? "," : "") << e[i].v[c];
            t << ")x" << e[i].n;
        }
        if (overflow) t << "; +" << overflow << " more";
        t << '}';
        return t.str();
    }
};

struct Capture
{
    bool valid = false;
    bool vcUsed = false;  // the program itself reads the view-clip rows (else they are only the buffer's bytes)
    char family = 0;
    int off[sCount]{};
    std::vector<float> cb;  // $Globals prefix as floats
    float vs[20]{};         // VS cb0[0..4]: view-clip rows of the draw's world space + gVC_CameraPos
    bool vsValid = false;
    ComPtr<ID3D11ShaderResourceView> t7;
    ComPtr<ID3D11SamplerState> s7;
    uint64_t recordSerial = 0;
    const float* At(int sem, int add = 0) const
    {
        const int o = off[sem];
        if (o < 0) return nullptr;
        const size_t idx = static_cast<size_t>(o / 4 + add * 4);
        return idx + 4 <= cb.size() ? cb.data() + idx : nullptr;
    }
    // View-clip row r of the receiver's world space: the PS's own rows when the program reads them, else the VS's.
    const float* Vc(int r) const
    {
        if (vcUsed) return At(sVc, r);
        return vsValid ? vs + r * 4 : At(sVc, r);
    }
    const char* VcSource() const { return vcUsed ? "PS" : vsValid ? "VS" : "PS-unread"; }
};

struct TexUse { ComPtr<ID3D11Resource> res; uint32_t csd = 0, sdw = 0; };

struct Detail
{
    uint32_t draws = 0, litA = 0, litB = 0, csd = 0, csdLegacy = 0, sdw = 0, noShadow = 0, blendedLit = 0, blendedOther = 0;
    uint32_t sfx = 0, lightShaft = 0, filter = 0, shadowAtlas = 0, shadowSmall = 0, shadowOther = 0, snapFail = 0;
    int firstLit = -1, lastShadowAtlas = -1;
    Vec4Set dirA, dirB, lsDir, lsSun, fog, dirVec, shadowColor, shadowParam, splits, vsFog, vsCam, mtxZ, pow, tone;
    std::vector<TexUse> t7;
    std::string samplerDesc;
    void Merge(const Detail& o)
    {
        draws += o.draws; litA += o.litA; litB += o.litB; csd += o.csd; csdLegacy += o.csdLegacy; sdw += o.sdw;
        noShadow += o.noShadow;
        blendedLit += o.blendedLit; blendedOther += o.blendedOther; sfx += o.sfx; lightShaft += o.lightShaft;
        filter += o.filter; shadowAtlas += o.shadowAtlas; shadowSmall += o.shadowSmall; shadowOther += o.shadowOther;
        snapFail += o.snapFail;
        dirA.Merge(o.dirA); dirB.Merge(o.dirB); lsDir.Merge(o.lsDir); lsSun.Merge(o.lsSun); fog.Merge(o.fog);
        dirVec.Merge(o.dirVec); shadowColor.Merge(o.shadowColor); shadowParam.Merge(o.shadowParam);
        splits.Merge(o.splits); vsFog.Merge(o.vsFog); vsCam.Merge(o.vsCam); mtxZ.Merge(o.mtxZ); pow.Merge(o.pow);
        tone.Merge(o.tone);
        for (auto& u : o.t7)
        {
            auto f = std::find_if(t7.begin(), t7.end(), [&](const TexUse& x) { return x.res == u.res; });
            if (f == t7.end()) t7.push_back(u);
            else { f->csd += u.csd; f->sdw += u.sdw; }
        }
        if (samplerDesc.empty()) samplerDesc = o.samplerDesc;
    }
};

struct Segment
{
    bool started = false, detail = false, taa = false;
    uint32_t lit = 0;     // lit draws (always counted)
    uint32_t scDraws = 0, scW = 0;  // cascaded draws with a readable ShadowColor; of those with .w > 0.01
    float scRgbMax = 0.0f;          // max over them of max(ShadowColor.rgb)
    Capture cap;          // first cascaded lit draw (always)
    Detail det;           // only when detail
};

struct Recording { Segment cur, pre; bool sealed = false; };
struct ListData { Segment pre, post; bool sealed = false; };

std::mutex g_mutex;
thread_local bool t_inVol = false;  // our own GATE-0 draw goes through the game's draw hook: ignore it
std::unordered_map<ID3D11DeviceContext*, Recording> g_rec;
// OnDraw has nothing to record for most draws (shadow casters, depth pre-pass, post passes): once a context's current
// segment is started and is not a detail segment, such a draw changes nothing. Each thread remembers that for its
// context; g_segmentEpoch (bumped under g_mutex whenever any segment is reset or erased) invalidates it. Before
// 2026-11-22 every draw of every recording thread took g_mutex here.
std::atomic<uint32_t> g_segmentEpoch = 1;
struct IdleMemo { ID3D11DeviceContext* context = nullptr; uint32_t epoch = 0; };
thread_local IdleMemo t_idle;
std::unordered_map<ID3D11CommandList*, ListData> g_lists;
std::atomic_bool g_detail = false;
std::atomic<uint64_t> g_recordSerial = 0;
ID3D11Resource* g_atlas = nullptr;  // largest shadow DSV seen (not owned; identity only)

bool BlendEnabled(ID3D11DeviceContext* context)
{
    ComPtr<ID3D11BlendState> bs;
    float factor[4];
    UINT mask = 0;
    context->OMGetBlendState(&bs, factor, &mask);
    if (!bs) return false;
    D3D11_BLEND_DESC d{};
    bs->GetDesc(&d);
    return d.RenderTarget[0].BlendEnable != FALSE;
}

std::string SamplerString(ID3D11SamplerState* s)
{
    if (!s) return "none";
    D3D11_SAMPLER_DESC d{};
    s->GetDesc(&d);
    std::ostringstream t;
    t << "filter 0x" << std::hex << d.Filter << std::dec << " addr " << d.AddressU << '/' << d.AddressV << " cmp "
      << d.ComparisonFunc << " border " << d.BorderColor[0] << ',' << d.BorderColor[1] << ',' << d.BorderColor[2]
      << ',' << d.BorderColor[3] << " lod " << d.MinLOD << ".." << d.MaxLOD;
    return t.str();
}

bool LightUsable(const ShaderInfo& info, const std::vector<float>& cb);

void CaptureLit(ID3D11DeviceContext* context, const ShaderInfo& info, Segment& seg)
{
    // Exact extent of the semantics we read, clamped to the bound buffer (core's copy holds ByteWidth bytes).
    int maxEnd = 0;
    for (int i = 0; i < sCount; ++i)
        if (info.off[i] >= 0)
            maxEnd = std::max(maxEnd, info.off[i] + (i == sMtx ? 256 : i == sClamp || i == sVc ? 64
                : i == sDirVec || i == sDirCol ? 48 : 16));
    ComPtr<ID3D11Buffer> buffer;
    context->PSGetConstantBuffers(0, 1, &buffer);
    UINT width = 0;
    if (buffer) { D3D11_BUFFER_DESC bd{}; buffer->GetDesc(&bd); width = bd.ByteWidth; }
    const size_t bytes = std::min<size_t>(static_cast<size_t>(maxEnd), width) & ~size_t{ 15 };
    std::vector<float> cb(bytes / 4);
    const bool got = bytes > 0 && g_constants && g_constants(buffer.Get(), cb.data(), bytes);
    static std::atomic_uint32_t sizeLogs = 0;
    if (static_cast<size_t>(maxEnd) > width && width && sizeLogs.fetch_add(1) < 4)
        Log(std::string("lit $Globals family ") + info.family + ": need " + std::to_string(maxEnd) + " bytes, bound buffer " +
            std::to_string(width) + " (reading what fits)");
    // VS cb0 (uniform layout in all 676 vertex programs): [0..3] view-clip, [4] gVC_CameraPos, [7] gVC_FogParam.
    ComPtr<ID3D11Buffer> vsb;
    context->VSGetConstantBuffers(0, 1, &vsb);
    float vs[8 * 4]{};
    const bool vsGot = vsb && g_constants && g_constants(vsb.Get(), vs, sizeof(vs));
    if (seg.detail)
    {
        Detail& d = seg.det;
        if (!got) { ++d.snapFail; return; }
        auto at = [&](int s, int add = 0) -> const float* {
            const int o = info.off[s];
            const size_t idx = o >= 0 ? static_cast<size_t>(o / 4 + add * 4) : SIZE_MAX;
            return idx != SIZE_MAX && idx + 4 <= cb.size() ? cb.data() + idx : nullptr;
        };
        if (const float* v = at(sDir)) (info.family == 'A' ? d.dirA : d.dirB).Add(v);
        if (const float* v = at(sLsDir)) d.lsDir.Add(v);
        if (const float* v = at(sLsSun)) d.lsSun.Add(v);
        if (const float* v = at(sFogCol)) d.fog.Add(v);
        if (const float* v = at(sTone)) d.tone.Add(v);
        if (info.used[sDirVec])
        {
            const float* cnt = at(sDirCount);
            const int n = cnt ? std::min(3, static_cast<int>(reinterpret_cast<const uint32_t*>(cnt)[0])) : 3;
            for (int i = 0; i < n && at(sDirVec, i); ++i)
            {
                float v[4]; std::memcpy(v, at(sDirVec, i), 12);
                v[3] = static_cast<float>(i);
                d.dirVec.Add(v);
            }
        }
        if (info.cascaded && at(sColor) && at(sParam) && at(sSplits))
        {
            d.shadowColor.Add(at(sColor));
            d.shadowParam.Add(at(sParam));
            d.splits.Add(at(sSplits));
            if (const float* p = at(sPow)) d.pow.Add(p);
            // Light axis of cascade 0: normalize(cross(row0.xyz, row1.xyz)), the direction along which the atlas
            // u and v do not change (the z/w rows are perspective-warped, not the light axis). w = |cross|.
            if (const float* x = at(sMtx, 0); x && at(sMtx, 1))
            {
                const float* y = at(sMtx, 1);
                const float a[3] = { x[1] * y[2] - x[2] * y[1], x[2] * y[0] - x[0] * y[2], x[0] * y[1] - x[1] * y[0] };
                const float len = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
                if (len > 0.0f) { const float n[4] = { a[0] / len, a[1] / len, a[2] / len, len }; d.mtxZ.Add(n, 1, 1e-3f); }
            }
        }
        if (vsGot)
        {
            d.vsFog.Add(vs + 7 * 4);
            d.vsCam.Add(vs + 4 * 4, 1, 1e-4f);
        }
        if (info.t7)
        {
            ComPtr<ID3D11ShaderResourceView> srv;
            context->PSGetShaderResources(7, 1, &srv);
            ComPtr<ID3D11Resource> res;
            if (srv) srv->GetResource(&res);
            auto f = std::find_if(d.t7.begin(), d.t7.end(), [&](const TexUse& x) { return x.res == res; });
            if (f == d.t7.end()) { d.t7.push_back({ res }); f = d.t7.end() - 1; }
            (info.cascaded ? f->csd : f->sdw)++;
            if (d.samplerDesc.empty() && info.cascaded)
            {
                ComPtr<ID3D11SamplerState> s;
                context->PSGetSamplers(7, 1, &s);
                d.samplerDesc = SamplerString(s.Get());
            }
        }
    }
    if (!got || !info.cascaded || (seg.cap.valid && (seg.cap.vcUsed || !info.used[sVc])))
        return;
    // Only validated light data becomes the capture (else the next cascaded draw is tried).
    if (!LightUsable(info, cb))
        return;
    ComPtr<ID3D11ShaderResourceView> t7;
    ComPtr<ID3D11SamplerState> s7;
    context->PSGetShaderResources(7, 1, &t7);
    context->PSGetSamplers(7, 1, &s7);
    if (!t7 || !s7)
        return;
    Capture& c = seg.cap;
    c = Capture{};
    c.valid = true;
    c.vcUsed = info.used[sVc];
    c.family = info.family;
    std::memcpy(c.off, info.off, sizeof(c.off));
    c.cb = std::move(cb);
    c.vsValid = vsGot;
    std::memcpy(c.vs, vs, sizeof(c.vs));
    c.t7 = std::move(t7);
    c.s7 = std::move(s7);
    c.recordSerial = ++g_recordSerial;
}

// ------------------------------------------------------------------------------------------------ frame state
// Touched only on the immediate context's thread (execute, TAA, Present).
struct Frame
{
    uint32_t segs = 0, segsDetailed = 0, lists = 0, lit = 0, immediateSegs = 0;
    bool litAtlasSeen = false, shadowAfterLit = false, taa = false;
    uint32_t scDraws = 0, scW = 0;
    float scRgbMax = 0.0f;
    Capture cap;
    Detail det, post;
    bool postValid = false;
    uint32_t postDraws = 0;
    // TAA match
    bool matched = false;
    float rowResidual = -1.0f, dwZ = 0.0f, dwW = 0.0f;
    float camDelta = -1.0f, vsCam[3]{}, taaCam[3]{};
};

Frame g_frame;
ListData g_pendingPost;  // after-TAA half of the TAA list, merged once the TAA point has run
bool g_havePending = false;

void MergeSegment(Frame& f, Segment& s, bool afterTaa)
{
    if (!s.started) return;
    ++f.segs;
    f.lit += s.lit;
    if (!afterTaa)
    {
        f.scDraws += s.scDraws;
        f.scW += s.scW;
        f.scRgbMax = std::max(f.scRgbMax, s.scRgbMax);
    }
    if (s.detail) ++f.segsDetailed;
    if (afterTaa)
    {
        if (s.detail) { f.post.Merge(s.det); f.postValid = true; }
        f.postDraws += s.det.draws;
        return;
    }
    if (s.detail)
    {
        if (s.det.shadowAtlas && (f.litAtlasSeen || (s.det.firstLit >= 0 && s.det.lastShadowAtlas > s.det.firstLit)))
            f.shadowAfterLit = true;
        if (s.det.csd) f.litAtlasSeen = true;
        f.det.Merge(s.det);
    }
    // The frame's capture: the most recently recorded one, preferring programs that read the view-clip rows.
    if (s.cap.valid && (!f.cap.valid || (s.cap.vcUsed && !f.cap.vcUsed) ||
            (s.cap.vcUsed == f.cap.vcUsed && s.cap.recordSerial > f.cap.recordSerial)))
        f.cap = std::move(s.cap);
}

// ------------------------------------------------------------------------------------------------ scene / burst
uint64_t g_presents = 0;
int g_burstLeft = 0;
uint32_t g_burstId = 0, g_sceneId = 0;
bool g_burstHeader = false;
Detail g_burstDet, g_burstPost;
uint32_t g_burstFrames = 0, g_burstFull = 0, g_burstShadowAfterLit = 0, g_burstMatched = 0, g_burstTaa = 0;
float g_burstMaxResidual = 0.0f, g_burstDwZ = 0.0f, g_burstDwW = 0.0f, g_burstMaxCamDelta = -1.0f;
float g_burstVsCam[3]{}, g_burstTaaCam[3]{};
uint32_t g_burstCamOk = 0;
std::string g_burstReason;
int g_framesNoLit = 0;
bool g_haveCam = false;
float g_lastCam[3]{};
std::array<int, 7> g_sceneSig{}, g_candSig{};
int g_candFrames = 0;
bool g_haveSig = false;
std::string g_lastShadowCap;

void StartBurst(const std::string& reason)
{
    if (g_burstLeft > 0) { g_burstReason += ", " + reason; return; }
    g_burstLeft = g_s.burstFrames;
    g_burstReason = reason;
    g_burstDet = Detail{};
    g_burstPost = Detail{};
    g_burstFrames = g_burstFull = g_burstShadowAfterLit = g_burstMatched = g_burstTaa = 0;
    g_burstMaxResidual = g_burstDwZ = g_burstDwW = 0.0f;
    g_burstMaxCamDelta = -1.0f;
    g_burstCamOk = 0;
    ++g_burstId;
}

void SceneChange(const std::string& reason)
{
    ++g_sceneId;
    std::ostringstream t;
    t << std::fixed << std::setprecision(1) << "scene #" << g_sceneId << " (" << reason << ") at frame " << g_presents
      << ", camera abs (" << g_lastCam[0] << ", " << g_lastCam[1] << ", " << g_lastCam[2] << ")";
    Log(t.str());
    StartBurst("scene #" + std::to_string(g_sceneId) + " " + reason);
}

std::string TexString(ID3D11Resource* r)
{
    ComPtr<ID3D11Texture2D> t;
    if (!r || FAILED(r->QueryInterface(IID_PPV_ARGS(&t)))) return "null";
    D3D11_TEXTURE2D_DESC d{};
    t->GetDesc(&d);
    std::ostringstream s;
    s << d.Width << 'x' << d.Height << " fmt " << d.Format << " bind 0x" << std::hex << d.BindFlags << std::dec;
    return s.str();
}

std::string Floats(const float* v, int n, int prec = 5)
{
    if (!v) return "n/a";
    std::ostringstream t;
    t << std::setprecision(prec) << '(';
    for (int i = 0; i < n; ++i) t << (i ? "," : "") << v[i];
    t << ')';
    return t.str();
}

void ReportBurst()
{
    const Detail& d = g_burstDet;
    const double n = std::max<uint32_t>(1, g_burstFull);
    std::ostringstream t;
    t << std::setprecision(4) << "burst #" << g_burstId << " [" << g_burstReason << "] scene #" << g_sceneId << ": "
      << g_burstFull << "/" << g_burstFrames << " frames fully inspected; per frame: draws " << d.draws / n << ", lit A "
      << d.litA / n << " B " << d.litB / n << " (cascaded " << d.csd / n << ", legacy RGB-cascaded " << d.csdLegacy / n
      << ", other t7 (Sdw) " << d.sdw / n
      << ", no shadow " << d.noShadow / n << "), blended lit " << d.blendedLit / n << ", blended other "
      << d.blendedOther / n << ", SfxPBL " << d.sfx / n << ", LightShaft " << d.lightShaft / n << ", shadow-pass draws atlas "
      << d.shadowAtlas / n << " / small " << d.shadowSmall / n << " / other " << d.shadowOther / n << ", cbuffer misses "
      << d.snapFail;
    Log(t.str());
    Log("  sun: ShadowLightDir A " + d.dirA.Str(3) + " B " + d.dirB.Str(3) + "; LsLightDir " + d.lsDir.Str() +
        "; DirLightVec[i] (w = i) " + d.dirVec.Str() + "; cascade-0 light axis normalize(cross(row0,row1)) (w = |cross|; must be +-ShadowLightDir) " + d.mtxZ.Str());
    Log("  colour: LsSunColor " + d.lsSun.Str() + "; FogCol " + d.fog.Str() + "; VS FogParam " + d.vsFog.Str() +
        "; VS CameraPos " + d.vsCam.Str() + "; ToneCorrect(A) " + d.tone.Str());
    std::string uses;
    for (auto& u : d.t7)
        uses += "[" + TexString(u.res.Get()) + (u.res.Get() == g_atlas ? " ATLAS" : "") + ": csd " +
            std::to_string(u.csd) + ", sdw " + std::to_string(u.sdw) + "] ";
    Log("  shadow: t7 " + uses + "; s7 " + (d.samplerDesc.empty() ? "n/a" : d.samplerDesc) + "; ShadowColor " +
        d.shadowColor.Str() + "; ShadowMapParam " + d.shadowParam.Str() + "; StartDist " + d.splits.Str() +
        "; pow(.z) " + d.pow.Str());
    std::ostringstream o;
    o << std::setprecision(4) << "  order/match: atlas drawn after a lit read before TAA in " << g_burstShadowAfterLit
      << "/" << g_burstFull << " frames; TAA points " << g_burstTaa << ", capture matched to TAA view " << g_burstMatched
      << ", max z/w-row residual " << g_burstMaxResidual << ", row w offset z " << g_burstDwZ << " w " << g_burstDwW
      << "; VS gVC_CameraPos vs TAA eye: within 1 cm in " << g_burstCamOk << " frames, max delta " << g_burstMaxCamDelta
      << " m (last VS " << Floats(g_burstVsCam, 3, 7) << ", TAA " << Floats(g_burstTaaCam, 3, 7) << ")";
    Log(o.str());
    const Detail& p = g_burstPost;
    std::ostringstream q;
    q << std::setprecision(4) << "  after TAA (same list): draws " << p.draws / n << ", lit " << (p.litA + p.litB) / n
      << ", blended " << (p.blendedLit + p.blendedOther) / n << ", SfxPBL " << p.sfx / n << ", Filter " << p.filter / n
      << ", LightShaft " << p.lightShaft / n;
    Log(q.str());
    Log("  last frame capture: " + g_lastShadowCap);
    std::ostringstream r;
    r << "  programs reflected: lit A " << g_famA << " (cascaded " << g_famCascA << "), lit B " << g_famB << " (cascaded "
      << g_famCascB << "), TAA " << g_classified[kTaa] << ", LightShaft " << g_classified[kLightShaft] << ", Filter "
      << g_classified[kFilter] << ", SfxPBL " << g_classified[kSfx] << ", other " << g_classified[kOther]
      << ", dir offset mismatches " << g_offsetMismatch;
    Log(r.str());
}

std::string CaptureString(const Capture& c)
{
    if (!c.valid) return "none";
    std::ostringstream t;
    t << "family " << c.family << ", dir " << Floats(c.At(sDir), 4) << ", splits " << Floats(c.At(sSplits), 4)
      << ", param " << Floats(c.At(sParam), 4) << ", color " << Floats(c.At(sColor), 4);
    for (int k = 0; k < 4; ++k)
    {
        t << ", c" << k << " mtx";
        for (int r = 0; r < 4; ++r) t << ' ' << Floats(c.At(sMtx, k * 4 + r), 4, 6);
        t << " clamp " << Floats(c.At(sClamp, k), 4);
    }
    t << ", vc";
    for (int r = 0; r < 4; ++r) t << ' ' << Floats(c.At(sVc, r), 4, 6);
    t << " (PS read " << c.vcUsed << "), VS vc";
    for (int r = 0; r < 4; ++r) t << ' ' << (c.vsValid ? Floats(c.vs + r * 4, 4, 6) : std::string("n/a"));
    t << " VS cam " << (c.vsValid ? Floats(c.vs + 16, 3, 7) : std::string("n/a")) << ", capture view rows from " << c.VcSource() << " (fog and GATE-0 use the TAA camera)";
    ComPtr<ID3D11Resource> res;
    if (c.t7) c.t7->GetResource(&res);
    t << ", t7 " << TexString(res.Get()) << (res.Get() == g_atlas ? " (atlas)" : "") << ", s7 " << SamplerString(c.s7.Get());
    return t.str();
}

// ------------------------------------------------------------------------------------------------ fog light
// Light data of the frame's capture for the fog and the GATE-0 view (vol_fog.cpp; docs/vol-fog.md section 2).
fog::Light BuildLight(const Capture& c)
{
    fog::Light l;
    if (!c.valid || !c.t7 || !c.s7 || !c.At(sDir) || !c.At(sMtx, 15) || !c.At(sClamp, 3) || !c.At(sSplits) ||
        !c.At(sParam) || !c.At(sColor))
        return l;
    std::memcpy(l.dir, c.At(sDir), 12);
    for (int r = 0; r < 16; ++r) std::memcpy(l.mtx[r], c.At(sMtx, r), 16);
    for (int k = 0; k < 4; ++k) std::memcpy(l.clamp[k], c.At(sClamp, k), 16);
    std::memcpy(l.splits, c.At(sSplits), 16);
    std::memcpy(l.param, c.At(sParam), 16);
    std::memcpy(l.shadowColor, c.At(sColor), 16);
    if (const float* f = c.At(sFogCol)) { std::memcpy(l.fogCol, f, 16); l.hasFogCol = true; }
    if (const float* s = c.At(sLsSun)) { std::memcpy(l.lsSun, s, 16); l.hasLsSun = true; }
    const float* pw = c.At(sPow);
    l.powExp = pw && std::isfinite(pw[2]) && pw[2] > 0.0f ? pw[2] : 1.0f;
    // Exposure: family A cb0[88].x (docs/vol-contract.md section 1). Out-of-range values are ignored.
    if (c.family == 'A' && c.cb.size() >= 88 * 4 + 4)
    {
        const float e = c.cb[88 * 4];
        if (std::isfinite(e) && e >= 0.01f && e <= 100.0f) { l.exposure = e; l.hasExposure = true; }
    }
    if (c.family == 'A' && c.cb.size() >= 91 * 4 + 4 && std::isfinite(c.cb[91 * 4]))
        l.autoExposure = c.cb[91 * 4];
    if (c.family == 'A' && c.cb.size() >= 9 * 4)
    {
        std::memcpy(l.envDif, &c.cb[3 * 4], 16);
        std::memcpy(l.spcVec, &c.cb[5 * 4], 16);
        std::memcpy(l.spcCol, &c.cb[6 * 4], 16);
        std::memcpy(l.hemUp, &c.cb[7 * 4], 16);
        std::memcpy(l.hemDown, &c.cb[8 * 4], 16);
        l.hasBank = true;
    }
    l.atlas = c.t7.Get();
    l.cmp = c.s7.Get();
    l.valid = true;
    return l;
}

// A cascaded draw's constants are usable as the frame's light data: unit ShadowLightDir, non-zero cascade rows,
// all shadow constants present. One cascaded draw per frame in Firelink has an all-zero $Globals.
bool LightUsable(const ShaderInfo& info, const std::vector<float>& cb)
{
    auto at = [&](int s, int add) -> const float* {
        const int o = info.off[s];
        const size_t idx = o >= 0 ? static_cast<size_t>(o / 4 + add * 4) : SIZE_MAX;
        return idx != SIZE_MAX && idx + 4 <= cb.size() ? cb.data() + idx : nullptr;
    };
    const float* d = at(sDir, 0);
    if (!d || !at(sClamp, 3) || !at(sSplits, 0) || !at(sParam, 0) || !at(sColor, 0))
        return false;
    const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(std::fabs(len - 1.0f) < 0.05f))
        return false;
    float sum = 0.0f;
    for (int r = 0; r < 16; ++r)
    {
        const float* m = at(sMtx, r);
        if (!m) return false;
        sum += std::fabs(m[0]) + std::fabs(m[1]) + std::fabs(m[2]) + std::fabs(m[3]);
    }
    return std::isfinite(sum) && sum > 0.0f;
}

std::array<int, 7> Signature(const Capture& c)
{
    std::array<int, 7> s{};
    const float* d = c.At(sDir);
    const float* f = c.At(sFogCol);
    const float* l = c.At(sLsSun);
    auto q = [](const float* v, int i) { return v ? static_cast<int>(std::lround(v[i] * 50.0f)) : 0; };
    s = { q(d, 0), q(d, 1), q(d, 2), q(f, 0), q(f, 1), q(f, 2), q(l, 3) };
    return s;
}
} // namespace

// ================================================================================================ API
void Configure(const std::filesystem::path& root, LogFn log, ConstantsFn constants)
{
    g_ini = root / "dsr_vol.ini";
    g_log = log;
    g_constants = constants;
    fog::Configure(log);
    IniChanged();
    LoadSettings("configured");
    std::ostringstream t;
    t << "pixel shaders reflected so far: lit A " << g_famA << " (cascaded " << g_famCascA << "), lit B " << g_famB
      << " (cascaded " << g_famCascB << "), offset mismatches " << g_offsetMismatch;
    Log(t.str());
    StartBurst("startup");
}

void OnCreatePixelShader(ID3D11PixelShader* shader, const void* bytecode, SIZE_T length)
{
    if (!shader || !bytecode || length < 32)
        return;
    ShaderInfo info;
    const auto* blob = static_cast<const uint8_t*>(bytecode);
    for (const auto& k : kKnownShaders)
        if (std::memcmp(k.hash, blob + 4, 16) == 0)
        {
            info.name = k.name;
            info.kind = std::strcmp(k.name, "FRPG_Fil_ResolveTAA") == 0 ? kTaa
                : std::strcmp(k.name, "FRPG_Fil_LightShaft") == 0 ? kLightShaft
                : k.kind[0] == 'S' ? kSfx : kFilter;
            break;
        }
    if (info.kind == kOther)
        Reflect(blob, length, info);
    else
        for (int i = 0; i < sCount; ++i) { info.off[i] = -1; info.used[i] = false; }
    ++g_classified[info.kind];
    if (info.kind == kLit)
    {
        (info.family == 'A' ? g_famA : g_famB)++;
        if (info.cascaded) (info.family == 'A' ? g_famCascA : g_famCascB)++;
    }
    std::unique_lock lock(g_shaderMutex);
    g_shaders[shader] = info;
}

void OnDraw(ID3D11DeviceContext* context)
{
    if (!g_enabled.load(std::memory_order_relaxed) || !context || t_inVol)
        return;
    ComPtr<ID3D11PixelShader> ps;
    context->PSGetShader(&ps, nullptr, nullptr);
    // No pixel shader (sun casters, depth pre-pass): kind kOther and no ShadowColor, so the test below applies as it
    // is; taken here, before the shader record is set up.
    if (!ps && t_idle.context == context && t_idle.epoch == g_segmentEpoch.load(std::memory_order_acquire))
        return;
    ShaderInfo info;
    bool known = false;
    if (ps)
    {
        std::shared_lock lock(g_shaderMutex);
        const auto f = g_shaders.find(ps.Get());
        if (f != g_shaders.end()) { info = f->second; known = true; }
    }
    if (!known)
        for (int i = 0; i < sCount; ++i) { info.off[i] = -1; info.used[i] = false; }
    // Frame-wide ShadowColor (sunless rule, docs/vol-fog.md section 6): every cascaded draw, a prefix snapshot up
    // to ShadowColor (368 B family A, 1968 B family B).
    float shadowColor[4]{};
    bool haveShadowColor = false;
    if (info.kind == kLit && info.cascaded && info.off[sColor] >= 0 && g_constants)
    {
        ComPtr<ID3D11Buffer> buffer;
        context->PSGetConstantBuffers(0, 1, &buffer);
        thread_local std::vector<float> tmp;
        const size_t bytes = static_cast<size_t>(info.off[sColor]) + 16;
        tmp.resize(bytes / 4 + 4);
        if (buffer && g_constants(buffer.Get(), tmp.data(), bytes))
        {
            std::memcpy(shadowColor, tmp.data() + info.off[sColor] / 4, 16);
            haveShadowColor = std::isfinite(shadowColor[0] + shadowColor[1] + shadowColor[2] + shadowColor[3]);
        }
    }
    const uint32_t epoch = g_segmentEpoch.load(std::memory_order_acquire);
    if (info.kind != kLit && info.kind != kTaa && !haveShadowColor && t_idle.context == context && t_idle.epoch == epoch)
        return; // started, not a detail segment, nothing to count: see g_segmentEpoch
    std::lock_guard lock(g_mutex);
    Recording& rec = g_rec[context];
    if (info.kind == kTaa && !rec.sealed)
    {
        rec.pre = std::move(rec.cur);
        rec.pre.taa = true;
        rec.cur = Segment{};
        rec.sealed = true;
        g_segmentEpoch.fetch_add(1, std::memory_order_release);
    }
    Segment& seg = rec.cur;
    if (!seg.started)
    {
        seg.started = true;
        seg.detail = g_detail.load(std::memory_order_relaxed);
    }
    // `epoch` was read before the lock: a reset in between leaves the memo stale, and the next draw comes back here.
    if (!seg.detail)
        t_idle = { context, epoch };
    else if (t_idle.context == context)
        t_idle = {};
    if (info.kind == kLit)
        ++seg.lit;
    if (haveShadowColor)
    {
        ++seg.scDraws;
        if (shadowColor[3] > 0.01f) ++seg.scW;
        seg.scRgbMax = std::max({ seg.scRgbMax, shadowColor[0], shadowColor[1], shadowColor[2] });
    }
    if (seg.detail)
    {
        Detail& d = seg.det;
        const int idx = static_cast<int>(d.draws++);
        D3D11_VIEWPORT vp{};
        if (shadow::ShadowBound(context, &vp))
        {
            ComPtr<ID3D11DepthStencilView> dsv;
            context->OMGetRenderTargets(0, nullptr, &dsv);
            ComPtr<ID3D11Resource> res;
            if (dsv) dsv->GetResource(&res);
            ComPtr<ID3D11Texture2D> tex;
            D3D11_TEXTURE2D_DESC td{};
            if (res && SUCCEEDED(res.As(&tex))) tex->GetDesc(&td);
            if (td.Width >= 2048) { ++d.shadowAtlas; d.lastShadowAtlas = idx; g_atlas = res.Get(); }
            else if (td.Width > 0) ++d.shadowSmall;
            else ++d.shadowOther;
            return;
        }
        const bool blended = BlendEnabled(context);
        switch (info.kind)
        {
        case kLit:
            (info.family == 'A' ? d.litA : d.litB)++;
            if (info.cascaded) { ++d.csd; if (d.firstLit < 0) d.firstLit = idx; }
            else if (info.legacyCsd) { ++d.csdLegacy; if (d.firstLit < 0) d.firstLit = idx; }
            else if (info.t7) ++d.sdw;
            else ++d.noShadow;
            if (blended) ++d.blendedLit;
            break;
        case kSfx: ++d.sfx; if (blended) ++d.blendedOther; break;
        case kLightShaft: ++d.lightShaft; break;
        case kFilter: case kTaa: ++d.filter; break;
        default: if (blended) ++d.blendedOther; break;
        }
    }
    if (info.kind == kLit &&
        (seg.detail || (info.cascaded && (!seg.cap.valid || (!seg.cap.vcUsed && info.used[sVc])))))
        CaptureLit(context, info, seg);
}

void OnFinishCommandList(ID3D11DeviceContext* context, ID3D11CommandList* list)
{
    if (!context)
        return;
    std::lock_guard lock(g_mutex);
    const auto f = g_rec.find(context);
    if (f == g_rec.end())
        return;
    if (list && g_enabled.load())
    {
        ListData& l = g_lists[list];
        l.sealed = f->second.sealed;
        l.pre = std::move(f->second.pre);
        l.post = std::move(f->second.cur);
        if (!l.sealed) std::swap(l.pre, l.post);  // unsplit list: everything is "pre" (before any TAA)
    }
    g_rec.erase(f);
    g_segmentEpoch.fetch_add(1, std::memory_order_release);
}

void OnExecuteCommandList(ID3D11DeviceContext* context, ID3D11CommandList* list)
{
    if (!context || !list || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
        return;
    std::lock_guard lock(g_mutex);
    const auto f = g_lists.find(list);
    if (f == g_lists.end())
        return;
    ListData l = std::move(f->second);
    g_lists.erase(f);
    ++g_frame.lists;
    MergeSegment(g_frame, l.pre, false);
    if (l.sealed)
    {
        if (g_havePending) MergeSegment(g_frame, g_pendingPost.post, true);
        g_pendingPost = std::move(l);
        g_havePending = true;
    }
}

void Evaluate(ID3D11DeviceContext* context, ID3D11Texture2D* color, const D3D11_TEXTURE2D_DESC& colorDesc,
    ID3D11ShaderResourceView* depth, const float* clipToWorld, const float* cameraPosition)
{
    if (!g_enabled.load() || !context)
        return;
    std::lock_guard lock(g_mutex);
    Frame& fr = g_frame;
    fr.taa = true;
    // Camera jump -> scene change.
    if (cameraPosition)
    {
        if (g_haveCam)
        {
            const float dx = cameraPosition[0] - g_lastCam[0], dy = cameraPosition[1] - g_lastCam[1],
                dz = cameraPosition[2] - g_lastCam[2];
            std::memcpy(g_lastCam, cameraPosition, 12);
            if (std::sqrt(dx * dx + dy * dy + dz * dz) > g_s.jumpMeters)
                SceneChange("camera jump " + std::to_string(static_cast<int>(std::sqrt(dx * dx + dy * dy + dz * dz))) + " m");
        }
        std::memcpy(g_lastCam, cameraPosition, 12);
        g_haveCam = true;
    }
    // Match the frame's lit capture against the TAA view: the w and z rows of view-clip are unjittered.
    // The rotation rows cannot see a one-frame lag while walking straight, so the VS gVC_CameraPos captured with
    // the lit draw is also compared with the TAA's absolute eye (core matches the two in its jitter patch).
    if (fr.cap.valid && fr.cap.vsValid && cameraPosition)
    {
        const float* vc = fr.cap.vs + 16;
        fr.camDelta = std::sqrt((vc[0] - cameraPosition[0]) * (vc[0] - cameraPosition[0]) +
            (vc[1] - cameraPosition[1]) * (vc[1] - cameraPosition[1]) + (vc[2] - cameraPosition[2]) * (vc[2] - cameraPosition[2]));
        std::memcpy(fr.vsCam, vc, 12);
        std::memcpy(fr.taaCam, cameraPosition, 12);
    }
    if (fr.cap.valid && clipToWorld && fr.cap.Vc(3) && fr.cap.Vc(2))
    {
        DirectX::XMFLOAT4X4 c2w;
        std::memcpy(&c2w, clipToWorld, 64);
        DirectX::XMVECTOR det;
        DirectX::XMFLOAT4X4 vc;
        DirectX::XMStoreFloat4x4(&vc, DirectX::XMMatrixInverse(&det, DirectX::XMLoadFloat4x4(&c2w)));
        float res = 0.0f, scale = 0.0f;
        for (int r = 2; r < 4; ++r)
        {
            const float* row = fr.cap.Vc(r);
            for (int k = 0; k < 3; ++k)
            {
                res = std::max(res, std::fabs(row[k] - vc.m[k][r]));
                scale = std::max(scale, std::fabs(vc.m[k][r]));
            }
        }
        fr.rowResidual = scale > 0.0f ? res / scale : -1.0f;
        fr.dwZ = fr.cap.Vc(2)[3] - vc.m[3][2];
        fr.dwW = fr.cap.Vc(3)[3] - vc.m[3][3];
        fr.matched = fr.rowResidual >= 0.0f && fr.rowResidual < 1e-3f;
    }
    // GATE-0 (Debug 1..3) or the fog (with its views 4..6). Both reconstruct with the TAA camera and take only the
    // light data from the capture (docs/vol-fog.md section 2). Our draws must not re-enter OnDraw (g_mutex held).
    const int mode = g_debug.load();
    fog::Light light = BuildLight(fr.cap);
    light.frameCascaded = fr.scDraws;
    light.frameShadowRgbMax = fr.scRgbMax;
    light.frameShadowWFrac = fr.scDraws ? static_cast<float>(fr.scW) / static_cast<float>(fr.scDraws) : 0.0f;
    const fog::View view{ clipToWorld, cameraPosition };
    t_inVol = true;
    if (mode >= 1 && mode <= 3)
    {
        static uint32_t skipLogs = 0;
        static bool drewLogged = false;
        const std::string why = fog::DrawGate0(context, color, colorDesc, depth, view, light, mode);
        if (!why.empty()) { if (skipLogs++ < 8) Log("GATE-0 skipped: " + why); }
        else if (!drewLogged) { drewLogged = true; Log("GATE-0 drew its first frame (mode " + std::to_string(mode) + ")"); }
    }
    else
        fog::Evaluate(context, color, colorDesc, depth, view, light, mode, fr.cap.valid ? fr.rowResidual : -1.0f);
    t_inVol = false;
    if (g_havePending)
    {
        MergeSegment(fr, g_pendingPost.post, true);
        g_havePending = false;
        g_pendingPost = ListData{};
    }
}

void OnPresent()
{
    if (g_log == nullptr)
        return;
    ++g_presents;
    if (g_presents % 60 == 0 && IniChanged())
    {
        LoadSettings("dsr_vol.ini reloaded");
        StartBurst("ini reload");
    }
    if (!g_enabled.load())
        return;
    // Hotkey (edge, focused window only).
    static bool keyWas = false;
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    const bool key = pid == GetCurrentProcessId() && !menu::IsOpen() && (GetAsyncKeyState(g_s.debugKey) & 0x8000) != 0;
    if (key && !keyWas)
    {
        static const char* const kNames[kDebugModes] = { "off", "GATE-0 red shadow", "GATE-0 visibility",
            "GATE-0 cascades", "fog only", "fog transmittance", "sun visibility in the volume" };
        const int m = (g_debug.load() + 1) % kDebugModes;
        g_debug = m;
        Log("Debug -> " + std::to_string(m) + " (" + kNames[m] + (m ? "; needs effects on)" : ")"));
        StartBurst("hotkey");
    }
    keyWas = key;

    std::lock_guard lock(g_mutex);
    Frame& fr = g_frame;
    if (g_havePending)
    {
        MergeSegment(fr, g_pendingPost.post, true);
        g_havePending = false;
        g_pendingPost = ListData{};
    }
    // Draws issued directly on the immediate context never reach a command list: merge them once per frame
    // (their order relative to the executed lists is not known; counted as before / after the TAA by the seal).
    for (auto it = g_rec.begin(); it != g_rec.end();)
    {
        if (it->first->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) { ++it; continue; }
        ++fr.immediateSegs;
        MergeSegment(fr, it->second.sealed ? it->second.pre : it->second.cur, false);
        if (it->second.sealed) MergeSegment(fr, it->second.cur, true);
        it = g_rec.erase(it);
        g_segmentEpoch.fetch_add(1, std::memory_order_release);
    }
    // Loading-screen gap and parameter-signature change -> scene change.
    if (fr.lit == 0)
        ++g_framesNoLit;
    else
    {
        if (g_framesNoLit >= g_s.loadGapFrames)
            SceneChange("lit draws resumed after " + std::to_string(g_framesNoLit) + " frames without");
        g_framesNoLit = 0;
    }
    if (fr.cap.valid)
    {
        const auto sig = Signature(fr.cap);
        if (!g_haveSig) { g_sceneSig = sig; g_haveSig = true; }
        else if (sig != g_sceneSig)
        {
            if (sig == g_candSig) ++g_candFrames; else { g_candSig = sig; g_candFrames = 1; }
            if (g_candFrames >= 30)
            {
                g_sceneSig = sig;
                g_candFrames = 0;
                SceneChange("sun/fog parameters changed");
            }
        }
        else
            g_candFrames = 0;
    }
    if (g_s.periodFrames > 0 && g_presents % static_cast<uint64_t>(g_s.periodFrames) == 0)
        StartBurst("periodic");
    // Burst accounting: a frame counts when every executed segment was recorded with detail on.
    if (g_burstLeft > 0 && g_detail.load())
    {
        ++g_burstFrames;
        if (fr.segs > 0 && fr.segsDetailed == fr.segs)
        {
            ++g_burstFull;
            g_burstDet.Merge(fr.det);
            if (fr.postValid) g_burstPost.Merge(fr.post);
            if (fr.shadowAfterLit) ++g_burstShadowAfterLit;
            if (fr.taa) ++g_burstTaa;
            if (fr.matched) ++g_burstMatched;
            g_burstMaxResidual = std::max(g_burstMaxResidual, fr.rowResidual);
            g_burstDwZ = fr.dwZ;
            g_burstDwW = fr.dwW;
            if (fr.camDelta >= 0.0f)
            {
                g_burstMaxCamDelta = std::max(g_burstMaxCamDelta, fr.camDelta);
                if (fr.camDelta < 0.01f) ++g_burstCamOk;
                std::memcpy(g_burstVsCam, fr.vsCam, 12);
                std::memcpy(g_burstTaaCam, fr.taaCam, 12);
            }
            g_lastShadowCap = CaptureString(fr.cap);
        }
        if (--g_burstLeft == 0)
        {
            ReportBurst();
            g_detail = false;
        }
    }
    else if (g_burstLeft > 0)
        g_detail = true;  // recording with detail starts now; frames count from the next Present
    g_frame = Frame{};
}
} // namespace vol
