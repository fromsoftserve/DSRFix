// Scene wetness: PS b6 for the wet-patched FLVER programs (include/wet.h).
#include "wet.h"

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

namespace wet
{
namespace
{
constexpr UINT kSlot = 6;

struct Params
{
    bool enabled = true, puddles = true, debug = false;
    float amount = 0.0f, darkening = 1.0f, gloss = 1.0f, wetRough = 0.12f, puddleAmount = 1.0f, puddleStart = 0.5f,
          puddleSlope = 0.9f, puddleBreakup = 0.5f, puddleRough = 0.03f, puddleFlatten = 1.0f, dryRough = 1.0f,
          dust = 0.5f;
    bool operator==(const Params&) const = default;
};

LogFn g_log = nullptr;
std::filesystem::path g_ini;
std::filesystem::file_time_type g_iniTime{};

std::mutex g_mutex; // everything below
Params g_params;
std::unordered_set<ID3D11PixelShader*> g_flagged; // declare cb6 (wet_patch.py)
ComPtr<ID3D11Buffer> g_cb;
Params g_cbParams;
bool g_cbValid = false;
std::atomic<uint32_t> g_binds{ 0 }, g_failures{ 0 };

void Log(const std::string& s)
{
    if (g_log)
        g_log("[wet] " + s);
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

float ReadFloat(const wchar_t* key, float def, float lo, float hi, bool exists)
{
    if (!exists)
        return def;
    wchar_t buf[64]{};
    GetPrivateProfileStringW(L"Wetness", key, L"", buf, 64, g_ini.c_str());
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
    p.amount = ReadFloat(L"Amount", 0.0f, -1.0f, 1.0f, exists);
    p.darkening = ReadFloat(L"Darkening", 1.0f, 0.0f, 2.0f, exists);
    p.gloss = ReadFloat(L"Gloss", 1.0f, 0.0f, 2.0f, exists);
    p.wetRough = ReadFloat(L"WetRoughness", 0.12f, 0.02f, 0.6f, exists);
    p.puddles = ReadFloat(L"Puddles", 1.0f, 0.0f, 1.0f, exists) >= 0.5f;
    p.puddleAmount = ReadFloat(L"PuddleAmount", 1.0f, 0.0f, 2.0f, exists);
    p.puddleStart = ReadFloat(L"PuddleStart", 0.5f, 0.0f, 0.95f, exists);
    p.puddleSlope = ReadFloat(L"PuddleSlope", 0.9f, 0.5f, 0.99f, exists);
    p.puddleBreakup = ReadFloat(L"PuddleBreakup", 0.5f, 0.0f, 1.0f, exists);
    p.puddleRough = ReadFloat(L"PuddleRoughness", 0.03f, 0.02f, 0.3f, exists);
    p.puddleFlatten = ReadFloat(L"PuddleFlatten", 1.0f, 0.0f, 1.0f, exists);
    p.dryRough = ReadFloat(L"DryRoughness", 1.0f, 0.0f, 1.0f, exists);
    p.dust = ReadFloat(L"Dust", 0.5f, 0.0f, 1.0f, exists);
    p.debug = ReadFloat(L"Debug", 0.0f, 0.0f, 1.0f, exists) >= 0.5f;
    std::lock_guard lock(g_mutex);
    if (force || !(p == g_params))
    {
        g_params = p;
        std::ostringstream s;
        s << "configured: Enabled " << p.enabled << ", Amount " << p.amount << ", Darkening " << p.darkening
          << ", Gloss " << p.gloss << ", WetRoughness " << p.wetRough << ", Puddles " << p.puddles << " (amount "
          << p.puddleAmount << ", start " << p.puddleStart << ", slope " << p.puddleSlope << ", breakup "
          << p.puddleBreakup << ", roughness " << p.puddleRough << ", flatten " << p.puddleFlatten << "), DryRoughness " << p.dryRough << ", Dust "
          << p.dust << ", Debug " << p.debug;
        Log(s.str());
    }
}

// b6 for the current parameters (recreated on change; caller holds g_mutex). nullptr on failure.
ID3D11Buffer* Buffer(ID3D11DeviceContext* context)
{
    if (g_cb && g_cbValid && g_cbParams == g_params)
        return g_cb.Get();
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!device)
        return nullptr;
    const Params& p = g_params;
    const float wetA = std::max(p.amount, 0.0f), dryA = std::max(-p.amount, 0.0f);
    const bool active = p.enabled && (p.amount != 0.0f || p.debug);
    const float thr = p.puddleSlope, inv = 1.0f / (1.0f - thr);
    const float ramp = std::clamp((wetA - p.puddleStart) / (1.0f - p.puddleStart), 0.0f, 1.0f);
    const float v[16] = {
        active ? 1.0f : 0.0f,
        std::clamp(wetA * p.gloss, 0.0f, 1.0f),
        p.wetRough,
        -std::min(0.6f * wetA * p.darkening, 0.95f),
        p.puddles ? p.puddleAmount * ramp : 0.0f,
        -thr * inv,
        inv,
        -4.0f * p.puddleBreakup,
        dryA * p.dryRough * 0.6f,
        dryA * p.dust * 0.35f,
        -0.35f,
        p.puddleRough,
        p.debug ? 1.0f : 0.0f,
        p.puddleFlatten, // level water: lerp the final world normal to +Y by puddle * this
        0.0f,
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
    const bool flag = DeclaresSlot(static_cast<const uint8_t*>(bytecode), length, kSlot);
    std::lock_guard lock(g_mutex);
    if (flag)
        g_flagged.insert(shader);
    else
        g_flagged.erase(shader); // address reused by a new, unpatched shader
}

void OnPSSetShader(ID3D11DeviceContext* context, ID3D11PixelShader* shader)
{
    if (!context || !shader)
        return;
    ID3D11Buffer* cb = nullptr;
    {
        std::lock_guard lock(g_mutex);
        if (g_flagged.find(shader) == g_flagged.end())
            return;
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
        size_t flagged = 0;
        float amount = 0.0f;
        {
            std::lock_guard lock(g_mutex);
            flagged = g_flagged.size();
            amount = g_params.enabled ? g_params.amount : 0.0f;
        }
        std::ostringstream s;
        s << "last 600 presents: " << g_binds.exchange(0) << " b6 binds, " << g_failures.exchange(0)
          << " buffer failures; " << flagged << " wet-patched pixel shaders loaded; Amount " << amount;
        Log(s.str());
    }
}
} // namespace wet
