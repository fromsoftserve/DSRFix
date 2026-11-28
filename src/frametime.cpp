// Per-frame frametime recorder (include/frametime.h).
#include "frametime.h"
#include "prof.h"

#include <windows.h>
#include <d3d11_1.h>
#include <dxgi1_3.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace ft
{
namespace
{
constexpr int kEvCount = static_cast<int>(Ev::Count);
constexpr int kCpuCount = static_cast<int>(prof::Cpu::Count);
constexpr int kSlots = 8;          // GPU query ring (frames in flight + readback latency)
constexpr uint64_t kGpuGiveUp = 24; // frames to wait for a frame's GPU data

LogFn g_log = nullptr;
CameraFn g_camera = nullptr;
ComPtr<ID3D11Device> g_device;
std::atomic<bool> g_enabled{ false };
bool g_overlay = true;
UINT g_cell = 12;
uint32_t g_summaryEvery = 600;
double g_toMs = 0.0;
int64_t g_qpcStart = 0;
std::atomic<uint32_t> g_ev[kEvCount]{};

struct Row
{
    uint64_t frame = 0;
    double tMs = 0, intervalMs = 0, cpuMs = 0, blockedMs = -1;
    bool profWindow = false;
    float rotDeg = -1, moveM = -1;
    uint32_t ev[kEvCount]{};
    int64_t cpuTicks[kCpuCount]{};
    uint64_t cpuN[kCpuCount]{};
    // DXGI after the real Present
    int64_t lastPresentCount = -1, statPresentCount = -1, statPresentRefresh = -1, statSyncRefresh = -1;
    double statSyncQpcMs = -1;
    // GPU
    bool gpuDone = false, gpuValid = false, gpuHasStart = false;
    uint64_t gpuStart = 0, gpuEnd = 0, gpuFreq = 0;
};

struct Slot
{
    ComPtr<ID3D11Query> disjoint, start, end;
    uint64_t frame = 0;
    bool open = false, started = false, pending = false;
};

std::array<Slot, kSlots> g_slots;
int g_cur = -1;
std::deque<Row> g_rows; // render thread only
uint64_t g_frame = 0;
int64_t g_lastEnter = 0, g_lastExit = 0;
float g_lastPos[3]{}, g_lastFwd[3]{};
bool g_haveCam = false;
uint64_t g_lastGpuEnd = 0, g_lastGpuFreq = 0;
double g_gpuBaseMs = -1;

// summary
std::vector<float> g_sumInterval, g_sumGpu;
uint32_t g_sumRot = 0, g_sumRotSlow = 0, g_sumStill = 0, g_sumStillSlow = 0, g_sumShaders = 0, g_sumLate = 0;

// writer
std::mutex g_wMutex;
std::condition_variable g_wCv;
std::vector<std::string> g_wQueue;
bool g_wStop = false;
std::thread g_writer;
FILE* g_file = nullptr;

void Log(const std::string& s)
{
    if (g_log)
        g_log("[ft] " + s);
}

int64_t Now()
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

void WriterLoop()
{
    std::vector<std::string> batch;
    for (;;)
    {
        {
            std::unique_lock lock(g_wMutex);
            g_wCv.wait_for(lock, std::chrono::milliseconds(500), [] { return g_wStop || g_wQueue.size() >= 240; });
            batch.swap(g_wQueue);
            if (g_wStop && batch.empty())
                break;
        }
        if (g_file)
        {
            for (const std::string& line : batch)
                fputs(line.c_str(), g_file);
            fflush(g_file);
        }
        batch.clear();
    }
}

const char* kHeader =
    "frame,t_ms,interval_ms,cpu_ms,blocked_ms,gpu_frame_ms,gpu_busy_ms,gpu_idle_ms,gpu_end_ms,"
    "dxgi_last_present,dxgi_stat_present,dxgi_present_refresh,dxgi_sync_refresh,dxgi_sync_qpc_ms,"
    "rot_deg,move_m,prof_window,"
    "draws,sun_draws,skipped_draws,drawhook_ms,d3d_draw_ms,backface_n,backface_ms,fused_n,rc_n,rc_ms,pcube_n,"
    "pcube_ms,map_ms,unmap_ms,update_ms,execute_ms,"
    "ps_created,vs_created,tex_created,buf_created,suncache_capture,suncache_restore,pcube_static,pcube_dynamic\n";

void Summary(const Row& r)
{
    if (!g_summaryEvery)
        return;
    g_sumInterval.push_back(float(r.intervalMs));
    const bool slow = r.intervalMs > 20.0;
    if (r.rotDeg > 0.5f)
    {
        ++g_sumRot;
        g_sumRotSlow += slow ? 1 : 0;
    }
    else if (r.rotDeg >= 0.0f && r.rotDeg < 0.05f && r.moveM >= 0.0f && r.moveM < 0.01f)
    {
        ++g_sumStill;
        g_sumStillSlow += slow ? 1 : 0;
    }
    g_sumShaders += r.ev[int(Ev::PsCreate)] + r.ev[int(Ev::VsCreate)];
    if (g_sumInterval.size() < g_summaryEvery)
        return;
    std::vector<float> v = g_sumInterval;
    std::sort(v.begin(), v.end());
    double sum = 0;
    for (float x : v)
        sum += x;
    auto pct = [&](double p) { return v[std::min(v.size() - 1, size_t(p * (v.size() - 1) + 0.5))]; };
    size_t over20 = 0, over25 = 0;
    for (float x : v)
    {
        over20 += x > 20.0f;
        over25 += x > 25.0f;
    }
    char b[512];
    snprintf(b, sizeof b,
        "frames %llu..%llu: interval avg %.2f ms, p50 %.2f, p95 %.2f, p99 %.2f, max %.2f, >20ms %zu, >25ms %zu | "
        "rotating frames %u (%u >20ms), still frames %u (%u >20ms) | shaders created %u",
        (unsigned long long)(r.frame + 1 - v.size()), (unsigned long long)r.frame, sum / v.size(), pct(0.5),
        pct(0.95), pct(0.99), v.back(), over20, over25, g_sumRot, g_sumRotSlow, g_sumStill, g_sumStillSlow,
        g_sumShaders);
    Log(b);
    g_sumInterval.clear();
    g_sumRot = g_sumRotSlow = g_sumStill = g_sumStillSlow = g_sumShaders = 0;
}

void Emit(Row& r)
{
    double gpuFrame = -1, gpuBusy = -1, gpuIdle = -1, gpuEnd = -1;
    if (r.gpuValid && r.gpuFreq)
    {
        const double toMs = 1000.0 / double(r.gpuFreq);
        if (g_gpuBaseMs < 0)
            g_gpuBaseMs = double(r.gpuEnd) * toMs;
        gpuEnd = double(r.gpuEnd) * toMs - g_gpuBaseMs;
        if (g_lastGpuEnd && g_lastGpuFreq == r.gpuFreq && r.gpuEnd > g_lastGpuEnd)
            gpuFrame = double(r.gpuEnd - g_lastGpuEnd) * toMs;
        if (r.gpuHasStart && r.gpuEnd >= r.gpuStart)
        {
            gpuBusy = double(r.gpuEnd - r.gpuStart) * toMs;
            if (g_lastGpuEnd && g_lastGpuFreq == r.gpuFreq && r.gpuStart >= g_lastGpuEnd)
                gpuIdle = double(r.gpuStart - g_lastGpuEnd) * toMs;
        }
        g_lastGpuEnd = r.gpuEnd;
        g_lastGpuFreq = r.gpuFreq;
    }
    else
        g_lastGpuEnd = 0;
    auto ms = [&](prof::Cpu c) { return double(r.cpuTicks[int(c)]) * g_toMs; };
    auto n = [&](prof::Cpu c) { return (unsigned long long)r.cpuN[int(c)]; };
    char b[1024];
    snprintf(b, sizeof b,
        "%llu,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%lld,%lld,%lld,%lld,%.3f,%.3f,%.4f,%d,"
        "%llu,%llu,%llu,%.3f,%.3f,%llu,%.3f,%llu,%llu,%.3f,%llu,%.3f,%.3f,%.3f,%.3f,%.3f,"
        "%u,%u,%u,%u,%u,%u,%u,%u\n",
        (unsigned long long)r.frame, r.tMs, r.intervalMs, r.cpuMs, r.blockedMs, gpuFrame, gpuBusy, gpuIdle, gpuEnd,
        (long long)r.lastPresentCount, (long long)r.statPresentCount, (long long)r.statPresentRefresh,
        (long long)r.statSyncRefresh, r.statSyncQpcMs, r.rotDeg, r.moveM, r.profWindow ? 1 : 0,
        n(prof::Cpu::DrawHook), n(prof::Cpu::DrawHookShadow), n(prof::Cpu::SkippedDraw), ms(prof::Cpu::DrawHook),
        ms(prof::Cpu::DrawD3D), n(prof::Cpu::BackFace), ms(prof::Cpu::BackFace), n(prof::Cpu::Fused),
        n(prof::Cpu::RcReplay), ms(prof::Cpu::RcReplay), n(prof::Cpu::Pcube), ms(prof::Cpu::Pcube),
        ms(prof::Cpu::MapHook), ms(prof::Cpu::UnmapHook), ms(prof::Cpu::UpdateHook), ms(prof::Cpu::Execute),
        r.ev[0], r.ev[1], r.ev[2], r.ev[3], r.ev[4], r.ev[5], r.ev[6], r.ev[7]);
    bool wake;
    {
        std::lock_guard lock(g_wMutex);
        g_wQueue.emplace_back(b);
        wake = g_wQueue.size() >= 240;
    }
    if (wake)
        g_wCv.notify_one();
    Summary(r);
}

void ReadGpu(ID3D11DeviceContext* ctx)
{
    for (Slot& s : g_slots)
    {
        if (!s.pending)
            continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        if (ctx->GetData(s.disjoint.Get(), &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
            continue;
        UINT64 end = 0, start = 0;
        if (ctx->GetData(s.end.Get(), &end, sizeof end, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
            continue;
        const bool hasStart = s.started &&
            ctx->GetData(s.start.Get(), &start, sizeof start, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
        s.pending = false;
        for (Row& r : g_rows)
            if (r.frame == s.frame)
            {
                r.gpuDone = true;
                r.gpuValid = !dj.Disjoint && dj.Frequency;
                r.gpuFreq = dj.Frequency;
                r.gpuEnd = end;
                r.gpuStart = start;
                r.gpuHasStart = hasStart;
                break;
            }
    }
}

void Drain(bool all)
{
    while (!g_rows.empty())
    {
        Row& r = g_rows.front();
        // DXGI stats arrive with OnPresented of the same frame; GPU data a few frames later.
        if (!all && !r.gpuDone && g_frame - r.frame < kGpuGiveUp)
            break;
        if (!all && g_frame == r.frame)
            break;
        Emit(r);
        g_rows.pop_front();
    }
}

void DrawStrip(IDXGISwapChain* swapChain, ID3D11DeviceContext* ctx, uint64_t frame)
{
    ComPtr<ID3D11DeviceContext1> ctx1;
    if (FAILED(ctx->QueryInterface(IID_PPV_ARGS(&ctx1))))
        return;
    ComPtr<ID3D11Texture2D> back;
    if (FAILED(swapChain->GetBuffer(0, IID_PPV_ARGS(&back))) || !back)
        return;
    D3D11_TEXTURE2D_DESC td{};
    back->GetDesc(&td);
    D3D11_RENDER_TARGET_VIEW_DESC rd{};
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    rd.Format = td.Format;
    if (td.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS)
        rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    else if (td.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS)
        rd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    else if (td.Format == DXGI_FORMAT_R10G10B10A2_TYPELESS)
        rd.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
    ComPtr<ID3D11RenderTargetView> rtv; // per frame: a held back-buffer ref would hang ResizeBuffers
    if (FAILED(g_device->CreateRenderTargetView(back.Get(), &rd, &rtv)))
        return;
    const LONG c = LONG(g_cell);
    // cell 0: magenta locator, cells 1..16: frame index bits (MSB first), white = 1, black = 0
    const D3D11_RECT all{ 0, 0, c * 17, c };
    const float black[4] = { 0, 0, 0, 1 }, white[4] = { 1, 1, 1, 1 }, magenta[4] = { 1, 0, 1, 1 };
    ctx1->ClearView(rtv.Get(), black, &all, 1);
    const D3D11_RECT loc{ 0, 0, c, c };
    ctx1->ClearView(rtv.Get(), magenta, &loc, 1);
    D3D11_RECT ones[16];
    UINT k = 0;
    const uint32_t v = uint32_t(frame & 0xFFFF);
    for (int bit = 0; bit < 16; ++bit)
        if (v & (0x8000u >> bit))
            ones[k++] = { c * (1 + bit), 0, c * (2 + bit), c };
    if (k)
        ctx1->ClearView(rtv.Get(), white, ones, k);
}

void LogSwapChain(IDXGISwapChain* swapChain)
{
    DXGI_SWAP_CHAIN_DESC d{};
    if (FAILED(swapChain->GetDesc(&d)))
        return;
    BOOL fullscreen = FALSE;
    swapChain->GetFullscreenState(&fullscreen, nullptr);
    std::ostringstream t;
    t << "swapchain: " << d.BufferDesc.Width << "x" << d.BufferDesc.Height << " format " << d.BufferDesc.Format
      << ", buffers " << d.BufferCount << ", SwapEffect " << d.SwapEffect << " (0 discard, 1 sequential, 3 flip-seq, 4 "
      << "flip-discard), Windowed " << d.Windowed << ", exclusive fullscreen " << fullscreen << ", flags 0x" << std::hex
      << d.Flags << std::dec << ", mode refresh " << d.BufferDesc.RefreshRate.Numerator << "/"
      << d.BufferDesc.RefreshRate.Denominator;
    ComPtr<IDXGIOutput> output;
    if (SUCCEEDED(swapChain->GetContainingOutput(&output)) && output)
    {
        DXGI_OUTPUT_DESC od{};
        output->GetDesc(&od);
        DEVMODEW dm{};
        dm.dmSize = sizeof dm;
        if (EnumDisplaySettingsW(od.DeviceName, ENUM_CURRENT_SETTINGS, &dm))
            t << ", monitor " << dm.dmPelsWidth << "x" << dm.dmPelsHeight << " @ " << dm.dmDisplayFrequency << " Hz";
    }
    ComPtr<IDXGISwapChain2> sc2;
    if (SUCCEEDED(swapChain->QueryInterface(IID_PPV_ARGS(&sc2))))
    {
        UINT latency = 0;
        if (SUCCEEDED(sc2->GetMaximumFrameLatency(&latency)))
            t << ", swapchain max frame latency " << latency;
    }
    ComPtr<IDXGIDevice1> dxgiDevice;
    if (g_device && SUCCEEDED(g_device.As(&dxgiDevice)))
    {
        UINT latency = 0;
        if (SUCCEEDED(dxgiDevice->GetMaximumFrameLatency(&latency)))
            t << ", device max frame latency " << latency;
    }
    Log(t.str());
}
}

void Configure(const std::filesystem::path& root, LogFn log, CameraFn camera, ID3D11Device* device)
{
    g_log = log;
    g_camera = camera;
    const std::wstring ini = (root / "dsr_frametime.ini").wstring();
    const bool on = GetPrivateProfileIntW(L"FrameTime", L"Enabled", 0, ini.c_str()) != 0;
    g_overlay = GetPrivateProfileIntW(L"FrameTime", L"Overlay", 0, ini.c_str()) != 0;
    g_cell = std::clamp<UINT>(GetPrivateProfileIntW(L"FrameTime", L"Cell", 12, ini.c_str()), 4, 64);
    g_summaryEvery = GetPrivateProfileIntW(L"FrameTime", L"SummaryEvery", 600, ini.c_str());
    if (!on || g_enabled)
    {
        if (!on)
            Log("off (dsr_frametime.ini [FrameTime] Enabled=0)");
        return;
    }
    g_device = device;
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    g_toMs = 1000.0 / double(f.QuadPart);
    g_qpcStart = Now();
    for (Slot& s : g_slots)
    {
        D3D11_QUERY_DESC dj{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 }, ts{ D3D11_QUERY_TIMESTAMP, 0 };
        if (!device || FAILED(device->CreateQuery(&dj, &s.disjoint)) || FAILED(device->CreateQuery(&ts, &s.start)) ||
            FAILED(device->CreateQuery(&ts, &s.end)))
        {
            Log("query creation failed: GPU columns will be -1");
            for (Slot& x : g_slots)
                x = Slot{};
            break;
        }
    }
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t name[96];
    swprintf_s(name, L"dsr_frametime_%04u%02u%02u_%02u%02u%02u.csv", st.wYear, st.wMonth, st.wDay, st.wHour,
        st.wMinute, st.wSecond);
    const std::filesystem::path path = root / name;
    if (_wfopen_s(&g_file, path.c_str(), L"wb") != 0)
        g_file = nullptr;
    if (!g_file)
    {
        Log("cannot open " + path.string());
        return;
    }
    fprintf(g_file, "# started %04u-%02u-%02u %02u:%02u:%02u.%03u local; t_ms is QPC since then\n", st.wYear,
        st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    fputs(kHeader, g_file);
    fflush(g_file);
    g_writer = std::thread(WriterLoop);
    prof::ForceCpu(true);
    g_enabled = true;
    Log("recording to " + path.string() + (g_overlay ? " (frame-index strip on)" : ""));
}

bool Enabled()
{
    return g_enabled.load(std::memory_order_relaxed);
}

void Count(Ev what)
{
    if (g_enabled.load(std::memory_order_relaxed))
        g_ev[int(what)].fetch_add(1, std::memory_order_relaxed);
}

void OnExecute(ID3D11DeviceContext* context)
{
    if (!g_enabled.load(std::memory_order_relaxed) || g_cur < 0)
        return;
    Slot& s = g_slots[g_cur];
    if (s.open && !s.started && s.start)
    {
        context->End(s.start.Get());
        s.started = true;
    }
}

void OnPresent(IDXGISwapChain* swapChain, ID3D11DeviceContext* immediate)
{
    if (!g_enabled.load(std::memory_order_relaxed) || !immediate)
        return;
    static bool loggedChain = false;
    if (!loggedChain && swapChain)
    {
        loggedChain = true;
        LogSwapChain(swapChain);
    }
    if (g_overlay && swapChain)
        DrawStrip(swapChain, immediate, g_frame);

    const int64_t now = Now();
    Row r;
    r.frame = g_frame;
    r.tMs = double(now - g_qpcStart) * g_toMs;
    r.intervalMs = g_lastEnter ? double(now - g_lastEnter) * g_toMs : -1;
    r.cpuMs = g_lastExit ? double(now - g_lastExit) * g_toMs : -1;
    r.profWindow = prof::WindowActive();
    for (int i = 0; i < kEvCount; ++i)
        r.ev[i] = g_ev[i].exchange(0, std::memory_order_relaxed);
    prof::TakeFrame(r.cpuTicks, r.cpuN);
    float pos[3], fwd[3];
    if (g_camera && g_camera(pos, fwd))
    {
        if (g_haveCam)
        {
            const float d = std::clamp(fwd[0] * g_lastFwd[0] + fwd[1] * g_lastFwd[1] + fwd[2] * g_lastFwd[2], -1.0f,
                1.0f);
            r.rotDeg = std::acos(d) * 57.29578f;
            const float dx = pos[0] - g_lastPos[0], dy = pos[1] - g_lastPos[1], dz = pos[2] - g_lastPos[2];
            r.moveM = std::sqrt(dx * dx + dy * dy + dz * dz);
        }
        std::copy(pos, pos + 3, g_lastPos);
        std::copy(fwd, fwd + 3, g_lastFwd);
        g_haveCam = true;
    }
    g_lastEnter = now;

    // GPU: close this frame's slot, open the next one
    if (g_cur >= 0)
    {
        Slot& s = g_slots[g_cur];
        if (s.open)
        {
            immediate->End(s.end.Get());
            immediate->End(s.disjoint.Get());
            s.open = false;
            s.pending = true;
        }
    }
    if (g_slots[0].disjoint)
    {
        ReadGpu(immediate);
        g_cur = (g_cur + 1) % kSlots;
        Slot& n = g_slots[g_cur];
        if (n.pending) // never read back: its row gives up on GPU data
            n.pending = false;
        immediate->Begin(n.disjoint.Get());
        n.open = true;
        n.started = false;
        n.frame = g_frame + 1;
    }
    g_rows.push_back(r);
    Drain(false);
}

void OnPresented(IDXGISwapChain* swapChain)
{
    if (!g_enabled.load(std::memory_order_relaxed))
        return;
    const int64_t now = Now();
    g_lastExit = now;
    if (!g_rows.empty() && g_rows.back().frame == g_frame)
    {
        Row& r = g_rows.back();
        r.blockedMs = double(now - g_lastEnter) * g_toMs;
        if (swapChain)
        {
            UINT last = 0;
            if (SUCCEEDED(swapChain->GetLastPresentCount(&last)))
                r.lastPresentCount = last;
            DXGI_FRAME_STATISTICS st{};
            if (SUCCEEDED(swapChain->GetFrameStatistics(&st)))
            {
                r.statPresentCount = st.PresentCount;
                r.statPresentRefresh = st.PresentRefreshCount;
                r.statSyncRefresh = st.SyncRefreshCount;
                r.statSyncQpcMs = double(st.SyncQPCTime.QuadPart - g_qpcStart) * g_toMs;
            }
        }
    }
    ++g_frame;
}

void Shutdown()
{
    if (!g_enabled.exchange(false))
        return;
    Drain(true);
    {
        std::lock_guard lock(g_wMutex);
        g_wStop = true;
    }
    g_wCv.notify_one();
    if (g_writer.joinable())
        g_writer.join();
    if (g_file)
        fclose(g_file);
    g_file = nullptr;
}
}
