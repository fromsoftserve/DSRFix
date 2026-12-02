// Metal gloss: PS b4 for the gloss-patched FLVER programs (include/gloss.h).
#include "gloss.h"

#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <sstream>
#include <unordered_set>

using Microsoft::WRL::ComPtr;

namespace gloss
{
namespace
{
constexpr UINT kSlot = 4;
constexpr float kMin = 0.25f, kMax = 4.0f;

LogFn g_log = nullptr;
std::filesystem::path g_ini;
std::filesystem::file_time_type g_iniTime{};
std::atomic<float> g_gloss{ 1.0f };
std::atomic<float> g_diffuse{ 1.0f }; // metal diffuse strength P (cb4.y)
std::atomic<float> g_ptde{ 0.0f };    // PTDE spec power m (cb4.z; 0 = off): metal F0 = (m * PTDE spec grey)^p (ptde_specmode_patch.py)
std::atomic<float> g_ptdeGamma{ 2.2f }; // response exponent p (cb4.w)

std::mutex g_mutex; // g_flagged, g_cb, g_cbGloss
std::unordered_set<ID3D11PixelShader*> g_flagged;
ComPtr<ID3D11Buffer> g_cb;
float g_cbGloss = -1.0f, g_cbDiffuse = -1.0f, g_cbPtde = -1.0f, g_cbPtdeGamma = -1.0f;
std::atomic<uint32_t> g_binds{ 0 }, g_failures{ 0 };

void Log(const std::string& s)
{
    if (g_log)
        g_log("[gloss] " + s);
}

// true when the SM4/5 bytecode declares a constant buffer at register kSlot (dcl_constantbuffer cbN[..])
bool DeclaresSlot(const uint8_t* b, size_t n)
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
            if (op == 0x35) // customdata: length in the next token
                len = i + 1 < words ? tok(i + 1) : 0;
            if (op == 0x59 && i + 2 < words && tok(i + 2) == kSlot)
                return true;
            const bool decl = (op >= 0x58 && op <= 0x6A) || (op >= 0x8F && op <= 0xA2) || op == 0x35;
            if (!decl || len == 0)
                return false; // declarations come first
            i += len;
        }
    }
    return false;
}

void ReadIni(bool force)
{
    std::error_code ec;
    const bool exists = std::filesystem::exists(g_ini, ec);
    const auto t = exists ? std::filesystem::last_write_time(g_ini, ec) : std::filesystem::file_time_type{};
    if (!force && t == g_iniTime)
        return;
    g_iniTime = t;
    wchar_t buf[64]{};
    if (exists)
        GetPrivateProfileStringW(L"Gloss", L"MetalGloss", L"0.5", buf, 64, g_ini.c_str());
    float v = exists ? static_cast<float>(_wtof(buf)) : 1.0f;
    if (!(v > 0.0f))
        v = 1.0f;
    v = std::clamp(v, kMin, kMax);
    float p = 1.0f;
    if (exists)
    {
        GetPrivateProfileStringW(L"Gloss", L"MetalDiffuse", L"0.5", buf, 64, g_ini.c_str());
        p = static_cast<float>(_wtof(buf));
        if (!(p >= 0.0f)) // NaN
            p = 1.0f;
        p = std::clamp(p, 0.0f, 1.0f);
    }
    float c = 0.0f;
    if (exists)
    {
        GetPrivateProfileStringW(L"Gloss", L"PtdeSpec", L"2.16", buf, 64, g_ini.c_str());
        c = static_cast<float>(_wtof(buf));
        if (!(c >= 0.0f))
            c = 0.0f;
        c = std::clamp(c, 0.0f, 8.0f);
    }
    float pg = 2.2f;
    if (exists)
    {
        GetPrivateProfileStringW(L"Gloss", L"PtdeGamma", L"2.2", buf, 64, g_ini.c_str());
        pg = static_cast<float>(_wtof(buf));
        if (!(pg > 0.0f))
            pg = 2.2f;
        pg = std::clamp(pg, 0.5f, 4.0f);
    }
    if (force || v != g_gloss.load() || p != g_diffuse.load() || c != g_ptde.load() || pg != g_ptdeGamma.load())
    {
        g_gloss.store(v);
        g_diffuse.store(p);
        g_ptde.store(c);
        g_ptdeGamma.store(pg);
        std::ostringstream s;
        s << "configured: MetalGloss " << v << " (metal roughness x" << 1.0f / v << "), MetalDiffuse " << p
          << ", PtdeSpec " << c << " PtdeGamma " << pg << (c > 0.0f ? " (metal F0 = (PtdeSpec * PTDE spec map)^PtdeGamma)" : " (off)");
        Log(s.str());
    }
}

// The b4 buffer for the current setting (recreated on change; caller holds g_mutex). nullptr on failure.
ID3D11Buffer* Buffer(ID3D11DeviceContext* context)
{
    const float gloss = g_gloss.load(std::memory_order_relaxed), diffuse = g_diffuse.load(std::memory_order_relaxed);
    const float ptde = g_ptde.load(std::memory_order_relaxed), ptdeGamma = g_ptdeGamma.load(std::memory_order_relaxed);
    if (g_cb && g_cbGloss == gloss && g_cbDiffuse == diffuse && g_cbPtde == ptde && g_cbPtdeGamma == ptdeGamma)
        return g_cb.Get();
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!device)
        return nullptr;
    const float v[4] = { 1.0f / gloss - 1.0f, diffuse, ptde, ptdeGamma };
    D3D11_BUFFER_DESC desc{ 16, D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
    D3D11_SUBRESOURCE_DATA init{ v, 0, 0 };
    ComPtr<ID3D11Buffer> cb;
    if (FAILED(device->CreateBuffer(&desc, &init, &cb)))
        return nullptr;
    g_cb = cb; // a context that still has the old buffer bound keeps its own reference
    g_cbGloss = gloss;
    g_cbDiffuse = diffuse;
    g_cbPtde = ptde;
    g_cbPtdeGamma = ptdeGamma;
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
    const bool flag = DeclaresSlot(static_cast<const uint8_t*>(bytecode), length);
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
        {
            std::lock_guard lock(g_mutex);
            flagged = g_flagged.size();
        }
        std::ostringstream s;
        s << "last 600 presents: " << g_binds.exchange(0) << " b4 binds, " << g_failures.exchange(0)
          << " buffer failures; " << flagged << " gloss-patched pixel shaders loaded; MetalGloss " << g_gloss.load()
          << ", MetalDiffuse " << g_diffuse.load() << ", PtdeSpec " << g_ptde.load() << ", PtdeGamma " << g_ptdeGamma.load();
        Log(s.str());
    }
}
} // namespace gloss
