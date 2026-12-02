// Split Radiance Cascades for DSR, probe core: resources, probe passes, debug view, GPU timing, counter readback.
// See docs/rc-contract.md (the shared contract) and shaders/rc/*.hlsl.
#include "rc.h"
#include "menu.h" // [menu] hotkeys are ignored while the menu is open
#include "rc_internal.h"

#include "rc/generated/g_rcArgs.h"
#include "rc/generated/g_rcClearFreed.h"
#include "rc/generated/g_rcDebugPS.h"
#include "rc/generated/g_rcDebugVS.h"
#include "rc/generated/g_rcFill.h"
#include "rc/generated/g_rcLifetime.h"
#include "rc/generated/g_rcResolve.h"
#include "rc/generated/g_rcSeed.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <map>
#include <mutex>
#include <sstream>
#include <vector>

namespace rc
{
namespace
{
LogFn g_log = nullptr;
std::filesystem::path g_root;
bool g_enabled = true;
std::atomic_bool g_active = true;
std::atomic_int g_debugView = 0;
constexpr int kDebugViews = 6;
constexpr const wchar_t* kDebugNames[kDebugViews] = { L"off", L"c0 probes", L"c1 probes", L"c2 probes",
    L"c3 probes", L"c0 LOD level" };
int g_debugKey = VK_INSERT;
int g_activeKey = 0; // none: Home opens the menu (GI on/off is in the menu and [RC] Active)
float g_c0PixelsMin = 24.0f, g_c0PixelsMax = 128.0f;
float g_c0Pixels = 24.0f; // adaptive (render thread only)
float g_maxDistance = 400.0f;
uint32_t g_lifetime = 32;
bool g_seedCharacters = true;
bool g_earlyEvict = true; // review fix B: evict stale probes at 80 % occupancy, not only after allocation failures
uint32_t g_logInterval = 240;
bool g_diagnostics = false; // [RC] Diagnostics: GPU timers and the periodic [rc] lines
std::atomic_uint64_t g_lastKeyTick = 0;
std::atomic_uint64_t g_lastEvalTick = 0;

// Adaptive c0 cell size (PTDE rcAdaptC0Pixels): grow while any cascade fails allocations, shrink back with room.
// Growth is sized by the failing fraction of touches (cells per area ~ 1 / px^2) and capped at kC0GrowMax; after a
// growth step the policy holds for kC0Hold frames, the time the step needs to show in the counters (readback 2 frames
// + RcPressureFrames 4 for the stale smaller-cell probes to be evicted - 1). Without the hold, the 1.1x step compounded
// on stale failures every frame (24 -> 128 px in game, 8 -> 128 px in the offline empty-to-full churn run).
constexpr float kC0Grow = 1.1f, kC0GrowMax = 1.5f, kC0GrowMargin = 1.05f, kC0Shrink = 1.01f, kC0ShrinkOccupancy = 0.6f;
constexpr uint64_t kC0Hold = 5;
uint64_t g_c0GrowFrame = 0;

PassFn& TraceHook() { static PassFn fn = nullptr; return fn; }
PassFn& MergeHook() { static PassFn fn = nullptr; return fn; }

struct Shaders
{
    ComPtr<ID3D11ComputeShader> lifetime, seed, resolve, fill, args, clearFreed;
    ComPtr<ID3D11VertexShader> debugVs;
    ComPtr<ID3D11PixelShader> debugPs;
    ComPtr<ID3D11BlendState> debugBlend;
    ComPtr<ID3D11RasterizerState> debugRs;
} g_sh;

Resources g_res;
bool g_failed = false;   // resource / shader creation failed (logged once)
bool g_needClear = true; // persistent buffers not yet zeroed
uint64_t g_frame = 0;

// Debug view render target on the TAA input colour.
ID3D11Texture2D* g_colorTex = nullptr; // identity only
ComPtr<ID3D11RenderTargetView> g_colorRtv;

// Counter readback ring (non-blocking).
// Counter readback (review fix C): a ring of staging copies, each polled with DO_NOT_WAIT every frame until it maps.
// A pending copy is never overwritten (the old 3-slot ring tried each copy once and then reused the slot, so with a
// deep GPU queue the counters went stale for thousands of frames). Every copy that maps feeds the per-interval
// maxima the log prints, so one-frame allocation failures between log lines are no longer invisible.
constexpr UINT kReadbackRing = 8;
std::array<ComPtr<ID3D11Buffer>, kReadbackRing> g_staging;
std::array<bool, kReadbackRing> g_stagingUsed{};            // a copy is pending in this slot
std::array<uint64_t, kReadbackRing> g_stagingFrame{};       // frame the pending copy was taken at
struct IntervalCounters
{
    uint32_t readbacks = 0, skipped = 0, failFrames = 0, tableFullFrames = 0;
    uint64_t newestFrame = 0;
    std::array<int32_t, 4> maxAllocFail{}, maxTableFull{}, maxLive{};
    int32_t maxPending = 0;
};
IntervalCounters g_interval;
std::array<int32_t, kCounterCount> g_counters{}; // latest read back
bool g_haveCounters = false;
bool g_countersFresh = false; // g_counters updated since AdaptC0 last used them

// GPU timing: per frame one disjoint query and up to kMarks timestamps, ring of kTimerRing frames.
constexpr UINT kTimerRing = 4, kMarks = 16;
struct TimerFrame
{
    ComPtr<ID3D11Query> disjoint;
    std::array<ComPtr<ID3D11Query>, kMarks> stamps;
    std::array<const char*, kMarks> names{};
    UINT used = 0;
    bool pending = false;
};
std::array<TimerFrame, kTimerRing> g_timers;
TimerFrame* g_currentTimer = nullptr;
struct TimeSum { double ms = 0.0, max = 0.0; uint32_t samples = 0; };
std::vector<std::pair<std::string, TimeSum>> g_timeSums; // insertion order = pass order
uint32_t g_timerLost = 0;

std::mutex g_statsMutex;
std::wstring g_statsLine; // overlay

void Log(const std::string& text)
{
    if (g_log)
        g_log("[rc] " + text);
}

void LogOnce(bool& flag, const std::string& text)
{
    if (!flag)
    {
        flag = true;
        Log(text);
    }
}

bool CreateQueries(ID3D11Device* device)
{
    for (auto& t : g_timers)
    {
        D3D11_QUERY_DESC d{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
        if (FAILED(device->CreateQuery(&d, &t.disjoint)))
            return false;
        d.Query = D3D11_QUERY_TIMESTAMP;
        for (auto& s : t.stamps)
            if (FAILED(device->CreateQuery(&d, &s)))
                return false;
    }
    return true;
}

const char* FeatureLevelName(D3D_FEATURE_LEVEL level)
{
    switch (level)
    {
    case D3D_FEATURE_LEVEL_12_2: return "12_2";
    case D3D_FEATURE_LEVEL_12_1: return "12_1";
    case D3D_FEATURE_LEVEL_12_0: return "12_0";
    case D3D_FEATURE_LEVEL_11_1: return "11_1";
    case D3D_FEATURE_LEVEL_11_0: return "11_0";
    case D3D_FEATURE_LEVEL_10_1: return "10_1";
    case D3D_FEATURE_LEVEL_10_0: return "10_0";
    default: return "other";
    }
}

bool CreateResources(ID3D11Device* device)
{
    const auto ok = [&](bool v, const char* what) {
        if (!v)
            Log(std::string("resource creation failed: ") + what);
        return v;
    };
    bool good = ok(CreateRaw(device, 2 * kTotalCapacity * 8, g_res.table), "table") &&
        ok(CreateRaw(device, kTotalCapacity * kProbeStride, g_res.probes), "probes") &&
        ok(CreateRaw(device, kCounterCount * 4, g_res.counters), "counters") &&
        ok(CreateRaw(device, kArgsCount * 12, g_res.args, D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS), "args") &&
        ok(CreateRaw(device, kCapacities[0] * BinCount(0) * 4, g_res.merged), "merged") &&
        ok(CreateRaw(device, kReducedTotal * 4, g_res.reduced), "reduced") &&
        ok(CreateRaw(device, kCapacities[0] * 6 * 8, g_res.irradiance), "irradiance");
    for (uint32_t n = 0; good && n < kCascades; ++n)
        good = ok(CreateRaw(device, kCapacities[n] * BinCount(n) * 16, g_res.accum[n]), "accumulators");
    if (!good)
        return false;
    D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
    u.Format = DXGI_FORMAT_R32_TYPELESS;
    u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    u.Buffer.FirstElement = 0;
    u.Buffer.NumElements = kFrameCounters;
    u.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    if (!ok(SUCCEEDED(device->CreateUnorderedAccessView(g_res.counters.buffer.Get(), &u, &g_res.frameCountersUav)),
            "frame counter view"))
        return false;
    u.Buffer.FirstElement = kLongCounters;
    u.Buffer.NumElements = kLongCounterCount;
    if (!ok(SUCCEEDED(device->CreateUnorderedAccessView(g_res.counters.buffer.Get(), &u, &g_res.longCountersUav)),
            "long-chain counter view"))
        return false;
    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = sizeof(FrameConstants);
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (!ok(SUCCEEDED(device->CreateBuffer(&cb, nullptr, &g_res.frameCb)), "frame cbuffer"))
        return false;
    cb.ByteWidth = 16;
    if (!ok(SUCCEEDED(device->CreateBuffer(&cb, nullptr, &g_res.passCb)), "pass cbuffer"))
        return false;
    D3D11_SAMPLER_DESC s{};
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    s.MaxLOD = D3D11_FLOAT32_MAX;
    if (!ok(SUCCEEDED(device->CreateSamplerState(&s, &g_res.pointClamp)), "point sampler"))
        return false;
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    if (!ok(SUCCEEDED(device->CreateSamplerState(&s, &g_res.linearClamp)), "linear sampler"))
        return false;
    D3D11_BUFFER_DESC st{};
    st.ByteWidth = kCounterCount * 4;
    st.Usage = D3D11_USAGE_STAGING;
    st.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for (auto& b : g_staging)
        if (!ok(SUCCEEDED(device->CreateBuffer(&st, nullptr, &b)), "counter staging"))
            return false;
    if (!ok(CreateQueries(device), "timestamp queries"))
        return false;

    uint64_t bytes = g_res.table.bytes + g_res.probes.bytes + g_res.counters.bytes + g_res.args.bytes +
        g_res.merged.bytes + g_res.reduced.bytes + g_res.irradiance.bytes;
    for (const auto& a : g_res.accum)
        bytes += a.bytes;
    std::ostringstream t;
    t << "resources created: " << (bytes >> 20) << " MiB (accumulators " << (g_res.accum[0].bytes >> 20) << "/"
      << (g_res.accum[1].bytes >> 20) << "/" << (g_res.accum[2].bytes >> 20) << "/" << (g_res.accum[3].bytes >> 20)
      << " MiB), device feature level " << FeatureLevelName(device->GetFeatureLevel()) << " (0x" << std::hex
      << device->GetFeatureLevel() << std::dec << ", "
      << (device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_1 ? 64 : 8) << " CS UAV slots; probe core uses the 11_0 baseline)";
    Log(t.str());
    return true;
}

bool CreateShaders(ID3D11Device* device)
{
    const auto cs = [&](const BYTE* code, size_t size, ComPtr<ID3D11ComputeShader>& out) {
        return SUCCEEDED(device->CreateComputeShader(code, size, nullptr, &out));
    };
    if (!cs(g_rcLifetime, sizeof(g_rcLifetime), g_sh.lifetime) || !cs(g_rcSeed, sizeof(g_rcSeed), g_sh.seed) ||
        !cs(g_rcResolve, sizeof(g_rcResolve), g_sh.resolve) || !cs(g_rcFill, sizeof(g_rcFill), g_sh.fill) ||
        !cs(g_rcArgs, sizeof(g_rcArgs), g_sh.args) || !cs(g_rcClearFreed, sizeof(g_rcClearFreed), g_sh.clearFreed) ||
        FAILED(device->CreateVertexShader(g_rcDebugVS, sizeof(g_rcDebugVS), nullptr, &g_sh.debugVs)) ||
        FAILED(device->CreatePixelShader(g_rcDebugPS, sizeof(g_rcDebugPS), nullptr, &g_sh.debugPs)))
    {
        Log("shader creation failed");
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
    if (FAILED(device->CreateBlendState(&bd, &g_sh.debugBlend)) || FAILED(device->CreateRasterizerState(&rd, &g_sh.debugRs)))
    {
        Log("debug pipeline state creation failed");
        return false;
    }
    return true;
}

bool EnsureRecords(ID3D11Device* device, UINT width, UINT height)
{
    const UINT rx = (width + kRecordStride - 1) / kRecordStride, ry = (height + kRecordStride - 1) / kRecordStride;
    if (g_res.recordProbes.buffer && g_res.recordsX == rx && g_res.recordsY == ry)
        return true;
    g_res.recordProbes = {};
    if (!CreateRaw(device, rx * ry * 8, g_res.recordProbes))
    {
        Log("record probe buffer creation failed");
        return false;
    }
    g_res.recordsX = rx;
    g_res.recordsY = ry;
    Log("record grid " + std::to_string(rx) + "x" + std::to_string(ry) + " for " + std::to_string(width) + "x" +
        std::to_string(height));
    return true;
}

void BeginTimer(ID3D11DeviceContext* context)
{
    TimerFrame& t = g_timers[g_frame % kTimerRing];
    g_currentTimer = nullptr;
    if (!g_diagnostics)
        return;
    if (t.pending)
    {
        // Still not resolved after kTimerRing frames: drop it rather than wait.
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        if (context->GetData(t.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
        {
            ++g_timerLost;
            return;
        }
        t.pending = false;
    }
    context->Begin(t.disjoint.Get());
    t.used = 0;
    g_currentTimer = &t;
}

void MarkTimer(ID3D11DeviceContext* context, const char* name)
{
    TimerFrame* t = g_currentTimer;
    if (!t || t->used >= kMarks)
        return;
    context->End(t->stamps[t->used].Get());
    t->names[t->used] = name;
    ++t->used;
}

void EndTimer(ID3D11DeviceContext* context)
{
    if (!g_currentTimer)
        return;
    context->End(g_currentTimer->disjoint.Get());
    g_currentTimer->pending = true;
    g_currentTimer = nullptr;
}

// Collects every finished frame's timings into g_timeSums (non-blocking).
void CollectTimers(ID3D11DeviceContext* context)
{
    for (auto& t : g_timers)
    {
        if (!t.pending || &t == g_currentTimer)
            continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        if (context->GetData(t.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
            continue;
        std::array<UINT64, kMarks> stamps{};
        bool ready = true;
        for (UINT i = 0; i < t.used && ready; ++i)
            ready = context->GetData(t.stamps[i].Get(), &stamps[i], sizeof(UINT64), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
        if (!ready)
            continue;
        t.pending = false;
        if (dj.Disjoint || !dj.Frequency || t.used < 2)
            continue;
        for (UINT i = 1; i < t.used; ++i)
        {
            const double ms = double(stamps[i] - stamps[i - 1]) * 1000.0 / double(dj.Frequency);
            const std::string name = t.names[i] ? t.names[i] : "?";
            auto it = std::find_if(g_timeSums.begin(), g_timeSums.end(), [&](const auto& e) { return e.first == name; });
            if (it == g_timeSums.end())
                it = g_timeSums.insert(g_timeSums.end(), { name, {} });
            it->second.ms += ms;
            it->second.max = std::max(it->second.max, ms);
            ++it->second.samples;
        }
        const double total = double(stamps[t.used - 1] - stamps[0]) * 1000.0 / double(dj.Frequency);
        auto it = std::find_if(g_timeSums.begin(), g_timeSums.end(), [](const auto& e) { return e.first == "total"; });
        if (it == g_timeSums.end())
            it = g_timeSums.insert(g_timeSums.end(), { "total", {} });
        it->second.ms += total;
        it->second.max = std::max(it->second.max, total);
        ++it->second.samples;
    }
}

void CopyCounters(ID3D11DeviceContext* context)
{
    // Poll every pending copy, oldest first; each one that maps updates the interval maxima, the newest one the
    // latest counters (AdaptC0, the overlay, the log line).
    std::array<UINT, kReadbackRing> order{};
    UINT pending = 0;
    for (UINT i = 0; i < kReadbackRing; ++i)
        if (g_stagingUsed[i])
            order[pending++] = i;
    std::sort(order.begin(), order.begin() + pending, [](UINT a, UINT b) { return g_stagingFrame[a] < g_stagingFrame[b]; });
    for (UINT k = 0; k < pending; ++k)
    {
        const UINT i = order[k];
        D3D11_MAPPED_SUBRESOURCE m{};
        if (context->Map(g_staging[i].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m) != S_OK)
            break; // later copies cannot have finished before this one
        std::array<int32_t, kCounterCount> c{};
        std::memcpy(c.data(), m.pData, sizeof(int32_t) * kCounterCount);
        context->Unmap(g_staging[i].Get(), 0);
        g_stagingUsed[i] = false;
        auto& iv = g_interval;
        ++iv.readbacks;
        bool fail = false, full = false;
        for (uint32_t n = 0; n < kCascades; ++n)
        {
            iv.maxAllocFail[n] = std::max(iv.maxAllocFail[n], c[kCntAllocFail + n]);
            iv.maxTableFull[n] = std::max(iv.maxTableFull[n], c[kCntTableFull + n]);
            iv.maxLive[n] = std::max(iv.maxLive[n], c[kCntHigh + n] - c[kCntFreeTop + n]);
            fail |= c[kCntAllocFail + n] > 0;
            full |= c[kCntTableFull + n] > 0;
        }
        iv.failFrames += fail;
        iv.tableFullFrames += full;
        iv.maxPending = std::max(iv.maxPending, c[kCntPending]);
        if (g_stagingFrame[i] >= iv.newestFrame)
        {
            iv.newestFrame = g_stagingFrame[i];
            g_counters = c;
            g_haveCounters = true;
            g_countersFresh = true;
        }
    }
    // This frame's copy goes to a free slot; with all slots still in flight the frame is not sampled (counted).
    for (UINT i = 0; i < kReadbackRing; ++i)
        if (!g_stagingUsed[i])
        {
            context->CopyResource(g_staging[i].Get(), g_res.counters.buffer.Get());
            g_stagingUsed[i] = true;
            g_stagingFrame[i] = g_frame;
            return;
        }
    ++g_interval.skipped;
}

void AdaptC0()
{
    if (!g_haveCounters || !g_countersFresh)
        return; // a failed DO_NOT_WAIT map leaves the old counters: do not react to them twice
    g_countersFresh = false;
    const auto& c = g_counters;
    int32_t failures = 0;
    float failing = 0.0f; // worst per-cascade fraction of touches that failed allocation
    for (uint32_t n = 0; n < kCascades; ++n)
    {
        const int32_t fails = std::max(c[kCntAllocFail + n], 0);
        const int32_t touches = n == 0 ? 2 * c[kCntSeeded] : c[kCntActive + n - 1];
        failures += fails;
        if (fails > 0)
            failing = std::max(failing, std::min(float(fails) / float(std::max(touches, 1)), 1.0f));
    }
    const int32_t c0Live = c[kCntHigh] - c[kCntFreeTop];
    if (g_frame < g_c0GrowFrame + kC0Hold)
        return;
    if (failures > 0)
    {
        const float grow = std::clamp(kC0GrowMargin / std::sqrt(std::max(1.0f - failing, 0.25f)), kC0Grow, kC0GrowMax);
        g_c0Pixels = std::min(g_c0Pixels * grow, g_c0PixelsMax);
        g_c0GrowFrame = g_frame;
    }
    else if (float(c0Live) < kC0ShrinkOccupancy * float(kCapacities[0]))
        g_c0Pixels = std::max(g_c0Pixels / kC0Shrink, g_c0PixelsMin);
}

void LogStats()
{
    if (!g_haveCounters)
        return;
    const auto& c = g_counters;
    std::ostringstream t;
    t.setf(std::ios::fixed);
    t.precision(2);
    t << "frame " << g_frame << ": live c0-c3 ";
    for (uint32_t n = 0; n < kCascades; ++n)
        t << (n ? "/" : "") << (c[kCntHigh + n] - c[kCntFreeTop + n]);
    t << " (cap " << kCapacities[0] << "/" << kCapacities[1] << "/" << kCapacities[2] << "/" << kCapacities[3] << "), active ";
    for (uint32_t n = 0; n < kCascades; ++n)
        t << (n ? "/" : "") << c[kCntActive + n];
    t << ", seeded " << c[kCntSeeded] << " of " << (g_res.recordsX * g_res.recordsY) << ", pending " << c[kCntPending]
      << ", alloc fail ";
    for (uint32_t n = 0; n < kCascades; ++n)
        t << (n ? "/" : "") << c[kCntAllocFail + n];
    t << ", table full ";
    for (uint32_t n = 0; n < kCascades; ++n)
        t << (n ? "/" : "") << c[kCntTableFull + n];
    t << ", freed ";
    for (uint32_t n = 0; n < kCascades; ++n)
        t << (n ? "/" : "") << c[kCntFreed + n];
    t << ", long chains " << c[kCntLongLifetime] << "/" << c[kCntLongTouch];
    t << ", rays " << c[kCntRays] << " (screen hits " << c[kCntHits] << ", voxel hits " << c[kCntVoxelHits]
      << ", exits " << c[kCntExits] << ", misses " << c[kCntMisses] << "), c0 px " << g_c0Pixels << ". GPU ms:";
    for (auto& [name, sum] : g_timeSums)
    {
        if (sum.samples)
            t << ' ' << name << ' ' << std::setprecision(3) << sum.ms / sum.samples << " (max " << sum.max << ')';
        sum = {};
    }
    if (g_timerLost)
        t << " (timer frames dropped " << g_timerLost << ")";
    g_timerLost = 0;
    // Interval maxima over every counter readback since the last line (fix C): one-frame failures show up here.
    const auto& iv = g_interval;
    t << ". Interval: " << iv.readbacks << " frames read back (" << iv.skipped << " not sampled, newest frame "
      << iv.newestFrame << "), frames with alloc fail " << iv.failFrames << ", with table full " << iv.tableFullFrames
      << "; max alloc fail ";
    for (uint32_t n = 0; n < kCascades; ++n)
        t << (n ? "/" : "") << iv.maxAllocFail[n];
    t << ", max table full ";
    for (uint32_t n = 0; n < kCascades; ++n)
        t << (n ? "/" : "") << iv.maxTableFull[n];
    t << ", max live ";
    for (uint32_t n = 0; n < kCascades; ++n)
        t << (n ? "/" : "") << iv.maxLive[n];
    t << ", max pending " << iv.maxPending;
    g_interval = {};
    Log(t.str());
    std::wostringstream w;
    w << L"live " << (c[kCntHigh] - c[kCntFreeTop]) << L"/" << (c[kCntHigh + 1] - c[kCntFreeTop + 1]) << L"/"
      << (c[kCntHigh + 2] - c[kCntFreeTop + 2]) << L"/" << (c[kCntHigh + 3] - c[kCntFreeTop + 3]);
    std::lock_guard lock(g_statsMutex);
    g_statsLine = w.str();
}

void DrawDebug(const PassContext& pass, ID3D11Texture2D* color, const D3D11_TEXTURE2D_DESC& desc)
{
    ID3D11DeviceContext* context = pass.context;
    if (color != g_colorTex)
    {
        g_colorRtv.Reset();
        g_colorTex = nullptr;
        static bool logged = false;
        if (!(desc.BindFlags & D3D11_BIND_RENDER_TARGET) ||
            FAILED(pass.device->CreateRenderTargetView(color, nullptr, &g_colorRtv)))
        {
            LogOnce(logged, "TAA input colour is not render-targetable; no debug view");
            return;
        }
        g_colorTex = color;
    }
    ID3D11RenderTargetView* rtv = g_colorRtv.Get();
    context->OMSetRenderTargets(1, &rtv, nullptr);
    context->OMSetBlendState(g_sh.debugBlend.Get(), nullptr, 0xFFFFFFFF);
    context->OMSetDepthStencilState(nullptr, 0);
    const D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(desc.Width), static_cast<float>(desc.Height), 0.0f, 1.0f };
    context->RSSetViewports(1, &vp);
    context->RSSetState(g_sh.debugRs.Get());
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(g_sh.debugVs.Get(), nullptr, 0);
    context->HSSetShader(nullptr, nullptr, 0);
    context->DSSetShader(nullptr, nullptr, 0);
    context->GSSetShader(nullptr, nullptr, 0);
    context->PSSetShader(g_sh.debugPs.Get(), nullptr, 0);
    ID3D11ShaderResourceView* srvs[3] = { g_res.table.srv.Get(), g_res.probes.srv.Get(), g_res.recordProbes.srv.Get() };
    context->PSSetShaderResources(4, 3, srvs);
    ID3D11Buffer* cb = g_res.frameCb.Get();
    context->PSSetConstantBuffers(0, 1, &cb);
    context->Draw(3, 0);
    ID3D11ShaderResourceView* none[3] = {};
    context->PSSetShaderResources(4, 3, none);
    ID3D11RenderTargetView* noRtv = nullptr;
    context->OMSetRenderTargets(1, &noRtv, nullptr);
}

DWORD WINAPI HotkeyThread(void*)
{
    bool debugWas = false, activeWas = false;
    for (;;)
    {
        Sleep(25);
        DWORD pid = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        const bool focused = pid == GetCurrentProcessId() && !menu::IsOpen();
        const bool debugDown = focused && (GetAsyncKeyState(g_debugKey) & 0x8000) != 0;
        if (debugDown && !debugWas)
        {
            const int v = (g_debugView.load() + 1) % kDebugViews;
            g_debugView = v;
            g_lastKeyTick = GetTickCount64();
            Log("debug view -> " + std::to_string(v));
        }
        debugWas = debugDown;
        // ActiveKey 0 = unbound; a key shared with the menu hotkey (e.g. an old ActiveKey=36 = Home) is ignored
        const bool activeBound = g_activeKey > 0 && g_activeKey != menu::HotkeyVk();
        const bool activeDown = activeBound && focused && (GetAsyncKeyState(g_activeKey) & 0x8000) != 0;
        if (activeDown && !activeWas)
        {
            const bool on = !g_active.load();
            g_active = on;
            g_lastKeyTick = GetTickCount64();
            Log(std::string("RC -> ") + (on ? "ON" : "OFF"));
        }
        activeWas = activeDown;
    }
}

std::wstring KeyName(int vk)
{
    if (vk <= 0)
        return L"none";
    switch (vk)
    {
    case VK_INSERT: return L"Ins";
    case VK_HOME: return L"Home";
    case VK_END: return L"End";
    case VK_DELETE: return L"Del";
    case VK_PRIOR: return L"PgUp";
    case VK_NEXT: return L"PgDn";
    default: break;
    }
    if (vk >= VK_F1 && vk <= VK_F24)
        return L"F" + std::to_wstring(vk - VK_F1 + 1);
    return L"0x" + std::to_wstring(vk);
}
} // namespace

// --- Shared helpers (rc_internal.h) ---

bool CreateRaw(ID3D11Device* device, UINT bytes, RawBuffer& out, UINT extraMisc)
{
    bytes = (bytes + 15u) & ~15u;
    D3D11_BUFFER_DESC d{};
    d.ByteWidth = bytes;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS | extraMisc;
    RawBuffer b;
    if (!device || FAILED(device->CreateBuffer(&d, nullptr, &b.buffer)))
        return false;
    D3D11_SHADER_RESOURCE_VIEW_DESC s{};
    s.Format = DXGI_FORMAT_R32_TYPELESS;
    s.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
    s.BufferEx.FirstElement = 0;
    s.BufferEx.NumElements = bytes / 4;
    s.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
    u.Format = DXGI_FORMAT_R32_TYPELESS;
    u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    u.Buffer.FirstElement = 0;
    u.Buffer.NumElements = bytes / 4;
    u.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    if (FAILED(device->CreateShaderResourceView(b.buffer.Get(), &s, &b.srv)) ||
        FAILED(device->CreateUnorderedAccessView(b.buffer.Get(), &u, &b.uav)))
        return false;
    b.bytes = bytes;
    out = std::move(b);
    return true;
}

void Run(const PassContext& pass, ID3D11ComputeShader* shader, std::initializer_list<SrvBinding> srvs,
    std::initializer_list<ID3D11UnorderedAccessView*> uavs, UINT gx, UINT gy, UINT gz, std::array<uint32_t, 4> passInfo,
    ID3D11Buffer* indirect, UINT indirectOffset)
{
    ID3D11DeviceContext* context = pass.context;
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(context->Map(pass.res->passCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
    {
        std::memcpy(m.pData, passInfo.data(), 16);
        context->Unmap(pass.res->passCb.Get(), 0);
    }
    ID3D11Buffer* cbs[2] = { pass.res->frameCb.Get(), pass.res->passCb.Get() };
    context->CSSetConstantBuffers(0, 2, cbs);
    ID3D11SamplerState* samplers[2] = { pass.res->pointClamp.Get(), pass.res->linearClamp.Get() };
    context->CSSetSamplers(0, 2, samplers);
    context->CSSetShader(shader, nullptr, 0);
    for (const auto& [slot, srv] : srvs)
        context->CSSetShaderResources(slot, 1, &srv);
    std::array<ID3D11UnorderedAccessView*, 8> list{};
    UINT count = 0;
    for (ID3D11UnorderedAccessView* uav : uavs)
        if (count < list.size())
            list[count++] = uav;
    if (count)
        context->CSSetUnorderedAccessViews(0, count, list.data(), nullptr);
    if (indirect)
        context->DispatchIndirect(indirect, indirectOffset);
    else if (gx && gy && gz)
        context->Dispatch(gx, gy, gz);
    ID3D11ShaderResourceView* noSrv = nullptr;
    for (const auto& binding : srvs)
        context->CSSetShaderResources(binding.first, 1, &noSrv);
    if (count)
    {
        std::array<ID3D11UnorderedAccessView*, 8> none{};
        context->CSSetUnorderedAccessViews(0, count, none.data(), nullptr);
    }
}

void Mark(const PassContext& pass, const char* name)
{
    MarkTimer(pass.context, name);
}

void LogLine(const std::string& text)
{
    Log(text);
}

bool RegisterTrace(PassFn fn)
{
    TraceHook() = fn;
    return true;
}

bool RegisterMerge(PassFn fn)
{
    MergeHook() = fn;
    return true;
}

// --- Public API ---

void Configure(const std::filesystem::path& root, LogFn log)
{
    g_log = log;
    g_root = root;
    const auto ini = (root / "dsr_rc.ini").wstring();
    const auto readFloat = [&](const wchar_t* key, float fallback) {
        wchar_t text[64]{};
        GetPrivateProfileStringW(L"RC", key, L"", text, 64, ini.c_str());
        return text[0] ? static_cast<float>(_wtof(text)) : fallback;
    };
    const auto readInt = [&](const wchar_t* key, int fallback) {
        return static_cast<int>(GetPrivateProfileIntW(L"RC", key, fallback, ini.c_str()));
    };
    g_enabled = readInt(L"Enabled", 1) != 0;
    g_active = readInt(L"Active", 1) != 0;
    g_c0PixelsMin = std::clamp(readFloat(L"C0CellPixels", 24.0f), 4.0f, 256.0f);
    g_c0PixelsMax = std::clamp(readFloat(L"C0CellPixelsMax", 128.0f), g_c0PixelsMin, 512.0f);
    g_c0Pixels = g_c0PixelsMin;
    g_maxDistance = std::clamp(readFloat(L"MaxDistance", 400.0f), 1.0f, 100000.0f);
    g_lifetime = static_cast<uint32_t>(std::clamp(readInt(L"Lifetime", 32), 2, 1000));
    g_seedCharacters = readInt(L"SeedCharacters", 1) != 0;
    g_earlyEvict = readInt(L"EarlyEvict", 1) != 0;
    g_debugView = std::clamp(readInt(L"DebugView", 0), 0, kDebugViews - 1);
    g_debugKey = readInt(L"DebugKey", VK_INSERT);
    g_activeKey = readInt(L"ActiveKey", 0);
    g_logInterval = static_cast<uint32_t>(std::max(readInt(L"LogInterval", 240), 1));
    g_diagnostics = readInt(L"Diagnostics", 0) != 0;
    std::ostringstream t;
    t << "configured: Enabled " << g_enabled << ", Active " << g_active.load() << " (ActiveKey " << g_activeKey
      << "), DebugView " << g_debugView.load() << " (DebugKey " << g_debugKey << "), C0CellPixels " << g_c0PixelsMin
      << ".." << g_c0PixelsMax << ", MaxDistance " << g_maxDistance << ", Lifetime " << g_lifetime
      << ", SeedCharacters " << g_seedCharacters << ", EarlyEvict " << g_earlyEvict << ", LogInterval " << g_logInterval
      << " (probe core; needs effects on and the SSSR G-buffer for normals)";
    Log(t.str());
    if (g_enabled)
        if (HANDLE thread = CreateThread(nullptr, 0, &HotkeyThread, nullptr, 0, nullptr))
            CloseHandle(thread);
}

void Evaluate(ID3D11DeviceContext* context, ID3D11Texture2D* color, const D3D11_TEXTURE2D_DESC& colorDesc,
    ID3D11ShaderResourceView* colorSrv, ID3D11ShaderResourceView* depthSrv, ID3D11ShaderResourceView* gbuffer,
    ID3D11ShaderResourceView* objectMotion, const sssr::ffx::Camera& camera)
{
    if (!g_enabled || g_failed || !g_active.load() || !context || !depthSrv || !colorSrv)
        return;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!g_res.table.buffer)
    {
        if (!CreateResources(device.Get()) || !CreateShaders(device.Get()))
        {
            g_failed = true;
            g_res = {};
            Log("disabled: resource or shader creation failed");
            return;
        }
        g_needClear = true;
    }
    const UINT width = colorDesc.Width, height = colorDesc.Height;
    if (!EnsureRecords(device.Get(), width, height))
        return;
    ++g_frame;
    g_lastEvalTick = GetTickCount64();
    CollectTimers(context);
    AdaptC0();

    // Per-frame constants (docs sec. 7). Camera split into an exact integer cell and a fraction (docs sec. 1).
    FrameConstants f{};
    f.clipToWorld = camera.clipToWorld;
    DirectX::XMVECTOR det;
    DirectX::XMStoreFloat4x4(&f.worldToClip,
        DirectX::XMMatrixInverse(&det, DirectX::XMLoadFloat4x4(&camera.clipToWorld)));
    const double cam[3] = { camera.position.x, camera.position.y, camera.position.z };
    for (int i = 0; i < 3; ++i)
    {
        const double cell = std::floor(cam[i] / double(kBaseCell));
        f.camCell[i] = static_cast<int32_t>(cell);
        f.camFrac[i] = static_cast<float>(std::clamp(cam[i] - cell * double(kBaseCell), 0.0, double(kBaseCell) * 0.999999));
        f.camPos[i] = static_cast<float>(cam[i]);
    }
    const float m00 = camera.projection.m[0][0];
    f.proj[0] = m00;
    f.proj[1] = camera.projection.m[1][1];
    f.proj[2] = camera.projection.m[2][2];
    f.proj[3] = camera.projection.m[3][2];
    f.camPos[3] = f.proj[2] != 0.0f ? -f.proj[3] / f.proj[2] : 0.0f; // near
    f.screen[0] = width;
    f.screen[1] = height;
    f.screen[2] = g_res.recordsX;
    f.screen[3] = g_res.recordsY;
    const int debugView = g_debugView.load();
    f.frameInfo[0] = static_cast<uint32_t>(g_frame);
    f.frameInfo[1] = g_lifetime;
    f.frameInfo[2] = (g_seedCharacters ? kFlagSeedCharacters : 0u) | (gbuffer ? kFlagGBuffer : 0u) |
        (objectMotion ? kFlagObjectMotion : 0u) | (g_needClear ? kFlagCleared : 0u) | (g_earlyEvict ? kFlagEarlyEvict : 0u);
    f.frameInfo[3] = static_cast<uint32_t>(debugView);
    f.params[0] = g_maxDistance;
    f.params[1] = g_c0Pixels;
    f.params[2] = m00 > 0.0f ? 2.0f / (m00 * static_cast<float>(width)) : 0.0f;
    f.params[3] = 0.9f;
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(context->Map(g_res.frameCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        return;
    std::memcpy(m.pData, &f, sizeof(f));
    context->Unmap(g_res.frameCb.Get(), 0);

    PassContext pass;
    pass.context = context;
    pass.device = device.Get();
    pass.res = &g_res;
    pass.frame = &f;
    pass.camera = &camera;
    pass.depth = depthSrv;
    pass.gbuffer = gbuffer;
    pass.objectMotion = objectMotion;
    pass.color = colorSrv;
    pass.width = width;
    pass.height = height;
    pass.frameIndex = g_frame;
    pass.root = g_root;

    BeginTimer(context);
    MarkTimer(context, "start");
    const UINT zero[4] = {};
    if (g_needClear)
    {
        for (RawBuffer* b : { &g_res.probes, &g_res.counters, &g_res.args, &g_res.merged, &g_res.reduced, &g_res.irradiance })
            context->ClearUnorderedAccessViewUint(b->uav.Get(), zero);
        for (auto& a : g_res.accum)
            context->ClearUnorderedAccessViewUint(a.uav.Get(), zero);
        Log("persistent state cleared");
        g_needClear = false;
    }
    context->ClearUnorderedAccessViewUint(g_res.table.uav.Get(), zero);
    context->ClearUnorderedAccessViewUint(g_res.frameCountersUav.Get(), zero);
    context->ClearUnorderedAccessViewUint(g_res.longCountersUav.Get(), zero);
    // Separate interval: GPU work still in flight from before rc::Evaluate (the mvec pass, the game) is expected to
    // drain into the first commands after the "start" stamp, i.e. here rather than in "lifetime" (hypothesis for the
    // in-game lifetime growth). Preemption by other GPU work can still land in any interval: the log prints the
    // per-interval max next to the mean (max >> mean = a few stalled frames, max ~ mean = a steady cost).
    MarkTimer(context, "clear");

    ID3D11UnorderedAccessView* table = g_res.table.uav.Get();
    ID3D11UnorderedAccessView* probes = g_res.probes.uav.Get();
    ID3D11UnorderedAccessView* counters = g_res.counters.uav.Get();
    ID3D11UnorderedAccessView* records = g_res.recordProbes.uav.Get();
    ID3D11Buffer* args = g_res.args.buffer.Get();
    const auto runArgs = [&] {
        Run(pass, g_sh.args.Get(), { { 7u, g_res.counters.srv.Get() } }, { g_res.args.uav.Get() }, 1);
    };

    // Lifetime, then zero the bins of freed probes (before seeding can reuse their indices).
    Run(pass, g_sh.lifetime.Get(), {}, { table, probes, counters, records }, (kTotalCapacity + 63) / 64);
    MarkTimer(context, "lifetime");
    runArgs();
    Run(pass, g_sh.clearFreed.Get(), { { 5u, g_res.probes.srv.Get() }, { 7u, g_res.counters.srv.Get() } },
        { g_res.accum[0].uav.Get(), g_res.accum[1].uav.Get(), g_res.accum[2].uav.Get(), g_res.accum[3].uav.Get() },
        0, 1, 1, {}, args, 12 * kArgsClearFreed);
    MarkTimer(context, "freed");

    // Seed c0 from depth, then resolve the records that raced on a key.
    const UINT gx = (g_res.recordsX + 7) / 8, gy = (g_res.recordsY + 7) / 8;
    Run(pass, g_sh.seed.Get(), { { 0u, depthSrv }, { 2u, objectMotion } }, { table, probes, counters, records }, gx, gy);
    Run(pass, g_sh.resolve.Get(), { { 0u, depthSrv }, { 2u, objectMotion } }, { table, probes, counters, records }, gx, gy);
    MarkTimer(context, "seed");

    // Cascade fill 1..3 (indirect over the previous cascade's active list).
    runArgs();
    for (uint32_t n = 1; n < kCascades; ++n)
    {
        Run(pass, g_sh.fill.Get(), {}, { table, probes, counters, records }, 0, 1, 1, { n, 0, 0, 0 }, args,
            12 * (kArgsFill + n));
        runArgs();
    }
    MarkTimer(context, "fill");

    // Later stages (tracer, merge/gather).
    if (PassFn trace = TraceHook())
    {
        static bool logged = false;
        if (!trace(pass))
            LogOnce(logged, "trace hook reported a failure");
        MarkTimer(context, "trace");
    }
    if (PassFn merge = MergeHook())
    {
        static bool logged = false;
        if (!merge(pass))
            LogOnce(logged, "merge hook reported a failure");
        MarkTimer(context, "merge");
    }
    ID3D11Buffer* noCb[2] = {};
    context->CSSetConstantBuffers(0, 2, noCb);
    context->CSSetShader(nullptr, nullptr, 0);

    if (debugView > 0)
    {
        DrawDebug(pass, color, colorDesc);
        MarkTimer(context, "debug");
    }
    CopyCounters(context);
    EndTimer(context);
    if (g_frame <= 3 || (g_diagnostics && g_frame % g_logInterval == 0))
        LogStats();
}

std::wstring OverlayText()
{
    if (!g_enabled)
        return {};
    std::wostringstream t;
    t.setf(std::ios::fixed);
    t.precision(1);
    const int view = g_debugView.load();
    t << L"RC     [" << KeyName(g_activeKey) << L"]  " << (g_failed ? L"FAILED (see log)" : g_active.load() ? L"ON" : L"OFF");
    if (g_active.load() && GetTickCount64() - g_lastEvalTick.load() > 250)
        t << L" (not running: needs effects on)";
    t << L"\nRC dbg [" << KeyName(g_debugKey) << L"]  " << view << L"/" << (kDebugViews - 1) << L"  " << kDebugNames[view];
    {
        std::lock_guard lock(g_statsMutex);
        if (!g_statsLine.empty())
            t << L"  " << g_statsLine;
    }
    t << L"  c0 " << g_c0Pixels << L" px";
    return t.str();
}

bool OverlayWanted()
{
    return g_enabled && (g_debugView.load() != 0 || GetTickCount64() - g_lastKeyTick.load() < 4000);
}
} // namespace rc
