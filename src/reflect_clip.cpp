// Planar water reflection: live clip-plane offset (dsrr shader mod/planar-reflection-findings.md).
//
// The game cuts the mirrored scene at the map's MSB reflection height: lit vertex shaders write
// SV_ClipDistance = dot(ClipPlane, clipPos) from VS b2 (ClipPlaneBuffer: int Enabled @0, float4 ClipPlane @16, in the
// reflection camera's clip space). When that height is above the real water, wall/stair bottoms are cut away and the
// sky dome shows through in the reflection. Here every clip-enabled draw of the reflection pass gets a copy of the
// buffer whose plane is moved DOWN by an offset in metres (the mirror itself is unchanged):
//   world plane Pw = M^T Pc (M = the draw's gVC_WorldViewClipMtx, VS cb0 c0-c3, camera-relative world),
//   Pw'.w = Pw.w + Pw.y * offset (plane y = -w/y goes down by offset), Pc' = (M^T)^-1 Pw'.
// Offsets are kept per plane: the key is the plane's absolute height (camera-relative height + core camera y),
// rounded to 0.1 m, i.e. per MSB reflection height ~ per water area. Stored in dsr_reflect.ini [Offsets].
// Ctrl + Numpad- lowers the cut (offset +Step), Ctrl + Numpad+ raises it, Ctrl + Numpad* resets the current plane.
#include "reflect.h"
#include "menu.h" // [menu] hotkeys are ignored while the menu is open
#include "reflect_internal.h"

#include <wrl/client.h>

#include <atomic>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace reflect
{
namespace
{
using Microsoft::WRL::ComPtr;

void (*c_log)(const std::string&) = nullptr;
std::wstring c_ini;
std::atomic<bool> c_enabled{ true };
float c_default = 0.0f;
float c_step = 0.05f;
int c_keyLower = VK_SUBTRACT, c_keyRaise = VK_ADD, c_keyReset = VK_MULTIPLY;

constexpr int kMaxBound = 16;
std::atomic<ID3D11DeviceContext*> c_bound[kMaxBound]{};
// Entries of c_bound in use. ReflectionBound runs for every draw and NoteReflectionBound for every target bind of
// every thread; with no reflection pass being recorded anywhere (the usual case) both stop here (2026-11-23).
std::atomic<int> c_boundCount{ 0 };

std::mutex c_mutex;
std::map<int, float> c_offsets;        // plane key (absolute height in decimetres) -> offset (m)
std::atomic<int> c_currentKey{ INT32_MIN };
std::atomic<uint32_t> c_draws{ 0 }, c_rewrites{ 0 }, c_noVp{ 0 };
// Early exits after the clip-VS check: b2 unknown, b2 from another context, not enabled, not horizontal, no camera.
std::atomic<uint32_t> c_noB2{ 0 }, c_b2Global{ 0 }, c_disabled{ 0 }, c_tilted{ 0 }, c_noCamera{ 0 };
std::atomic<uint32_t> c_firstDrawFrame{ 0 };
std::atomic<uint32_t> c_vpFallback{ 0 };
// Last VS cb0 VP of a reflection draw (the pass's first draw can come before its context's cb0 write is seen).
std::mutex c_vpMutex;
float c_lastVp[16]{};
bool c_haveLastVp = false;
std::atomic<uint32_t> c_frame{ 0 };

struct ContextBuffer
{
    ComPtr<ID3D11Buffer> buffer;
    UINT size = 0;
    uint8_t last[64]{};
    bool valid = false;
};
std::mutex c_bufferMutex;
std::unordered_map<ID3D11DeviceContext*, ContextBuffer> c_buffers;

void Log(const std::string& line)
{
    if (c_log)
        c_log("[reflect] clip: " + line);
}

std::string F(float v, int p = 2)
{
    std::ostringstream s;
    s << std::fixed << std::setprecision(p) << v;
    return s.str();
}

std::wstring KeyName(int key)
{
    wchar_t text[32];
    swprintf_s(text, L"%.1f", key / 10.0);
    return text;
}

float OffsetFor(int key)
{
    std::lock_guard lock(c_mutex);
    const auto found = c_offsets.find(key);
    if (found != c_offsets.end())
        return found->second;
    wchar_t text[64]{};
    GetPrivateProfileStringW(L"Offsets", KeyName(key).c_str(), L"", text, 64, c_ini.c_str());
    const float value = text[0] ? static_cast<float>(_wtof(text)) : c_default;
    c_offsets[key] = value;
    Log("plane " + F(key / 10.0f, 1) + " m: offset " + F(value) + " m" + (text[0] ? " (from ini)" : " (default)"));
    return value;
}

void SetOffset(int key, float value)
{
    value = std::round(value * 1000.0f) / 1000.0f;
    {
        // ini first, under the lock: ReloadClip must never read the old ini value after the map has the new one.
        std::lock_guard lock(c_mutex);
        WritePrivateProfileStringW(L"Offsets", KeyName(key).c_str(), std::to_wstring(value).c_str(), c_ini.c_str());
        c_offsets[key] = value;
    }
    Log("plane " + F(key / 10.0f, 1) + " m: offset -> " + F(value) + " m (cut now at " + F(key / 10.0f - value) + " m)");
}

// Solve A x = b for 4x4 A (row-major) by Gauss-Jordan with partial pivoting.
bool Solve4(double a[4][4], double b[4], double x[4])
{
    for (int c = 0; c < 4; ++c)
    {
        int pivot = c;
        for (int r = c + 1; r < 4; ++r)
            if (std::fabs(a[r][c]) > std::fabs(a[pivot][c]))
                pivot = r;
        if (std::fabs(a[pivot][c]) < 1e-12)
            return false;
        if (pivot != c)
        {
            for (int k = 0; k < 4; ++k)
                std::swap(a[c][k], a[pivot][k]);
            std::swap(b[c], b[pivot]);
        }
        for (int r = 0; r < 4; ++r)
        {
            if (r == c)
                continue;
            const double f = a[r][c] / a[c][c];
            for (int k = c; k < 4; ++k)
                a[r][k] -= f * a[c][k];
            b[r] -= f * b[c];
        }
    }
    for (int i = 0; i < 4; ++i)
        x[i] = b[i] / a[i][i];
    return true;
}

// Plane keys are absolute heights in decimetres. The camera y from core can lag the reflection pass by a frame, so a
// height within 0.3 m of a plane already seen snaps to it (no flip-flop between two keys near a rounding boundary).
std::mutex c_keyMutex;
std::vector<int> c_knownKeys;
int SnapKey(double height)
{
    std::lock_guard lock(c_keyMutex);
    int best = INT32_MIN;
    double bestDistance = 0.3;
    for (int k : c_knownKeys)
    {
        const double d = std::fabs(k / 10.0 - height);
        if (d < bestDistance)
        {
            bestDistance = d;
            best = k;
        }
    }
    if (best != INT32_MIN)
        return best;
    const int key = static_cast<int>(std::lround(height * 10.0));
    if (c_knownKeys.size() < 256)
        c_knownKeys.push_back(key);
    return key;
}

DWORD WINAPI HotkeyThread(void*)
{
    bool was[3]{};
    for (;;)
    {
        Sleep(30);
        DWORD process = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &process);
        const bool ctrl = process == GetCurrentProcessId() && !menu::IsOpen() && (GetAsyncKeyState(VK_CONTROL) & 0x8000);
        const int keys[3] = { c_keyLower, c_keyRaise, c_keyReset };
        for (int i = 0; i < 3; ++i)
        {
            const bool now = ctrl && (GetAsyncKeyState(keys[i]) & 0x8000);
            if (now && !was[i])
            {
                const int key = c_currentKey.load();
                if (key == INT32_MIN)
                    Log("no reflection plane seen yet (look at water first)");
                else
                {
                    const float current = OffsetFor(key);
                    SetOffset(key, i == 2 ? 0.0f : current + (i == 0 ? c_step : -c_step));
                }
            }
            was[i] = now;
        }
    }
}
}

void ConfigureClip(const wchar_t* ini, void (*log)(const std::string&))
{
    c_log = log;
    c_ini = ini;
    c_enabled = GetPrivateProfileIntW(L"Reflect", L"ClipOffset", 1, ini) != 0;
    wchar_t text[64]{};
    GetPrivateProfileStringW(L"Reflect", L"DefaultOffset", L"0", text, 64, ini);
    c_default = static_cast<float>(_wtof(text));
    GetPrivateProfileStringW(L"Reflect", L"StepCm", L"5", text, 64, ini);
    c_step = std::max(0.001f, static_cast<float>(_wtof(text)) / 100.0f);
    c_keyLower = GetPrivateProfileIntW(L"Reflect", L"KeyLower", VK_SUBTRACT, ini);
    c_keyRaise = GetPrivateProfileIntW(L"Reflect", L"KeyRaise", VK_ADD, ini);
    c_keyReset = GetPrivateProfileIntW(L"Reflect", L"KeyReset", VK_MULTIPLY, ini);
    Log(std::string(c_enabled ? "on" : "off") + ", default offset " + F(c_default) + " m, step " + F(c_step * 100, 0) +
        " cm, Ctrl+vk " + std::to_string(c_keyLower) + " lower / " + std::to_string(c_keyRaise) + " raise / " +
        std::to_string(c_keyReset) + " reset");
    if (HANDLE thread = CreateThread(nullptr, 0, &HotkeyThread, nullptr, 0, nullptr))
        CloseHandle(thread);
}

void NoteReflectionBound(ID3D11DeviceContext* context, bool bound)
{
    if (!bound && c_boundCount.load(std::memory_order_relaxed) == 0)
        return; // nothing to clear
    for (int attempt = 0; attempt < 4; ++attempt)
    {
        int empty = -1;
        for (int i = 0; i < kMaxBound; ++i)
        {
            ID3D11DeviceContext* c = c_bound[i].load(std::memory_order_relaxed);
            if (c == context)
            {
                if (!bound)
                {
                    c_bound[i].store(nullptr, std::memory_order_relaxed);
                    c_boundCount.fetch_sub(1, std::memory_order_relaxed);
                }
                return;
            }
            if (!c && empty < 0)
                empty = i;
        }
        if (!bound || empty < 0)
            return;
        ID3D11DeviceContext* expected = nullptr;
        if (c_bound[empty].compare_exchange_strong(expected, context))
        {
            c_boundCount.fetch_add(1, std::memory_order_relaxed);
            // Entering the pass: VS cb0 prefixes written before it (main pass, captures) must not be used.
            DropContextLarge(context);
            return;
        }
    }
}

bool ReflectionBound(ID3D11DeviceContext* context)
{
    if (c_boundCount.load(std::memory_order_relaxed) == 0)
        return false;
    for (int i = 0; i < kMaxBound; ++i)
        if (c_bound[i].load(std::memory_order_relaxed) == context)
            return true;
    return false;
}

void OnPresentClip()
{
    const uint32_t frame = ++c_frame;
    const uint32_t first = c_firstDrawFrame.load();
    if (first && (frame == first + 120 || frame % 3600 == 0))
        Log(std::to_string(c_draws.exchange(0)) + " clip-enabled reflection draws, " +
            std::to_string(c_rewrites.exchange(0)) + " plane rewrites (" + std::to_string(c_vpFallback.exchange(0)) +
            " with the previous reflection VP) | skipped: " + std::to_string(c_noVp.exchange(0)) +
            " no VS cb0, " + std::to_string(c_noB2.exchange(0)) + " b2 unknown, " +
            std::to_string(c_disabled.exchange(0)) + " b2 disabled, " + std::to_string(c_tilted.exchange(0)) +
            " not horizontal, " + std::to_string(c_noCamera.exchange(0)) + " no camera | b2 read from another context: " +
            std::to_string(c_b2Global.exchange(0)));
}

void ReloadClip()
{
    if (c_ini.empty())
        return;
    const bool enabled = GetPrivateProfileIntW(L"Reflect", L"ClipOffset", 1, c_ini.c_str()) != 0;
    if (enabled != c_enabled.exchange(enabled))
        Log(std::string("ClipOffset -> ") + (enabled ? "on" : "off"));
    wchar_t text[64]{};
    GetPrivateProfileStringW(L"Reflect", L"DefaultOffset", L"0", text, 64, c_ini.c_str());
    c_default = static_cast<float>(_wtof(text));
    GetPrivateProfileStringW(L"Reflect", L"StepCm", L"5", text, 64, c_ini.c_str());
    c_step = std::max(0.001f, static_cast<float>(_wtof(text)) / 100.0f);
    // Hand edits of [Offsets] while the game runs.
    std::lock_guard lock(c_mutex);
    for (auto& [key, value] : c_offsets)
    {
        GetPrivateProfileStringW(L"Offsets", KeyName(key).c_str(), L"", text, 64, c_ini.c_str());
        const float fromIni = text[0] ? static_cast<float>(_wtof(text)) : c_default;
        if (std::fabs(fromIni - value) > 1e-4f)
        {
            Log("plane " + F(key / 10.0f, 1) + " m: offset " + F(value) + " -> " + F(fromIni) + " m (ini)");
            value = fromIni;
        }
    }
}

DrawScope::DrawScope(ID3D11DeviceContext* context)
{
    if (c_ini.empty() || !ReflectionBound(context)) // ClipOffset=0 still runs to here: it confirms the target pair
        return;
    ComPtr<ID3D11VertexShader> vs;
    context->VSGetShader(&vs, nullptr, nullptr);
    if (!vs || !VertexShaderClips(vs.Get()))
        return;
    ComPtr<ID3D11Buffer> b2;
    context->VSGetConstantBuffers(2, 1, &b2);
    if (!b2)
        return;
    D3D11_BUFFER_DESC desc{};
    b2->GetDesc(&desc);
    if (desc.ByteWidth < 32 || desc.ByteWidth > 64)
        return;
    uint8_t bytes[64]{};
    bool fromContext = false;
    if (!ReadSmallCb(context, b2.Get(), bytes, desc.ByteWidth, &fromContext))
    {
        c_noB2.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (!fromContext)
        c_b2Global.fetch_add(1, std::memory_order_relaxed);
    int32_t enabled = 0;
    std::memcpy(&enabled, bytes, 4);
    if (enabled != 1)
    {
        c_disabled.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    ConfirmReflection(context);
    if (!c_enabled.load(std::memory_order_relaxed))
        return;
    c_draws.fetch_add(1, std::memory_order_relaxed);
    uint32_t unset = 0;
    c_firstDrawFrame.compare_exchange_strong(unset, c_frame.load() + 1);
    ComPtr<ID3D11Buffer> cb0;
    context->VSGetConstantBuffers(0, 1, &cb0);
    float m[16];
    if (cb0 && ReadContextCb(context, cb0.Get(), m, sizeof(m)))
    {
        std::lock_guard lock(c_vpMutex);
        std::memcpy(c_lastVp, m, sizeof(m));
        c_haveLastVp = true;
    }
    else
    {
        // The VP was written before the reflection targets were bound (dropped on pass entry as possibly stale):
        // use the last reflection VP seen (same pass, or one frame old at worst).
        std::lock_guard lock(c_vpMutex);
        if (!c_haveLastVp)
        {
            c_noVp.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        std::memcpy(m, c_lastVp, sizeof(m));
        c_vpFallback.fetch_add(1, std::memory_order_relaxed);
    }
    float pc[4];
    std::memcpy(pc, bytes + 16, sizeof(pc));
    double pw[4]{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            pw[j] += static_cast<double>(pc[i]) * m[i * 4 + j];
    const double len = std::sqrt(pw[0] * pw[0] + pw[1] * pw[1] + pw[2] * pw[2]);
    if (len < 1e-12 || pw[1] / len < 0.995) // horizontal planes keeping what is above (DSR: (0.0002 1 0.0002))
    {
        c_tilted.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    float camera[3]{};
    if (!CameraPosition(camera))
    {
        c_noCamera.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const double relative = -pw[3] / pw[1];
    const int key = SnapKey(relative + camera[1]);
    if (c_currentKey.exchange(key) != key)
    {
        static std::atomic<uint32_t> lastLog{ 0 };
        const uint32_t now = c_frame.load();
        if (now - lastLog.exchange(now) > 60 || now < 60)
            Log("current plane " + F(key / 10.0f, 1) + " m (camera-relative " + F(static_cast<float>(relative)) +
                ", camera y " + F(camera[1]) + ")");
    }
    const float offset = OffsetFor(key);
    if (offset == 0.0f)
        return;
    pw[3] += pw[1] * offset;
    double mt[4][4];
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            mt[j][i] = m[i * 4 + j];
    double x[4];
    if (!Solve4(mt, pw, x))
        return;
    float plane[4] = { static_cast<float>(x[0]), static_cast<float>(x[1]), static_cast<float>(x[2]),
        static_cast<float>(x[3]) };
    std::memcpy(bytes + 16, plane, sizeof(plane));

    ID3D11Buffer* ours = nullptr;
    {
        std::lock_guard lock(c_bufferMutex);
        ContextBuffer& cb = c_buffers[context];
        if (!cb.buffer || cb.size != desc.ByteWidth)
        {
            ComPtr<ID3D11Device> device;
            context->GetDevice(&device);
            D3D11_BUFFER_DESC d{};
            d.ByteWidth = desc.ByteWidth;
            d.Usage = D3D11_USAGE_DYNAMIC;
            d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            cb.buffer.Reset();
            cb.valid = false;
            if (FAILED(device->CreateBuffer(&d, nullptr, &cb.buffer)))
                return;
            cb.size = desc.ByteWidth;
        }
        // Map every draw: on a deferred context a dynamic buffer must be (re)written in each command list.
        {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(context->Map(cb.buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
                return;
            std::memcpy(mapped.pData, bytes, desc.ByteWidth);
            context->Unmap(cb.buffer.Get(), 0);
            std::memcpy(cb.last, bytes, desc.ByteWidth);
            cb.valid = true;
            c_rewrites.fetch_add(1, std::memory_order_relaxed);
        }
        ours = cb.buffer.Get();
    }
    context->VSSetConstantBuffers(2, 1, &ours);
    m_context = context;
    m_restore = b2.Detach();
}

DrawScope::~DrawScope()
{
    if (!m_context)
        return;
    m_context->VSSetConstantBuffers(2, 1, &m_restore);
    m_restore->Release();
}
}
