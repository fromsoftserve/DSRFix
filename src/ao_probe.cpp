#include "prof.h"
#include "ao_probe.h"
#include "ao.h"

#include <MinHook.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <iomanip>
#include <map>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace aoprobe
{
namespace
{
using Microsoft::WRL::ComPtr;

// DXBC checksums (bytes 4..19) of the game's AO shaders, from analysis/shaders (docs/game-ao.md section 3).
struct Known
{
    std::array<uint8_t, 16> hash;
    const char* name;
};
const Known kKnown[] = {
    { { 0x20, 0xd2, 0x5c, 0xea, 0x13, 0x0f, 0x2b, 0xff, 0xfe, 0xfa, 0x24, 0x20, 0xb3, 0xf1, 0x77, 0x80 }, "CS SAO_Blur" },
    { { 0x93, 0xee, 0x90, 0xba, 0x06, 0xab, 0xd3, 0xd8, 0xeb, 0x4f, 0xd8, 0x1d, 0xbf, 0x3e, 0xe3, 0x02 }, "CS SAO_Depth" },
    { { 0x46, 0x75, 0xe1, 0xb9, 0x88, 0xa7, 0xbe, 0x00, 0x78, 0x42, 0xd3, 0xc2, 0xb2, 0xbe, 0xe2, 0x4a }, "CS SAO_Main" },
    { { 0xac, 0x02, 0x67, 0xaa, 0xf3, 0x16, 0xbb, 0xa3, 0xfc, 0x38, 0x2d, 0xa7, 0x9b, 0x16, 0x59, 0x93 }, "CS SSAO_BlurUpsample" },
    { { 0x63, 0xc2, 0x2e, 0x48, 0x05, 0x0c, 0xbc, 0x3d, 0x2f, 0x0c, 0xdc, 0x50, 0x41, 0x75, 0xcb, 0x2a }, "CS SSAO_BlurUpsampleBlendOut" },
    { { 0x7d, 0x80, 0x9d, 0x54, 0xb8, 0x8b, 0x2c, 0x1b, 0x89, 0x41, 0x17, 0x6e, 0xb6, 0x35, 0x88, 0xa8 }, "CS SSAO_BlurUpsamplePreMin" },
    { { 0x4b, 0xde, 0xf1, 0x60, 0x78, 0x93, 0x88, 0xf5, 0xd2, 0x96, 0x8e, 0xab, 0xf1, 0xa1, 0x3e, 0xda }, "CS SSAO_BlurUpsamplePreMinBlendOut" },
    { { 0x66, 0x8a, 0xe5, 0x53, 0xd1, 0x74, 0x8e, 0x8f, 0xf3, 0x81, 0xd8, 0xb2, 0xf3, 0x30, 0x00, 0x01 }, "CS SSAO_PrepareDepthBuffers1" },
    { { 0xb6, 0x9e, 0x3d, 0xef, 0x11, 0x2a, 0x12, 0x6e, 0xaf, 0x9a, 0x8c, 0xd8, 0x2c, 0xbf, 0x93, 0xdb }, "CS SSAO_PrepareDepthBuffers1CB" },
    { { 0x1d, 0xfa, 0x58, 0x64, 0xab, 0x7d, 0xc9, 0xe2, 0x05, 0x94, 0xd6, 0x50, 0xb4, 0x0f, 0x29, 0xec }, "CS SSAO_PrepareDepthBuffers2" },
    { { 0x47, 0xb3, 0x0a, 0x50, 0x64, 0x77, 0x90, 0x01, 0x60, 0x45, 0xe7, 0x3e, 0xa5, 0x56, 0x56, 0xa1 }, "CS SSAO_Render1" },
    { { 0x10, 0xe4, 0x05, 0x6e, 0x68, 0xfe, 0xf9, 0xfe, 0x7e, 0x07, 0xd7, 0x91, 0xf2, 0x9c, 0x45, 0x7d }, "CS SSAO_Render2" },
    { { 0xbc, 0xe0, 0x49, 0xc3, 0x03, 0x60, 0xe8, 0xd8, 0xc5, 0x4f, 0x3f, 0x28, 0x34, 0x03, 0x00, 0x47 }, "PS SAO_Blur" },
    { { 0x5b, 0x69, 0x08, 0x58, 0x78, 0xc6, 0x7f, 0xc7, 0x22, 0x51, 0xe0, 0x17, 0xff, 0x6b, 0x00, 0xd4 }, "PS SAO_Combine" },
    { { 0x84, 0x00, 0x90, 0x3e, 0xd7, 0x97, 0xea, 0xd8, 0xe6, 0xb0, 0xe9, 0xa8, 0x7e, 0xe0, 0x0a, 0xb0 }, "PS SAO_Depth" },
    { { 0xd7, 0xa7, 0x2f, 0x24, 0xcd, 0xb3, 0x44, 0xa0, 0x96, 0xe3, 0x9c, 0xa7, 0xde, 0xf4, 0x4a, 0xeb }, "PS SAO_Main" },
    { { 0x07, 0x98, 0xf7, 0x26, 0x7a, 0x2d, 0x78, 0xab, 0x6a, 0x51, 0x50, 0xc8, 0xd2, 0xce, 0x7d, 0x41 }, "PS SAO_Minify" },
};
constexpr int kKnownCount = int(sizeof(kKnown) / sizeof(kKnown[0]));
constexpr uint64_t kFirstReport = 600, kReportEvery = 1800, kReports = 20;
constexpr uint64_t kWindow = 8;          // frames recorded before each report frame
constexpr UINT kLitAoSlot = 8, kLitAoRegister = 90;
constexpr uint64_t kResolveAfter = 4, kResolveGiveUp = 60; // frames

using CreateComputeShaderFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*,
    ID3D11ComputeShader**);
using CSSetShaderFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11ComputeShader*, ID3D11ClassInstance* const*,
    UINT);
using DispatchFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT);
using DispatchIndirectFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Buffer*, UINT);
struct ContextFns
{
    CSSetShaderFn csSetShader{};
    DispatchFn dispatch{};
    DispatchIndirectFn dispatchIndirect{};
};

LogFn g_log = nullptr;
ConstantsFn g_constants = nullptr;
bool g_reports = false; // periodic pass/GPU-timing reports (diagnostic)
CreateComputeShaderFn g_createCs = nullptr;
ComPtr<ID3D11Device> g_device;
ID3D11DeviceContext* g_immediate = nullptr;
int g_prepareIndex = -1, g_lastIndex = -1; // SSAO_PrepareDepthBuffers1, SSAO_BlurUpsample
ao::GamePass g_passOf[64];                 // by kKnown index: which SSAO pass for the AO replacement
std::mutex g_mutex;
std::unordered_map<void*, ContextFns> g_contextFns;         // by vtable
std::unordered_map<void*, void*> g_trampolines;             // by target
std::unordered_map<ID3D11ComputeShader*, int> g_csKnown;    // -1: not an AO shader
std::unordered_map<ID3D11ComputeShader*, std::array<uint8_t, 16>> g_csHash;
std::unordered_map<ID3D11DeviceContext*, int> g_currentCs, g_currentPs;
std::atomic<uint64_t> g_frame{ 0 };
std::atomic<uint64_t> g_seq{ 0 };
std::atomic<bool> g_collect{ false };

std::string Hex(const std::array<uint8_t, 16>& h)
{
    std::ostringstream t;
    for (uint8_t b : h)
        t << std::hex << std::setw(2) << std::setfill('0') << int(b);
    return t.str();
}

struct TexInfo
{
    UINT w = 0, h = 0, mips = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
};
std::string Describe(const TexInfo& t)
{
    return std::to_string(t.w) + "x" + std::to_string(t.h) + " fmt " + std::to_string(int(t.format)) + " mips " +
        std::to_string(t.mips);
}
bool Texture(ID3D11Resource* r, TexInfo& out)
{
    ComPtr<ID3D11Texture2D> tex;
    if (!r || FAILED(r->QueryInterface(IID_PPV_ARGS(&tex))))
        return false;
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    out = { d.Width, d.Height, d.MipLevels, d.Format };
    return true;
}
std::string DescribeView(ID3D11View* view)
{
    if (!view)
        return "none";
    ComPtr<ID3D11Resource> r;
    view->GetResource(&r);
    TexInfo info;
    std::ostringstream t;
    t << r.Get() << " ";
    if (Texture(r.Get(), info))
        t << Describe(info);
    else
    {
        ComPtr<ID3D11Buffer> b;
        D3D11_BUFFER_DESC bd{};
        if (r && SUCCEEDED(r->QueryInterface(IID_PPV_ARGS(&b))))
        {
            b->GetDesc(&bd);
            t << "buffer " << bd.ByteWidth << " B";
        }
        else
            t << "other";
    }
    return t.str();
}

// Per report window.
struct Producer
{
    uint64_t binds = 0, runs = 0;
    std::map<ID3D11Resource*, TexInfo> outputs;
    std::string blend; // pixel-shader passes: RT0 blend state
    std::string groups;
};
struct LitSlot
{
    uint64_t draws = 0, withCb = 0, aoOn = 0;
    TexInfo info;
    float cb90[4] = {};
    bool haveCb90 = false;
};
struct ContextOrder
{
    uint64_t firstAo = 0, lastAo = 0, aoRuns = 0;    // AO dispatches / draws
    uint64_t firstT8 = 0, lastT8 = 0, t8Draws = 0;   // draws with a 2D texture at PS t8
    uint64_t firstMrt = 0, mrtDraws = 0;             // draws with 2+ render targets
    uint64_t t8BeforeAo = 0;                         // t8 draws recorded before this context's first AO dispatch
    bool immediate = false;
};
std::map<int, Producer> g_producers;
std::map<ID3D11Resource*, LitSlot> g_t8;
std::map<std::string, uint64_t> g_otherCs; // hash -> binds, during the window
std::map<ID3D11DeviceContext*, ContextOrder> g_order;
std::unordered_map<ID3D11CommandList*, ID3D11DeviceContext*> g_listOwner; // recorded during the window
std::vector<std::string> g_executes;       // execute order, one frame of the window
uint64_t g_executeFrame = 0;
std::string g_prepareInputs, g_firstT8Targets;
uint64_t g_litDrawsNoT8 = 0;

// Timestamps (V5).
struct Stamp
{
    int index;           // producer before which it was taken; -1 = after the last pass
    uint64_t seq;
    ComPtr<ID3D11Query> query;
};
struct TimedFrame
{
    uint64_t frame = 0;
    ComPtr<ID3D11Query> disjoint;
    std::vector<Stamp> stamps;
};
std::deque<TimedFrame> g_timed;            // frames whose queries are pending
TimedFrame* g_timing = nullptr;            // frame being recorded (back of g_timed)
struct TimingSum
{
    std::map<int, double> ms;              // stamp-to-stamp time, by the pass the interval starts with
    double total = 0.0;
    uint64_t frames = 0, dropped = 0;
    uint64_t report = 0;
    bool open = false;
} g_timingSum;

void Log(const std::string& s)
{
    if (g_log)
        g_log("[ao] " + s);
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

ContextFns Fns(ID3D11DeviceContext* context)
{
    void* vtable = *reinterpret_cast<void***>(context);
    std::lock_guard lock(g_mutex);
    const auto it = g_contextFns.find(vtable);
    return it != g_contextFns.end() ? it->second : ContextFns{};
}

int Match(const std::array<uint8_t, 16>& hash)
{
    for (int i = 0; i < kKnownCount; ++i)
        if (kKnown[i].hash == hash)
            return i;
    return -1;
}

ContextOrder& Order(ID3D11DeviceContext* context) // g_mutex held
{
    ContextOrder& o = g_order[context];
    o.immediate = context == g_immediate;
    return o;
}

HRESULT STDMETHODCALLTYPE CreateComputeShaderHook(ID3D11Device* device, const void* code, SIZE_T size,
    ID3D11ClassLinkage* linkage, ID3D11ComputeShader** shader)
{
    const HRESULT hr = g_createCs(device, code, size, linkage, shader);
    if (SUCCEEDED(hr) && shader && *shader && code && size >= 20)
    {
        std::array<uint8_t, 16> h{};
        std::memcpy(h.data(), static_cast<const uint8_t*>(code) + 4, h.size());
        const int known = Match(h);
        std::lock_guard lock(g_mutex);
        g_csKnown[*shader] = known;
        g_csHash[*shader] = h;
        if (known >= 0 && g_log)
            g_log(std::string("[ao] created ") + kKnown[known].name);
    }
    return hr;
}

void STDMETHODCALLTYPE CSSetShaderHook(ID3D11DeviceContext* context, ID3D11ComputeShader* shader,
    ID3D11ClassInstance* const* instances, UINT count)
{
    const ContextFns fns = Fns(context);
    if (fns.csSetShader)
        fns.csSetShader(context, shader, instances, count);
    std::lock_guard lock(g_mutex);
    int known = -1;
    if (shader)
    {
        const auto it = g_csKnown.find(shader);
        known = it != g_csKnown.end() ? it->second : -1;
        if (g_collect.load(std::memory_order_relaxed))
        {
            if (known >= 0)
                ++g_producers[known].binds;
            else
            {
                const auto h = g_csHash.find(shader);
                ++g_otherCs[h != g_csHash.end() ? Hex(h->second) : std::string("created before the hook")];
            }
        }
    }
    g_currentCs[context] = known;
}

std::string PrepareInputs(ID3D11DeviceContext* context)
{
    std::ostringstream t;
    ID3D11ShaderResourceView* srvs[4] = {};
    context->CSGetShaderResources(0, 4, srvs);
    for (int i = 0; i < 4; ++i)
    {
        t << (i ? "; " : "") << "t" << i << " " << DescribeView(srvs[i]);
        if (srvs[i])
            srvs[i]->Release();
    }
    ID3D11UnorderedAccessView* uavs[4] = {};
    context->CSGetUnorderedAccessViews(0, 4, uavs);
    for (int i = 0; i < 4; ++i)
    {
        if (uavs[i])
        {
            t << "; u" << i << " " << DescribeView(uavs[i]);
            uavs[i]->Release();
        }
    }
    ComPtr<ID3D11Buffer> cb;
    context->CSGetConstantBuffers(0, 1, &cb);
    float c[16] = {};
    if (cb && g_constants && g_constants(cb.Get(), c, sizeof(c)))
    {
        t << "; cb0[0..3] =";
        for (int i = 0; i < 16; ++i)
            t << (i % 4 == 0 ? " (" : ", ") << c[i] << (i % 4 == 3 ? ")" : "");
    }
    else
        t << "; cb0 contents unknown";
    return t.str();
}

// Stamp indices: kKnown index, or kKnownCount + n for our own AO pass n (StampOwnPass).
const char* StampName(int index)
{
    static const char* const kOwn[] = { "ours_Depth", "ours_Main", "ours_Blur", "ours_LvfFar", "ours_LvfResolve" };
    if (index >= kKnownCount)
        return index - kKnownCount < 5 ? kOwn[index - kKnownCount] : "ours_?";
    return kKnown[index].name + 3; // without "CS "
}

void Timestamp(ID3D11DeviceContext* context, int index) // before (index >= 0) or after the last pass (-1)
{
    if (!g_device)
        return;
    ComPtr<ID3D11Query> q;
    D3D11_QUERY_DESC d{ D3D11_QUERY_TIMESTAMP, 0 };
    if (FAILED(g_device->CreateQuery(&d, &q)))
        return;
    context->End(q.Get());
    std::lock_guard lock(g_mutex);
    if (g_timing)
        g_timing->stamps.push_back({ index, ++g_seq, q });
}

void OnComputeRun(ID3D11DeviceContext* context, const std::string& groups, bool before)
{
    if (!g_collect.load(std::memory_order_relaxed))
        return;
    int known;
    {
        std::lock_guard lock(g_mutex);
        const auto it = g_currentCs.find(context);
        known = it != g_currentCs.end() ? it->second : -1;
    }
    if (known < 0)
        return;
    if (!before)
    {
        if (known == g_lastIndex)
            Timestamp(context, -1);
        return;
    }
    Timestamp(context, known);
    ComPtr<ID3D11UnorderedAccessView> uav;
    context->CSGetUnorderedAccessViews(0, 1, &uav);
    ComPtr<ID3D11Resource> r;
    TexInfo info;
    if (uav)
        uav->GetResource(&r);
    const bool tex = r && Texture(r.Get(), info);
    std::string inputs;
    bool wantInputs;
    {
        std::lock_guard lock(g_mutex);
        wantInputs = known == g_prepareIndex && g_prepareInputs.empty();
    }
    if (wantInputs)
        inputs = PrepareInputs(context);
    std::lock_guard lock(g_mutex);
    Producer& p = g_producers[known];
    ++p.runs;
    if (tex)
        p.outputs[r.Get()] = info;
    if (p.groups.empty())
        p.groups = groups;
    if (!inputs.empty())
        g_prepareInputs = inputs;
    ContextOrder& o = Order(context);
    const uint64_t seq = ++g_seq;
    if (!o.firstAo)
        o.firstAo = seq;
    o.lastAo = seq;
    ++o.aoRuns;
}

// The SSAO pass of the compute shader bound on `context`, Other if none.
ao::GamePass CurrentPass(ID3D11DeviceContext* context)
{
    std::lock_guard lock(g_mutex);
    const auto it = g_currentCs.find(context);
    return it != g_currentCs.end() && it->second >= 0 ? g_passOf[it->second] : ao::GamePass::Other;
}

void STDMETHODCALLTYPE DispatchHook(ID3D11DeviceContext* context, UINT x, UINT y, UINT z)
{
    const std::string groups = g_collect.load(std::memory_order_relaxed)
        ? std::to_string(x) + "x" + std::to_string(y) + "x" + std::to_string(z) : std::string();
    prof::OnWork(context, false);
    OnComputeRun(context, groups, true);
    const ao::GamePass pass = CurrentPass(context);
    bool replaced = false;
    if (pass != ao::GamePass::Other)
    {
        prof::Scope scope(context, "ao");
        replaced = ao::BeforeGamePass(context, pass);
    }
    const ContextFns fns = Fns(context);
    if (fns.dispatch && !replaced)
        fns.dispatch(context, x, y, z);
    OnComputeRun(context, groups, false);
}

void STDMETHODCALLTYPE DispatchIndirectHook(ID3D11DeviceContext* context, ID3D11Buffer* args, UINT offset)
{
    prof::OnWork(context, false);
    OnComputeRun(context, "indirect", true);
    const ContextFns fns = Fns(context);
    if (fns.dispatchIndirect)
        fns.dispatchIndirect(context, args, offset);
    OnComputeRun(context, "indirect", false);
}

std::string BlendText(ID3D11DeviceContext* context)
{
    ComPtr<ID3D11BlendState> state;
    float factor[4] = {};
    UINT mask = 0;
    context->OMGetBlendState(&state, factor, &mask);
    if (!state)
        return "default (off)";
    D3D11_BLEND_DESC d{};
    state->GetDesc(&d);
    const auto& rt = d.RenderTarget[0];
    std::ostringstream t;
    if (!rt.BlendEnable)
        t << "off";
    else
        t << "color src " << rt.SrcBlend << " dst " << rt.DestBlend << " op " << rt.BlendOp << ", alpha src "
          << rt.SrcBlendAlpha << " dst " << rt.DestBlendAlpha << " op " << rt.BlendOpAlpha;
    t << ", write mask 0x" << std::hex << int(rt.RenderTargetWriteMask);
    return t.str();
}

std::string TargetsText(ID3D11DeviceContext* context)
{
    ID3D11RenderTargetView* rtvs[8] = {};
    ID3D11DepthStencilView* dsv = nullptr;
    context->OMGetRenderTargets(8, rtvs, &dsv);
    std::ostringstream t;
    for (int i = 0; i < 8; ++i)
        if (rtvs[i])
        {
            t << "RT" << i << " " << DescribeView(rtvs[i]) << "; ";
            rtvs[i]->Release();
        }
    t << "DSV " << DescribeView(dsv);
    if (dsv)
        dsv->Release();
    return t.str();
}

UINT TargetCount(ID3D11DeviceContext* context)
{
    ID3D11RenderTargetView* rtvs[8] = {};
    context->OMGetRenderTargets(8, rtvs, nullptr);
    UINT n = 0;
    for (auto* v : rtvs)
        if (v)
        {
            ++n;
            v->Release();
        }
    return n;
}

std::string Seq(uint64_t s)
{
    return s ? std::to_string(s) : std::string("-");
}

void Report(uint64_t frame)
{
    std::lock_guard lock(g_mutex);
    std::ostringstream t;
    t << "report at frame " << frame << " (" << kWindow << " frames):";
    if (g_producers.empty())
        t << " no AO producer ran";
    Log(t.str());
    std::map<ID3D11Resource*, std::string> writer;
    for (const auto& [index, p] : g_producers)
    {
        std::ostringstream l;
        l << "  " << kKnown[index].name << ": binds " << p.binds << ", runs " << p.runs;
        if (!p.groups.empty())
            l << ", first " << (kKnown[index].name[0] == 'C' ? "dispatch " : "") << p.groups;
        if (!p.blend.empty())
            l << ", blend " << p.blend;
        for (const auto& [r, info] : p.outputs)
        {
            l << "; out " << r << " " << Describe(info);
            writer[r] += std::string(writer[r].empty() ? "" : ", ") + kKnown[index].name;
        }
        Log(l.str());
    }
    if (!g_prepareInputs.empty())
        Log("  PrepareDepthBuffers1 inputs: " + g_prepareInputs);
    if (g_t8.empty())
        Log("  PS t8: no draw had a 2D texture there (" + std::to_string(g_litDrawsNoT8) + " draws checked)");
    for (const auto& [r, s] : g_t8)
    {
        std::ostringstream l;
        l << "  PS t8 " << r << " " << Describe(s.info) << ": draws " << s.draws << ", cb0[90] known " << s.withCb
          << ", AO on (cb0[90].w != 0) " << s.aoOn;
        if (s.haveCb90)
            l << ", first cb0[90] = (" << s.cb90[0] << ", " << s.cb90[1] << ", " << s.cb90[2] << ", " << s.cb90[3] << ")";
        const auto w = writer.find(r);
        l << ", written by " << (w != writer.end() ? w->second : std::string("no AO producer seen"));
        Log(l.str());
    }
    if (!g_firstT8Targets.empty())
        Log("  targets at the first t8 draw: " + g_firstT8Targets);
    for (const auto& [ctx, o] : g_order)
    {
        if (!o.aoRuns && !o.t8Draws && !o.mrtDraws)
            continue;
        std::ostringstream l;
        l << "  order " << ctx << (o.immediate ? " (immediate)" : " (deferred)") << ": AO runs " << o.aoRuns
          << " seq " << Seq(o.firstAo) << ".." << Seq(o.lastAo) << ", t8 draws " << o.t8Draws << " seq "
          << Seq(o.firstT8) << ".." << Seq(o.lastT8) << " (" << o.t8BeforeAo << " before this context's first AO)"
          << ", MRT draws " << o.mrtDraws << " first seq " << Seq(o.firstMrt);
        Log(l.str());
    }
    if (!g_executes.empty())
    {
        std::ostringstream l;
        l << "  executes in frame " << g_executeFrame << ":";
        for (const auto& e : g_executes)
            l << " " << e;
        Log(l.str());
    }
    if (!g_otherCs.empty())
    {
        std::ostringstream l;
        l << "  other compute shaders bound: " << g_otherCs.size();
        Log(l.str());
    }
    g_producers.clear();
    g_t8.clear();
    g_otherCs.clear();
    g_order.clear();
    g_listOwner.clear();
    g_executes.clear();
    g_executeFrame = 0;
    g_prepareInputs.clear();
    g_firstT8Targets.clear();
    g_litDrawsNoT8 = 0;
}

// Present thread (immediate context). Resolves timestamp frames without waiting.
void ResolveTimestamps(uint64_t frame)
{
    std::vector<TimedFrame> ready;
    {
        std::lock_guard lock(g_mutex);
        while (!g_timed.empty() && &g_timed.front() != g_timing && g_timed.front().frame + kResolveAfter <= frame)
        {
            ready.push_back(std::move(g_timed.front()));
            g_timed.pop_front();
        }
    }
    std::vector<TimedFrame> retry;
    for (TimedFrame& f : ready)
    {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        bool ok = f.disjoint && g_immediate->GetData(f.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
        std::vector<uint64_t> ts(f.stamps.size());
        for (size_t i = 0; ok && i < f.stamps.size(); ++i)
            ok = g_immediate->GetData(f.stamps[i].query.Get(), &ts[i], sizeof(uint64_t), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
        std::lock_guard lock(g_mutex);
        if (!ok)
        {
            if (f.frame + kResolveGiveUp > frame)
                retry.push_back(std::move(f));
            else
                ++g_timingSum.dropped;
            continue;
        }
        // Stamps in recording order; GPU order is the same within one context.
        std::vector<size_t> order(f.stamps.size());
        for (size_t i = 0; i < order.size(); ++i)
            order[i] = i;
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return f.stamps[a].seq < f.stamps[b].seq; });
        if (dj.Disjoint || !dj.Frequency || order.size() < 2 || f.stamps[order.back()].index != -1)
        {
            ++g_timingSum.dropped; // disjoint, or the chain did not run (or ran only partly) in this frame
            continue;
        }
        const double toMs = 1000.0 / double(dj.Frequency);
        for (size_t k = 0; k + 1 < order.size(); ++k)
        {
            const Stamp& a = f.stamps[order[k]];
            const double ms = double(int64_t(ts[order[k + 1]] - ts[order[k]])) * toMs;
            if (a.index >= 0)
                g_timingSum.ms[a.index] += ms;
        }
        g_timingSum.total += double(int64_t(ts[order.back()] - ts[order.front()])) * toMs;
        ++g_timingSum.frames;
    }
    std::lock_guard lock(g_mutex);
    for (TimedFrame& f : retry)
        g_timed.push_front(std::move(f));
    if (g_timingSum.open && g_timed.empty() && !g_timing)
    {
        std::ostringstream t;
        t << "gpu ms (report " << g_timingSum.report << ", avg of " << g_timingSum.frames << " frames, " << g_timingSum.dropped
          << " dropped; stamp to stamp, so work interleaved between passes counts):";
        if (g_timingSum.frames)
        {
            for (const auto& [index, ms] : g_timingSum.ms)
                t << " " << StampName(index) << " " << std::fixed << std::setprecision(3)
                  << ms / double(g_timingSum.frames);
            t << " total " << std::fixed << std::setprecision(3) << g_timingSum.total / double(g_timingSum.frames);
        }
        Log(t.str());
        g_timingSum = {};
    }
}
} // namespace

void Configure(LogFn log, ConstantsFn constants, bool reports)
{
    g_log = log;
    g_reports = reports;
    g_constants = constants;
    static_assert(kKnownCount <= 64, "g_passOf size");
    for (int i = 0; i < kKnownCount; ++i)
    {
        const char* n = kKnown[i].name;
        if (std::strcmp(n, "CS SSAO_PrepareDepthBuffers1") == 0)
            g_prepareIndex = i;
        if (std::strcmp(n, "CS SSAO_BlurUpsample") == 0)
            g_lastIndex = i;
        g_passOf[i] = std::strcmp(n, "CS SSAO_PrepareDepthBuffers1") == 0 ? ao::GamePass::Prepare
            : std::strcmp(n, "CS SSAO_Render1") == 0 ? ao::GamePass::Render
            : std::strcmp(n, "CS SSAO_BlurUpsampleBlendOut") == 0 ? ao::GamePass::BlendOut
            : std::strcmp(n, "CS SSAO_BlurUpsample") == 0 ? ao::GamePass::BlurUpsample : ao::GamePass::Other;
    }
}

bool HookDevice(ID3D11Device* device, ID3D11DeviceContext* immediate)
{
    if (!device || !immediate)
        return false;
    g_device = device;
    g_immediate = immediate;
    void** vtable = *reinterpret_cast<void***>(device);
    const bool ok = Hook(vtable[18], &CreateComputeShaderHook, reinterpret_cast<void**>(&g_createCs),
        "CreateComputeShader");
    Log(ok ? (g_reports ? "probe armed: reports at frame 600, then every 1800 frames (20 reports)" : "probe armed (reports off: dsr_rc.ini [AO] ProbeReports=0)")
           : "probe off: CreateComputeShader hook failed");
    return ok;
}

bool HookContext(ID3D11DeviceContext* context)
{
    if (!context || !g_createCs)
        return false;
    void** vtable = *reinterpret_cast<void***>(context);
    {
        std::lock_guard lock(g_mutex);
        if (g_contextFns.contains(vtable))
            return true;
    }
    ContextFns fns{};
    if (!Hook(vtable[69], &CSSetShaderHook, reinterpret_cast<void**>(&fns.csSetShader), "CSSetShader") ||
        !Hook(vtable[41], &DispatchHook, reinterpret_cast<void**>(&fns.dispatch), "Dispatch") ||
        !Hook(vtable[42], &DispatchIndirectHook, reinterpret_cast<void**>(&fns.dispatchIndirect), "DispatchIndirect"))
        return false;
    std::lock_guard lock(g_mutex);
    g_contextFns[vtable] = fns;
    return true;
}

void OnPSSetShader(ID3D11DeviceContext* context, const std::array<uint8_t, 16>* hash)
{
    // g_currentPs is read only by OnDraw while collecting; outside a window this skips g_mutex on every PS bind.
    // (Cleared when a window opens, so a program bound before it reads as unknown until it is bound again.)
    if (!g_collect.load(std::memory_order_relaxed))
        return;
    const int known = hash ? Match(*hash) : -1;
    std::lock_guard lock(g_mutex);
    if (known >= 0 || g_currentPs.contains(context))
        g_currentPs[context] = known;
}

void OnDraw(ID3D11DeviceContext* context)
{
    if (!g_collect.load(std::memory_order_relaxed) || !context)
        return;
    int ps;
    {
        std::lock_guard lock(g_mutex);
        const auto it = g_currentPs.find(context);
        ps = it != g_currentPs.end() ? it->second : -1;
    }
    if (ps >= 0)
    {
        ComPtr<ID3D11RenderTargetView> rtv;
        context->OMGetRenderTargets(1, &rtv, nullptr);
        ComPtr<ID3D11Resource> r;
        TexInfo info;
        if (rtv)
            rtv->GetResource(&r);
        const bool tex = r && Texture(r.Get(), info);
        const std::string blend = BlendText(context);
        D3D11_VIEWPORT vp{};
        UINT vps = 1;
        context->RSGetViewports(&vps, &vp);
        std::lock_guard lock(g_mutex);
        Producer& p = g_producers[ps];
        ++p.runs;
        if (tex)
            p.outputs[r.Get()] = info;
        if (p.blend.empty())
            p.blend = blend;
        if (p.groups.empty() && vps)
            p.groups = "viewport " + std::to_string(int(vp.Width)) + "x" + std::to_string(int(vp.Height));
        ContextOrder& o = Order(context);
        const uint64_t seq = ++g_seq;
        if (!o.firstAo)
            o.firstAo = seq;
        o.lastAo = seq;
        ++o.aoRuns;
        return;
    }
    const bool mrt = TargetCount(context) >= 2;
    if (mrt)
    {
        std::lock_guard lock(g_mutex);
        ContextOrder& o = Order(context);
        ++o.mrtDraws;
        if (!o.firstMrt)
            o.firstMrt = ++g_seq;
    }
    ComPtr<ID3D11ShaderResourceView> srv;
    context->PSGetShaderResources(kLitAoSlot, 1, &srv);
    ComPtr<ID3D11Resource> r;
    TexInfo info;
    if (srv)
    {
        D3D11_SHADER_RESOURCE_VIEW_DESC d{};
        srv->GetDesc(&d);
        if (d.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D)
            srv->GetResource(&r);
    }
    if (!r || !Texture(r.Get(), info))
    {
        std::lock_guard lock(g_mutex);
        ++g_litDrawsNoT8;
        return;
    }
    float cb90[4] = {};
    bool haveCb = false;
    ComPtr<ID3D11Buffer> cb;
    context->PSGetConstantBuffers(0, 1, &cb);
    if (cb && g_constants)
    {
        D3D11_BUFFER_DESC bd{};
        cb->GetDesc(&bd);
        std::vector<float> bytes((kLitAoRegister + 1) * 4);
        if (bd.ByteWidth >= bytes.size() * sizeof(float) &&
            g_constants(cb.Get(), bytes.data(), bytes.size() * sizeof(float)))
        {
            std::memcpy(cb90, &bytes[kLitAoRegister * 4], sizeof(cb90));
            haveCb = true;
        }
    }
    bool wantTargets;
    {
        std::lock_guard lock(g_mutex);
        wantTargets = g_firstT8Targets.empty();
    }
    const std::string targets = wantTargets ? TargetsText(context) : std::string();
    std::lock_guard lock(g_mutex);
    if (!targets.empty() && g_firstT8Targets.empty())
        g_firstT8Targets = targets;
    LitSlot& s = g_t8[r.Get()];
    ++s.draws;
    s.info = info;
    if (haveCb)
    {
        ++s.withCb;
        s.aoOn += cb90[3] != 0.0f;
        if (!s.haveCb90)
        {
            std::memcpy(s.cb90, cb90, sizeof(cb90));
            s.haveCb90 = true;
        }
    }
    ContextOrder& o = Order(context);
    const uint64_t seq = ++g_seq;
    if (!o.firstT8)
        o.firstT8 = seq;
    o.lastT8 = seq;
    ++o.t8Draws;
    if (!o.firstAo)
        ++o.t8BeforeAo;
}

void OnFinishCommandList(ID3D11DeviceContext* context, ID3D11CommandList* list)
{
    if (!g_collect.load(std::memory_order_relaxed) || !list)
        return;
    std::lock_guard lock(g_mutex);
    g_listOwner[list] = context;
}

void OnExecuteCommandList(ID3D11DeviceContext* context, ID3D11CommandList* list)
{
    if (!g_collect.load(std::memory_order_relaxed) || context != g_immediate)
        return;
    const uint64_t frame = g_frame.load();
    std::lock_guard lock(g_mutex);
    if (g_executeFrame == 0)
        g_executeFrame = frame;
    if (g_executeFrame != frame || g_executes.size() >= 32)
        return;
    const auto it = g_listOwner.find(list);
    std::ostringstream t;
    t << "[seq " << ++g_seq << " list of ";
    if (it == g_listOwner.end())
        t << "?";
    else
    {
        t << it->second;
        const auto o = g_order.find(it->second);
        if (o != g_order.end())
            t << (o->second.aoRuns ? " AO" : "") << (o->second.t8Draws ? " t8" : "") << (o->second.mrtDraws ? " MRT" : "");
    }
    t << "]";
    g_executes.push_back(t.str());
}

void OnPresent()
{
    const uint64_t frame = ++g_frame;
    bool collect = false, report = false;
    for (uint64_t k = 0; g_reports && k < kReports; ++k)
    {
        const uint64_t f = kFirstReport + k * kReportEvery;
        report = report || frame == f;
        collect = collect || (frame + kWindow >= f && frame < f);
    }
    // Close the frame being timed, open the next one (disjoint queries on the immediate context).
    {
        std::lock_guard lock(g_mutex);
        if (g_timing)
        {
            if (g_timing->disjoint)
                g_immediate->End(g_timing->disjoint.Get());
            g_timing = nullptr;
        }
        if (collect && g_device)
        {
            TimedFrame f;
            f.frame = frame;
            D3D11_QUERY_DESC d{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
            if (SUCCEEDED(g_device->CreateQuery(&d, &f.disjoint)))
            {
                g_immediate->Begin(f.disjoint.Get());
                g_timed.push_back(std::move(f));
                g_timing = &g_timed.back();
                if (!g_timingSum.open)
                {
                    g_timingSum.open = true;
                    for (uint64_t k = 0; k < kReports && !g_timingSum.report; ++k)
                        if (kFirstReport + k * kReportEvery > frame)
                            g_timingSum.report = kFirstReport + k * kReportEvery;
                }
            }
        }
    }
    if (report)
        Report(frame);
    ResolveTimestamps(frame);
    if (collect && !g_collect.load(std::memory_order_relaxed))
    {
        std::lock_guard lock(g_mutex);
        g_currentPs.clear(); // filled only while collecting (OnPSSetShader)
    }
    g_collect.store(collect, std::memory_order_relaxed);
}
void StampOwnPass(ID3D11DeviceContext* context, int pass)
{
    if (context && pass >= 0 && g_collect.load(std::memory_order_relaxed))
        Timestamp(context, kKnownCount + pass);
}
} // namespace aoprobe
