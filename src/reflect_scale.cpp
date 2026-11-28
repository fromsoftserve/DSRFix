// Planar water reflection resolution (dsrr shader mod/planar-reflection-findings.md).
//
// The game renders the water's planar reflection into a quarter-resolution pair: an R16G16B16A16_FLOAT colour
// target plus a depth texture of the same size (640x360 at 2560x1440). The water pixel shaders (FRPG_Water_Reflect_*,
// FRPG_Water_Mask) read it at PS t0 with normalised screen UVs, so a larger texture needs no shader change.
//
// Bind-time substitution, not creation-time: the bloom chain creates targets of the same size and format, so the
// pair is recognised where it is bound (colour RGBA16F + same-size depth, one target). Then:
//  - OMSetRenderTargets(AndUAVs): our Scale x pair is bound instead (shadow_scale.cpp calls FilterTargets); our depth
//    is registered with shadow::SetDepthScale, so the game's viewports/scissors are scaled while it is bound;
//  - ClearRenderTargetView / ClearDepthStencilView of the game's views clear ours;
//  - PSSetShaderResources: any view of the game's colour/depth texture is swapped for a view of ours
//    (point_shadow.cpp's hook calls FilterShaderResources).
// [Reflect] Scale in dsr_reflect.ini: 1 = vanilla (no substitution), 2 = half resolution, 4 = full. Re-read every
// 120 presents; a change takes effect at the next bind.
#include "reflect.h"
#include "reflect_internal.h"
#include "shadow_scale.h"

#include <MinHook.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "ini_stamp.h"

namespace reflect
{
namespace
{
using Microsoft::WRL::ComPtr;

using ClearRtvFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11RenderTargetView*, const FLOAT[4]);
using ClearDsvFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11DepthStencilView*, UINT, FLOAT, UINT8);

LogFn s_log = nullptr;
std::wstring s_ini;
std::atomic<UINT> s_scale{ 4 };
std::atomic<bool> s_active{ false }; // a pair has been seen and Scale > 1 (fast path for the SRV filter)

struct Pair
{
    ComPtr<ID3D11Texture2D> gameColor, gameDepth; // held so their addresses cannot be reused while mapped
    UINT scale = 0;
    ComPtr<ID3D11Texture2D> color, depth;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11DepthStencilView> dsv;
    D3D11_TEXTURE2D_DESC desc{};
};

std::shared_mutex s_mutex;
std::vector<Pair> s_pairs;                                                     // usually one
std::unordered_map<ID3D11ShaderResourceView*, ComPtr<ID3D11ShaderResourceView>> s_srvMap; // game view -> ours/null
std::vector<ComPtr<ID3D11ShaderResourceView>> s_srvHeld;                       // game views that map to ours
std::unordered_map<void*, void*> s_trampolines;                                // hooked target -> trampoline
// Game colour textures proven to be the planar reflection (a ClipPlaneEnabled draw went into them). Held so the
// address cannot be reused by an unrelated texture.
std::unordered_map<ID3D11Texture2D*, ComPtr<ID3D11Texture2D>> s_confirmed;
// Per context: the game's unconfirmed RGBA16F + same-size depth colour currently bound (null otherwise).
std::unordered_map<ID3D11DeviceContext*, ID3D11Texture2D*> s_candidate;
std::atomic<uint32_t> s_substituted{ 0 }, s_srvSwaps{ 0 }, s_clears{ 0 };

void Log(const std::string& line)
{
    if (s_log)
        s_log("[reflect] " + line);
}

ComPtr<ID3D11Texture2D> TextureOf(ID3D11View* view)
{
    ComPtr<ID3D11Texture2D> tex;
    if (!view)
        return tex;
    ComPtr<ID3D11Resource> r;
    view->GetResource(&r);
    if (r)
        r.As(&tex);
    return tex;
}

bool IsOurs(ID3D11Texture2D* tex)
{
    for (const auto& p : s_pairs)
        if (p.color.Get() == tex || p.depth.Get() == tex)
            return true;
    return false;
}

// Creates (or re-creates at a new scale) our textures/views for a game pair. Caller holds the unique lock.
bool Build(Pair& p, ID3D11RenderTargetView* gameRtv, ID3D11DepthStencilView* gameDsv, UINT scale)
{
    ComPtr<ID3D11Device> device;
    p.gameColor->GetDevice(&device);
    D3D11_TEXTURE2D_DESC cd{}, dd{};
    p.gameColor->GetDesc(&cd);
    p.gameDepth->GetDesc(&dd);
    cd.Width *= scale; cd.Height *= scale;
    dd.Width *= scale; dd.Height *= scale;
    ComPtr<ID3D11Texture2D> color, depth;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11DepthStencilView> dsv;
    D3D11_RENDER_TARGET_VIEW_DESC rd{};
    D3D11_DEPTH_STENCIL_VIEW_DESC dvd{};
    gameRtv->GetDesc(&rd);
    gameDsv->GetDesc(&dvd);
    HRESULT hr = device->CreateTexture2D(&cd, nullptr, &color);
    if (SUCCEEDED(hr)) hr = device->CreateTexture2D(&dd, nullptr, &depth);
    if (SUCCEEDED(hr)) hr = device->CreateRenderTargetView(color.Get(), &rd, &rtv);
    if (SUCCEEDED(hr)) hr = device->CreateDepthStencilView(depth.Get(), &dvd, &dsv);
    if (FAILED(hr))
    {
        std::ostringstream t;
        t << "scale: creating the " << cd.Width << "x" << cd.Height << " reflection pair failed 0x" << std::hex << hr;
        Log(t.str());
        return false;
    }
    if (p.depth)
        shadow::SetDepthScale(p.depth.Get(), 0); // unregister the old one
    p.color = color; p.depth = depth; p.rtv = rtv; p.dsv = dsv; p.scale = scale; p.desc = cd;
    shadow::SetDepthScale(depth.Get(), scale);
    // Views made of the old textures are stale.
    s_srvMap.clear();
    s_srvHeld.clear();
    D3D11_TEXTURE2D_DESC gd{};
    p.gameColor->GetDesc(&gd);
    Log("scale: reflection " + std::to_string(gd.Width) + "x" + std::to_string(gd.Height) + " fmt " +
        std::to_string(gd.Format) + " -> " + std::to_string(cd.Width) + "x" + std::to_string(cd.Height) + " (x" +
        std::to_string(scale) + ")");
    return true;
}

// Drop pairs whose game textures only we still reference (resolution change / device reset).
void Purge()
{
    for (auto it = s_confirmed.begin(); it != s_confirmed.end();)
    {
        it->second->AddRef();
        if (it->second->Release() <= 1)
        {
            for (auto& [ctx, tex] : s_candidate)
                if (tex == it->first)
                    tex = nullptr;
            it = s_confirmed.erase(it);
        }
        else
            ++it;
    }
    for (auto it = s_pairs.begin(); it != s_pairs.end();)
    {
        it->gameColor->AddRef();
        const ULONG refs = it->gameColor->Release();
        if (refs <= 1)
        {
            shadow::SetDepthScale(it->depth.Get(), 0);
            Log("scale: released a stale reflection pair");
            it = s_pairs.erase(it);
            s_srvMap.clear();
            s_srvHeld.clear();
        }
        else
            ++it;
    }
}

ClearRtvFn OriginalClearRtv(ID3D11DeviceContext* context)
{
    void** vtable = *reinterpret_cast<void***>(context);
    std::shared_lock lock(s_mutex);
    const auto it = s_trampolines.find(vtable[50]);
    return it != s_trampolines.end() ? reinterpret_cast<ClearRtvFn>(it->second) : nullptr;
}

ClearDsvFn OriginalClearDsv(ID3D11DeviceContext* context)
{
    void** vtable = *reinterpret_cast<void***>(context);
    std::shared_lock lock(s_mutex);
    const auto it = s_trampolines.find(vtable[53]);
    return it != s_trampolines.end() ? reinterpret_cast<ClearDsvFn>(it->second) : nullptr;
}

void STDMETHODCALLTYPE ClearRtvHook(ID3D11DeviceContext* context, ID3D11RenderTargetView* view, const FLOAT color[4])
{
    const ClearRtvFn original = OriginalClearRtv(context);
    if (!original)
        return;
    ID3D11RenderTargetView* target = view;
    if (s_active.load(std::memory_order_relaxed) && s_scale.load(std::memory_order_relaxed) > 1 && view)
    {
        const auto tex = TextureOf(view);
        std::shared_lock lock(s_mutex);
        for (const auto& p : s_pairs)
            if (p.gameColor.Get() == tex.Get() && p.rtv)
            {
                target = p.rtv.Get();
                s_clears.fetch_add(1, std::memory_order_relaxed);
                break;
            }
    }
    original(context, target, color);
}

void STDMETHODCALLTYPE ClearDsvHook(ID3D11DeviceContext* context, ID3D11DepthStencilView* view, UINT flags,
    FLOAT depth, UINT8 stencil)
{
    const ClearDsvFn original = OriginalClearDsv(context);
    if (!original)
        return;
    ID3D11DepthStencilView* target = view;
    if (s_active.load(std::memory_order_relaxed) && s_scale.load(std::memory_order_relaxed) > 1 && view)
    {
        const auto tex = TextureOf(view);
        std::shared_lock lock(s_mutex);
        for (const auto& p : s_pairs)
            if (p.gameDepth.Get() == tex.Get() && p.dsv)
            {
                target = p.dsv.Get();
                s_clears.fetch_add(1, std::memory_order_relaxed);
                break;
            }
    }
    original(context, target, flags, depth, stencil);
}

bool HookSlot(void** vtable, int index, void* detour)
{
    void* target = vtable[index];
    {
        std::shared_lock lock(s_mutex);
        if (s_trampolines.contains(target))
            return true;
    }
    void* trampoline = nullptr;
    if (MH_CreateHook(target, detour, &trampoline) != MH_OK || MH_EnableHook(target) != MH_OK)
        return false;
    std::unique_lock lock(s_mutex);
    s_trampolines[target] = trampoline;
    return true;
}
}

void ConfigureScale(const std::filesystem::path& root, LogFn log)
{
    s_log = log;
    s_ini = (root / L"dsr_reflect.ini").wstring();
    const UINT scale = std::clamp<UINT>(GetPrivateProfileIntW(L"Reflect", L"Scale", 4, s_ini.c_str()), 1, 4);
    s_scale = scale == 3 ? 2 : scale;
    Log("scale: Scale=" + std::to_string(s_scale.load()) + " (1 vanilla quarter res, 2 half, 4 full)");
}

void ReloadScale()
{
    if (s_ini.empty())
        return;
    static IniStamp stamp; // dsr_reflect.ini also holds the clip keys ReloadClip reads
    if (stamp.Changed(s_ini))
    {
        UINT scale = std::clamp<UINT>(GetPrivateProfileIntW(L"Reflect", L"Scale", 4, s_ini.c_str()), 1, 4);
        if (scale == 3)
            scale = 2;
        if (scale != s_scale.exchange(scale))
            Log("scale: Scale -> " + std::to_string(scale));
        ReloadClip();
    }
    static uint32_t ticks = 0;
    static uint32_t activeTicks = 0;
    if (s_active.load())
        ++activeTicks;
    if (activeTicks == 1 || activeTicks == 2 || (activeTicks && ++ticks % 30 == 0)) // soon after, then ~3600 presents
        Log("scale: " + std::to_string(s_substituted.exchange(0)) + " target binds, " +
            std::to_string(s_srvSwaps.exchange(0)) + " view swaps, " + std::to_string(s_clears.exchange(0)) +
            " clears redirected");
}

bool HookContext(ID3D11DeviceContext* context)
{
    if (!context)
        return false;
    void** vtable = *reinterpret_cast<void***>(context);
    const bool ok = HookSlot(vtable, 50, reinterpret_cast<void*>(&ClearRtvHook)) &&
        HookSlot(vtable, 53, reinterpret_cast<void*>(&ClearDsvHook));
    static std::atomic<bool> logged{ false };
    if (!ok || !logged.exchange(true))
        Log(ok ? "scale: clear hooks installed" : "scale: clear hooks FAILED");
    return ok;
}

namespace
{
bool FilterTargetsImpl(ID3D11DeviceContext* context, UINT count, ID3D11RenderTargetView* const* rtvs,
    ID3D11DepthStencilView* dsv, ID3D11RenderTargetView** out, ID3D11DepthStencilView** outDsv, bool* reflection)
{
    const UINT scale = s_scale.load(std::memory_order_relaxed);
    if (count == 0 || count > D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT || !rtvs || !rtvs[0] || s_ini.empty())
        return false;
    if (!dsv)
    {
        // The game's reflection colour bound without its depth: those draws would land in the abandoned texture.
        if (s_active.load(std::memory_order_relaxed))
        {
            static std::atomic<bool> logged{ false };
            const auto tex = TextureOf(rtvs[0]);
            std::shared_lock lock(s_mutex);
            for (const auto& p : s_pairs)
                if (p.gameColor.Get() == tex.Get() && !logged.exchange(true))
                    Log("scale: WARNING the game binds its reflection colour WITHOUT depth (not substituted)");
        }
        return false;
    }
    for (UINT i = 1; i < count; ++i)
        if (rtvs[i])
        {
            static std::atomic<bool> logged{ false };
            const auto c0 = TextureOf(rtvs[0]);
            D3D11_TEXTURE2D_DESC d0{};
            if (c0)
                c0->GetDesc(&d0);
            if (c0 && d0.Format == DXGI_FORMAT_R16G16B16A16_FLOAT && d0.Width <= 2048 && !logged.exchange(true))
            {
                std::ostringstream t;
                t << "scale: note: RGBA16F " << d0.Width << "x" << d0.Height << " bound with " << count
                  << " targets (slot " << i << " set) - not substituted";
                Log(t.str());
            }
            return false;
        }
    // Cheap rejection first: only RGBA16F colour with a same-size depth texture.
    const auto color = TextureOf(rtvs[0]);
    if (!color)
        return false;
    D3D11_TEXTURE2D_DESC cd{};
    color->GetDesc(&cd);
    if (cd.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || cd.SampleDesc.Count != 1 || cd.ArraySize != 1 ||
        !(cd.BindFlags & D3D11_BIND_SHADER_RESOURCE) || cd.Width > 2048)
        return false;
    const auto depth = TextureOf(dsv);
    if (!depth)
        return false;
    D3D11_TEXTURE2D_DESC dd{};
    depth->GetDesc(&dd);
    if (dd.Width != cd.Width || dd.Height != cd.Height)
        return false;
    *reflection = true; // the game's reflection pair (or ours, re-bound after an OMGetRenderTargets)
    {
        std::shared_lock lock(s_mutex);
        if (IsOurs(color.Get()))
            return false;
        const bool confirmed = s_confirmed.contains(color.Get());
        const auto cand = s_candidate.find(context);
        const bool candidateSet = cand != s_candidate.end() && cand->second == color.Get();
        if (!confirmed)
        {
            if (!candidateSet)
            {
                lock.unlock();
                std::unique_lock w(s_mutex);
                s_candidate[context] = color.Get();
            }
            return false; // not (yet) seen drawing clipped reflection geometry: leave it alone
        }
    }
    if (scale <= 1)
        return false;
    {
        std::shared_lock lock(s_mutex);
        for (const auto& p : s_pairs)
            if (p.gameColor.Get() == color.Get() && p.gameDepth.Get() == depth.Get() && p.scale == scale && p.rtv)
            {
                for (UINT i = 1; i < count; ++i)
                    out[i] = nullptr;
                out[0] = p.rtv.Get();
                *outDsv = p.dsv.Get();
                s_substituted.fetch_add(1, std::memory_order_relaxed);
                lock.unlock();
                HookContext(context); // clears on this context must be redirected too (no-op once hooked)
                return true;
            }
    }
    std::unique_lock lock(s_mutex);
    Purge();
    Pair* pair = nullptr;
    for (auto& p : s_pairs)
        if (p.gameColor.Get() == color.Get() && p.gameDepth.Get() == depth.Get())
            pair = &p;
    if (!pair)
    {
        s_pairs.push_back({});
        pair = &s_pairs.back();
        pair->gameColor = color;
        pair->gameDepth = depth;
    }
    if (pair->scale != scale && !Build(*pair, rtvs[0], dsv, scale))
    {
        pair->scale = scale; // do not retry every bind; the stale views (if any) are still valid at the old size
        if (!pair->rtv)
            return false;
    }
    if (!pair->rtv)
        return false;
    s_active = true;
    for (UINT i = 1; i < count; ++i)
        out[i] = nullptr;
    out[0] = pair->rtv.Get();
    *outDsv = pair->dsv.Get();
    s_substituted.fetch_add(1, std::memory_order_relaxed);
    lock.unlock();
    HookContext(context);
    return true;
}
}

bool FilterTargets(ID3D11DeviceContext* context, UINT count, ID3D11RenderTargetView* const* rtvs,
    ID3D11DepthStencilView* dsv, ID3D11RenderTargetView** out, ID3D11DepthStencilView** outDsv)
{
    bool reflection = false;
    const bool swapped = FilterTargetsImpl(context, count, rtvs, dsv, out, outDsv, &reflection);
    if (!reflection && !s_ini.empty())
    {
        bool stale = false;
        {
            std::shared_lock lock(s_mutex);
            const auto cand = s_candidate.find(context);
            stale = cand != s_candidate.end() && cand->second;
        }
        if (stale)
        {
            std::unique_lock lock(s_mutex);
            s_candidate[context] = nullptr;
        }
    }
    NoteReflectionBound(context, reflection || swapped);
    return swapped;
}

void ConfirmReflection(ID3D11DeviceContext* context)
{
    ID3D11Texture2D* tex = nullptr;
    {
        std::shared_lock lock(s_mutex);
        const auto cand = s_candidate.find(context);
        if (cand == s_candidate.end() || !cand->second || s_confirmed.contains(cand->second))
            return;
        tex = cand->second;
    }
    std::unique_lock lock(s_mutex);
    const auto cand = s_candidate.find(context);
    if (cand == s_candidate.end() || cand->second != tex || s_confirmed.contains(tex))
        return;
    s_confirmed.emplace(tex, ComPtr<ID3D11Texture2D>(tex));
    cand->second = nullptr;
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    lock.unlock();
    Log("scale: confirmed planar reflection target " + std::to_string(d.Width) + "x" + std::to_string(d.Height) +
        " (clip-enabled draw); other RGBA16F + depth pairs stay untouched");
}

ID3D11ShaderResourceView* const* FilterShaderResources(UINT count, ID3D11ShaderResourceView* const* views,
    ID3D11ShaderResourceView** scratch)
{
    if (!s_active.load(std::memory_order_relaxed) || !views || count == 0 ||
        count > D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT ||
        s_scale.load(std::memory_order_relaxed) <= 1)
        return views;
    bool any = false;
    UINT unknown[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT];
    UINT unknownCount = 0;
    {
        std::shared_lock lock(s_mutex);
        for (UINT i = 0; i < count; ++i)
        {
            ID3D11ShaderResourceView* v = views[i];
            scratch[i] = v;
            if (!v)
                continue;
            const auto found = s_srvMap.find(v);
            if (found == s_srvMap.end())
                unknown[unknownCount++] = i;
            else if (found->second)
            {
                scratch[i] = found->second.Get();
                any = true;
            }
        }
    }
    for (UINT u = 0; u < unknownCount; ++u)
    {
        const UINT i = unknown[u];
        ID3D11ShaderResourceView* v = views[i];
        const auto tex = TextureOf(v);
        std::unique_lock lock(s_mutex);
        ComPtr<ID3D11ShaderResourceView> ours;
        for (const auto& p : s_pairs)
        {
            ID3D11Texture2D* replacement = p.gameColor.Get() == tex.Get() ? p.color.Get()
                : p.gameDepth.Get() == tex.Get()                         ? p.depth.Get()
                                                                         : nullptr;
            if (!replacement)
                continue;
            D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
            v->GetDesc(&desc);
            ComPtr<ID3D11Device> device;
            replacement->GetDevice(&device);
            if (FAILED(device->CreateShaderResourceView(replacement, &desc, &ours)))
                ours.Reset();
            else
                s_srvHeld.emplace_back(v); // keep the game's view alive so its address stays this view
            break;
        }
        if (s_srvMap.size() > 65536)
            s_srvMap.clear();
        s_srvMap[v] = ours;
        if (ours)
        {
            scratch[i] = ours.Get();
            any = true;
        }
    }
    if (!any)
        return views;
    s_srvSwaps.fetch_add(1, std::memory_order_relaxed);
    return scratch;
}
}
