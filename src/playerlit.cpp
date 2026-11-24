// Player light boost: binds PS b3 around the player's draws (include/playerlit.h).
#include "playerlit.h"
#include "map_detect.h"

namespace rcv { bool IsSkinnedDraw(ID3D11DeviceContext* context); } // src/rc_voxel.cpp

#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <sstream>

using Microsoft::WRL::ComPtr;

namespace playerlit
{
namespace
{
constexpr UINT kSlot = 3;
constexpr UINT kFlverVsCbBytes = 2288;  // FLVER VS $Globals (Phn / Gst): gVC_LocalWorldMtxArray[38] at byte 448
constexpr size_t kBone0Bytes = 448 + 48; // up to and including bone matrix 0 (row_major float3x4, translation in .w)

LogFn g_log = nullptr;
SnapshotFn g_snapshot = nullptr;
CameraFn g_camera = nullptr;
std::filesystem::path g_ini;
std::filesystem::file_time_type g_iniTime{};

std::atomic_bool g_enabled{ true };
std::atomic<float> g_boost{ 1.25f }, g_saturation{ 0.8f }, g_radius{ 1.2f };
std::atomic_bool g_debug{ false };

// Per frame (present thread): player and camera position, valid flag.
std::atomic<float> g_player[3]{}, g_cam[3]{};
std::atomic_bool g_haveFrame{ false };
// Frame of gVC_LocalWorldMtxArray: 2 = camera-relative (default: gVC_WorldViewClipMtx takes camera-relative world,
// docs/rc-tracer.md), 1 = absolute. dsr_lights.ini [PlayerLit] Frame.
std::atomic_int g_frameMode{ 2 };

std::atomic_uint64_t g_flagged{ 0 }, g_flaggedSkinned{ 0 }, g_candidates{ 0 }, g_matchAbs{ 0 }, g_matchRel{ 0 }, g_noSnapshot{ 0 };
std::atomic<float> g_nearestMiss{ 1e9f };

std::mutex g_cbMutex;
ComPtr<ID3D11Buffer> g_cb;
float g_cbValues[4]{ -1, -1, -1, -1 };

void Log(const std::string& s)
{
    if (g_log)
        g_log("[playerlit] " + s);
}

float ReadFloat(const wchar_t* key, float def, float lo, float hi)
{
    wchar_t buf[64]{};
    GetPrivateProfileStringW(L"PlayerLit", key, L"", buf, 64, g_ini.c_str());
    if (!buf[0])
        return def;
    const double v = std::wcstod(buf, nullptr);
    return std::isfinite(v) ? static_cast<float>(std::clamp(v, double(lo), double(hi))) : def;
}

void ReadIni(bool force)
{
    std::error_code ec;
    const bool exists = std::filesystem::exists(g_ini, ec);
    const auto t = exists ? std::filesystem::last_write_time(g_ini, ec) : std::filesystem::file_time_type{};
    if (!force && t == g_iniTime)
        return;
    g_iniTime = t;
    const bool enabled = !exists || GetPrivateProfileIntW(L"PlayerLit", L"Enabled", 1, g_ini.c_str()) != 0;
    g_enabled = enabled;
    g_boost = exists ? ReadFloat(L"Boost", 1.25f, 0.0f, 4.0f) : 1.25f;
    g_saturation = exists ? ReadFloat(L"Saturation", 0.8f, 0.0f, 2.0f) : 0.8f;
    g_radius = exists ? ReadFloat(L"Radius", 1.2f, 0.1f, 5.0f) : 1.2f;
    g_debug = exists && GetPrivateProfileIntW(L"PlayerLit", L"Debug", 0, g_ini.c_str()) != 0;
    g_frameMode = exists && GetPrivateProfileIntW(L"PlayerLit", L"Frame", 2, g_ini.c_str()) == 1 ? 1 : 2;
    std::ostringstream s;
    s << "configured: Enabled " << enabled << ", Boost " << g_boost.load() << ", Saturation " << g_saturation.load()
      << ", Radius " << g_radius.load() << " m, Debug " << g_debug.load() << ", Frame "
      << (g_frameMode.load() == 1 ? "absolute" : "camera-relative")
      << (exists ? "" : " (dsr_lights.ini absent: defaults)");
    Log(s.str());
}

// The b3 buffer for the current settings (recreated when they change). nullptr on failure.
ID3D11Buffer* Buffer(ID3D11DeviceContext* context)
{
    const bool dbg = g_debug.load(std::memory_order_relaxed);
    const float v[4] = { 1.0f, dbg ? 3.0f : g_boost.load(std::memory_order_relaxed),
                         dbg ? 0.0f : g_saturation.load(std::memory_order_relaxed), 0.0f };
    std::lock_guard lock(g_cbMutex);
    if (g_cb && std::equal(v, v + 4, g_cbValues))
        return g_cb.Get();
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!device)
        return nullptr;
    D3D11_BUFFER_DESC desc{ 16, D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
    D3D11_SUBRESOURCE_DATA init{ v, 0, 0 };
    ComPtr<ID3D11Buffer> cb;
    if (FAILED(device->CreateBuffer(&desc, &init, &cb)))
        return nullptr;
    g_cb = cb; // the previous buffer stays alive while a context still has it bound (D3D holds a reference)
    std::copy(v, v + 4, g_cbValues);
    return g_cb.Get();
}

bool IsPlayerDraw(ID3D11DeviceContext* context)
{
    if (!g_haveFrame.load(std::memory_order_relaxed) || !g_snapshot)
        return false;
    ComPtr<ID3D11Buffer> vsCb;
    context->VSGetConstantBuffers(0, 1, &vsCb);
    if (!vsCb)
        return false;
    D3D11_BUFFER_DESC desc{};
    vsCb->GetDesc(&desc);
    if (desc.ByteWidth < kFlverVsCbBytes)
        return false;
    ComPtr<ID3D11PixelShader> ps;
    context->PSGetShader(&ps, nullptr, nullptr);
    if (!ps)
        return false; // depth / shadow passes: nothing reads b3
    g_candidates.fetch_add(1, std::memory_order_relaxed);
    float cb[kBone0Bytes / 4];
    if (!g_snapshot(vsCb.Get(), cb, kBone0Bytes))
    {
        g_noSnapshot.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    const float t[3] = { cb[28 * 4 + 3], cb[29 * 4 + 3], cb[30 * 4 + 3] };
    float player[3], cam[3];
    for (int i = 0; i < 3; ++i)
    {
        player[i] = g_player[i].load(std::memory_order_relaxed);
        cam[i] = g_cam[i].load(std::memory_order_relaxed);
    }
    const int m = Classify(t, player, cam, g_radius.load(std::memory_order_relaxed));
    if (m & 1)
        g_matchAbs.fetch_add(1, std::memory_order_relaxed);
    if (m & 2)
        g_matchRel.fetch_add(1, std::memory_order_relaxed);
    if (!m)
    {
        const bool rel = g_frameMode.load(std::memory_order_relaxed) == 2;
        const float dx = t[0] + (rel ? cam[0] : 0.0f) - player[0], dz = t[2] + (rel ? cam[2] : 0.0f) - player[2];
        const float d = std::sqrt(dx * dx + dz * dz);
        float cur = g_nearestMiss.load(std::memory_order_relaxed);
        while (d < cur && !g_nearestMiss.compare_exchange_weak(cur, d, std::memory_order_relaxed)) {}
        return false;
    }
    return (m & g_frameMode.load(std::memory_order_relaxed)) != 0;
}
} // namespace

int Classify(const float t[3], const float player[3], const float camera[3], float radius)
{
    auto isNear = [&](float x, float y, float z) {
        const float dx = x - player[0], dy = y - player[1], dz = z - player[2];
        return dx * dx + dz * dz <= radius * radius && dy >= -1.0f && dy <= 2.5f;
    };
    int m = 0;
    if (isNear(t[0], t[1], t[2]))
        m |= 1;
    if (camera && isNear(t[0] + camera[0], t[1] + camera[1], t[2] + camera[2]))
        m |= 2;
    return m;
}

void Configure(const std::filesystem::path& root, LogFn log, SnapshotFn snapshot, CameraFn camera)
{
    g_log = log;
    g_snapshot = snapshot;
    g_camera = camera;
    g_ini = root / "dsr_lights.ini";
    ReadIni(true);
}

void OnPresent()
{
    static uint64_t frame = 0;
    ++frame;
    if (frame % 30 == 0)
        ReadIni(false);
    float p[3]{}, c[3]{};
    const bool have = mapdetect::PlayerWorldPosition(p) && g_camera && g_camera(c);
    for (int i = 0; i < 3; ++i)
    {
        g_player[i].store(p[i], std::memory_order_relaxed);
        g_cam[i].store(c[i], std::memory_order_relaxed);
    }
    g_haveFrame.store(have, std::memory_order_relaxed);
    if (frame % 600 == 0)
    {
        std::ostringstream s;
        s << "last 600 presents: player draws flagged " << g_flagged.exchange(0) << " (skinned "
          << g_flaggedSkinned.exchange(0) << ") of " << g_candidates.exchange(0)
          << " FLVER candidates, matches absolute " << g_matchAbs.load() << " / camera-relative " << g_matchRel.load()
          << " (total), frame mode " << g_frameMode.load() << ", no snapshot " << g_noSnapshot.exchange(0)
          << ", nearest miss " << g_nearestMiss.exchange(1e9f) << " m; player " << p[0] << "," << p[1] << ","
          << p[2] << (have ? "" : " (not resolved)") << ", camera " << c[0] << "," << c[1] << "," << c[2];
        Log(s.str());
    }
}

DrawScope::DrawScope(ID3D11DeviceContext* context)
{
    if (!context || !g_enabled.load(std::memory_order_relaxed) || !IsPlayerDraw(context))
        return;
    ID3D11Buffer* cb = Buffer(context);
    if (!cb)
        return;
    context->PSGetConstantBuffers(kSlot, 1, &restore_);
    context->PSSetConstantBuffers(kSlot, 1, &cb);
    context_ = context;
    g_flagged.fetch_add(1, std::memory_order_relaxed);
    if (rcv::IsSkinnedDraw(context))
        g_flaggedSkinned.fetch_add(1, std::memory_order_relaxed);
}

DrawScope::~DrawScope()
{
    if (!context_)
        return;
    context_->PSSetConstantBuffers(kSlot, 1, &restore_);
    if (restore_)
        restore_->Release();
}
} // namespace playerlit
