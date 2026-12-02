// Skin SSS: PS b5 for the skin-patched Subsurf FLVER programs (include/skin.h).
#include "skin.h"

#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <sstream>
#include <unordered_set>

using Microsoft::WRL::ComPtr;

namespace skin
{
namespace
{
constexpr UINT kSlot = 5;
constexpr float kDMax = 0.06f; // bake.py: G = sqrt(d / 0.06 m)

struct Params
{
    bool enabled = true;
    float intensity = 1.0f, thickness = 1.0f, point = 1.0f, wrap = 0.3f, limit = 0.6f, ao = 1.0f, wetness = 1.6f;
    bool operator==(const Params&) const = default;
};

LogFn g_log = nullptr;
std::filesystem::path g_ini;
std::filesystem::file_time_type g_iniTime{};

std::mutex g_mutex; // everything below
Params g_params;
std::unordered_set<ID3D11PixelShader*> g_flagged; // declare cb5 (skin_patch.py)
std::unordered_set<ID3D11PixelShader*> g_blur;    // FRPG_Fil_SubsurfX/Y (vanilla screen-space SSS)
ComPtr<ID3D11Buffer> g_cb;
Params g_cbParams;
bool g_cbValid = false;
std::atomic<uint32_t> g_binds{ 0 }, g_failures{ 0 }, g_blurBinds{ 0 };

void Log(const std::string& s)
{
    if (g_log)
        g_log("[skin] " + s);
}

// Walks the SHEX declarations: true when one is dcl_constantbuffer at register `slot`.
bool DeclaresSlot(const uint8_t* b, size_t n, uint32_t slot)
{
    if (n < 32 || std::memcmp(b, "DXBC", 4) != 0)
        return false;
    uint32_t count = 0;
    std::memcpy(&count, b + 28, 4);
    for (uint32_t c = 0; c < count && 32 + 4 * (c + 1) <= n; ++c)
    {
        uint32_t off = 0;
        std::memcpy(&off, b + 32 + 4 * c, 4);
        if (off + 8 > n || (std::memcmp(b + off, "SHEX", 4) != 0 && std::memcmp(b + off, "SHDR", 4) != 0))
            continue;
        uint32_t size = 0;
        std::memcpy(&size, b + off + 4, 4);
        const uint8_t* t = b + off + 8;
        const size_t words = std::min<size_t>(size, n - off - 8) / 4;
        auto tok = [&](size_t i) { uint32_t v; std::memcpy(&v, t + 4 * i, 4); return v; };
        for (size_t i = 2; i < words;)
        {
            const uint32_t op = tok(i) & 0x7FF;
            uint32_t len = (tok(i) >> 24) & 0x7F;
            if (op == 0x35)
                len = i + 1 < words ? tok(i + 1) : 0;
            if (op == 0x59 && i + 2 < words && tok(i + 2) == slot)
                return true;
            const bool decl = (op >= 0x58 && op <= 0x6A) || (op >= 0x8F && op <= 0xA2) || op == 0x35;
            if (!decl || len == 0)
                return false;
            i += len;
        }
    }
    return false;
}

// FRPG_Fil_SubsurfX/Y: the only programs with the Jimenez separable-SSS kernel centre weight (0.560479, 0.669086,
// 0.784728) as an immediate.
bool IsSssBlur(const uint8_t* b, size_t n)
{
    const float w[3] = { 0.560479f, 0.669086f, 0.784728f };
    uint8_t pat[12];
    std::memcpy(pat, w, 12);
    for (size_t i = 0; i + 12 <= n; i += 4)
        if (std::memcmp(b + i, pat, 12) == 0)
            return true;
    return false;
}

float ReadFloat(const wchar_t* key, float def, float lo, float hi, bool exists)
{
    if (!exists)
        return def;
    wchar_t buf[64]{};
    GetPrivateProfileStringW(L"Skin", key, L"", buf, 64, g_ini.c_str());
    if (!buf[0])
        return def;
    const float v = static_cast<float>(_wtof(buf));
    return std::isfinite(v) ? std::clamp(v, lo, hi) : def;
}

void ReadIni(bool force)
{
    std::error_code ec;
    const bool exists = std::filesystem::exists(g_ini, ec);
    const auto t = exists ? std::filesystem::last_write_time(g_ini, ec) : std::filesystem::file_time_type{};
    if (!force && t == g_iniTime)
        return;
    g_iniTime = t;
    Params p;
    p.enabled = ReadFloat(L"Enabled", 1.0f, 0.0f, 1.0f, exists) >= 0.5f;
    p.intensity = ReadFloat(L"Intensity", 1.0f, 0.0f, 3.0f, exists);
    p.thickness = ReadFloat(L"Thickness", 1.0f, 0.25f, 4.0f, exists);
    p.point = ReadFloat(L"PointLights", 1.0f, 0.0f, 3.0f, exists);
    p.wrap = ReadFloat(L"Wrap", 0.3f, 0.0f, 1.0f, exists);
    p.limit = ReadFloat(L"Limit", 0.6f, 0.0f, 8.0f, exists);
    p.ao = ReadFloat(L"AO", 1.0f, 0.0f, 1.0f, exists);
    p.wetness = ReadFloat(L"Wetness", 0.76f, 0.5f, 4.0f, exists);
    std::lock_guard lock(g_mutex);
    if (force || !(p == g_params))
    {
        g_params = p;
        std::ostringstream s;
        s << "configured: Enabled " << p.enabled << ", Intensity " << p.intensity << ", Thickness " << p.thickness
          << ", PointLights " << p.point << ", Wrap " << p.wrap << ", Limit " << p.limit << ", AO " << p.ao << ", Wetness " << p.wetness;
        Log(s.str());
    }
}

// b5 for the current parameters (recreated on change; caller holds g_mutex). nullptr on failure.
ID3D11Buffer* Buffer(ID3D11DeviceContext* context)
{
    if (g_cb && g_cbValid && g_cbParams == g_params)
        return g_cb.Get();
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!device)
        return nullptr;
    const Params& p = g_params;
    const float v[8] = {
        p.enabled ? p.intensity - 1.0f : -1.0f,
        p.enabled ? std::sqrt(kDMax) * p.thickness - 1.0f : 0.0f,
        p.enabled && p.limit > 0.0f ? 1.0f / p.limit : 0.0f,
        p.ao,
        p.enabled ? p.point : 0.0f,
        p.wrap,
        1.0f / p.wetness - 1.0f, // skin roughness / Wetness (independent of Enabled)
        0.0f,
    };
    D3D11_BUFFER_DESC desc{ sizeof(v), D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
    D3D11_SUBRESOURCE_DATA init{ v, 0, 0 };
    ComPtr<ID3D11Buffer> cb;
    if (FAILED(device->CreateBuffer(&desc, &init, &cb)))
        return nullptr;
    g_cb = cb; // a context that still has the old buffer bound keeps its own reference
    g_cbParams = g_params;
    g_cbValid = true;
    return g_cb.Get();
}
} // namespace

void Configure(const std::filesystem::path& root, LogFn log)
{
    g_log = log;
    g_ini = root / "dsr_lights.ini";
    ReadIni(true);
}

void OnCreatePixelShader(ID3D11PixelShader* shader, const void* bytecode, size_t length)
{
    if (!shader || !bytecode)
        return;
    const auto* b = static_cast<const uint8_t*>(bytecode);
    const bool flag = DeclaresSlot(b, length, kSlot);
    const bool blur = !flag && IsSssBlur(b, length);
    std::lock_guard lock(g_mutex);
    if (flag)
        g_flagged.insert(shader);
    else
        g_flagged.erase(shader); // address reused by a new, unpatched shader
    if (blur)
        g_blur.insert(shader);
    else
        g_blur.erase(shader);
}

void OnPSSetShader(ID3D11DeviceContext* context, ID3D11PixelShader* shader)
{
    if (!context || !shader)
        return;
    ID3D11Buffer* cb = nullptr;
    {
        std::lock_guard lock(g_mutex);
        if (g_flagged.find(shader) == g_flagged.end())
        {
            if (g_blur.find(shader) != g_blur.end())
                g_blurBinds.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        cb = Buffer(context);
        if (cb)
            cb->AddRef();
    }
    if (!cb)
    {
        g_failures.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    context->PSSetConstantBuffers(kSlot, 1, &cb);
    cb->Release();
    g_binds.fetch_add(1, std::memory_order_relaxed);
}

void OnPresent()
{
    static uint64_t frame = 0;
    ++frame;
    if (frame % 30 == 0)
        ReadIni(false);
    if (frame % 600 == 0)
    {
        size_t flagged = 0, blur = 0;
        bool enabled = false;
        {
            std::lock_guard lock(g_mutex);
            flagged = g_flagged.size();
            blur = g_blur.size();
            enabled = g_params.enabled;
        }
        std::ostringstream s;
        s << "last 600 presents: " << g_binds.exchange(0) << " b5 binds, " << g_failures.exchange(0)
          << " buffer failures, " << g_blurBinds.exchange(0) << " screen-space SSS blur binds; " << flagged
          << " skin-patched pixel shaders, " << blur << " SSS blur shaders loaded; Enabled " << enabled;
        Log(s.str());
    }
}
} // namespace skin
