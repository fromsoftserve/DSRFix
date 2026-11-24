// Split RC tracer: per-frame GPU passes (docs/rc-tracer.md). Registered with the probe core as the trace hook.
#include "rc_trace.h"
#include "rc_internal.h"
#include "rc_voxel.h"
#include "point_shadow.h"

#include "rc/generated/g_rcDeposit.h"
#include "rc/generated/g_rcHiZCopy.h"
#include "rc/generated/g_rcHiZReduce.h"
#include "rc/generated/g_rcLightList.h"
#include "rc/generated/g_rcLitShadow.h"
#include "rc/generated/g_rcTraceDebugPS.h"
#include "rc/generated/g_rcTraceDebugVS.h"
#include "rc/generated/g_rcVoxelClear.h"
#include "rc/generated/g_rcVoxelInject.h"
#include "rc/generated/g_rcVoxelUpdate.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <vector>

namespace rctrace
{
namespace
{
using Microsoft::WRL::ComPtr;

struct Shaders
{
    ComPtr<ID3D11ComputeShader> clear, inject, update, hizCopy, hizReduce, lightList, deposit, litShadow;
    ComPtr<ID3D11VertexShader> debugVs;
    ComPtr<ID3D11PixelShader> debugPs;
    bool tried = false, ok = false;
} g_sh;

// Hi-Z (own chain: SSSR builds its own later in the frame).
struct HiZ
{
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> all;
    std::vector<ComPtr<ID3D11ShaderResourceView>> mipSrv;
    std::vector<ComPtr<ID3D11UnorderedAccessView>> mipUav;
    std::vector<std::pair<UINT, UINT>> mipSize;
    UINT width = 0, height = 0;
} g_hiz;

rc::RawBuffer g_lightList;

// Deposit diagnostics (u5, layout in rc_trace_passes.hlsl): cleared per frame, read back kReadbackSlots later.
constexpr UINT kStatWords = 32;
rc::RawBuffer g_stats;
std::array<ComPtr<ID3D11Buffer>, 3> g_statsStaging;
std::array<bool, 3> g_statsPending{};
std::array<uint64_t, kStatWords> g_statsSum{};
uint64_t g_statsFrames = 0;
// Scroll activity accumulated over the log interval.
uint64_t g_scrollMoved = 0, g_scrollResets = 0, g_scrollFrames = 0;
constexpr int kReadbackSlots = 3;
struct Readback
{
    ComPtr<ID3D11Buffer> staging;
    double cam[3]{};
    bool pending = false;
};
std::array<Readback, kReadbackSlots> g_readback;

ComPtr<ID3D11Texture2D> g_litTex;
ComPtr<ID3D11ShaderResourceView> g_litSrv;
ComPtr<ID3D11UnorderedAccessView> g_litUav;
UINT g_litW = 0, g_litH = 0;
uint64_t g_litFrame = 0;
bool g_litValid = false;

ID3D11Texture2D* g_dbgColor = nullptr;
ComPtr<ID3D11RenderTargetView> g_dbgRtv;
ComPtr<ID3D11Texture2D> g_dbgCopy;
ComPtr<ID3D11ShaderResourceView> g_dbgCopySrv;

// GPU timestamps: own ring (the core's Mark budget is shared with the other stages).
constexpr int kTimerFrames = 4;
constexpr int kMaxStamps = 12;
struct TimerFrame
{
    ComPtr<ID3D11Query> disjoint;
    std::array<ComPtr<ID3D11Query>, kMaxStamps> stamps;
    std::array<const char*, kMaxStamps> names{};
    int count = 0;
    bool pending = false;
};
std::array<TimerFrame, kTimerFrames> g_timers;
int g_timerIndex = 0;
TimerFrame* g_timer = nullptr;
struct TimerSum
{
    const char* name;
    double ms;
};
std::vector<TimerSum> g_timerSums;
uint64_t g_timerSamples = 0;
uint64_t g_frames = 0;
bool g_failedLogged = false;

void Fail(const std::string& what)
{
    if (!g_failedLogged)
        rcv::LogLine(what);
    g_failedLogged = true;
}

bool EnsureShaders(ID3D11Device* d)
{
    if (g_sh.tried)
        return g_sh.ok;
    g_sh.tried = true;
    g_sh.ok = SUCCEEDED(d->CreateComputeShader(g_rcVoxelClear, sizeof(g_rcVoxelClear), nullptr, &g_sh.clear)) &&
        SUCCEEDED(d->CreateComputeShader(g_rcVoxelInject, sizeof(g_rcVoxelInject), nullptr, &g_sh.inject)) &&
        SUCCEEDED(d->CreateComputeShader(g_rcVoxelUpdate, sizeof(g_rcVoxelUpdate), nullptr, &g_sh.update)) &&
        SUCCEEDED(d->CreateComputeShader(g_rcHiZCopy, sizeof(g_rcHiZCopy), nullptr, &g_sh.hizCopy)) &&
        SUCCEEDED(d->CreateComputeShader(g_rcHiZReduce, sizeof(g_rcHiZReduce), nullptr, &g_sh.hizReduce)) &&
        SUCCEEDED(d->CreateComputeShader(g_rcLightList, sizeof(g_rcLightList), nullptr, &g_sh.lightList)) &&
        SUCCEEDED(d->CreateComputeShader(g_rcDeposit, sizeof(g_rcDeposit), nullptr, &g_sh.deposit)) &&
        SUCCEEDED(d->CreateComputeShader(g_rcLitShadow, sizeof(g_rcLitShadow), nullptr, &g_sh.litShadow)) &&
        SUCCEEDED(d->CreateVertexShader(g_rcTraceDebugVS, sizeof(g_rcTraceDebugVS), nullptr, &g_sh.debugVs)) &&
        SUCCEEDED(d->CreatePixelShader(g_rcTraceDebugPS, sizeof(g_rcTraceDebugPS), nullptr, &g_sh.debugPs));
    if (!g_sh.ok)
        rcv::LogLine("tracer shader creation failed");
    return g_sh.ok;
}

bool EnsureHiZ(ID3D11Device* d, UINT w, UINT h)
{
    if (g_hiz.tex && g_hiz.width == w && g_hiz.height == h)
        return true;
    g_hiz = HiZ{};
    UINT mips = 1;
    while ((std::max(w, h) >> mips) > 0)
        ++mips;
    D3D11_TEXTURE2D_DESC t{};
    t.Width = w;
    t.Height = h;
    t.MipLevels = mips;
    t.ArraySize = 1;
    t.Format = DXGI_FORMAT_R32_FLOAT;
    t.SampleDesc.Count = 1;
    t.Usage = D3D11_USAGE_DEFAULT;
    t.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(d->CreateTexture2D(&t, nullptr, &g_hiz.tex)) ||
        FAILED(d->CreateShaderResourceView(g_hiz.tex.Get(), nullptr, &g_hiz.all)))
        return false;
    for (UINT m = 0; m < mips; ++m)
    {
        D3D11_SHADER_RESOURCE_VIEW_DESC s{};
        s.Format = t.Format;
        s.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        s.Texture2D.MostDetailedMip = m;
        s.Texture2D.MipLevels = 1;
        D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = t.Format;
        u.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        u.Texture2D.MipSlice = m;
        ComPtr<ID3D11ShaderResourceView> srv;
        ComPtr<ID3D11UnorderedAccessView> uav;
        if (FAILED(d->CreateShaderResourceView(g_hiz.tex.Get(), &s, &srv)) ||
            FAILED(d->CreateUnorderedAccessView(g_hiz.tex.Get(), &u, &uav)))
            return false;
        g_hiz.mipSrv.push_back(srv);
        g_hiz.mipUav.push_back(uav);
        g_hiz.mipSize.push_back({ std::max(w >> m, 1u), std::max(h >> m, 1u) });
    }
    g_hiz.width = w;
    g_hiz.height = h;
    return true;
}

bool EnsureLightList(ID3D11Device* d, ID3D11DeviceContext* c)
{
    if (g_lightList.buffer)
        return true;
    if (!rc::CreateRaw(d, rcv::kLightListBytes, g_lightList))
        return false;
    const UINT zero[4] = {};
    c->ClearUnorderedAccessViewUint(g_lightList.uav.Get(), zero);
    D3D11_BUFFER_DESC b{};
    b.ByteWidth = rcv::kLightListBytes;
    b.Usage = D3D11_USAGE_STAGING;
    b.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for (Readback& r : g_readback)
        if (FAILED(d->CreateBuffer(&b, nullptr, &r.staging)))
            return false;
    if (!rc::CreateRaw(d, kStatWords * 4, g_stats))
        return false;
    b.ByteWidth = kStatWords * 4;
    for (auto& s : g_statsStaging)
        if (FAILED(d->CreateBuffer(&b, nullptr, &s)))
            return false;
    return true;
}

bool EnsureLitShadow(ID3D11Device* d, UINT w, UINT h)
{
    const UINT hw = (w + 1) / 2, hh = (h + 1) / 2;
    if (g_litTex && g_litW == hw && g_litH == hh)
        return true;
    g_litTex.Reset();
    g_litSrv.Reset();
    g_litUav.Reset();
    D3D11_TEXTURE2D_DESC t{};
    t.Width = hw;
    t.Height = hh;
    t.MipLevels = 1;
    t.ArraySize = 1;
    t.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    t.SampleDesc.Count = 1;
    t.Usage = D3D11_USAGE_DEFAULT;
    t.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(d->CreateTexture2D(&t, nullptr, &g_litTex)) ||
        FAILED(d->CreateShaderResourceView(g_litTex.Get(), nullptr, &g_litSrv)) ||
        FAILED(d->CreateUnorderedAccessView(g_litTex.Get(), nullptr, &g_litUav)))
        return false;
    g_litW = hw;
    g_litH = hh;
    return true;
}

// --- Timers ---

void TimerBegin(ID3D11Device* d, ID3D11DeviceContext* c)
{
    TimerFrame& f = g_timers[g_timerIndex];
    g_timer = nullptr;
    if (f.pending)
        return; // still in flight: skip timing this frame
    if (!f.disjoint)
    {
        D3D11_QUERY_DESC q{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
        if (FAILED(d->CreateQuery(&q, &f.disjoint)))
            return;
        q.Query = D3D11_QUERY_TIMESTAMP;
        for (auto& s : f.stamps)
            if (FAILED(d->CreateQuery(&q, &s)))
                return;
    }
    c->Begin(f.disjoint.Get());
    f.count = 0;
    g_timer = &f;
}

void Stamp(ID3D11DeviceContext* c, const char* name)
{
    if (!g_timer || g_timer->count >= kMaxStamps)
        return;
    g_timer->names[g_timer->count] = name;
    c->End(g_timer->stamps[g_timer->count++].Get());
}

void TimerEnd(ID3D11DeviceContext* c)
{
    if (!g_timer)
        return;
    c->End(g_timer->disjoint.Get());
    g_timer->pending = true;
    g_timer = nullptr;
    g_timerIndex = (g_timerIndex + 1) % kTimerFrames;
}

void CollectTimers(ID3D11DeviceContext* c)
{
    for (TimerFrame& f : g_timers)
    {
        if (!f.pending)
            continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        if (c->GetData(f.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
            continue;
        std::array<UINT64, kMaxStamps> t{};
        bool ready = true;
        for (int i = 0; i < f.count && ready; ++i)
            ready = c->GetData(f.stamps[i].Get(), &t[i], sizeof(UINT64), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
        if (!ready)
            continue;
        f.pending = false;
        if (dj.Disjoint || dj.Frequency == 0 || f.count < 2)
            continue;
        for (int i = 1; i < f.count; ++i)
        {
            const double ms = double(t[i] - t[i - 1]) * 1000.0 / double(dj.Frequency);
            auto it = std::find_if(g_timerSums.begin(), g_timerSums.end(),
                [&](const TimerSum& s) { return std::strcmp(s.name, f.names[i]) == 0; });
            if (it == g_timerSums.end())
                g_timerSums.push_back({ f.names[i], ms });
            else
                it->ms += ms;
        }
        const double total = double(t[f.count - 1] - t[0]) * 1000.0 / double(dj.Frequency);
        auto it = std::find_if(g_timerSums.begin(), g_timerSums.end(),
            [](const TimerSum& s) { return std::strcmp(s.name, "total") == 0; });
        if (it == g_timerSums.end())
            g_timerSums.push_back({ "total", total });
        else
            it->ms += total;
        ++g_timerSamples;
    }
}

void LogTraceStats()
{
    if (!g_statsFrames)
        return;
    const auto& v = g_statsSum;
    uint64_t voxelHits = 0;
    for (int i = 0; i < 8; ++i)
        voxelHits += v[i];
    std::ostringstream t;
    t.setf(std::ios::fixed);
    t.precision(1);
    t << "voxel hits/frame " << double(voxelHits) / double(g_statsFrames) << ", t histogram % (<0.25/0.5/1/2/4/8/16/>16 m)";
    for (int i = 0; i < 8; ++i)
        t << (i ? "/" : " ") << (voxelHits ? 100.0 * double(v[i]) / double(voxelHits) : 0.0);
    t << ", by level %";
    for (int i = 0; i < 4; ++i)
        t << (i ? "/" : " ") << (voxelHits ? 100.0 * double(v[8 + i]) / double(voxelHits) : 0.0);
    t.precision(2);
    t << ", mean t " << (voxelHits ? double(v[12]) / 100.0 / double(voxelHits) : 0.0) << " m, within 2 start voxels "
      << (voxelHits ? 100.0 * double(v[14]) / double(voxelHits) : 0.0) << "%";
    rcv::LogLine(t.str());
    const double nearHits = double(v[14]);
    const auto pct = [&](uint64_t x) { return nearHits > 0.0 ? 100.0 * double(x) / nearHits : 0.0; };
    std::ostringstream u;
    u.setf(std::ios::fixed);
    u.precision(1);
    u << "near voxel hits: after screen MISS " << pct(v[15]) << "% / HANDOFF " << pct(v[16]) << "%, origin floor-like "
      << pct(v[17]) << "%, inside leading occupied run " << pct(v[18]) << "%, character origin " << pct(v[19])
      << "%, start level " << pct(v[20]) << "/" << pct(v[21]) << "/" << pct(v[22]) << "/" << pct(v[23])
      << "%; rays/frame " << double(v[24]) / double(g_statsFrames) << ", voxel marches "
      << (v[24] ? 100.0 * double(v[25]) / double(v[24]) : 0.0) << "%";
    rcv::LogLine(u.str());
    g_statsSum = {};
    g_statsFrames = 0;
}

void LogStats(const rcv::Settings& s, bool lights)
{
    std::ostringstream t;
    t.setf(std::ios::fixed);
    t.precision(3);
    t << "gpu ms (avg of " << g_timerSamples << "):";
    for (const TimerSum& ts : g_timerSums)
        t << " " << ts.name << " " << (g_timerSamples ? ts.ms / double(g_timerSamples) : 0.0);
    g_timerSums.clear();
    g_timerSamples = 0;
    rcv::LogLine(t.str());
    const rcv::ReplayStats r = rcv::TakeReplayStats();
    std::ostringstream u;
    u << "replay (since last line) seen " << r.seen[0] << "/" << r.seen[1] << "/" << r.seen[2] << "/" << r.seen[3]
      << " replayed " << r.replayed[0] << "/" << r.replayed[1] << "/" << r.replayed[2] << "/" << r.replayed[3]
      << " (max " << r.maxPerFrame << " in one frame, stride " << r.stride << ", thin " << r.thin << "), skipped skinned " << r.skippedSkinned << " alpha " << r.skippedAlpha << " vsCb "
      << r.skippedVsCb << ", camera cb updates " << r.cameraUpdates << "; input layouts " << r.layoutsSkinned
      << " skinned of " << r.layoutsSeen << (r.layoutHook ? "" : " (layout hook NOT installed)") << "; scroll: "
      << g_scrollMoved << " level moves, " << g_scrollResets << " resets over " << g_scrollFrames
      << " frames; game lights " << (lights ? "bound" : "not seen");
    g_scrollMoved = g_scrollResets = g_scrollFrames = 0;
    const rcv::LitSample lit = rcv::LatestLitSample();
    u.setf(std::ios::fixed);
    u.precision(3);
    if (lit.valid)
        u << "; lit sample frame " << lit.frame << " shadowLightDir " << lit.shadowLightDir[0] << ","
          << lit.shadowLightDir[1] << "," << lit.shadowLightDir[2] << " exposure " << lit.exposure;
    else
        u << "; no lit sample yet";
    rcv::LogLine(u.str());
    if (rcv::Tagging(s))
        rcv::LogLine(rcv::TagReport());
    LogTraceStats();
}

// --- Debug view: drawn over the TAA input colour (before merge/composite). ---

void DrawDebug(const rc::PassContext& pass, ID3D11ShaderResourceView* lightList)
{
    ID3D11DeviceContext* c = pass.context;
    ComPtr<ID3D11Resource> res;
    pass.color->GetResource(&res);
    ComPtr<ID3D11Texture2D> color;
    if (!res || FAILED(res.As(&color)))
        return;
    D3D11_TEXTURE2D_DESC desc{};
    color->GetDesc(&desc);
    if (color.Get() != g_dbgColor)
    {
        g_dbgRtv.Reset();
        g_dbgCopy.Reset();
        g_dbgCopySrv.Reset();
        g_dbgColor = nullptr;
        D3D11_TEXTURE2D_DESC cd = desc;
        cd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        cd.MiscFlags = 0;
        cd.CPUAccessFlags = 0;
        cd.Usage = D3D11_USAGE_DEFAULT;
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        pass.color->GetDesc(&sd);
        if (!(desc.BindFlags & D3D11_BIND_RENDER_TARGET) ||
            FAILED(pass.device->CreateRenderTargetView(color.Get(), nullptr, &g_dbgRtv)) ||
            FAILED(pass.device->CreateTexture2D(&cd, nullptr, &g_dbgCopy)) ||
            FAILED(pass.device->CreateShaderResourceView(g_dbgCopy.Get(), &sd, &g_dbgCopySrv)))
        {
            Fail("debug view: TAA input colour is not render-targetable/copyable");
            g_dbgRtv.Reset();
            return;
        }
        g_dbgColor = color.Get();
    }
    c->CopyResource(g_dbgCopy.Get(), color.Get());
    ID3D11RenderTargetView* rtv = g_dbgRtv.Get();
    c->OMSetRenderTargets(1, &rtv, nullptr);
    c->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    c->OMSetDepthStencilState(nullptr, 0);
    const D3D11_VIEWPORT vp{ 0.0f, 0.0f, float(desc.Width), float(desc.Height), 0.0f, 1.0f };
    c->RSSetViewports(1, &vp);
    c->RSSetState(nullptr);
    c->IASetInputLayout(nullptr);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(g_sh.debugVs.Get(), nullptr, 0);
    c->HSSetShader(nullptr, nullptr, 0);
    c->DSSetShader(nullptr, nullptr, 0);
    c->GSSetShader(nullptr, nullptr, 0);
    c->PSSetShader(g_sh.debugPs.Get(), nullptr, 0);
    rcv::VoxelResources& v = rcv::Resources();
    ID3D11ShaderResourceView* srvs[15] = {};
    srvs[0] = pass.depth;
    srvs[1] = pass.gbuffer;
    srvs[3] = g_dbgCopySrv.Get();
    srvs[8] = v.occSrv.Get();
    srvs[9] = v.radSrv.Get();
    srvs[12] = g_hiz.all.Get();
    srvs[14] = lightList;
    c->PSSetShaderResources(0, 15, srvs);
    ID3D11Buffer* cbs[3] = { pass.res->frameCb.Get(), pass.res->passCb.Get(), v.constants.Get() };
    c->PSSetConstantBuffers(0, 3, cbs);
    c->Draw(3, 0);
    ID3D11ShaderResourceView* none[15] = {};
    c->PSSetShaderResources(0, 15, none);
    ID3D11Buffer* noCb[3] = {};
    c->PSSetConstantBuffers(0, 3, noCb);
    ID3D11RenderTargetView* noRtv = nullptr;
    c->OMSetRenderTargets(1, &noRtv, nullptr);
}

UINT Groups(UINT n, UINT size)
{
    return (n + size - 1) / size;
}

bool RecordTrace(const rc::PassContext& pass)
{
    const rcv::Settings& s = rcv::LoadSettings(pass.root);
    if (!s.enabled)
        return true;
    ID3D11DeviceContext* c = pass.context;
    ID3D11Device* d = pass.device;
    if (!EnsureShaders(d) || !rcv::EnsureResources(d, s) || !EnsureHiZ(d, pass.width, pass.height) ||
        !EnsureLightList(d, c))
    {
        Fail("tracer resources unavailable");
        return false;
    }
    ++g_frames;
    CollectTimers(c);
    if (s.diagnostics)
        TimerBegin(d, c);
    Stamp(c, "begin");

    // Light list readback from kReadbackSlots frames ago (referenced lights, for lit-shadow tagging).
    const int slot = int(pass.frameIndex % kReadbackSlots);
    if (g_readback[slot].pending)
    {
        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(c->Map(g_readback[slot].staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m)))
        {
            const auto* header = static_cast<const uint32_t*>(m.pData);
            const uint32_t count = std::min(header[0], rcv::kLightListMax);
            rcv::SetReferencedLights(reinterpret_cast<const float*>(static_cast<const uint8_t*>(m.pData) + 16), count,
                g_readback[slot].cam);
            c->Unmap(g_readback[slot].staging.Get(), 0);
        }
        g_readback[slot].pending = false;
    }

    if (g_statsPending[slot])
    {
        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(c->Map(g_statsStaging[slot].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m)))
        {
            const auto* w = static_cast<const uint32_t*>(m.pData);
            for (UINT i = 0; i < kStatWords; ++i)
                g_statsSum[i] += w[i];
            ++g_statsFrames;
            c->Unmap(g_statsStaging[slot].Get(), 0);
        }
        g_statsPending[slot] = false;
    }

    // Constants.
    rcv::VoxelResources& v = rcv::Resources();
    const double cam[3] = { pass.camera->position.x, pass.camera->position.y, pass.camera->position.z };
    rcv::VoxelConstants k{};
    const rcv::FrameScroll scroll = rcv::BeginFrame(cam, pass.frameIndex, k);
    g_scrollMoved += scroll.moved;
    g_scrollResets += scroll.reset ? 1 : 0;
    ++g_scrollFrames;
    std::array<ComPtr<ID3D11ShaderResourceView>, 3> gameLights;
    const bool lights = rcv::GameLightViews(gameLights);
    const rcv::LitSample lit = rcv::LatestLitSample();
    if (s.sunDirOverride)
    {
        std::memcpy(k.sunDir, s.sunDir, sizeof(s.sunDir));
        k.sunDir[3] = 1.0f;
    }
    else if (lit.valid)
    {
        for (int i = 0; i < 3; ++i)
            k.sunDir[i] = -lit.shadowLightDir[i]; // L = -gFC_ShadowLightDir
        k.sunDir[3] = 1.0f;
    }
    for (int i = 0; i < 3; ++i)
    {
        k.sunColor[i] = s.sunColor[i] * s.sunIntensity;
        k.sky[i] = s.sky[i];
    }
    k.lightInfo[0] = lights ? 1u : 0u;
    k.reserved[0][0] = s.normalOffset;
    k.reserved[0][1] = s.lightClearRadius;
    k.reserved[0][2] = s.shadowCone;
    k.reserved[0][3] = s.injectOccMinDistance;
    k.reserved[1][0] = float(s.sunCacheSteps);
    k.reserved[1][1] = s.sunCacheCone;
    k.reserved[1][2] = float(s.leadSkip);
    k.reserved[1][3] = float(s.litShadowSteps);
    k.reserved[2][0] = s.depositUpper ? 1.0f : 0.0f;
    k.reserved[2][1] = s.lodOverlap;
    const bool stats = s.traceStats > 0 && pass.frameIndex % s.traceStats == 0;
    k.screen[0] = s.thicknessMin;
    k.screen[1] = s.thicknessScale;
    k.screen[2] = s.minTMin;
    k.screen[3] = s.backoffExtra;
    k.voxel[0] = s.coneRatio;
    k.voxel[1] = s.selfSkip;
    k.voxel[2] = s.carveMargin;
    k.voxel[3] = s.carveMarginScale;
    k.shade[0] = s.unseenAlbedo;
    k.shade[1] = s.ambient;
    k.shade[2] = s.exposure * (lit.valid ? lit.exposure : 1.0f);
    k.shade[3] = s.gamma;
    k.sky[3] = s.injectAlpha;
    k.steps[0] = s.hizIterations;
    k.steps[1] = s.voxelSteps;
    k.steps[2] = s.shadowSteps;
    k.steps[3] = s.maxLightsPerHit;
    const uint32_t totalWords = v.levels * rcv::kLevelWords;
    const uint32_t updateCount = std::max(totalWords / s.updateFrames, 64u);
    k.frame[0] = static_cast<uint32_t>(pass.frameIndex);
    k.frame[1] = static_cast<uint32_t>((pass.frameIndex * uint64_t(updateCount)) % totalWords);
    k.frame[2] = updateCount;
    uint32_t flags = 0;
    if (s.voxels) flags |= rcv::kFlagVoxels;
    if (s.charactersPass) flags |= rcv::kFlagCharsPass;
    if (s.outsideIsExit) flags |= rcv::kFlagOutsideExit;
    if (s.injectOccupancy) flags |= rcv::kFlagInjectOcc;
    if (s.carve) flags |= rcv::kFlagCarve;
    if (s.sun) flags |= rcv::kFlagSun;
    if (s.pointLights && lights) flags |= rcv::kFlagPoint;
    if (s.verifyScreenMiss) flags |= rcv::kFlagVerifyMiss;
    if (lights) flags |= rcv::kFlagLights;
    if (stats) flags |= rcv::kFlagStats;
    k.frame[3] = flags;
    const int view = rcv::DebugView();
    k.debug[0] = static_cast<uint32_t>(view);
    k.debug[1] = s.debugLevel;
    k.debug[2] = static_cast<uint32_t>(g_hiz.mipUav.size());
    k.debug[3] = s.litShadowSteps;
    c->UpdateSubresource(v.constants.Get(), 0, nullptr, &k, 0, 0);
    rcv::PublishFrame(pass.frameIndex);
    ID3D11Buffer* voxCb = v.constants.Get();
    c->CSSetConstantBuffers(2, 1, &voxCb);

    // Voxel maintenance.
    if (s.voxels)
    {
        if (scroll.reset)
        {
            const UINT zero[4] = {};
            c->ClearUnorderedAccessViewUint(v.occUav.Get(), zero);
            c->ClearUnorderedAccessViewUint(v.radUav.Get(), zero);
        }
        else if (scroll.moved > 0)
            rc::Run(pass, g_sh.clear.Get(), {}, { v.occUav.Get(), v.radUav.Get() }, Groups(totalWords, 64));
        Stamp(c, "scroll");
        if (s.inject)
            rc::Run(pass, g_sh.inject.Get(),
                { { 0u, pass.depth }, { 1u, pass.gbuffer }, { 2u, pass.objectMotion }, { 3u, pass.color } },
                { v.occUav.Get(), v.radUav.Get() }, Groups((pass.width + 1) / 2, 8), Groups((pass.height + 1) / 2, 8));
        Stamp(c, "inject");
        rc::Run(pass, g_sh.update.Get(), { { 0u, pass.depth } }, { v.occUav.Get(), v.radUav.Get() },
            Groups(updateCount, 64));
        Stamp(c, "update");
    }

    // Hi-Z.
    rc::Run(pass, g_sh.hizCopy.Get(), { { 0u, pass.depth }, { 2u, pass.objectMotion } }, { g_hiz.mipUav[0].Get() },
        Groups(pass.width, 8), Groups(pass.height, 8));
    for (size_t m = 1; m < g_hiz.mipUav.size(); ++m)
        rc::Run(pass, g_sh.hizReduce.Get(), { { 0u, g_hiz.mipSrv[m - 1].Get() } }, { g_hiz.mipUav[m].Get() },
            Groups(g_hiz.mipSize[m].first, 8), Groups(g_hiz.mipSize[m].second, 8));
    Stamp(c, "hiz");

    // Referenced game lights.
    if (lights)
    {
        rc::Run(pass, g_sh.lightList.Get(),
            { { 0u, gameLights[0].Get() }, { 1u, gameLights[1].Get() }, { 2u, gameLights[2].Get() } },
            { g_lightList.uav.Get() }, 1);
        if (rcv::Tagging(s))
        {
            c->CopyResource(g_readback[slot].staging.Get(), g_lightList.buffer.Get());
            std::memcpy(g_readback[slot].cam, cam, sizeof(cam));
            g_readback[slot].pending = true;
        }
    }
    Stamp(c, "lights");

    // Trace + deposit (contract v2 sec. 10): one ray per record (2x2 phase), into the accumulators.
    rc::Resources& r = *pass.res;
    if (stats)
    {
        const UINT zero[4] = {};
        c->ClearUnorderedAccessViewUint(g_stats.uav.Get(), zero);
    }
    rc::Run(pass, g_sh.deposit.Get(),
        { { 0u, pass.depth }, { 1u, pass.gbuffer }, { 2u, pass.objectMotion }, { 3u, pass.color },
          { 4u, r.table.srv.Get() }, { 5u, r.probes.srv.Get() }, { 6u, r.recordProbes.srv.Get() },
          { 8u, v.occSrv.Get() }, { 9u, v.radSrv.Get() }, { 12u, g_hiz.all.Get() }, { 14u, g_lightList.srv.Get() } },
        { r.accum[0].uav.Get(), r.accum[1].uav.Get(), r.accum[2].uav.Get(), r.accum[3].uav.Get(), r.counters.uav.Get(),
          g_stats.uav.Get() },
        Groups((r.recordsX + 1) / 2, 8), Groups((r.recordsY + 1) / 2, 8));
    if (stats)
    {
        c->CopyResource(g_statsStaging[slot].Get(), g_stats.buffer.Get());
        g_statsPending[slot] = true;
    }
    Stamp(c, "deposit");

    // Lit-shadow mask for the tagged lights (consumed by a patched lit shader, docs/rc-tracer-integration.md).
    g_litValid = false;
    if (s.litShadows && lights && !pshadow::Enabled() && EnsureLitShadow(d, pass.width, pass.height))
    {
        rc::Run(pass, g_sh.litShadow.Get(),
            { { 0u, pass.depth }, { 1u, pass.gbuffer }, { 2u, pass.objectMotion }, { 8u, v.occSrv.Get() }, { 9u, v.radSrv.Get() },
              { 14u, g_lightList.srv.Get() } },
            { g_litUav.Get() }, Groups(g_litW, 8), Groups(g_litH, 8));
        g_litValid = true;
        g_litFrame = pass.frameIndex;
        Stamp(c, "litshadow");
    }

    ID3D11Buffer* noCb = nullptr;
    c->CSSetConstantBuffers(2, 1, &noCb);

    if (view > 0 && pass.color)
    {
        DrawDebug(pass, g_lightList.srv.Get());
        Stamp(c, "debug");
    }
    TimerEnd(c);

    if (g_frames <= 3 || (s.diagnostics && g_frames % s.logInterval == 0))
        LogStats(s, lights);
    else if (g_frames % 1800 == 0) // which lights are tagged, also without Diagnostics
        rcv::LogLine(rcv::Tagging(s) ? rcv::TagReport() : rcv::PlayerAoReport());
    return true;
}

const bool g_registered = rc::RegisterTrace(&RecordTrace);
} // namespace

ID3D11ShaderResourceView* LitShadowView()
{
    return g_litValid ? g_litSrv.Get() : nullptr;
}

uint64_t LitShadowFrame()
{
    return g_litFrame;
}

const char* DebugViewName(int view)
{
    static const char* names[rcv::kDebugViews] = { "off", "voxel ray", "occupancy slice", "trace kind",
        "trace radiance", "point-light visibility", "sun visibility", "sun cache" };
    return view >= 0 && view < rcv::kDebugViews ? names[view] : "?";
}
} // namespace rctrace
