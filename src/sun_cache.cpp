// Far-cascade cache for the sun shadow atlas (include/sun_cache.h, write-up: "dsrr shader mod/far-cascade-cache.md").
#include "sun_cache.h"
#include "sun_cache_passes.h"
#include "prof.h"
#include "frametime.h"
#include "shadow_scale.h"

#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <memory>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <vector>
#include "ini_stamp.h"

namespace suncache
{
namespace
{
using Microsoft::WRL::ComPtr;

// VS cb0 of the caster programs (FRPG_*_Dep / _DepAlp): gVC_WorldViewClipMtx at 0, gVC_LocalWorldMtxArray[38]
// (row_major float3x4) at byte 448. We read the clip matrix and entry 0 of the array.
constexpr size_t kCbFloats = 448 / 4 + 12;
constexpr size_t kLocalWorld = 448 / 4;
constexpr int kMaxPending = 48;        // caster draws of a cached cascade drawn normally while it is undecided
constexpr int kMaxTouchesUnknown = 512; // caster draws examined per pass while the origin is unknown
constexpr int kUpkeepTouches = 128;    // more draws examined per pass once it is known (keeps the table current)
constexpr size_t kMaxVotes = 64;
constexpr double kVoteTol = 0.003;     // m
constexpr size_t kMaxAnchors = 8192;
constexpr uint32_t kGapPresents = 30;  // presents without a shadow pass: caches dropped (loading screens)
constexpr uint32_t kHoldPasses = 600;  // passes without reuse after two passes were recorded at once
constexpr float kContinuity = 1e-3f;

enum Reason : int
{
    kNone, kInterval, kCoverage, kScale, kLight, kNoCache, kAtlas, kNoOrigin, kNoMatrix, kOverlap, kShort, kInternal,
    kReasons
};
constexpr const char* kReasonNames[kReasons] = { "", "interval", "coverage", "scale", "light direction", "no cache",
    "atlas changed", "no origin", "no matrix", "overlapping passes", "few draws", "internal" };

struct Settings
{
    std::atomic_bool enabled{ false }, stats{ false };
    std::atomic_uint mask{ 8 }, interval{ 4 };
    std::atomic<float> slack{ 16.0f }, maxScale{ 1.5f }, bias{ 0.0f };
};
Settings g_s;

std::filesystem::path g_root;
LogFn g_log = nullptr;
ConstantsFn g_constants = nullptr;

void Log(const std::string& text)
{
    if (g_log)
        g_log("[suncache] " + text);
}

struct Key
{
    ID3D11Buffer* vb = nullptr;
    ID3D11Buffer* ib = nullptr;
    bool operator==(const Key& o) const { return vb == o.vb && ib == o.ib; }
};
struct KeyHash
{
    size_t operator()(const Key& k) const
    {
        return std::hash<void*>()(k.vb) * 1099511628211ull ^ std::hash<void*>()(k.ib);
    }
};
// A caster whose local-to-world matrix we follow from frame to frame. abs = its translation plus the origin of the
// pass that registered it: constant for anything that does not move.
struct Anchor
{
    float lin[9]{};
    double abs[3]{};
    float passT[3]{};
    uint64_t seenPass = 0;
    bool ambiguous = false; // the same buffers drawn with different matrices in one pass (placed several times)
};
struct Fresh
{
    Key key;
    float lin[9]{};
    float t[3]{};
};

enum class Mode { Off, Pending, Update, Reuse };
struct Run
{
    int cascade = -1;
    Mode mode = Mode::Off;
    bool masked = false;
    D3D11_VIEWPORT vp{};
    UINT scale = 1, hw = 0;
    ID3D11Resource* atlas = nullptr; // identity only
    DXGI_FORMAT atlasFormat = DXGI_FORMAT_UNKNOWN;
    float rows[16]{};
    int vpReads = 0, pending = 0;
    uint32_t draws = 0, skipped = 0;
    Reason reason = kNone;
};
struct PassState
{
    uint64_t id = 0;
    bool active = false;
    bool originKnown = false;
    double origin[3]{};
    std::vector<math::Vote> votes;
    std::vector<Fresh> fresh;
    int touches = 0, upkeep = 0;
    bool intervalUpdate = false;
    Mode done[4] = { Mode::Off, Mode::Off, Mode::Off, Mode::Off }; // how a cascade's earlier run in this pass ended
    Run run;
};

struct CacheInfo
{
    bool valid = false;
    double vp[16]{};
    double origin[3]{};
    uint64_t epoch = 0;
    ID3D11Resource* atlas = nullptr;
    UINT size = 0;
    uint32_t age = 0; // passes since it was captured
};
struct Motion
{
    bool valid = false;
    double vp[16]{};
    double origin[3]{};
    uint64_t epoch = 0;
};
struct Stats
{
    uint64_t draws[4]{}, skinned[4]{}, reused[4]{}, updated[4]{}, skipped = 0, failedCaptures = 0;
    uint64_t reasons[kReasons]{};
    uint64_t passes = 0, passesWithOrigin = 0, noConsensus = 0, epochs = 0, overlaps = 0, gaps = 0;
    uint64_t anchorAgree = 0, anchorMoved = 0, anchorAmbiguous = 0;
    // Frame-to-frame motion of each cascade (cached texels the new frame reaches past the previous one).
    double motionSum[4]{}, motionMax[4]{}, lightShiftMax[4]{};
    uint64_t motionCount[4]{};
    double lastExcess[4]{}, lastScaleMin[4]{}, lastScaleMax[4]{};
};

std::mutex g_m; // everything below
Passes g_passes;
bool g_passesFailed = false;
CacheInfo g_cache[4];
Motion g_motion[4];
std::unordered_map<Key, Anchor, KeyHash> g_anchors;
uint64_t g_epoch = 1;
uint32_t g_failPasses = 0, g_hold = 0, g_presentsSincePass = 0;
uint64_t g_passId = 1, g_presents = 0;
Stats g_stat;
std::unordered_map<ID3D11Resource*, ComPtr<ID3D11ShaderResourceView>> g_atlasSrv;
std::unordered_map<ID3D11DeviceContext*, std::unique_ptr<PassState>> g_pass;
std::atomic_int g_openRuns = 0, g_activePasses = 0;

thread_local int t_guard = 0;
thread_local ID3D11DeviceContext* t_lastContext = nullptr;
thread_local PassState* t_lastState = nullptr;

PassState* State(ID3D11DeviceContext* context, bool create)
{
    if (t_lastContext == context && t_lastState)
        return t_lastState;
    std::lock_guard lock(g_m);
    auto it = g_pass.find(context);
    if (it == g_pass.end())
    {
        if (!create)
            return nullptr;
        it = g_pass.emplace(context, std::make_unique<PassState>()).first;
        it->second->id = g_passId++;
    }
    t_lastContext = context;
    t_lastState = it->second.get();
    return t_lastState;
}

bool ReadConstants(ID3D11DeviceContext* context, float out[kCbFloats])
{
    if (!g_constants)
        return false;
    ID3D11Buffer* cb = nullptr;
    context->VSGetConstantBuffers(0, 1, &cb);
    if (!cb)
        return false;
    const bool ok = g_constants(cb, out, kCbFloats * sizeof(float));
    cb->Release();
    if (!ok)
        return false;
    for (size_t i = 0; i < kCbFloats; ++i)
        if (!std::isfinite(out[i]))
            return false;
    return true;
}

bool SameLinear(const float a[9], const float b[9])
{
    for (int i = 0; i < 9; ++i)
        if (std::fabs(a[i] - b[i]) > 1e-4f * (1.0f + std::fabs(a[i])))
            return false;
    return true;
}

// g_m held. Registers the casters first seen this pass (and those whose matrix changed) with the pass origin.
void FlushFresh(PassState& ps)
{
    for (const Fresh& f : ps.fresh)
    {
        auto it = g_anchors.find(f.key);
        if (it == g_anchors.end())
        {
            if (g_anchors.size() >= kMaxAnchors)
                continue;
            it = g_anchors.emplace(f.key, Anchor{}).first;
        }
        else if (it->second.seenPass == ps.id)
        {
            // Second matrix for the same buffers in one pass: a model placed more than once.
            if (!SameLinear(it->second.lin, f.lin) || std::fabs(it->second.passT[0] - f.t[0]) > kVoteTol ||
                std::fabs(it->second.passT[1] - f.t[1]) > kVoteTol || std::fabs(it->second.passT[2] - f.t[2]) > kVoteTol)
            {
                if (!it->second.ambiguous)
                    ++g_stat.anchorAmbiguous;
                it->second.ambiguous = true;
            }
            continue;
        }
        Anchor& a = it->second;
        std::memcpy(a.lin, f.lin, sizeof(a.lin));
        std::memcpy(a.passT, f.t, sizeof(a.passT));
        for (int i = 0; i < 3; ++i)
            a.abs[i] = static_cast<double>(f.t[i]) + ps.origin[i];
        a.seenPass = ps.id;
    }
    ps.fresh.clear();
}

// One caster draw: vote for the pass origin, or keep the table current once it is known.
void Touch(ID3D11DeviceContext* context, PassState& ps, const float cb[kCbFloats])
{
    Key key;
    UINT stride = 0, offset = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    context->IAGetVertexBuffers(0, 1, &key.vb, &stride, &offset);
    context->IAGetIndexBuffer(&key.ib, &format, &offset);
    if (key.vb)
        key.vb->Release(); // identity only
    if (key.ib)
        key.ib->Release();
    if (!key.vb || !key.ib)
        return;
    const float* m = cb + kLocalWorld;
    Fresh f;
    f.key = key;
    float norm = 0.0f;
    for (int r = 0; r < 3; ++r)
    {
        for (int c = 0; c < 3; ++c)
        {
            f.lin[r * 3 + c] = m[r * 4 + c];
            norm += m[r * 4 + c] * m[r * 4 + c];
        }
        f.t[r] = m[r * 4 + 3];
    }
    if (!(norm > 1e-6f) || !(norm < 1e8f))
        return;

    std::lock_guard lock(g_m);
    const auto it = g_anchors.find(key);
    if (it == g_anchors.end())
    {
        if (ps.fresh.size() < 1024)
            ps.fresh.push_back(f);
    }
    else if (!it->second.ambiguous)
    {
        Anchor& a = it->second;
        const bool sameT = std::fabs(a.passT[0] - f.t[0]) <= kVoteTol && std::fabs(a.passT[1] - f.t[1]) <= kVoteTol &&
            std::fabs(a.passT[2] - f.t[2]) <= kVoteTol;
        if (a.seenPass == ps.id)
        {
            if (!SameLinear(a.lin, f.lin) || !sameT)
            {
                a.ambiguous = true;
                ++g_stat.anchorAmbiguous;
            }
        }
        else if (!SameLinear(a.lin, f.lin))
        {
            ++g_stat.anchorMoved;
            if (ps.fresh.size() < 1024)
                ps.fresh.push_back(f); // rotated, or the buffers were recycled: registered anew
        }
        else
        {
            a.seenPass = ps.id;
            std::memcpy(a.passT, f.t, sizeof(a.passT));
            math::Vote v;
            for (int i = 0; i < 3; ++i)
                v.v[i] = a.abs[i] - static_cast<double>(f.t[i]);
            if (!ps.originKnown)
            {
                if (ps.votes.size() < kMaxVotes)
                    ps.votes.push_back(v);
                if (ps.votes.size() >= 6 && (ps.votes.size() % 2) == 0 &&
                    math::Consensus(ps.votes.data(), ps.votes.size(), kVoteTol, 5, 0.7, ps.origin))
                    ps.originKnown = true;
            }
            else if (std::fabs(v.v[0] - ps.origin[0]) > kVoteTol || std::fabs(v.v[1] - ps.origin[1]) > kVoteTol ||
                     std::fabs(v.v[2] - ps.origin[2]) > kVoteTol)
            {
                ++g_stat.anchorMoved; // it moved without rotating (a lift): follow it
                for (int i = 0; i < 3; ++i)
                    a.abs[i] = static_cast<double>(f.t[i]) + ps.origin[i];
            }
            else
                ++g_stat.anchorAgree;
        }
    }
    if (ps.originKnown && !ps.fresh.empty())
        FlushFresh(ps);
}

DXGI_FORMAT SrvFormat(DXGI_FORMAT f)
{
    switch (f)
    {
    case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_D16_UNORM: return DXGI_FORMAT_R16_UNORM;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

void OpenRun(ID3D11DeviceContext* context, PassState& ps, int cascade, const D3D11_VIEWPORT& vp, UINT scale)
{
    Run& run = ps.run;
    run = Run{};
    run.cascade = cascade;
    run.vp = vp;
    run.scale = scale;
    g_openRuns.fetch_add(1);
    // The sun atlas: a square depth target of 2 x 2 square quadrants. The game's other shadow maps (512 x 512, one
    // viewport over the whole map) are left alone.
    ID3D11DepthStencilView* dsv = nullptr;
    context->OMGetRenderTargets(0, nullptr, &dsv);
    if (!dsv)
        return;
    ComPtr<ID3D11Resource> res;
    dsv->GetResource(&res);
    dsv->Release();
    ComPtr<ID3D11Texture2D> tex;
    if (!res || FAILED(res.As(&tex)))
        return;
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    const float w = vp.Width;
    const UINT hw = static_cast<UINT>(w) * scale;
    if (!(w >= 64.0f) || vp.Width != vp.Height || td.Width != td.Height || td.Width != hw * 2 ||
        (vp.TopLeftX != 0.0f && vp.TopLeftX != w) || (vp.TopLeftY != 0.0f && vp.TopLeftY != w) ||
        td.SampleDesc.Count != 1 || !(td.BindFlags & D3D11_BIND_SHADER_RESOURCE) ||
        SrvFormat(td.Format) == DXGI_FORMAT_UNKNOWN)
        return;
    run.hw = hw;
    run.atlas = res.Get();
    run.atlasFormat = td.Format;
    run.mode = Mode::Pending;
    run.masked = (g_s.mask.load(std::memory_order_relaxed) >> cascade) & 1u;
    // The game draws each cascade in one go. If it ever comes back to one it already redrew in this pass, the
    // second part must be drawn too (the capture taken at the end of the first part is replaced at the end of this one).
    if (ps.done[cascade] == Mode::Update)
    {
        run.mode = Mode::Update;
        run.reason = kShort;
    }
    if (!ps.active)
    {
        ps.active = true;
        if (g_activePasses.fetch_add(1) > 0)
        {
            // Two contexts are recording a shadow pass at once: the cache bookkeeping assumes one after the other.
            std::lock_guard lock(g_m);
            ++g_stat.overlaps;
            g_hold = kHoldPasses;
            for (auto& c : g_cache)
                c.valid = false;
        }
    }
}

// g_m held. Decides what a cached cascade does this pass; fills `out` for a reuse.
Reason Classify(PassState& ps, const Run& run, math::Reproj& out)
{
    const CacheInfo& c = g_cache[run.cascade];
    if (g_hold)
        return kOverlap;
    if (!ps.originKnown)
        return kNoOrigin;
    if (!c.valid || c.epoch != g_epoch)
        return kNoCache;
    if (c.atlas != run.atlas || c.size != run.hw || g_passes.CacheSize(run.cascade) != run.hw)
        return kAtlas;
    double vp[16], delta[3];
    for (int i = 0; i < 16; ++i)
        vp[i] = run.rows[i];
    for (int i = 0; i < 3; ++i)
        delta[i] = ps.origin[i] - c.origin[i];
    if (!math::BuildReproj(c.vp, vp, delta, out))
        return kNoMatrix;
    const math::Coverage cov = math::Evaluate(out.r, static_cast<double>(c.size));
    g_stat.lastExcess[run.cascade] = cov.excessTexels;
    g_stat.lastScaleMin[run.cascade] = cov.minScale;
    g_stat.lastScaleMax[run.cascade] = cov.maxScale;
    if (!cov.valid || cov.depthShiftTexels > 0.5)
        return kLight;
    if (cov.excessTexels > g_s.slack.load(std::memory_order_relaxed))
        return kCoverage;
    const double maxScale = std::max(1.01, static_cast<double>(g_s.maxScale.load(std::memory_order_relaxed)));
    if (cov.maxScale > maxScale || cov.minScale < 1.0 / maxScale)
        return kScale;
    const uint32_t interval = std::max(1u, g_s.interval.load(std::memory_order_relaxed));
    // Two cached cascades due in the same pass: the second waits for the next one (unless it is twice overdue).
    if (c.age >= interval && (!ps.intervalUpdate || c.age >= interval * 2))
    {
        ps.intervalUpdate = true;
        return kInterval;
    }
    return kNone;
}

void Decide(ID3D11DeviceContext* context, PassState& ps)
{
    Run& run = ps.run;
    std::lock_guard lock(g_m);
    math::Reproj rp;
    Reason why = g_passes.Ready() ? Classify(ps, run, rp) : kInternal;
    if (why == kNone)
    {
        const float s = static_cast<float>(run.scale);
        const float rect[4] = { run.vp.TopLeftX * s, run.vp.TopLeftY * s, run.vp.Width * s, run.vp.Height * s };
        Guard guard;
        prof::Scope scope(context, "suncache restore");
        ft::Count(ft::Ev::SunCacheRestore);
        if (!g_passes.Restore(context, run.cascade, rp, rect, g_s.slack.load(std::memory_order_relaxed),
                g_s.bias.load(std::memory_order_relaxed) * 1e-6f, kContinuity))
            why = kInternal;
    }
    run.reason = why;
    run.mode = why == kNone ? Mode::Reuse : Mode::Update;
}

// canDraw: the context still has the atlas bound as its depth target (a capture pass may be recorded).
void CloseRun(ID3D11DeviceContext* context, PassState& ps, bool canDraw)
{
    Run& run = ps.run;
    if (run.cascade < 0)
        return;
    g_openRuns.fetch_sub(1);
    if (run.mode != Mode::Off)
    {
        std::lock_guard lock(g_m);
        const int c = run.cascade;
        const bool matrix = run.vpReads >= 2;
        // Frame-to-frame motion of the cascade (statistics; the lead reads them to choose the keys).
        if (matrix && ps.originKnown)
        {
            Motion& mo = g_motion[c];
            double vp[16];
            for (int i = 0; i < 16; ++i)
                vp[i] = run.rows[i];
            if (mo.valid && mo.epoch == g_epoch)
            {
                double delta[3];
                for (int i = 0; i < 3; ++i)
                    delta[i] = ps.origin[i] - mo.origin[i];
                math::Reproj rp;
                if (math::BuildReproj(mo.vp, vp, delta, rp))
                {
                    const math::Coverage cov = math::Evaluate(rp.r, static_cast<double>(run.hw));
                    if (cov.valid)
                    {
                        g_stat.motionSum[c] += cov.excessTexels;
                        g_stat.motionMax[c] = std::max(g_stat.motionMax[c], cov.excessTexels);
                        g_stat.lightShiftMax[c] = std::max(g_stat.lightShiftMax[c], cov.depthShiftTexels);
                        ++g_stat.motionCount[c];
                    }
                }
            }
            std::memcpy(mo.vp, vp, sizeof(vp));
            std::memcpy(mo.origin, ps.origin, sizeof(mo.origin));
            mo.epoch = g_epoch;
            mo.valid = true;
        }
        if (run.masked && g_s.enabled.load(std::memory_order_relaxed))
        {
            if (run.mode == Mode::Pending)
            {
                // Closed before a decision (fewer draws than it takes): everything was drawn, so it can be captured.
                run.mode = Mode::Update;
                run.reason = kShort;
            }
            if (run.mode == Mode::Update)
            {
                CacheInfo& info = g_cache[c];
                bool ok = canDraw && matrix && ps.originKnown && !g_hold && g_passes.Ready();
                if (ok)
                {
                    ComPtr<ID3D11Device> device;
                    context->GetDevice(&device);
                    if (!g_atlasSrv.contains(run.atlas))
                    {
                        g_atlasSrv.clear(); // an older atlas (resolution change): drop our reference to it
                        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
                        sd.Format = SrvFormat(run.atlasFormat);
                        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                        sd.Texture2D.MipLevels = 1;
                        ComPtr<ID3D11ShaderResourceView> made;
                        if (device && SUCCEEDED(device->CreateShaderResourceView(run.atlas, &sd, &made)))
                            g_atlasSrv.emplace(run.atlas, made);
                    }
                    const auto found = g_atlasSrv.find(run.atlas);
                    ID3D11ShaderResourceView* atlasSrv = found != g_atlasSrv.end() ? found->second.Get() : nullptr;
                    ok = atlasSrv && device && g_passes.EnsureCache(device.Get(), c, run.hw);
                    if (ok)
                    {
                        Guard guard;
                        prof::Scope scope(context, "suncache capture");
                        ft::Count(ft::Ev::SunCacheCapture);
                        ok = g_passes.Capture(context, atlasSrv, c, static_cast<UINT>(run.vp.TopLeftX) * run.scale,
                            static_cast<UINT>(run.vp.TopLeftY) * run.scale);
                    }
                }
                if (ok)
                {
                    info.valid = true;
                    for (int i = 0; i < 16; ++i)
                        info.vp[i] = run.rows[i];
                    std::memcpy(info.origin, ps.origin, sizeof(info.origin));
                    info.epoch = g_epoch;
                    info.atlas = run.atlas;
                    info.size = run.hw;
                    info.age = 0;
                    ++g_stat.updated[c];
                }
                else
                {
                    info.valid = false;
                    ++g_stat.failedCaptures;
                }
                ++g_stat.reasons[run.reason];
            }
            else if (run.mode == Mode::Reuse)
            {
                ++g_stat.reused[c];
                g_stat.skipped += run.skipped;
            }
            ps.done[c] = run.mode;
        }
    }
    run = Run{};
}

void EndPass(ID3D11DeviceContext* context, PassState& ps)
{
    if (ps.run.cascade >= 0)
        CloseRun(context, ps, true);
    if (!ps.active)
        return;
    g_activePasses.fetch_sub(1);
    std::lock_guard lock(g_m);
    ++g_stat.passes;
    g_presentsSincePass = 0;
    if (ps.originKnown)
    {
        ++g_stat.passesWithOrigin;
        g_failPasses = 0;
        FlushFresh(ps);
    }
    else if (ps.votes.empty())
    {
        // Nothing we know was drawn (first pass, or a new area): start a new epoch at this pass. Caches of the old
        // epoch are unusable (their origin is unrelated).
        if (!ps.fresh.empty())
        {
            ++g_epoch;
            ++g_stat.epochs;
            g_anchors.clear();
            ps.origin[0] = ps.origin[1] = ps.origin[2] = 0.0;
            FlushFresh(ps);
        }
    }
    else if (ps.votes.size() < 6 && math::Consensus(ps.votes.data(), ps.votes.size(), kVoteTol, 2, 0.7, ps.origin))
    {
        // Too few known casters for an in-pass decision, but they agree: enough to register this pass's casters,
        // so the next pass has more to vote with.
        g_failPasses = 0;
        ps.originKnown = true;
        FlushFresh(ps);
    }
    else
    {
        ++g_stat.noConsensus;
        if (++g_failPasses > 30)
        {
            ++g_epoch;
            ++g_stat.epochs;
            g_anchors.clear();
            g_failPasses = 0;
        }
    }
    for (auto& c : g_cache)
        if (c.valid)
            ++c.age;
    if (g_hold)
        --g_hold;
    const uint64_t id = g_passId++;
    ps = PassState{};
    ps.id = id;
}

void LoadSettings()
{
    const std::wstring ini = (g_root / "dsr_shadow.ini").wstring();
    const auto real = [&](const wchar_t* key, const wchar_t* fallback) {
        wchar_t text[64]{};
        GetPrivateProfileStringW(L"Shadow", key, fallback, text, 64, ini.c_str());
        return static_cast<float>(_wtof(text));
    };
    const bool enabled = GetPrivateProfileIntW(L"Shadow", L"FarCascadeCache", 0, ini.c_str()) != 0;
    const bool stats = GetPrivateProfileIntW(L"Shadow", L"FarCascadeStats", 0, ini.c_str()) != 0;
    const UINT mask = GetPrivateProfileIntW(L"Shadow", L"FarCascadeMask", 8, ini.c_str()) & 15u;
    const UINT interval = std::clamp<UINT>(GetPrivateProfileIntW(L"Shadow", L"FarCascadeInterval", 4, ini.c_str()), 1, 100000);
    const float slack = std::clamp(real(L"FarCascadeSlack", L"16"), 0.0f, 100000.0f);
    const float maxScale = std::clamp(real(L"FarCascadeMaxScale", L"1.5"), 1.01f, 1000.0f);
    const float bias = std::clamp(real(L"FarCascadeBias", L"0"), -100000.0f, 100000.0f);
    const bool changed = enabled != g_s.enabled.load() || stats != g_s.stats.load() || mask != g_s.mask.load() ||
        interval != g_s.interval.load() || slack != g_s.slack.load() || maxScale != g_s.maxScale.load() ||
        bias != g_s.bias.load();
    const bool wasEnabled = g_s.enabled.exchange(enabled);
    const UINT oldMask = g_s.mask.exchange(mask);
    g_s.stats = stats;
    g_s.interval = interval;
    g_s.slack = slack;
    g_s.maxScale = maxScale;
    g_s.bias = bias;
    if (wasEnabled != enabled || oldMask != mask)
    {
        std::lock_guard lock(g_m);
        for (unsigned c = 0; c < 4; ++c)
        {
            g_cache[c].valid = false;
            if (!enabled || !((mask >> c) & 1u))
                g_passes.DropCache(c);
        }
        if (!enabled)
            g_atlasSrv.clear();
    }
    if (changed)
    {
        std::ostringstream t;
        t << "FarCascadeCache " << enabled << ", mask " << mask << ", interval " << interval << ", slack " << slack
          << " texels, max scale " << maxScale << ", bias " << bias << "e-6, stats " << stats;
        Log(t.str());
    }
}

void Report()
{
    Stats s;
    size_t anchors;
    uint64_t epoch;
    {
        std::lock_guard lock(g_m);
        s = g_stat;
        const Stats keep = g_stat;
        g_stat = Stats{};
        for (int c = 0; c < 4; ++c)
        {
            g_stat.lastExcess[c] = keep.lastExcess[c];
            g_stat.lastScaleMin[c] = keep.lastScaleMin[c];
            g_stat.lastScaleMax[c] = keep.lastScaleMax[c];
        }
        anchors = g_anchors.size();
        epoch = g_epoch;
    }
    const double passes = static_cast<double>(std::max<uint64_t>(s.passes, 1));
    std::ostringstream t;
    t << std::fixed << std::setprecision(1) << s.passes << " shadow passes: atlas draws/pass by cascade "
      << s.draws[0] / passes << "/" << s.draws[1] / passes << "/" << s.draws[2] / passes << "/" << s.draws[3] / passes;
    if (g_s.stats.load())
        t << " (skinned " << s.skinned[0] / passes << "/" << s.skinned[1] / passes << "/" << s.skinned[2] / passes << "/"
          << s.skinned[3] / passes << ")";
    if (g_s.enabled.load())
    {
        t << "; cache mask " << g_s.mask.load() << " interval " << g_s.interval.load() << ": reused "
          << s.reused[0] << "/" << s.reused[1] << "/" << s.reused[2] << "/" << s.reused[3] << ", redrawn "
          << s.updated[0] << "/" << s.updated[1] << "/" << s.updated[2] << "/" << s.updated[3] << " (";
        bool first = true;
        for (int r = 1; r < kReasons; ++r)
            if (s.reasons[r])
            {
                t << (first ? "" : ", ") << kReasonNames[r] << " " << s.reasons[r];
                first = false;
            }
        t << (first ? "none" : "") << "), draws skipped " << s.skipped << " (" << s.skipped / passes
          << "/pass), captures failed " << s.failedCaptures << "; last reuse check by cascade (excess texels, scale):";
        t << std::setprecision(2);
        for (int c = 0; c < 4; ++c)
            if ((g_s.mask.load() >> c) & 1u)
                t << " c" << c << " " << s.lastExcess[c] << ", " << s.lastScaleMin[c] << ".." << s.lastScaleMax[c];
        t << std::setprecision(1);
    }
    t << "; origin: found in " << s.passesWithOrigin << " passes, no majority in " << s.noConsensus << ", new epochs "
      << s.epochs << " (now " << epoch << "), casters followed " << anchors << " (checks agree " << s.anchorAgree
      << ", moved " << s.anchorMoved << ", placed more than once " << s.anchorAmbiguous << "); overlapping passes "
      << s.overlaps << ", gaps " << s.gaps << "; cascade motion per frame (texels past the previous frame, avg/max):";
    t << std::setprecision(2);
    for (int c = 0; c < 4; ++c)
    {
        const double n = static_cast<double>(std::max<uint64_t>(s.motionCount[c], 1));
        t << " c" << c << " " << s.motionSum[c] / n << "/" << s.motionMax[c];
    }
    t << "; light shift max (texels) " << s.lightShiftMax[0] << "/" << s.lightShiftMax[1] << "/" << s.lightShiftMax[2]
      << "/" << s.lightShiftMax[3];
    Log(t.str());
}
}

bool Guarded() { return t_guard != 0; }
Guard::Guard() { ++t_guard; }
Guard::~Guard() { --t_guard; }

void Configure(const std::filesystem::path& root, LogFn log, ConstantsFn constants)
{
    g_root = root;
    g_log = log;
    g_constants = constants;
    LoadSettings();
}

bool OnDraw(ID3D11DeviceContext* context, SkinnedFn skinned)
{
    if (t_guard)
        return false;
    const bool enabled = g_s.enabled.load(std::memory_order_relaxed);
    const bool stats = g_s.stats.load(std::memory_order_relaxed);
    if (!enabled && !stats && g_openRuns.load(std::memory_order_relaxed) == 0)
        return false;
    D3D11_VIEWPORT vp{};
    UINT scale = 1;
    if (!shadow::ShadowBound(context, &vp, &scale))
    {
        // A draw outside the shadow pass with a cascade still open: the target change was not seen. Too late to
        // capture (the atlas is no longer bound).
        if (g_openRuns.load(std::memory_order_relaxed) != 0)
            if (PassState* ps = State(context, false); ps && ps->run.cascade >= 0)
                CloseRun(context, *ps, false);
        return false;
    }
    if (!enabled && !stats)
        return false;
    PassState& ps = *State(context, true);
    const int cascade = (vp.TopLeftX > 0.0f ? 1 : 0) + (vp.TopLeftY > 0.0f ? 2 : 0);
    if (ps.run.cascade != cascade || ps.run.vp.TopLeftX != vp.TopLeftX || ps.run.vp.TopLeftY != vp.TopLeftY ||
        ps.run.vp.Width != vp.Width || ps.run.vp.Height != vp.Height)
    {
        if (ps.run.cascade >= 0)
            CloseRun(context, ps, true);
        OpenRun(context, ps, cascade, vp, scale);
    }
    Run& run = ps.run;
    if (run.mode == Mode::Off)
        return false;
    ++run.draws;
    // Counters are racy by design (statistics only).
    ++g_stat.draws[cascade];
    if (stats && skinned && skinned(context))
        ++g_stat.skinned[cascade];
    if (run.mode == Mode::Reuse)
    {
        ++run.skipped;
        return true;
    }

    // The caster constants are needed for: this cascade's matrix (two equal reads), the origin vote, table upkeep.
    const bool wantMatrix = run.vpReads < 2;
    // Until the origin is known every caster votes; after that every 8th draw (a different eighth each pass) keeps
    // the table current across all cascades, so a turn of the camera still finds casters it knows.
    const bool wantTouch = !ps.originKnown ? ps.touches < kMaxTouchesUnknown
        : ps.upkeep < kUpkeepTouches && ((run.draws + ps.id) & 7u) == 0;
    if (wantMatrix || wantTouch)
    {
        float cb[kCbFloats];
        if (ReadConstants(context, cb))
        {
            if (wantMatrix)
            {
                if (run.vpReads > 0 && std::memcmp(run.rows, cb, sizeof(run.rows)) == 0)
                    ++run.vpReads;
                else
                {
                    std::memcpy(run.rows, cb, sizeof(run.rows));
                    run.vpReads = 1;
                }
            }
            if (wantTouch && !(skinned && skinned(context)))
            {
                ++(ps.originKnown ? ps.upkeep : ps.touches);
                Touch(context, ps, cb);
            }
        }
        else if (wantTouch && !ps.originKnown)
            ++ps.touches;
    }
    if (!enabled || !run.masked || run.mode != Mode::Pending)
        return false;
    ++run.pending;
    if (run.vpReads >= 2 && (ps.originKnown || run.pending >= kMaxPending))
    {
        Decide(context, ps);
        if (run.mode == Mode::Reuse)
        {
            ++run.skipped;
            return true;
        }
    }
    else if (run.pending >= kMaxPending)
    {
        run.mode = Mode::Update;
        run.reason = kNoMatrix;
    }
    return false;
}

void OnTargetsChanging(ID3D11DeviceContext* context)
{
    if (t_guard || g_openRuns.load(std::memory_order_relaxed) == 0)
        return;
    if (PassState* ps = State(context, false); ps && ps->run.cascade >= 0)
        CloseRun(context, *ps, shadow::ShadowBound(context, nullptr, nullptr));
}

void OnFinish(ID3D11DeviceContext* context)
{
    if (t_guard || (g_openRuns.load(std::memory_order_relaxed) == 0 && g_activePasses.load(std::memory_order_relaxed) == 0))
        return;
    if (PassState* ps = State(context, false))
        EndPass(context, *ps);
}

void OnPresent(ID3D11DeviceContext* immediate)
{
    if (!g_log)
        return;
    // A shadow pass recorded on the immediate context ends here.
    if (immediate)
        OnFinish(immediate);
    const uint64_t frame = g_presents++;
    static IniStamp stamp; // present thread only
    if (frame % 120 == 0 && stamp.Changed(g_root / "dsr_shadow.ini"))
        LoadSettings();
    const bool enabled = g_s.enabled.load();
    if (enabled && immediate)
    {
        std::lock_guard lock(g_m);
        if (!g_passes.Ready() && !g_passesFailed)
        {
            ComPtr<ID3D11Device> device;
            immediate->GetDevice(&device);
            std::string error;
            if (!device || !g_passes.Create(device.Get(), &error))
            {
                g_passesFailed = true;
                Log("shader setup failed, the cache stays off: " + error);
            }
            else
                Log("ready");
        }
        if (++g_presentsSincePass == kGapPresents)
        {
            ++g_stat.gaps;
            for (auto& c : g_cache)
                c.valid = false;
        }
    }
    if ((enabled || g_s.stats.load()) && frame % 600 == 599)
        Report();
}
}
