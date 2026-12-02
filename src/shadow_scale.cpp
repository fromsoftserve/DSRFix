#include "prof.h"
#include "frametime.h"
#include "shadow_scale.h"
#include "reflect.h"
#include "sssr.h"
#include "sun_cache.h"

#include <MinHook.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace shadow
{
namespace
{
using Microsoft::WRL::ComPtr;

constexpr UINT kMaxViewports = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;

using CreateTexture2DFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_TEXTURE2D_DESC*,
    const D3D11_SUBRESOURCE_DATA*, ID3D11Texture2D**);
using OMSetRenderTargetsFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, ID3D11RenderTargetView* const*,
    ID3D11DepthStencilView*);
using OMSetRenderTargetsAndUAVsFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT,
    ID3D11RenderTargetView* const*, ID3D11DepthStencilView*, UINT, UINT, ID3D11UnorderedAccessView* const*,
    const UINT*);
using RSSetViewportsFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, const D3D11_VIEWPORT*);
using RSSetScissorRectsFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, const D3D11_RECT*);
using RSGetViewportsFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT*, D3D11_VIEWPORT*);
using RSGetScissorRectsFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT*, D3D11_RECT*);
using CopySubresourceRegionFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, UINT, UINT,
    UINT, ID3D11Resource*, UINT, const D3D11_BOX*);
using CopyResourceFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, ID3D11Resource*);
using ClearStateFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*);
using OMSetBlendStateFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11BlendState*, const FLOAT*, UINT);

struct Originals
{
    OMSetRenderTargetsFn omSetRenderTargets{};
    OMSetRenderTargetsAndUAVsFn omSetRenderTargetsAndUavs{};
    RSSetViewportsFn rsSetViewports{};
    RSSetScissorRectsFn rsSetScissorRects{};
    RSGetViewportsFn rsGetViewports{};
    RSGetScissorRectsFn rsGetScissorRects{};
    CopySubresourceRegionFn copySubresourceRegion{};
    CopyResourceFn copyResource{};
    ClearStateFn clearState{};
    OMSetBlendStateFn omSetBlendState{};
};

// What the game believes is set; the hardware gets the scaled version while a shadow DSV is bound.
struct ContextState
{
    UINT scale = 1;      // scale of the currently bound DSV's texture
    bool shadow = false; // a shadow map is the bound DSV (also in log-only mode)
    UINT viewportCount = 0;
    std::array<D3D11_VIEWPORT, kMaxViewports> viewports{};
    UINT scissorCount = 0;
    std::array<D3D11_RECT, kMaxViewports> scissors{};
};

std::filesystem::path g_root;
LogFn g_log = nullptr;
UINT g_scale = 1;
UINT g_minSize = 512;
UINT g_logLimit = 64;

CreateTexture2DFn g_createTexture2D = nullptr;
std::mutex g_mutex;
std::unordered_map<void*, Originals> g_originals;          // context vtable -> originals
std::unordered_map<void*, void*> g_trampolines;            // hooked target -> trampoline
std::unordered_map<ID3D11Resource*, UINT> g_scaled;        // shadow texture -> scale applied (1 = log-only)
std::unordered_map<ID3D11Resource*, UINT> g_otherScaled;   // non-shadow depth (reflection) -> scale
std::unordered_map<ID3D11DeviceContext*, ContextState> g_state;
std::atomic_uint32_t g_texLogs = 0, g_bindLogs = 0, g_vpLogs = 0, g_copyLogs = 0;

void Log(const std::string& text)
{
    if (g_log)
        g_log("[shadow] " + text);
}

bool Budget(std::atomic_uint32_t& counter)
{
    return counter.fetch_add(1) < g_logLimit;
}

bool IsPow2(UINT v)
{
    return v && !(v & (v - 1));
}

bool IsDepthFormat(DXGI_FORMAT f)
{
    switch (f)
    {
    case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_D16_UNORM:
    case DXGI_FORMAT_R32G8X24_TYPELESS: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        return true;
    default:
        return false;
    }
}

std::atomic_uint32_t g_originalsGeneration = 1; // bumped under g_mutex when g_originals changes

Originals Get(ID3D11DeviceContext* context)
{
    void** vtable = *reinterpret_cast<void***>(context);
    // Per-thread copy of the registered tables (2026-11-23: every hooked call took g_mutex for this lookup).
    struct Cached
    {
        void** vtable = nullptr;
        uint32_t generation = 0;
        Originals originals;
    };
    thread_local Cached cache[2];
    thread_local unsigned next = 0;
    const uint32_t generation = g_originalsGeneration.load(std::memory_order_acquire);
    for (const Cached& c : cache)
        if (c.vtable == vtable && c.generation == generation)
            return c.originals;
    std::lock_guard lock(g_mutex);
    const auto it = g_originals.find(vtable);
    if (it != g_originals.end())
    {
        Cached& c = cache[next++ & 1u];
        c.vtable = vtable;
        c.generation = g_originalsGeneration.load(std::memory_order_relaxed);
        c.originals = it->second;
        return it->second;
    }
    // Not registered yet: D3D11 calls hooked functions it shares with the immediate context while it initialises a
    // new deferred context, before CreateDeferredContext returns and HookContext runs. Resolve each slot through the
    // trampoline of the function that slot points to (the detour was reached through exactly that function).
    Originals o{};
    const auto tramp = [&](int index, auto& fn) {
        const auto t = g_trampolines.find(vtable[index]);
        if (t != g_trampolines.end())
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(t->second);
    };
    tramp(33, o.omSetRenderTargets);
    tramp(34, o.omSetRenderTargetsAndUavs);
    tramp(35, o.omSetBlendState);
    tramp(44, o.rsSetViewports);
    tramp(45, o.rsSetScissorRects);
    tramp(46, o.copySubresourceRegion);
    tramp(47, o.copyResource);
    tramp(95, o.rsGetViewports);
    tramp(96, o.rsGetScissorRects);
    tramp(110, o.clearState);
    return o;
}

UINT ScaleOf(ID3D11DepthStencilView* dsv)
{
    if (!dsv)
        return 1;
    ComPtr<ID3D11Resource> resource;
    dsv->GetResource(&resource);
    std::lock_guard lock(g_mutex);
    const auto it = g_scaled.find(resource.Get());
    if (it != g_scaled.end())
        return std::max(it->second, 1u) | 0x100;  // 0x100 marks "is a shadow map"
    const auto other = g_otherScaled.find(resource.Get());
    return other != g_otherScaled.end() ? std::max(other->second, 1u) : 1;
}

D3D11_VIEWPORT ScaleViewport(D3D11_VIEWPORT v, UINT s)
{
    v.TopLeftX *= s; v.TopLeftY *= s; v.Width *= s; v.Height *= s;
    return v;
}

D3D11_RECT ScaleRect(D3D11_RECT r, UINT s)
{
    r.left *= s; r.top *= s; r.right *= s; r.bottom *= s;
    return r;
}

// Push the game's viewports/scissors to the hardware, scaled for the bound DSV.
void Apply(ID3D11DeviceContext* context, const Originals& o, const ContextState& st)
{
    std::array<D3D11_VIEWPORT, kMaxViewports> vp{};
    std::array<D3D11_RECT, kMaxViewports> sc{};
    for (UINT i = 0; i < st.viewportCount; ++i)
        vp[i] = ScaleViewport(st.viewports[i], st.scale);
    for (UINT i = 0; i < st.scissorCount; ++i)
        sc[i] = ScaleRect(st.scissors[i], st.scale);
    if (st.viewportCount)
        o.rsSetViewports(context, st.viewportCount, vp.data());
    if (st.scissorCount)
        o.rsSetScissorRects(context, st.scissorCount, sc.data());
}

void OnDepthBound(ID3D11DeviceContext* context, const Originals& o, ID3D11DepthStencilView* dsv, UINT rtvCount,
    ID3D11RenderTargetView* const* rtvs)
{
    const UINT tagged = ScaleOf(dsv);
    const bool isShadow = (tagged & 0x100) != 0;
    UINT scale = tagged & 0xFF;
    // A depth texture caught by the shadow-map shape rule but drawn together with a colour target of its original
    // (unscaled) size is not a shadow pass: the character-creation / equipment preview binds a 512x512 colour + depth
    // pair. Scaling the viewport there renders the top-left quarter of the image at 2x (2026-11-23). Real shadow
    // passes are depth-only, so keep the game's viewports whenever a smaller colour target is bound.
    if (isShadow && scale > 1 && rtvs && rtvCount && dsv)
    {
        ComPtr<ID3D11Resource> dr;
        dsv->GetResource(&dr);
        ComPtr<ID3D11Texture2D> dt;
        D3D11_TEXTURE2D_DESC dd{};
        if (dr && SUCCEEDED(dr.As(&dt)))
            dt->GetDesc(&dd);
        for (UINT i = 0; i < rtvCount && dd.Width; ++i)
        {
            if (!rtvs[i])
                continue;
            ComPtr<ID3D11Resource> r;
            rtvs[i]->GetResource(&r);
            ComPtr<ID3D11Texture2D> ct;
            if (!r || FAILED(r.As(&ct)))
                continue;
            D3D11_TEXTURE2D_DESC cd{};
            ct->GetDesc(&cd);
            if (cd.Width < dd.Width || cd.Height < dd.Height)
            {
                static std::atomic_uint32_t s_colourLogs = 0; // outside the LogLimit budget
                if (s_colourLogs.fetch_add(1) < 4)
                {
                    std::ostringstream t;
                    t << "scaled depth " << dd.Width << "x" << dd.Height << " bound with colour RTV" << i << " "
                      << cd.Width << "x" << cd.Height << " fmt " << cd.Format
                      << " -> not a shadow pass, game viewports kept (preview fix)";
                    Log(t.str());
                }
                scale = 1;
                break;
            }
        }
    }
    ContextState st;
    bool changed;
    {
        std::lock_guard lock(g_mutex);
        ContextState& s = g_state[context];
        changed = s.scale != scale || scale != 1;
        s.scale = scale;
        s.shadow = isShadow;
        st = s;
    }
    if (isShadow && Budget(g_bindLogs))
    {
        std::ostringstream t;
        t << "shadow DSV bound on " << (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE ? "immediate" : "deferred")
          << " context " << context << ", scale " << scale << ", game viewports " << st.viewportCount;
        for (UINT i = 0; i < st.viewportCount && i < 2; ++i)
            t << " [" << st.viewports[i].TopLeftX << "," << st.viewports[i].TopLeftY << " "
              << st.viewports[i].Width << "x" << st.viewports[i].Height << "]";
        for (UINT i = 0; i < rtvCount && rtvs; ++i)
        {
            if (!rtvs[i]) continue;
            ComPtr<ID3D11Resource> r; rtvs[i]->GetResource(&r);
            ComPtr<ID3D11Texture2D> tex;
            if (SUCCEEDED(r.As(&tex))) { D3D11_TEXTURE2D_DESC d{}; tex->GetDesc(&d);
                t << " | RTV" << i << " " << d.Width << "x" << d.Height << " fmt " << d.Format; }
        }
        Log(t.str());
    }
    if (changed)
        Apply(context, o, st);
}

HRESULT STDMETHODCALLTYPE CreateTexture2DHook(ID3D11Device* device, const D3D11_TEXTURE2D_DESC* desc,
    const D3D11_SUBRESOURCE_DATA* initial, ID3D11Texture2D** texture)
{
    ft::Count(ft::Ev::TexCreate);
    const bool depth = desc && (desc->BindFlags & D3D11_BIND_DEPTH_STENCIL);
    const bool candidate = depth && (desc->BindFlags & D3D11_BIND_SHADER_RESOURCE) && IsDepthFormat(desc->Format) &&
        desc->ArraySize == 1 && desc->MipLevels == 1 && desc->SampleDesc.Count == 1 && !initial &&
        IsPow2(desc->Width) && IsPow2(desc->Height) && std::min(desc->Width, desc->Height) >= g_minSize;
    UINT scale = 1;
    if (candidate)
        while (scale < g_scale && desc->Width * scale * 2 <= D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION &&
               desc->Height * scale * 2 <= D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)
            scale *= 2;
    HRESULT hr = E_FAIL;
    if (scale > 1)
    {
        D3D11_TEXTURE2D_DESC big = *desc;
        big.Width *= scale;
        big.Height *= scale;
        hr = g_createTexture2D(device, &big, nullptr, texture);
        if (FAILED(hr))
        {
            Log("scaled CreateTexture2D failed (0x" + [&] { std::ostringstream s; s << std::hex << hr; return s.str(); }() +
                "); using the original size");
            scale = 1;
        }
    }
    if (scale == 1)
        hr = g_createTexture2D(device, desc, initial, texture);
    if (SUCCEEDED(hr) && candidate && texture && *texture)
    {
        std::lock_guard lock(g_mutex);
        g_scaled[*texture] = scale;
    }
    if (depth && Budget(g_texLogs))
    {
        std::ostringstream t;
        t << "depth texture " << desc->Width << "x" << desc->Height << " fmt " << desc->Format << " bind 0x"
          << std::hex << desc->BindFlags << std::dec << " mips " << desc->MipLevels << " array " << desc->ArraySize
          << " msaa " << desc->SampleDesc.Count << (candidate ? " -> SHADOW MAP, created x" + std::to_string(scale) : "")
          << " hr 0x" << std::hex << hr;
        Log(t.str());
    }
    return hr;
}

void STDMETHODCALLTYPE OMSetRenderTargetsHook(ID3D11DeviceContext* context, UINT count,
    ID3D11RenderTargetView* const* rtvs, ID3D11DepthStencilView* dsv)
{
    // Far-cascade cache: the cascade being recorded ends here. First thing in the hook: its capture pass binds
    // targets of its own through this hook, and the per-context state the filters below keep (main scene pass or
    // not) must end up describing the game's bind, not ours.
    suncache::OnTargetsChanging(context);
    const Originals o = Get(context);
    ID3D11RenderTargetView* list[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    ID3D11RenderTargetView* swapped[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    if (reflect::FilterTargets(context, count, rtvs, dsv, swapped, &dsv))
        rtvs = swapped;
    const UINT n = sssr::FilterTargets(context, count, rtvs, dsv, list);
    o.omSetRenderTargets(context, n, list, dsv);
    OnDepthBound(context, o, dsv, n, list);
    prof::OnTargets(context, n, list, dsv, 0);
}

void STDMETHODCALLTYPE OMSetRenderTargetsAndUAVsHook(ID3D11DeviceContext* context, UINT count,
    ID3D11RenderTargetView* const* rtvs, ID3D11DepthStencilView* dsv, UINT uavStart, UINT uavCount,
    ID3D11UnorderedAccessView* const* uavs, const UINT* initialCounts)
{
    const Originals o = Get(context);
    if (count == D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL)
    {
        o.omSetRenderTargetsAndUavs(context, count, rtvs, dsv, uavStart, uavCount, uavs, initialCounts);
        return;
    }
    suncache::OnTargetsChanging(context); // before the filters, see OMSetRenderTargetsHook
    ID3D11RenderTargetView* list[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    ID3D11RenderTargetView* swapped[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    if (reflect::FilterTargets(context, count, rtvs, dsv, swapped, &dsv))
        rtvs = swapped;
    UINT n = sssr::FilterTargets(context, count, rtvs, dsv, list);
    if (n > count && uavCount != D3D11_KEEP_UNORDERED_ACCESS_VIEWS && uavCount && uavStart < n)
        n = count;  // the injected RT1 would overlap the game's pixel-shader UAV slots
    o.omSetRenderTargetsAndUavs(context, n, list, dsv, uavStart, uavCount, uavs, initialCounts);
    OnDepthBound(context, o, dsv, n, list);
    prof::OnTargets(context, n, list, dsv, uavCount);
}

void STDMETHODCALLTYPE OMSetBlendStateHook(ID3D11DeviceContext* context, ID3D11BlendState* state,
    const FLOAT* factor, UINT mask)
{
    const Originals o = Get(context);
    ID3D11BlendState* mapped = sssr::MapBlendState(state);
    o.omSetBlendState(context, mapped, factor, mask);
    ID3D11RenderTargetView* list[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    UINT n = 0;
    ID3D11DepthStencilView* dsv = nullptr;
    if (sssr::OnBlendState(context, mapped, &n, list, &dsv))
        o.omSetRenderTargetsAndUavs(context, n, list, dsv, 0, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
}

void STDMETHODCALLTYPE RSSetViewportsHook(ID3D11DeviceContext* context, UINT count, const D3D11_VIEWPORT* viewports)
{
    const Originals o = Get(context);
    ContextState st;
    {
        std::lock_guard lock(g_mutex);
        ContextState& s = g_state[context];
        s.viewportCount = std::min(count, kMaxViewports);
        for (UINT i = 0; i < s.viewportCount; ++i)
            s.viewports[i] = viewports[i];
        st = s;
    }
    if (st.shadow && viewports && count && Budget(g_vpLogs))
    {
        std::ostringstream t;
        t << "viewport while shadow DSV bound: " << viewports[0].TopLeftX << "," << viewports[0].TopLeftY << " "
          << viewports[0].Width << "x" << viewports[0].Height << " depth " << viewports[0].MinDepth << "-"
          << viewports[0].MaxDepth << " count " << count << " -> x" << st.scale;
        Log(t.str());
    }
    if (st.scale == 1 || !viewports)
    {
        o.rsSetViewports(context, count, viewports);
        return;
    }
    std::array<D3D11_VIEWPORT, kMaxViewports> vp{};
    for (UINT i = 0; i < st.viewportCount; ++i)
        vp[i] = ScaleViewport(viewports[i], st.scale);
    o.rsSetViewports(context, st.viewportCount, vp.data());
}

void STDMETHODCALLTYPE RSSetScissorRectsHook(ID3D11DeviceContext* context, UINT count, const D3D11_RECT* rects)
{
    const Originals o = Get(context);
    ContextState st;
    {
        std::lock_guard lock(g_mutex);
        ContextState& s = g_state[context];
        s.scissorCount = std::min(count, kMaxViewports);
        for (UINT i = 0; i < s.scissorCount; ++i)
            s.scissors[i] = rects[i];
        st = s;
    }
    if (st.scale == 1 || !rects)
    {
        o.rsSetScissorRects(context, count, rects);
        return;
    }
    std::array<D3D11_RECT, kMaxViewports> sc{};
    for (UINT i = 0; i < st.scissorCount; ++i)
        sc[i] = ScaleRect(rects[i], st.scale);
    o.rsSetScissorRects(context, st.scissorCount, sc.data());
}

// Report the game's own (unscaled) values so save/restore code never scales twice.
void STDMETHODCALLTYPE RSGetViewportsHook(ID3D11DeviceContext* context, UINT* count, D3D11_VIEWPORT* viewports)
{
    const Originals o = Get(context);
    ContextState st;
    bool known;
    {
        std::lock_guard lock(g_mutex);
        const auto it = g_state.find(context);
        known = it != g_state.end() && it->second.scale != 1;
        if (known) st = it->second;
    }
    if (!known || !count)
    {
        o.rsGetViewports(context, count, viewports);
        return;
    }
    if (viewports)
        for (UINT i = 0; i < std::min(*count, st.viewportCount); ++i)
            viewports[i] = st.viewports[i];
    *count = viewports ? std::min(*count, st.viewportCount) : st.viewportCount;
}

void STDMETHODCALLTYPE RSGetScissorRectsHook(ID3D11DeviceContext* context, UINT* count, D3D11_RECT* rects)
{
    const Originals o = Get(context);
    ContextState st;
    bool known;
    {
        std::lock_guard lock(g_mutex);
        const auto it = g_state.find(context);
        known = it != g_state.end() && it->second.scale != 1;
        if (known) st = it->second;
    }
    if (!known || !count)
    {
        o.rsGetScissorRects(context, count, rects);
        return;
    }
    if (rects)
        for (UINT i = 0; i < std::min(*count, st.scissorCount); ++i)
            rects[i] = st.scissors[i];
    *count = rects ? std::min(*count, st.scissorCount) : st.scissorCount;
}

bool IsShadowResource(ID3D11Resource* r)
{
    std::lock_guard lock(g_mutex);
    return r && g_scaled.contains(r);
}

void STDMETHODCALLTYPE CopySubresourceRegionHook(ID3D11DeviceContext* context, ID3D11Resource* dst, UINT dstSub,
    UINT x, UINT y, UINT z, ID3D11Resource* src, UINT srcSub, const D3D11_BOX* box)
{
    if ((IsShadowResource(dst) || IsShadowResource(src)) && Budget(g_copyLogs))
        Log("CopySubresourceRegion touches a shadow map (dst " + std::to_string(IsShadowResource(dst)) + ", box " +
            (box ? std::to_string(box->right - box->left) + "x" + std::to_string(box->bottom - box->top) : "none") + ")");
    Get(context).copySubresourceRegion(context, dst, dstSub, x, y, z, src, srcSub, box);
}

void STDMETHODCALLTYPE CopyResourceHook(ID3D11DeviceContext* context, ID3D11Resource* dst, ID3D11Resource* src)
{
    if ((IsShadowResource(dst) || IsShadowResource(src)) && Budget(g_copyLogs))
        Log("CopyResource touches a shadow map");
    Get(context).copyResource(context, dst, src);
}

void STDMETHODCALLTYPE ClearStateHook(ID3D11DeviceContext* context)
{
    suncache::OnTargetsChanging(context);
    Get(context).clearState(context);
    sssr::OnClearState(context);
    std::lock_guard lock(g_mutex);
    g_state[context] = ContextState{};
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
}

void Configure(const std::filesystem::path& root, LogFn log)
{
    g_root = root;
    g_log = log;
    const auto ini = (root / "dsr_shadow.ini").wstring();
    const UINT scale = GetPrivateProfileIntW(L"Shadow", L"Scale", 2, ini.c_str());
    g_scale = scale >= 4 ? 4 : scale >= 2 ? 2 : 1;
    g_minSize = GetPrivateProfileIntW(L"Shadow", L"MinSize", 512, ini.c_str());
    g_logLimit = GetPrivateProfileIntW(L"Shadow", L"LogLimit", 64, ini.c_str());
    Log("configured: Scale " + std::to_string(g_scale) + ", MinSize " + std::to_string(g_minSize));
}

bool HookDevice(ID3D11Device* device)
{
    const MH_STATUS initialized = MH_Initialize();
    if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED)
        return false;
    void** vtable = *reinterpret_cast<void***>(device);
    if (g_createTexture2D)
        return true;
    const bool ok = Hook(vtable[5], &CreateTexture2DHook, reinterpret_cast<void**>(&g_createTexture2D),
        "CreateTexture2D");
    Log(ok ? "device hooks installed" : "device hooks FAILED");
    return ok;
}

void RawSetTargets(ID3D11DeviceContext* context, UINT count, ID3D11RenderTargetView* const* rtvs,
    ID3D11DepthStencilView* dsv)
{
    Get(context).omSetRenderTargets(context, count, rtvs, dsv);
}

void RawSetUavTargets(ID3D11DeviceContext* context, UINT uavCount, ID3D11UnorderedAccessView* const* uavs)
{
    Get(context).omSetRenderTargetsAndUavs(context, 0, nullptr, nullptr, 0, uavCount, uavs, nullptr);
}

void RawSetViewports(ID3D11DeviceContext* context, UINT count, const D3D11_VIEWPORT* viewports)
{
    Get(context).rsSetViewports(context, count, viewports);
}

void RawGetViewports(ID3D11DeviceContext* context, UINT* count, D3D11_VIEWPORT* viewports)
{
    Get(context).rsGetViewports(context, count, viewports);
}

bool ShadowBound(ID3D11DeviceContext* context, D3D11_VIEWPORT* viewport, UINT* scale)
{
    // Asked several times per draw by every recording thread (2026-11-22: this was a global lock each time). A
    // context's entry is only written by the hooks above, on the thread that is using the context, and g_state never
    // erases (ClearState assigns in place; unordered_map nodes do not move), so the thread that owns the context may
    // read its entry through a remembered pointer without the lock.
    thread_local ID3D11DeviceContext* cachedContext = nullptr;
    thread_local const ContextState* cachedState = nullptr;
    if (cachedContext != context || !cachedState)
    {
        std::lock_guard lock(g_mutex);
        const auto it = g_state.find(context);
        if (it == g_state.end())
            return false; // nothing bound through the hooks yet; not remembered, the entry appears later
        cachedContext = context;
        cachedState = &it->second;
    }
    const ContextState& s = *cachedState;
    if (!s.shadow)
        return false;
    if (scale)
        *scale = s.scale;
    if (viewport)
        *viewport = s.viewportCount ? s.viewports[0] : D3D11_VIEWPORT{};
    return true;
}

bool HookContext(ID3D11DeviceContext* context)
{
    void** vtable = *reinterpret_cast<void***>(context);
    {
        std::lock_guard lock(g_mutex);
        if (g_originals.contains(vtable))
            return true;
    }
    Originals o{};
    const bool ok =
        Hook(vtable[33], &OMSetRenderTargetsHook, reinterpret_cast<void**>(&o.omSetRenderTargets), "OMSetRenderTargets") &&
        Hook(vtable[34], &OMSetRenderTargetsAndUAVsHook, reinterpret_cast<void**>(&o.omSetRenderTargetsAndUavs),
            "OMSetRenderTargetsAndUnorderedAccessViews") &&
        Hook(vtable[44], &RSSetViewportsHook, reinterpret_cast<void**>(&o.rsSetViewports), "RSSetViewports") &&
        Hook(vtable[45], &RSSetScissorRectsHook, reinterpret_cast<void**>(&o.rsSetScissorRects), "RSSetScissorRects") &&
        Hook(vtable[46], &CopySubresourceRegionHook, reinterpret_cast<void**>(&o.copySubresourceRegion),
            "CopySubresourceRegion") &&
        Hook(vtable[47], &CopyResourceHook, reinterpret_cast<void**>(&o.copyResource), "CopyResource") &&
        Hook(vtable[95], &RSGetViewportsHook, reinterpret_cast<void**>(&o.rsGetViewports), "RSGetViewports") &&
        Hook(vtable[96], &RSGetScissorRectsHook, reinterpret_cast<void**>(&o.rsGetScissorRects), "RSGetScissorRects") &&
        Hook(vtable[110], &ClearStateHook, reinterpret_cast<void**>(&o.clearState), "ClearState") &&
        Hook(vtable[35], &OMSetBlendStateHook, reinterpret_cast<void**>(&o.omSetBlendState), "OMSetBlendState");
    if (!ok)
        return false;
    {
        std::lock_guard lock(g_mutex);
        g_originals[vtable] = o;
        g_originalsGeneration.fetch_add(1, std::memory_order_release);
    }
    Log(std::string("context hooks installed (") +
        (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE ? "immediate" : "deferred") + ")");
    return true;
}

void SetDepthScale(ID3D11Resource* depth, UINT scale)
{
    if (!depth)
        return;
    std::lock_guard lock(g_mutex);
    if (scale)
        g_otherScaled[depth] = scale;
    else
        g_otherScaled.erase(depth);
}
}
