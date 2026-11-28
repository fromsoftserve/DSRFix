// GPU frame profiler: timestamp + pipeline-statistics segments, sorted by GPU time (include/prof.h).
#include "prof.h"

#include <windows.h>
#include <wrl/client.h>
#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <vector>
#include "ini_stamp.h"

using Microsoft::WRL::ComPtr;

namespace prof
{
namespace
{
constexpr int kIdle = 0;                // Present stamp to the next stamp: present, vsync wait, unhooked work
constexpr int kGap = 1;                 // after a Scope or list boundary until the next stamp
constexpr int kBetween = 2;             // immediate context, after ExecuteCommandList returned
constexpr int kListStart = 3;           // a command list's commands before its first target bind
constexpr uint32_t kReloadEvery = 120;  // presents
constexpr uint64_t kGiveUp = 240;       // presents to wait for a window's queries
constexpr size_t kMaxSegs = 300000;

struct Settings
{
    bool enabled = false;
    uint32_t frames = 32;
    uint32_t every = 600;
    uint32_t top = 40;
    bool stats = true;
    bool cpu = true;
    uint32_t replayScopes = 0;
};

struct Label
{
    std::string name;
    uint64_t pixels = 0; // RT0 (else DSV) pixels, for overdraw
};

struct Seg
{
    int label = kGap;
    ComPtr<ID3D11Query> stamp;
    ComPtr<ID3D11Query> stats;
    uint32_t draws = 0;
    uint32_t dispatches = 0;
    uint32_t nullPs = 0;
    bool present = false;
};

// ---- CPU-side timers ----
constexpr int kCpuCount = static_cast<int>(Cpu::Count);
struct CpuSet
{
    std::atomic<int64_t> ticks[kCpuCount]{};
    std::atomic<uint64_t> n[kCpuCount]{};
    std::atomic<int64_t> spanTicks[4]{}, spanMax[4]{};
    std::atomic<uint64_t> spanRuns[4]{}, spanDraws[4]{};
    std::atomic<uint64_t> frames{ 0 };
    std::atomic<int64_t> periodTicks{ 0 }, periodMax{ 0 }, presentTicks{ 0 }, presentMax{ 0 };
};
struct CpuRun
{
    ID3D11DeviceContext* context = nullptr;
    unsigned cascade = 0;
    int64_t first = 0, last = 0;
    uint32_t draws = 0;
};
struct CpuLocal
{
    int64_t ticks[kCpuCount]{};
    uint32_t n[kCpuCount]{};
    uint32_t pending = 0;
    bool shadow = false;
    CpuRun run;
};
CpuSet g_cpu[2]; // 0 = between GPU windows, 1 = inside one
std::atomic<bool> g_cpuOn{ false };
std::atomic<bool> g_forceCpu{ false };                // [FrameTime] recording keeps the CPU counters on
std::atomic<int64_t> g_frameTicks[static_cast<int>(Cpu::Count)]{}; // since the last TakeFrame
std::atomic<uint64_t> g_frameN[static_cast<int>(Cpu::Count)]{};
std::atomic<uint32_t> g_replayScopes{ 0 };
// Occlusion Begin / SetPredication counters run only while profiling is on (they are printed only in its report; the
// QueryInterface + GetDesc per Begin cost every frame otherwise).
std::atomic<bool> g_counting{ false };
thread_local CpuLocal t_cpu;
int64_t g_qpcFrequency = 0;
int64_t g_lastPresent = 0, g_presentStart = 0; // immediate thread only
void CpuReport();
void CpuFlush(ID3D11DeviceContext* context);

struct Ctx
{
    bool open = false;
    size_t seg = 0;
    int scope = 0;
    int suppress = 0;
};

LogFn g_log = nullptr;
std::filesystem::path g_ini;
std::mutex g_mutex; // everything below except the atomics and the hook tables
Settings g_set;
ComPtr<ID3D11Device> g_device;
std::atomic<bool> g_active{ false };
ID3D11DeviceContext* g_immediate = nullptr; // identity only
std::atomic<int> g_openCount{ 0 };
std::vector<Label> g_labels;
std::unordered_map<std::string, int> g_labelIndex;
std::unordered_map<ID3D11DeviceContext*, Ctx> g_ctx;
std::vector<Seg> g_segs;
std::vector<ComPtr<ID3D11Query>> g_freeStamps;
std::vector<ComPtr<ID3D11Query>> g_freeStats;
ComPtr<ID3D11Query> g_disjoint;
enum class State { Idle, Recording, Resolving } g_state = State::Idle;
uint64_t g_frame = 0;
uint64_t g_nextStart = 600;
uint64_t g_windowFrames = 0;
uint64_t g_resolveStart = 0;
uint64_t g_windows = 0;
bool g_overflow = false;
bool g_loggedConfig = false;

// The game's occlusion-query use (all contexts).
std::atomic<uint64_t> g_createdOcclusion{ 0 }, g_createdPredicate{ 0 }, g_createdStatsOther{ 0 };
std::atomic<uint64_t> g_beginsOcclusion{ 0 }, g_setPredication{ 0 }, g_setPredicationNull{ 0 };

using CreateQueryFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_QUERY_DESC*, ID3D11Query**);
using CreatePredicateFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_QUERY_DESC*, ID3D11Predicate**);
using BeginFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Asynchronous*);
using SetPredicationFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Predicate*, BOOL);

CreateQueryFn g_createQuery = nullptr;
CreatePredicateFn g_createPredicate = nullptr;
std::mutex g_hookMutex;
std::unordered_map<void**, BeginFn> g_begin;              // by vtable
std::unordered_map<void**, SetPredicationFn> g_setPred;   // by vtable
std::unordered_map<void*, void*> g_trampolines;           // by hooked function

void Log(const std::string& s)
{
    if (g_log)
        g_log("[prof] " + s);
}

Settings Read()
{
    const wchar_t* ini = g_ini.c_str();
    Settings s;
    s.enabled = GetPrivateProfileIntW(L"Prof", L"Enabled", 0, ini) != 0;
    s.frames = std::clamp<UINT>(GetPrivateProfileIntW(L"Prof", L"Frames", 32, ini), 4, 240);
    s.every = std::clamp<UINT>(GetPrivateProfileIntW(L"Prof", L"Every", 600, ini), s.frames + 8, 100000);
    s.top = std::clamp<UINT>(GetPrivateProfileIntW(L"Prof", L"Top", 40, ini), 5, 200);
    s.stats = GetPrivateProfileIntW(L"Prof", L"Stats", 1, ini) != 0;
    s.cpu = GetPrivateProfileIntW(L"Prof", L"Cpu", 1, ini) != 0;
    s.replayScopes = GetPrivateProfileIntW(L"Prof", L"ReplayScopes", 0, ini) & 3u;
    return s;
}

std::string SettingsText(const Settings& s)
{
    std::ostringstream t;
    t << "Enabled " << s.enabled << ", Frames " << s.frames << ", Every " << s.every << ", Top " << s.top << ", Stats "
      << s.stats << ", Cpu " << s.cpu << ", ReplayScopes " << s.replayScopes;
    return t.str();
}

int LabelLocked(const std::string& name, uint64_t pixels)
{
    const auto it = g_labelIndex.find(name);
    if (it != g_labelIndex.end())
        return it->second;
    const int index = static_cast<int>(g_labels.size());
    g_labels.push_back({ name, pixels });
    g_labelIndex.emplace(name, index);
    return index;
}

std::string ViewText(ID3D11View* view, uint64_t* pixels, bool sizeToo)
{
    ComPtr<ID3D11Resource> r;
    view->GetResource(&r);
    ComPtr<ID3D11Texture2D> tex;
    if (!r || FAILED(r.As(&tex)))
        return "non2D";
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    if (pixels && !*pixels)
        *pixels = uint64_t(d.Width) * d.Height;
    std::ostringstream t;
    if (sizeToo)
        t << d.Width << "x" << d.Height << " ";
    t << "f" << d.Format;
    if (d.ArraySize > 1)
        t << " a" << d.ArraySize;
    if (d.SampleDesc.Count > 1)
        t << " ms" << d.SampleDesc.Count;
    return t.str();
}

int TargetsLabelLocked(UINT count, ID3D11RenderTargetView* const* rtvs, ID3D11DepthStencilView* dsv, UINT uavCount,
    bool immediate)
{
    std::ostringstream t;
    uint64_t pixels = 0;
    UINT bound = 0;
    std::ostringstream formats;
    for (UINT i = 0; rtvs && i < count && i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i)
        if (rtvs[i])
        {
            formats << (bound ? "," : "") << ViewText(rtvs[i], &pixels, bound == 0);
            ++bound;
        }
    t << "RT" << bound;
    if (bound)
        t << " " << formats.str();
    uint64_t depthPixels = 0;
    t << " | DSV " << (dsv ? ViewText(dsv, &depthPixels, true) : std::string("-"));
    if (!pixels)
        pixels = depthPixels;
    if (uavCount && uavCount != D3D11_KEEP_UNORDERED_ACCESS_VIEWS)
        t << " | UAV" << uavCount;
    if (immediate)
        t << " [imm]"; // bound on the immediate context itself, not inside a command list (see prof.h)
    return LabelLocked(t.str(), pixels);
}

int CurrentTargetsLabelLocked(ID3D11DeviceContext* c)
{
    ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    ID3D11DepthStencilView* dsv = nullptr;
    c->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
    const int label = TargetsLabelLocked(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv, 0, c == g_immediate);
    for (auto* v : rtvs)
        if (v)
            v->Release();
    if (dsv)
        dsv->Release();
    return label;
}

ComPtr<ID3D11Query> Take(std::vector<ComPtr<ID3D11Query>>& pool, D3D11_QUERY type)
{
    if (!pool.empty())
    {
        ComPtr<ID3D11Query> q = std::move(pool.back());
        pool.pop_back();
        return q;
    }
    ComPtr<ID3D11Query> q;
    D3D11_QUERY_DESC d{ type, 0 };
    if (g_device)
        g_device->CreateQuery(&d, &q);
    return q;
}

void CloseLocked(ID3D11DeviceContext* c, Ctx& x, bool gap)
{
    if (x.open)
    {
        Seg& s = g_segs[x.seg];
        if (s.stats)
            c->End(s.stats.Get());
        x.open = false;
        --g_openCount;
    }
    if (gap && g_active.load(std::memory_order_relaxed) && g_segs.size() < kMaxSegs)
    {
        Seg s;
        s.label = kGap;
        s.stamp = Take(g_freeStamps, D3D11_QUERY_TIMESTAMP);
        if (s.stamp)
        {
            c->End(s.stamp.Get());
            g_segs.push_back(std::move(s));
        }
    }
}

// A bare stamp (no statistics, nothing left open): the time until the next stamp gets `label`.
void StampLocked(ID3D11DeviceContext* c, int label)
{
    if (!g_active.load(std::memory_order_relaxed) || g_segs.size() >= kMaxSegs)
        return;
    Seg s;
    s.label = label;
    s.stamp = Take(g_freeStamps, D3D11_QUERY_TIMESTAMP);
    if (s.stamp)
    {
        c->End(s.stamp.Get());
        g_segs.push_back(std::move(s));
    }
}

void OpenLocked(ID3D11DeviceContext* c, Ctx& x, int label)
{
    CloseLocked(c, x, false);
    if (g_segs.size() >= kMaxSegs)
    {
        g_overflow = true;
        return;
    }
    Seg s;
    s.label = label;
    s.stamp = Take(g_freeStamps, D3D11_QUERY_TIMESTAMP);
    if (!s.stamp)
        return;
    c->End(s.stamp.Get());
    if (g_set.stats)
    {
        s.stats = Take(g_freeStats, D3D11_QUERY_PIPELINE_STATISTICS);
        if (s.stats)
            c->Begin(s.stats.Get());
    }
    g_segs.push_back(std::move(s));
    x.open = true;
    x.seg = g_segs.size() - 1;
    ++g_openCount;
}

// Inactive but a segment may still be open on this context (window ended while it was recording): close it.
void CloseIfOpen(ID3D11DeviceContext* c)
{
    if (g_openCount.load(std::memory_order_relaxed) <= 0)
        return;
    std::lock_guard lock(g_mutex);
    const auto it = g_ctx.find(c);
    if (it != g_ctx.end() && it->second.open)
        CloseLocked(c, it->second, false);
}

void PushPresentLocked(ID3D11DeviceContext* imm)
{
    Seg s;
    s.label = kIdle;
    s.present = true;
    s.stamp = Take(g_freeStamps, D3D11_QUERY_TIMESTAMP);
    if (!s.stamp)
        return;
    imm->End(s.stamp.Get());
    g_segs.push_back(std::move(s));
}

std::string Num(double v)
{
    std::ostringstream t;
    if (v >= 1e6)
        t << std::fixed << std::setprecision(2) << v / 1e6 << "M";
    else if (v >= 1e3)
        t << std::fixed << std::setprecision(1) << v / 1e3 << "k";
    else
        t << std::fixed << std::setprecision(v < 10 ? 1 : 0) << v;
    return t.str();
}

void ReportLocked(ID3D11DeviceContext* imm, bool gaveUp)
{
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
    const bool djOk = g_disjoint &&
        imm->GetData(g_disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
    struct Item { uint64_t t; size_t i; };
    std::vector<Item> items;
    items.reserve(g_segs.size());
    size_t unresolved = 0;
    for (size_t i = 0; i < g_segs.size(); ++i)
    {
        uint64_t t = 0;
        if (imm->GetData(g_segs[i].stamp.Get(), &t, sizeof(t), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK)
            items.push_back({ t, i });
        else
            ++unresolved;
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.t < b.t; });
    std::vector<size_t> presents; // positions in items
    for (size_t k = 0; k < items.size(); ++k)
        if (g_segs[items[k].i].present)
            presents.push_back(k);
    std::ostringstream head;
    head << "window " << g_windows << " (" << g_windowFrames << " frames, " << g_segs.size() << " stamps";
    if (unresolved)
        head << ", " << unresolved << " never resolved" << (gaveUp ? " (gave up)" : "");
    if (g_overflow)
        head << ", OVERFLOW";
    head << ")";
    if (!djOk || dj.Disjoint || !dj.Frequency || presents.size() < 3)
    {
        Log(head.str() + ": dropped (" + (!djOk ? "disjoint query not ready" : dj.Disjoint ? "disjoint" :
            !dj.Frequency ? "no frequency" : "fewer than 3 present stamps") + ")");
        return;
    }
    const size_t first = presents[1]; // skip the first frame: lists recorded before the window run in it
    const size_t last = presents.back();
    const double frames = double(presents.size() - 2);
    const double toMs = 1000.0 / double(dj.Frequency);

    struct Agg
    {
        double ms = 0;
        double segs = 0, draws = 0, dispatches = 0, nullPs = 0;
        double prims = 0, ps = 0, vs = 0;
        double maxMs = 0; // longest single segment
        int statSegs = 0;
    };
    std::vector<Agg> agg(g_labels.size());
    size_t statsMissing = 0;
    for (size_t k = first; k < last; ++k)
    {
        const Seg& s = g_segs[items[k].i];
        Agg& a = agg[s.label];
        const double segMs = double(items[k + 1].t - items[k].t) * toMs;
        a.ms += segMs;
        a.maxMs = std::max(a.maxMs, segMs);
        a.segs += 1;
        a.draws += s.draws;
        a.dispatches += s.dispatches;
        a.nullPs += s.nullPs;
        if (s.stats)
        {
            D3D11_QUERY_DATA_PIPELINE_STATISTICS p{};
            if (imm->GetData(s.stats.Get(), &p, sizeof(p), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK)
            {
                a.prims += double(p.CInvocations);
                a.ps += double(p.PSInvocations);
                a.vs += double(p.VSInvocations);
                ++a.statSegs;
            }
            else
                ++statsMissing;
        }
    }
    const double total = double(items[last].t - items[first].t) * toMs / frames;
    const double idle = agg[kIdle].ms / frames;
    std::ostringstream t;
    t << std::fixed << std::setprecision(2) << head.str() << ": GPU frame " << total << " ms = busy " << (total - idle)
      << " + idle (present/vsync/unhooked) " << idle << "; " << Num((last - first) / frames) << " segments/frame";
    if (statsMissing)
        t << ", " << statsMissing << " stats queries not ready";
    Log(t.str());
    std::vector<int> order;
    for (int i = 0; i < static_cast<int>(agg.size()); ++i)
        if (i != kIdle && agg[i].segs > 0)
            order.push_back(i);
    std::sort(order.begin(), order.end(), [&](int a, int b) { return agg[a].ms > agg[b].ms; });
    const double busy = std::max(total - idle, 1e-6);
    Log("    ms/frame  %busy  segs  draws  disp  nullPS%   prims      PS  overdraw  maxseg  label");
    double shown = 0;
    for (size_t r = 0; r < order.size() && r < g_set.top; ++r)
    {
        const Agg& a = agg[order[r]];
        const Label& l = g_labels[order[r]];
        const double ms = a.ms / frames;
        shown += ms;
        char line[512];
        const double ps = a.ps / frames;
        std::snprintf(line, sizeof(line), "  %8.3f  %5.1f  %4s  %5s  %4s  %6.0f  %6s  %6s  %8s  %6.2f  %s", ms,
            100.0 * ms / busy,
            Num(a.segs / frames).c_str(), Num(a.draws / frames).c_str(), Num(a.dispatches / frames).c_str(),
            a.draws > 0 ? 100.0 * a.nullPs / a.draws : 0.0, a.statSegs ? Num(a.prims / frames).c_str() : "-",
            a.statSegs ? Num(ps).c_str() : "-",
            a.statSegs && l.pixels ? [&] { std::ostringstream o; o << std::fixed << std::setprecision(2)
                << ps / double(l.pixels); return o.str(); }().c_str() : "-",
            a.maxMs, l.name.c_str());
        Log(line);
    }
    std::ostringstream tail;
    tail << std::fixed << std::setprecision(3) << "  shown " << shown << " ms of busy " << busy << " ("
         << order.size() << " labels). Game occlusion use: queries created occlusion " << g_createdOcclusion.load()
         << ", predicates " << g_createdPredicate.load() << ", pipeline-stats by others " << g_createdStatsOther.load()
         << "; occlusion Begins " << g_beginsOcclusion.load() << ", SetPredication non-null " << g_setPredication.load()
         << " / null " << g_setPredicationNull.load();
    Log(tail.str());
    // Where the GPU can only have been waiting for the CPU (prof.h): nothing but immediate-context state calls runs
    // in these, so a large sum means a CPU-bound frame, not a slow pass.
    double waitMs = 0, immMs = 0;
    for (size_t i = 0; i < agg.size(); ++i)
    {
        const std::string& name = g_labels[i].name;
        if (static_cast<int>(i) == kBetween)
            waitMs += agg[i].ms / frames;
        else if (name.size() > 6 && name.compare(name.size() - 6, 6, " [imm]") == 0 && agg[i].draws == 0)
            immMs += agg[i].ms / frames;
    }
    std::ostringstream w;
    w << std::fixed << std::setprecision(2) << "  wait rows: between lists " << waitMs
      << " ms + immediate-context binds without draws " << immMs << " ms + idle " << idle << " ms = "
      << (waitMs + immMs + idle) << " ms/frame the GPU was not inside a command list; inside lists and our passes "
      << (total - waitMs - immMs - idle) << " ms/frame";
    Log(w.str());
    CpuReport();
}

bool AllReadyLocked(ID3D11DeviceContext* imm)
{
    if (g_disjoint && imm->GetData(g_disjoint.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
        return false;
    for (const Seg& s : g_segs)
    {
        if (imm->GetData(s.stamp.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
            return false;
        if (s.stats && imm->GetData(s.stats.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
            return false;
    }
    return true;
}

void RecycleLocked(bool gaveUp)
{
    // A context that still has a segment open (never drew or finished since the window ended) keeps its stats query
    // begun: drop that one instead of reusing it.
    std::vector<bool> stillOpen(g_segs.size(), false);
    for (auto& [c, x] : g_ctx)
        if (x.open)
        {
            stillOpen[x.seg] = true;
            x.open = false;
            --g_openCount;
        }
    for (size_t i = 0; i < g_segs.size(); ++i)
    {
        Seg& s = g_segs[i];
        if (gaveUp)
            continue; // an unresolved query may still sit in a list that runs later: never reuse these
        if (s.stamp)
            g_freeStamps.push_back(std::move(s.stamp));
        if (s.stats && !stillOpen[i])
            g_freeStats.push_back(std::move(s.stats));
    }
    g_segs.clear();
    g_overflow = false;
}

// ---- CPU-side timers ----
void CpuFlushRun(CpuLocal& t, CpuSet& set)
{
    CpuRun& r = t.run;
    if (r.context && r.draws)
    {
        const unsigned c = r.cascade & 3u;
        const int64_t span = r.last - r.first;
        set.spanTicks[c] += span;
        if (span > set.spanMax[c].load(std::memory_order_relaxed))
            set.spanMax[c] = span;
        ++set.spanRuns[c];
        set.spanDraws[c] += r.draws;
    }
    r = CpuRun{};
}

// This thread's pending counts into the shared set; `context` null or the run's context also closes the cascade run.
void CpuFlush(ID3D11DeviceContext* context)
{
    CpuLocal& t = t_cpu;
    CpuSet& set = g_cpu[g_active.load(std::memory_order_relaxed) ? 1 : 0];
    if (t.pending)
    {
        for (int i = 0; i < kCpuCount; ++i)
            if (t.n[i] || t.ticks[i])
            {
                set.ticks[i] += t.ticks[i];
                set.n[i] += t.n[i];
                g_frameTicks[i].fetch_add(t.ticks[i], std::memory_order_relaxed);
                g_frameN[i].fetch_add(t.n[i], std::memory_order_relaxed);
                t.ticks[i] = 0;
                t.n[i] = 0;
            }
        t.pending = 0;
    }
    if (!context || t.run.context == context)
        CpuFlushRun(t, set);
}

void CpuReport()
{
    if (!g_cpuOn.load(std::memory_order_relaxed) || g_qpcFrequency <= 0)
        return;
    const double toMs = 1000.0 / double(g_qpcFrequency);
    static const char* const kNames[2] = { "between GPU windows", "inside the GPU window" };
    for (int k = 0; k < 2; ++k)
    {
        CpuSet& set = g_cpu[k];
        const uint64_t frames = set.frames.exchange(0);
        int64_t ticks[kCpuCount];
        uint64_t n[kCpuCount];
        for (int i = 0; i < kCpuCount; ++i)
        {
            ticks[i] = set.ticks[i].exchange(0);
            n[i] = set.n[i].exchange(0);
        }
        int64_t spanTicks[4], spanMax[4];
        uint64_t spanRuns[4], spanDraws[4];
        for (int c = 0; c < 4; ++c)
        {
            spanTicks[c] = set.spanTicks[c].exchange(0);
            spanMax[c] = set.spanMax[c].exchange(0);
            spanRuns[c] = set.spanRuns[c].exchange(0);
            spanDraws[c] = set.spanDraws[c].exchange(0);
        }
        const int64_t period = set.periodTicks.exchange(0), periodMax = set.periodMax.exchange(0);
        const int64_t present = set.presentTicks.exchange(0), presentMax = set.presentMax.exchange(0);
        if (!frames)
            continue;
        const double f = double(frames);
        const auto ms = [&](Cpu c) { return double(ticks[static_cast<int>(c)]) * toMs / f; };
        const auto cnt = [&](Cpu c) { return double(n[static_cast<int>(c)]) / f; };
        std::ostringstream t;
        t << std::fixed << std::setprecision(2) << "  cpu " << kNames[k] << " (" << frames
          << " frames; ms/frame are sums over all threads unless marked wall): frame period " << double(period) * toMs / f
          << " ms wall (max " << double(periodMax) * toMs << "), blocked in Present " << double(present) * toMs / f
          << " (max " << double(presentMax) * toMs << "), inside ExecuteCommandList " << ms(Cpu::Execute) << " ("
          << Num(cnt(Cpu::Execute)) << " lists)";
        Log(t.str());
        std::ostringstream d;
        const double hook = ms(Cpu::DrawHook), d3d = ms(Cpu::DrawD3D);
        d << std::fixed << std::setprecision(2) << "    draw hooks: " << Num(cnt(Cpu::DrawHook)) << " draws ("
          << Num(cnt(Cpu::DrawHookShadow)) << " sun-atlas, " << Num(cnt(Cpu::SkippedDraw))
          << " not issued as such: cache reuse or fused two-sided) "
          << hook << " ms (sun-atlas " << ms(Cpu::DrawHookShadow) << "), of it original D3D draw calls " << d3d << " ("
          << Num(cnt(Cpu::DrawD3D)) << " calls), mod code + replay state calls " << (hook - d3d);
        if (cnt(Cpu::DrawHook) > 0)
            d << " = " << std::setprecision(3) << 1000.0 * (hook - d3d) / cnt(Cpu::DrawHook) << " us/draw"
              << std::setprecision(2);
        d << " | replays (inside the above): back-face " << Num(cnt(Cpu::BackFace)) << " " << ms(Cpu::BackFace)
          << " ms, fused two-sided " << Num(cnt(Cpu::Fused)) << " " << ms(Cpu::Fused) << " ms, rc voxel "
          << Num(cnt(Cpu::RcReplay)) << " " << ms(Cpu::RcReplay) << " ms, pcube " << Num(cnt(Cpu::Pcube)) << " "
          << ms(Cpu::Pcube) << " ms | buffer-write hooks (original call excluded): Map " << Num(cnt(Cpu::MapHook)) << " "
          << ms(Cpu::MapHook) << " ms, Unmap " << Num(cnt(Cpu::UnmapHook)) << " " << ms(Cpu::UnmapHook)
          << " ms, UpdateSubresource " << Num(cnt(Cpu::UpdateHook)) << " " << ms(Cpu::UpdateHook) << " ms";
        Log(d.str());
        std::ostringstream c;
        c << std::fixed << std::setprecision(2)
          << "    sun pass recording by cascade (wall, first to last draw of a cascade on one context): draws/frame";
        for (int i = 0; i < 4; ++i)
            c << (i ? "/" : " ") << Num(double(spanDraws[i]) / f);
        c << ", span ms/frame";
        for (int i = 0; i < 4; ++i)
            c << (i ? "/" : " ") << double(spanTicks[i]) * toMs / f;
        c << ", longest single run ms";
        for (int i = 0; i < 4; ++i)
            c << (i ? "/" : " ") << double(spanMax[i]) * toMs;
        c << ", us per draw";
        for (int i = 0; i < 4; ++i)
            c << (i ? "/" : " ") << (spanDraws[i] ? 1000.0 * double(spanTicks[i]) * toMs / double(spanDraws[i]) : 0.0);
        c << ", runs/frame";
        for (int i = 0; i < 4; ++i)
            c << (i ? "/" : " ") << double(spanRuns[i]) / f;
        Log(c.str());
    }
}

// ---- occlusion-use hooks ----
HRESULT STDMETHODCALLTYPE CreateQueryHook(ID3D11Device* device, const D3D11_QUERY_DESC* desc, ID3D11Query** query)
{
    if (desc && query)
    {
        if (desc->Query == D3D11_QUERY_OCCLUSION || desc->Query == D3D11_QUERY_OCCLUSION_PREDICATE)
            ++g_createdOcclusion;
    }
    return g_createQuery(device, desc, query);
}

HRESULT STDMETHODCALLTYPE CreatePredicateHook(ID3D11Device* device, const D3D11_QUERY_DESC* desc,
    ID3D11Predicate** predicate)
{
    if (predicate)
        ++g_createdPredicate;
    return g_createPredicate(device, desc, predicate);
}

// Per-thread cache of the by-vtable originals: the maps only gain entries and an entry never changes, so a cached hit
// is current. Begin/SetPredication run per occlusion query on every recording thread; this skips g_hookMutex there.
template <class Fn>
Fn CachedOriginal(const std::unordered_map<void**, Fn>& map, void** vtable)
{
    thread_local void** cachedVtable[2]{};
    thread_local Fn cachedFn[2]{};
    thread_local unsigned next = 0;
    for (int i = 0; i < 2; ++i)
        if (cachedVtable[i] == vtable)
            return cachedFn[i];
    Fn found = nullptr;
    {
        std::lock_guard lock(g_hookMutex);
        const auto it = map.find(vtable);
        if (it != map.end())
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

void STDMETHODCALLTYPE BeginHook(ID3D11DeviceContext* context, ID3D11Asynchronous* async)
{
    BeginFn original = CachedOriginal(g_begin, *reinterpret_cast<void***>(context));
    if (async && g_counting.load(std::memory_order_relaxed))
    {
        ComPtr<ID3D11Query> q;
        if (SUCCEEDED(async->QueryInterface(IID_PPV_ARGS(&q))))
        {
            D3D11_QUERY_DESC d{};
            q->GetDesc(&d);
            if (d.Query == D3D11_QUERY_OCCLUSION || d.Query == D3D11_QUERY_OCCLUSION_PREDICATE)
                ++g_beginsOcclusion;
        }
    }
    if (original)
        original(context, async);
}

void STDMETHODCALLTYPE SetPredicationHook(ID3D11DeviceContext* context, ID3D11Predicate* predicate, BOOL value)
{
    SetPredicationFn original = CachedOriginal(g_setPred, *reinterpret_cast<void***>(context));
    if (g_counting.load(std::memory_order_relaxed))
        ++(predicate ? g_setPredication : g_setPredicationNull);
    if (original)
        original(context, predicate, value);
}

bool HookAt(void* target, void* detour, void** original, const char* name)
{
    std::lock_guard lock(g_hookMutex);
    const auto it = g_trampolines.find(target);
    if (it != g_trampolines.end())
    {
        *original = it->second;
        return true;
    }
    MH_STATUS st = MH_CreateHook(target, detour, original);
    if (st == MH_OK)
        st = MH_EnableHook(target);
    if (st != MH_OK)
    {
        Log(std::string("hook ") + name + " failed: " + MH_StatusToString(st));
        return false;
    }
    g_trampolines[target] = *original;
    return true;
}
} // namespace

void Configure(const std::filesystem::path& root, LogFn log)
{
    g_log = log;
    g_ini = root / "dsr_prof.ini";
    std::lock_guard lock(g_mutex);
    g_set = Read();
    if (g_labels.empty())
    {
        LabelLocked("(idle: present, vsync wait, unhooked)", 0);
        LabelLocked("(gap: after our pass / list boundary)", 0);
        LabelLocked("(between lists: immediate context, GPU waits for the CPU here)", 0);
        LabelLocked("(list start: before its first target bind)", 0);
    }
    g_cpuOn = (g_set.enabled && g_set.cpu) || g_forceCpu.load();
    g_counting = g_set.enabled;
    g_replayScopes = g_set.enabled ? g_set.replayScopes : 0u;
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    g_qpcFrequency = f.QuadPart;
    Log("configured: " + SettingsText(g_set) + " (dsr_prof.ini, re-read every 120 presents)");
    g_loggedConfig = true;
}

bool HookDevice(ID3D11Device* device, ID3D11DeviceContext* immediate)
{
    if (!device)
        return false;
    {
        std::lock_guard lock(g_mutex);
        g_device = device;
        g_immediate = immediate;
    }
    void** vt = *reinterpret_cast<void***>(device);
    bool ok = HookAt(vt[24], reinterpret_cast<void*>(&CreateQueryHook), reinterpret_cast<void**>(&g_createQuery),
                  "CreateQuery") &&
        HookAt(vt[25], reinterpret_cast<void*>(&CreatePredicateHook), reinterpret_cast<void**>(&g_createPredicate),
            "CreatePredicate");
    HookContext(immediate);
    return ok;
}

void HookContext(ID3D11DeviceContext* context)
{
    if (!context)
        return;
    void** vt = *reinterpret_cast<void***>(context);
    {
        std::lock_guard lock(g_hookMutex);
        if (g_begin.contains(vt))
            return;
    }
    void* begin = nullptr;
    void* setPred = nullptr;
    const bool a = HookAt(vt[27], reinterpret_cast<void*>(&BeginHook), &begin, "Begin");
    const bool b = HookAt(vt[30], reinterpret_cast<void*>(&SetPredicationHook), &setPred, "SetPredication");
    std::lock_guard lock(g_hookMutex);
    if (a)
        g_begin[vt] = reinterpret_cast<BeginFn>(begin);
    if (b)
        g_setPred[vt] = reinterpret_cast<SetPredicationFn>(setPred);
}

void OnTargets(ID3D11DeviceContext* context, UINT count, ID3D11RenderTargetView* const* rtvs,
    ID3D11DepthStencilView* dsv, UINT uavCount)
{
    if (!g_active.load(std::memory_order_relaxed))
    {
        CloseIfOpen(context);
        return;
    }
    std::lock_guard lock(g_mutex);
    Ctx& x = g_ctx[context];
    if (x.scope > 0 || x.suppress > 0)
        return;
    OpenLocked(context, x, TargetsLabelLocked(count, rtvs, dsv, uavCount, context == g_immediate));
}

void OnWork(ID3D11DeviceContext* context, bool draw)
{
    if (!g_active.load(std::memory_order_relaxed))
    {
        CloseIfOpen(context);
        return;
    }
    bool nullPs = false;
    if (draw)
    {
        ID3D11PixelShader* ps = nullptr;
        context->PSGetShader(&ps, nullptr, nullptr);
        nullPs = ps == nullptr;
        if (ps)
            ps->Release();
    }
    std::lock_guard lock(g_mutex);
    Ctx& x = g_ctx[context];
    if (!x.open && x.scope == 0)
        OpenLocked(context, x, CurrentTargetsLabelLocked(context));
    if (!x.open)
        return;
    Seg& s = g_segs[x.seg];
    if (draw)
    {
        ++s.draws;
        s.nullPs += nullPs ? 1 : 0;
    }
    else
        ++s.dispatches;
}

void OnFinish(ID3D11DeviceContext* context)
{
    if (g_cpuOn.load(std::memory_order_relaxed))
        CpuFlush(context);
    if (!g_active.load(std::memory_order_relaxed) && g_openCount.load(std::memory_order_relaxed) <= 0)
        return;
    std::lock_guard lock(g_mutex);
    const auto it = g_ctx.find(context);
    if (it != g_ctx.end())
        CloseLocked(context, it->second, true);
}

void OnExecute(ID3D11DeviceContext* context)
{
    if (!g_active.load(std::memory_order_relaxed) && g_openCount.load(std::memory_order_relaxed) <= 0)
        return;
    std::lock_guard lock(g_mutex);
    const auto it = g_ctx.find(context);
    if (it != g_ctx.end())
        CloseLocked(context, it->second, false);
    // The list's own commands before its first target bind get their own label; a GPU that was waiting for this
    // call stays billed to whatever was open on the immediate context before it.
    if (context == g_immediate && (it == g_ctx.end() || it->second.scope == 0))
        StampLocked(context, kListStart);
}

void OnExecuted(ID3D11DeviceContext* context)
{
    if (!g_active.load(std::memory_order_relaxed) || context != g_immediate)
        return;
    std::lock_guard lock(g_mutex);
    Ctx& x = g_ctx[context];
    if (x.scope > 0)
        return;
    CloseLocked(context, x, false);
    StampLocked(context, kBetween);
}

void OnPresent(ID3D11DeviceContext* immediate)
{
    if (!immediate)
        return;
    if (g_cpuOn.load(std::memory_order_relaxed))
    {
        CpuFlush(nullptr);
        const int64_t now = CpuNow();
        CpuSet& set = g_cpu[g_active.load(std::memory_order_relaxed) ? 1 : 0];
        if (g_lastPresent)
        {
            const int64_t period = now - g_lastPresent;
            set.periodTicks += period;
            if (period > set.periodMax.load(std::memory_order_relaxed))
                set.periodMax = period;
            ++set.frames;
        }
        g_lastPresent = now;
        g_presentStart = now;
    }
    else
        g_lastPresent = g_presentStart = 0;
    std::lock_guard lock(g_mutex);
    ++g_frame;
    static IniStamp stamp; // under g_mutex
    if (g_frame % kReloadEvery == 0 && stamp.Changed(g_ini))
    {
        const Settings s = Read();
        if (s.enabled != g_set.enabled || s.frames != g_set.frames || s.every != g_set.every || s.top != g_set.top ||
            s.stats != g_set.stats || s.cpu != g_set.cpu || s.replayScopes != g_set.replayScopes)
        {
            if (s.enabled && !g_set.enabled)
                g_nextStart = g_frame + 30; // first window soon after switching on
            g_set = s;
            g_cpuOn = (s.enabled && s.cpu) || g_forceCpu.load();
            g_counting = s.enabled;
            g_replayScopes = s.enabled ? s.replayScopes : 0u;
            Log("reloaded: " + SettingsText(s));
        }
    }
    switch (g_state)
    {
    case State::Idle:
        if (g_set.enabled && g_device && g_frame >= g_nextStart)
        {
            if (!g_disjoint)
            {
                D3D11_QUERY_DESC d{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
                g_device->CreateQuery(&d, &g_disjoint);
            }
            if (!g_disjoint)
                break;
            immediate->Begin(g_disjoint.Get());
            g_windowFrames = 0;
            ++g_windows;
            g_active = true;
            PushPresentLocked(immediate);
            g_state = State::Recording;
            g_nextStart = g_frame + g_set.every;
        }
        break;
    case State::Recording:
    {
        Ctx& x = g_ctx[immediate];
        CloseLocked(immediate, x, false);
        PushPresentLocked(immediate);
        if (++g_windowFrames >= g_set.frames)
        {
            g_active = false;
            immediate->End(g_disjoint.Get());
            g_state = State::Resolving;
            g_resolveStart = g_frame;
        }
        break;
    }
    case State::Resolving:
    {
        const bool gaveUp = g_frame - g_resolveStart >= kGiveUp;
        if (g_frame - g_resolveStart < 4 || (!gaveUp && (g_openCount.load() > 0 || !AllReadyLocked(immediate))))
            break;
        ReportLocked(immediate, gaveUp);
        RecycleLocked(gaveUp);
        g_state = State::Idle;
        break;
    }
    }
}

Scope::Scope(ID3D11DeviceContext* context, const char* label) : m_context(context), m_on(false)
{
    if (!context || !g_active.load(std::memory_order_relaxed))
        return;
    std::lock_guard lock(g_mutex);
    Ctx& x = g_ctx[context];
    m_on = true;
    if (x.scope++ == 0)
        OpenLocked(context, x, LabelLocked(std::string("ours: ") + label, 0));
}

Scope::~Scope()
{
    if (!m_on)
        return;
    std::lock_guard lock(g_mutex);
    Ctx& x = g_ctx[m_context];
    if (--x.scope == 0)
        CloseLocked(m_context, x, true);
}

Suppress::Suppress(ID3D11DeviceContext* context) : m_context(context), m_on(false)
{
    if (!context || !g_active.load(std::memory_order_relaxed))
        return;
    std::lock_guard lock(g_mutex);
    ++g_ctx[context].suppress;
    m_on = true;
}

Suppress::~Suppress()
{
    if (!m_on)
        return;
    std::lock_guard lock(g_mutex);
    --g_ctx[m_context].suppress;
}

ReplayScope::ReplayScope(ID3D11DeviceContext* context, const char* label, unsigned bit)
    : m_context(context), m_previous(-1), m_on(false)
{
    if (!context || !g_active.load(std::memory_order_relaxed) ||
        !(g_replayScopes.load(std::memory_order_relaxed) & (1u << bit)))
        return;
    std::lock_guard lock(g_mutex);
    Ctx& x = g_ctx[context];
    if (x.scope > 0)
        return;
    m_previous = x.open ? g_segs[x.seg].label : CurrentTargetsLabelLocked(context);
    OpenLocked(context, x, LabelLocked(std::string("ours: ") + label, 0));
    if (x.open)
    {
        ++g_segs[x.seg].draws;
        m_on = true;
    }
}

ReplayScope::~ReplayScope()
{
    if (!m_on)
        return;
    std::lock_guard lock(g_mutex);
    Ctx& x = g_ctx[m_context];
    // Back to the label the replay interrupted: the game's own draw comes after the replays.
    if (g_active.load(std::memory_order_relaxed))
        OpenLocked(m_context, x, m_previous);
    else
        CloseLocked(m_context, x, false);
}

void OnPresented()
{
    if (!g_cpuOn.load(std::memory_order_relaxed) || !g_presentStart)
        return;
    const int64_t blocked = CpuNow() - g_presentStart;
    CpuSet& set = g_cpu[g_active.load(std::memory_order_relaxed) ? 1 : 0];
    set.presentTicks += blocked;
    if (blocked > set.presentMax.load(std::memory_order_relaxed))
        set.presentMax = blocked;
}

bool CpuOn()
{
    return g_cpuOn.load(std::memory_order_relaxed);
}

int64_t CpuNow()
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

void CpuAdd(Cpu what, int64_t ticks, uint32_t count)
{
    if (!g_cpuOn.load(std::memory_order_relaxed))
        return;
    CpuLocal& t = t_cpu;
    t.ticks[static_cast<int>(what)] += ticks;
    t.n[static_cast<int>(what)] += count;
    if (++t.pending >= 256)
        CpuFlush(reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(1))); // counts only, keeps the run
}

void CpuCascadeDraw(ID3D11DeviceContext* context, unsigned cascade)
{
    if (!g_cpuOn.load(std::memory_order_relaxed))
        return;
    CpuLocal& t = t_cpu;
    t.shadow = true;
    const int64_t now = CpuNow();
    if (t.run.context != context || t.run.cascade != cascade)
    {
        CpuFlushRun(t, g_cpu[g_active.load(std::memory_order_relaxed) ? 1 : 0]);
        t.run = { context, cascade, now, now, 1 };
    }
    else
    {
        t.run.last = now;
        ++t.run.draws;
    }
}

int64_t CpuDrawBegin()
{
    if (!g_cpuOn.load(std::memory_order_relaxed))
        return 0;
    t_cpu.shadow = false;
    return CpuNow();
}

void CpuDrawEnd(int64_t begin)
{
    if (!begin)
        return;
    const int64_t ticks = CpuNow() - begin;
    if (t_cpu.shadow)
        CpuAdd(Cpu::DrawHookShadow, ticks);
    CpuAdd(Cpu::DrawHook, ticks);
}

void ForceCpu(bool on)
{
    g_forceCpu = on;
    if (on)
    {
        if (g_qpcFrequency <= 0)
        {
            LARGE_INTEGER f{};
            QueryPerformanceFrequency(&f);
            g_qpcFrequency = f.QuadPart;
        }
        g_cpuOn = true;
    }
}

void TakeFrame(int64_t* ticks, uint64_t* n)
{
    for (int i = 0; i < kCpuCount; ++i)
    {
        ticks[i] = g_frameTicks[i].exchange(0, std::memory_order_relaxed);
        n[i] = g_frameN[i].exchange(0, std::memory_order_relaxed);
    }
}

bool WindowActive()
{
    return g_active.load(std::memory_order_relaxed);
}
}
