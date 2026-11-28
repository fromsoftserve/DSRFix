// PCSS soft sun shadows: cb11 for the patched cascaded lit shaders (include/pcss.h, docs/pcss.md).
#include "pcss.h"

#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cwchar>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include "ini_stamp.h"

using Microsoft::WRL::ComPtr;

namespace pcss
{
namespace
{
constexpr uint32_t kFrames = 16;      // noise frames: one immutable cb each, picked by present count
constexpr uint32_t kReloadEvery = 120; // presents
constexpr uint32_t kLogEvery = 1800;   // presents

LogFn g_log = nullptr;
std::filesystem::path g_ini;
std::mutex g_mutex;
Settings g_set;
bool g_logBinds = false; // dsr_rc.ini [Shadows] LogBinds: periodic cb11 bind-count line (diagnostic)
bool g_dirty = true; // buffers must be rebuilt for g_set
bool g_failed = false;
std::array<ComPtr<ID3D11Buffer>, kFrames> g_cbs;
std::unordered_map<ID3D11DeviceContext*, bool> g_bound;
std::atomic<uint32_t> g_frame{0};
std::atomic<uint64_t> g_binds{0};

void Log(const std::string& s)
{
    if (g_log)
        g_log("[pcss] " + s);
}

float ReadFloat(const wchar_t* key, float fallback)
{
    wchar_t buffer[64] = {};
    GetPrivateProfileStringW(L"Shadows", key, L"", buffer, 64, g_ini.wstring().c_str());
    if (!buffer[0])
        return fallback;
    wchar_t* end = nullptr;
    const float v = std::wcstof(buffer, &end);
    return end != buffer && std::isfinite(v) ? v : fallback;
}

int ReadInt(const wchar_t* key, int fallback)
{
    return static_cast<int>(GetPrivateProfileIntW(L"Shadows", key, fallback, g_ini.wstring().c_str()));
}

Settings ReadSettings()
{
    Settings s;
    s.enabled = ReadInt(L"PCSS", 0) != 0;
    s.lightAngle = std::clamp(ReadFloat(L"LightAngle", s.lightAngle), 0.0f, 20.0f);
    s.blockerSamples = std::clamp(ReadInt(L"BlockerSamples", s.blockerSamples), 1, static_cast<int>(kMaxSamples));
    s.pcfSamples = std::clamp(ReadInt(L"PcfSamples", s.pcfSamples), 1, static_cast<int>(kMaxSamples));
    s.minRadius = std::clamp(ReadFloat(L"MinRadius", s.minRadius), 0.0f, 64.0f);
    s.maxRadius = std::clamp(ReadFloat(L"MaxRadius", s.maxRadius), s.minRadius, 128.0f);
    s.maxPenumbra = std::clamp(ReadFloat(L"MaxPenumbra", s.maxPenumbra), 0.0f, 10.0f);
    s.bias = std::clamp(ReadFloat(L"Bias", s.bias), 0.0f, 2.0f);
    s.slopeBias = std::clamp(ReadFloat(L"SlopeBias", s.slopeBias), 0.0f, 20.0f);
    s.jitter = ReadInt(L"Jitter", 1) != 0;
    s.debug = std::clamp(ReadInt(L"Debug", 0), 0, 2);
    return s;
}

std::string SettingsText(const Settings& s)
{
    std::ostringstream t;
    t << "PCSS " << s.enabled << ", LightAngle " << s.lightAngle << " deg, BlockerSamples " << s.blockerSamples
      << ", PcfSamples " << s.pcfSamples << ", MinRadius " << s.minRadius << " / MaxRadius " << s.maxRadius
      << " texels, MaxPenumbra " << s.maxPenumbra << " m, Bias " << s.bias << " m, SlopeBias " << s.slopeBias
      << ", Jitter " << s.jitter << ", Debug " << s.debug;
    return t.str();
}

bool RebuildLocked(ID3D11Device* device)
{
    for (uint32_t f = 0; f < kFrames; ++f)
    {
        Constants k{};
        BuildConstants(g_set, f, k);
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = sizeof(Constants);
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SUBRESOURCE_DATA init{ &k, 0, 0 };
        ComPtr<ID3D11Buffer> cb;
        if (FAILED(device->CreateBuffer(&desc, &init, &cb)))
            return false;
        g_cbs[f] = cb; // bound copies keep their own reference
    }
    return true;
}
} // namespace

void BuildConstants(const Settings& s, uint32_t frame, Constants& k)
{
    k = {};
    k.c0[0] = kMagic;
    k.c0[1] = static_cast<float>(s.blockerSamples);
    k.c0[2] = static_cast<float>(s.pcfSamples);
    k.c0[3] = s.jitter ? static_cast<float>(frame % kFrames) : 0.0f;
    k.c1[0] = std::tan(0.5f * s.lightAngle * 3.14159265f / 180.0f);
    k.c1[1] = s.minRadius;
    k.c1[2] = s.maxRadius;
    k.c1[3] = s.maxPenumbra;
    k.c2[0] = s.bias;
    k.c2[1] = s.slopeBias;
    k.c2[2] = static_cast<float>(s.debug);
    // Vogel (golden-angle) disks: even area coverage for any count. The PCF set is turned by half a step so the two
    // sets do not share directions.
    const float golden = 2.39996323f;
    for (int i = 0; i < s.blockerSamples; ++i)
    {
        const float r = std::sqrt((i + 0.5f) / s.blockerSamples), a = i * golden;
        k.disk[i][0] = r * std::cos(a);
        k.disk[i][1] = r * std::sin(a);
    }
    for (int i = 0; i < s.pcfSamples; ++i)
    {
        const float r = std::sqrt((i + 0.5f) / s.pcfSamples), a = i * golden + 0.5f * golden;
        k.disk[i][2] = r * std::cos(a);
        k.disk[i][3] = r * std::sin(a);
    }
}

void Configure(const std::filesystem::path& root, LogFn log)
{
    g_log = log;
    g_ini = root / "dsr_rc.ini";
    std::lock_guard lock(g_mutex);
    g_set = ReadSettings();
    g_logBinds = ReadInt(L"LogBinds", 0) != 0;
    g_dirty = true;
    Log("settings: " + SettingsText(g_set) + " (needs a --pcss shader bundle)");
}

void OnPresent()
{
    const uint32_t frame = g_frame.fetch_add(1) + 1;
    static IniStamp stamp; // present thread only
    if (frame % kReloadEvery == 0 && stamp.Changed(g_ini))
    {
        const Settings fresh = ReadSettings();
        std::lock_guard lock(g_mutex);
        if (SettingsText(fresh) != SettingsText(g_set))
        {
            Log("settings reloaded: " + SettingsText(fresh));
            g_set = fresh;
            g_dirty = true;
            g_failed = false;
        }
    }
    if (g_logBinds && frame % kLogEvery == 0)
    {
        bool enabled;
        {
            std::lock_guard lock(g_mutex);
            enabled = g_set.enabled;
        }
        if (enabled)
            Log("frame " + std::to_string(frame) + ": cb11 bound for the main pass " + std::to_string(g_binds.exchange(0)) +
                " times in the last " + std::to_string(kLogEvery) + " presents");
    }
}

void OnSceneTargets(ID3D11DeviceContext* context, bool mainPass)
{
    if (!context)
        return;
    std::lock_guard lock(g_mutex);
    const bool want = mainPass && g_set.enabled && !g_failed;
    auto it = g_bound.find(context);
    const bool was = it != g_bound.end() && it->second;
    if (!want)
    {
        if (was)
        {
            ID3D11Buffer* none = nullptr;
            context->PSSetConstantBuffers(kCbSlot, 1, &none);
            it->second = false;
        }
        return;
    }
    if (g_dirty)
    {
        ComPtr<ID3D11Device> device;
        context->GetDevice(&device);
        if (!device || !RebuildLocked(device.Get()))
        {
            g_failed = true;
            Log("could not create the cb11 buffers: PCSS off until the next settings change");
            return;
        }
        g_dirty = false;
    }
    ID3D11Buffer* cb = g_cbs[g_frame.load() % kFrames].Get();
    context->PSSetConstantBuffers(kCbSlot, 1, &cb);
    g_bound[context] = true;
    g_binds.fetch_add(1);
}
} // namespace pcss
