#include "frametime.h"
#include "light_recon.h"
#include "foliage.h" // [Foliage] forwarded hook
#include "menu.h" // [menu] hotkeys are ignored while the menu is open
#include "shadow_scale.h"

#include <MinHook.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <map>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace lights
{
namespace
{
using Microsoft::WRL::ComPtr;

// Slots and layout from FRPG_FlverPBL_fpo_DX11 (HemEnv / HemEnvPntS clustered loop):
//   t16 numLightsBuffer  uint per cluster (16 x 8 x 24): bits 0-5 count A, bits 6-11 count B, bits 12+ offset
//   t17 lightIDBuffer    uint per entry: bits 0-8 light index for list A, bits 9-17 for list B
//   t18 lightParamBuffer 48-byte light: [0] pos.xyz + atten scale, [16] colour.rgb + radius, [32],[36] used by some
//                        variants, [40..47] read by no shader.
constexpr UINT kSlotClusters = 16, kSlotIds = 17, kSlotParams = 18;
constexpr UINT kLightStride = 48;

using CreateBufferFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_BUFFER_DESC*,
    const D3D11_SUBRESOURCE_DATA*, ID3D11Buffer**);

std::filesystem::path g_root;
LogFn g_log = nullptr;
CameraFn g_camera = nullptr;
bool g_enabled = false;
UINT g_burstFrames = 60;
UINT g_summaryEvery = 600;
UINT g_logLimit = 48;

CreateBufferFn g_createBuffer = nullptr;
std::mutex g_mutex;
std::unordered_map<void*, void*> g_trampolines;
ComPtr<ID3D11Device> g_device;
ComPtr<ID3D11DeviceContext> g_immediate;

// Structured buffers with the light strides, and how each is written.
struct BufferInfo
{
    D3D11_BUFFER_DESC desc{};
    std::array<uint32_t, 4> writes{};          // by OnWrite kind, this summary window
    uint32_t writesImmediate = 0, writesDeferred = 0;
};
std::unordered_map<ID3D11Resource*, BufferInfo> g_buffers;
// Most recently bound buffer per light slot (any context).
std::array<ComPtr<ID3D11Buffer>, 3> g_bound;
std::array<uint32_t, 3> g_bindCount{};
// Per context: bit 0..2 = t16..t18 currently bound to a light buffer.
std::unordered_map<ID3D11DeviceContext*, uint8_t> g_contextSlots;

// Draw statistics for the current summary window.
std::map<uint64_t, uint64_t> g_shadowDraws;     // packed viewport -> draws
std::atomic_uint64_t g_draws = 0, g_litDraws = 0, g_litDrawsDeferred = 0;
std::atomic_uint32_t g_createLogs = 0;
std::atomic_uint32_t g_burstRemaining = 0;
uint64_t g_frame = 0, g_windowStart = 0;
std::array<ComPtr<ID3D11Buffer>, 3> g_staging;

void Log(const std::string& text)
{
    if (g_log)
        g_log("[lights] " + text);
}

uint64_t PackViewport(const D3D11_VIEWPORT& v)
{
    const auto c = [](float f) { return static_cast<uint64_t>(std::clamp(f, 0.0f, 65535.0f)) & 0xFFFF; };
    return (c(v.TopLeftX) << 48) | (c(v.TopLeftY) << 32) | (c(v.Width) << 16) | c(v.Height);
}

std::string Hex(uint32_t v)
{
    std::ostringstream t;
    t << "0x" << std::hex << v;
    return t.str();
}

bool IsLightBuffer(const D3D11_BUFFER_DESC& d)
{
    return (d.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) &&
        (d.StructureByteStride == kLightStride || d.StructureByteStride == 4);
}

HRESULT STDMETHODCALLTYPE CreateBufferHook(ID3D11Device* device, const D3D11_BUFFER_DESC* desc,
    const D3D11_SUBRESOURCE_DATA* initial, ID3D11Buffer** buffer)
{
    const HRESULT hr = g_createBuffer(device, desc, initial, buffer);
    ft::Count(ft::Ev::BufCreate);
    if (SUCCEEDED(hr) && buffer && *buffer)
        foliage::OnCreateBuffer(desc, initial, *buffer); // [Foliage] vertex buffer identities (we own this hook)
    if (!desc || !(desc->MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED))
        return hr;
    if (SUCCEEDED(hr) && buffer && *buffer && IsLightBuffer(*desc))
    {
        std::lock_guard lock(g_mutex);
        g_buffers[*buffer].desc = *desc;
    }
    if (g_createLogs.fetch_add(1) < g_logLimit)
    {
        std::ostringstream t;
        t << "structured buffer created: " << desc->ByteWidth << " bytes, stride " << desc->StructureByteStride
          << " (" << (desc->StructureByteStride ? desc->ByteWidth / desc->StructureByteStride : 0) << " elements)"
          << ", usage " << desc->Usage << ", bind " << Hex(desc->BindFlags) << ", cpu " << Hex(desc->CPUAccessFlags)
          << ", misc " << Hex(desc->MiscFlags) << (initial ? ", initial data" : "")
          << ((desc->BindFlags & D3D11_BIND_UNORDERED_ACCESS) ? " [UAV: GPU-written]" : "") << ", hr " << Hex(hr);
        Log(t.str());
    }
    return hr;
}

void TrackShaderResources(ID3D11DeviceContext* context, UINT start, UINT count,
    ID3D11ShaderResourceView* const* views)
{
    if (!g_enabled || start > kSlotParams || start + count <= kSlotClusters)
        return;
    std::array<ComPtr<ID3D11Buffer>, 3> found;
    std::array<bool, 3> touched{};
    for (UINT slot = std::max(start, kSlotClusters); slot <= kSlotParams && slot < start + count; ++slot)
    {
        const UINT i = slot - kSlotClusters;
        touched[i] = true;
        ID3D11ShaderResourceView* view = views ? views[slot - start] : nullptr;
        if (!view)
            continue;
        ComPtr<ID3D11Resource> resource;
        view->GetResource(&resource);
        ComPtr<ID3D11Buffer> buffer;
        if (FAILED(resource.As(&buffer)))
            continue;
        D3D11_BUFFER_DESC d{};
        buffer->GetDesc(&d);
        const UINT want = slot == kSlotParams ? kLightStride : 4;
        if ((d.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) && d.StructureByteStride == want)
            found[i] = buffer;
    }
    std::lock_guard lock(g_mutex);
    uint8_t& bits = g_contextSlots[context];
    for (UINT i = 0; i < 3; ++i)
    {
        if (!touched[i])
            continue;
        if (found[i])
        {
            bits |= 1u << i;
            g_bound[i] = found[i];
            ++g_bindCount[i];
            if (!g_buffers.contains(found[i].Get()))
            {
                D3D11_BUFFER_DESC d{};
                found[i]->GetDesc(&d);
                g_buffers[found[i].Get()].desc = d;
            }
        }
        else
            bits &= ~(1u << i);
    }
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

bool ReadBack(UINT index, ComPtr<ID3D11Buffer> source, std::vector<uint8_t>& out)
{
    if (!source || !g_device || !g_immediate)
        return false;
    D3D11_BUFFER_DESC d{};
    source->GetDesc(&d);
    D3D11_BUFFER_DESC staged{};
    if (g_staging[index])
        g_staging[index]->GetDesc(&staged);
    if (!g_staging[index] || staged.ByteWidth != d.ByteWidth || staged.StructureByteStride != d.StructureByteStride)
    {
        g_staging[index].Reset();
        D3D11_BUFFER_DESC s = d;
        s.Usage = D3D11_USAGE_STAGING;
        s.BindFlags = 0;
        s.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        s.MiscFlags = d.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        if (FAILED(g_createBuffer(g_device.Get(), &s, nullptr, &g_staging[index])))
        {
            Log("could not create a staging buffer for slot t" + std::to_string(kSlotClusters + index));
            return false;
        }
    }
    g_immediate->CopyResource(g_staging[index].Get(), source.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(g_immediate->Map(g_staging[index].Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        return false;
    out.resize(d.ByteWidth);
    std::memcpy(out.data(), mapped.pData, d.ByteWidth);
    g_immediate->Unmap(g_staging[index].Get(), 0);
    return true;
}

void Snapshot(uint32_t burstIndex)
{
    std::array<ComPtr<ID3D11Buffer>, 3> bound;
    {
        std::lock_guard lock(g_mutex);
        bound = g_bound;
    }
    std::vector<uint8_t> clusters, ids, params;
    const bool ok = ReadBack(0, bound[0], clusters) && ReadBack(1, bound[1], ids) && ReadBack(2, bound[2], params);
    float camera[3]{};
    const bool haveCamera = g_camera && g_camera(camera);
    if (!ok)
    {
        if (burstIndex == 0)
            Log(std::string("snapshot failed: light buffers bound t16 ") + (bound[0] ? "yes" : "no") + ", t17 " +
                (bound[1] ? "yes" : "no") + ", t18 " + (bound[2] ? "yes" : "no"));
        return;
    }
    const auto* cw = reinterpret_cast<const uint32_t*>(clusters.data());
    const auto* iw = reinterpret_cast<const uint32_t*>(ids.data());
    const size_t clusterCount = clusters.size() / 4, idCount = ids.size() / 4;
    const size_t lightCount = params.size() / kLightStride;

    // Per light: clusters referencing it in list A / list B.
    std::vector<uint32_t> inA(lightCount), inB(lightCount);
    uint32_t maxA = 0, maxB = 0, nonEmpty = 0, badRefs = 0;
    for (size_t c = 0; c < clusterCount; ++c)
    {
        const uint32_t w = cw[c], a = w & 63, b = (w >> 6) & 63, offset = w >> 12;
        maxA = std::max(maxA, a);
        maxB = std::max(maxB, b);
        if (a || b)
            ++nonEmpty;
        for (uint32_t i = 0; i < std::max(a, b); ++i)
        {
            if (offset + i >= idCount) { ++badRefs; break; }
            const uint32_t e = iw[offset + i];
            if (i < a) { const uint32_t l = e & 511; if (l < lightCount) ++inA[l]; else ++badRefs; }
            if (i < b) { const uint32_t l = (e >> 9) & 511; if (l < lightCount) ++inB[l]; else ++badRefs; }
        }
    }

    const auto path = g_root / "dsr_lights_dump.csv";
    const bool fresh = !std::filesystem::exists(path);
    std::ofstream csv(path, std::ios::app);
    if (fresh)
        csv << "frame,burst,cam_x,cam_y,cam_z,light,clusters_A,clusters_B,"
               "pos_x,pos_y,pos_z,p0_w,col_r,col_g,col_b,radius,p32,p36,p40_hex,p44_hex\n";
    csv << std::setprecision(7);
    uint32_t listedA = 0, listedB = 0, nonZero = 0;
    for (size_t l = 0; l < lightCount; ++l)
    {
        const auto* f = reinterpret_cast<const float*>(params.data() + l * kLightStride);
        const auto* u = reinterpret_cast<const uint32_t*>(f);
        const bool any = std::any_of(u, u + 12, [](uint32_t v) { return v != 0; });
        nonZero += any;
        listedA += inA[l] != 0;
        listedB += inB[l] != 0;
        // Every light referenced by a cluster, plus unreferenced non-zero ones (off-screen or culled) on the
        // first frame of a burst so the full table is visible once.
        if (!inA[l] && !inB[l] && !(any && burstIndex == 0))
            continue;
        csv << g_frame << ',' << burstIndex << ',' << camera[0] << ',' << camera[1] << ',' << camera[2] << ','
            << l << ',' << inA[l] << ',' << inB[l];
        for (int i = 0; i < 10; ++i)
            csv << ',' << f[i];
        csv << ',' << Hex(u[10]) << ',' << Hex(u[11]) << '\n';
    }
    if (burstIndex == 0 || burstIndex + 1 == g_burstFrames)
    {
        std::ostringstream t;
        t << std::setprecision(6) << "snapshot frame " << g_frame << " (burst " << burstIndex << "): camera "
          << (haveCamera ? "" : "(unknown) ") << camera[0] << ' ' << camera[1] << ' ' << camera[2] << "; clusters "
          << clusterCount << " (" << nonEmpty << " non-empty, max A " << maxA << ", max B " << maxB << "), id entries "
          << idCount << ", light slots " << lightCount << " (" << nonZero << " non-zero, " << listedA << " in list A, "
          << listedB << " in list B), bad refs " << badRefs;
        Log(t.str());
    }
}

void Summary()
{
    const uint64_t frames = std::max<uint64_t>(1, g_frame - g_windowStart);
    std::ostringstream t;
    t << std::fixed << std::setprecision(1) << "summary over " << frames << " frames: draws/frame "
      << double(g_draws.exchange(0)) / frames << ", lit (t16-18 bound) " << double(g_litDraws.exchange(0)) / frames
      << " (deferred " << double(g_litDrawsDeferred.exchange(0)) / frames << ")";
    std::lock_guard lock(g_mutex);
    if (g_shadowDraws.empty())
        t << "; NO draws with a shadow DSV bound";
    for (const auto& [key, n] : g_shadowDraws)
        t << "; shadow vp " << ((key >> 48) & 0xFFFF) << ',' << ((key >> 32) & 0xFFFF) << ' ' << ((key >> 16) & 0xFFFF)
          << 'x' << (key & 0xFFFF) << ": " << double(n) / frames << "/frame";
    g_shadowDraws.clear();
    t << "; light-slot binds/frame t16 " << double(g_bindCount[0]) / frames << " t17 " << double(g_bindCount[1]) / frames
      << " t18 " << double(g_bindCount[2]) / frames;
    g_bindCount = {};
    for (auto& [resource, info] : g_buffers)
    {
        const uint32_t total = info.writes[0] + info.writes[1] + info.writes[2] + info.writes[3];
        const bool bound = std::any_of(g_bound.begin(), g_bound.end(),
            [&](const ComPtr<ID3D11Buffer>& b) { return b.Get() == resource; });
        if (!total && !bound)
            continue;
        t << "; buffer " << resource << " (" << info.desc.ByteWidth << " B, stride " << info.desc.StructureByteStride
          << ", usage " << info.desc.Usage << (bound ? ", BOUND" : "") << ") writes/frame discard "
          << double(info.writes[0]) / frames << " nooverwrite " << double(info.writes[1]) / frames << " other map "
          << double(info.writes[2]) / frames << " update " << double(info.writes[3]) / frames << " (imm "
          << info.writesImmediate << ", def " << info.writesDeferred << ")";
        info.writes = {};
        info.writesImmediate = info.writesDeferred = 0;
    }
    g_windowStart = g_frame;
    Log(t.str());
}

DWORD WINAPI HotkeyThread(void*)
{
    bool down = false;
    for (;;)
    {
        Sleep(25);
        DWORD process = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &process);
        const bool now = process == GetCurrentProcessId() && !menu::IsOpen() && (GetAsyncKeyState(VK_F5) & 0x8000) != 0;
        if (now && !down)
        {
            g_burstRemaining = g_burstFrames;
            Log("F5: capturing light buffers for " + std::to_string(g_burstFrames) + " frames");
        }
        down = now;
    }
}
}

void Configure(const std::filesystem::path& root, LogFn log, CameraFn camera)
{
    g_root = root;
    g_log = log;
    g_camera = camera;
    const auto ini = (root / "dsr_lights.ini").wstring();
    g_enabled = GetPrivateProfileIntW(L"Lights", L"Recon", 0, ini.c_str()) != 0;
    g_burstFrames = std::clamp<UINT>(GetPrivateProfileIntW(L"Lights", L"BurstFrames", 60, ini.c_str()), 1, 600);
    g_summaryEvery = GetPrivateProfileIntW(L"Lights", L"SummaryEvery", 600, ini.c_str());
    g_logLimit = GetPrivateProfileIntW(L"Lights", L"LogLimit", 48, ini.c_str());
    Log(std::string("configured: Recon ") + (g_enabled ? "1" : "0") + ", BurstFrames " + std::to_string(g_burstFrames) +
        ", SummaryEvery " + std::to_string(g_summaryEvery));
}

bool Enabled()
{
    return g_enabled;
}

bool HookDevice(ID3D11Device* device, ID3D11DeviceContext* immediate)
{
    if (!g_enabled || g_createBuffer)
        return g_enabled;
    const MH_STATUS initialized = MH_Initialize();
    if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED)
        return false;
    g_device = device;
    g_immediate = immediate;
    void** vtable = *reinterpret_cast<void***>(device);
    const bool ok = Hook(vtable[3], &CreateBufferHook, reinterpret_cast<void**>(&g_createBuffer), "CreateBuffer");
    if (ok)
        if (HANDLE thread = CreateThread(nullptr, 0, &HotkeyThread, nullptr, 0, nullptr))
            CloseHandle(thread);
    Log(ok ? "hooks installed; F5 captures the light buffers" : "hooks FAILED");
    return ok;
}

void OnPSShaderResources(ID3D11DeviceContext* context, UINT start, UINT count, ID3D11ShaderResourceView* const* views)
{
    TrackShaderResources(context, start, count, views);
}

void OnDraw(ID3D11DeviceContext* context)
{
    if (!g_enabled)
        return;
    g_draws.fetch_add(1, std::memory_order_relaxed);
    D3D11_VIEWPORT vp{};
    const bool shadowPass = shadow::ShadowBound(context, &vp);
    std::lock_guard lock(g_mutex);
    if (shadowPass)
        ++g_shadowDraws[PackViewport(vp)];
    const auto it = g_contextSlots.find(context);
    if (it != g_contextSlots.end() && (it->second & 4))
    {
        g_litDraws.fetch_add(1, std::memory_order_relaxed);
        if (context != g_immediate.Get())
            g_litDrawsDeferred.fetch_add(1, std::memory_order_relaxed);
    }
}

void OnWrite(ID3D11DeviceContext* context, ID3D11Resource* resource, int kind)
{
    if (!g_enabled || !resource || kind < 0 || kind > 3)
        return;
    std::lock_guard lock(g_mutex);
    const auto it = g_buffers.find(resource);
    if (it == g_buffers.end())
        return;
    ++it->second.writes[kind];
    if (context == g_immediate.Get())
        ++it->second.writesImmediate;
    else
        ++it->second.writesDeferred;
}

void OnPresent()
{
    if (!g_enabled)
        return;
    ++g_frame;
    const uint32_t remaining = g_burstRemaining.load();
    if (remaining)
    {
        Snapshot(g_burstFrames - remaining);
        g_burstRemaining = remaining - 1;
        if (remaining == 1)
            Log("capture done -> dsr_lights_dump.csv");
    }
    if ((g_summaryEvery && g_frame - g_windowStart >= g_summaryEvery) || g_frame == 300)
        Summary();
}
}
