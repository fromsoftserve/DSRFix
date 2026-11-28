// Foliage mode (include/foliage.h): per-map-piece wind sway through the b5 block of the patched FRPG_*Wind* VS.
#include "foliage.h"
#include "menu.h"

#include <MinHook.h>
#include <imgui.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <mutex>
#include <shared_mutex>
#include <sstream>
#include <unordered_map>
#include <vector>
#include "ini_stamp.h"

namespace foliage
{
namespace
{
using Microsoft::WRL::ComPtr;

constexpr UINT kSlot = 5;
constexpr float kPi = 3.14159265358979f;

LogFn g_log = nullptr;
ConstantsFn g_constants = nullptr;
std::wstring g_ini;
std::atomic<bool> g_enabled{ true };
std::atomic<bool> g_recon{ false };
int g_nextKey = 0xDD, g_prevKey = 0xDB; // ] and [

// ---------------------------------------------------------------- what we know about shaders / buffers / layouts
struct VsInfo
{
    bool colour = false; // writes a COLOR0 output (the pass the highlight shows in, and the one pieces are picked from)
};
std::shared_mutex g_vsMutex;
std::unordered_map<ID3D11VertexShader*, VsInfo> g_vs; // patched (b5-declaring) programs only
std::atomic<uint32_t> g_patchedCreated{ 0 };

struct VbInfo
{
    uint64_t hash = 0; // 0: created without initial data (no stable identity)
    UINT bytes = 0;
};
std::shared_mutex g_vbMutex;
std::unordered_map<ID3D11Buffer*, VbInfo> g_vb;
std::atomic<uint32_t> g_vbHashed{ 0 }, g_vbNoData{ 0 };

std::mutex g_layoutMutex;
std::unordered_map<ID3D11InputLayout*, std::string> g_layouts;

using CreateBufferFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_BUFFER_DESC*,
    const D3D11_SUBRESOURCE_DATA*, ID3D11Buffer**);
CreateBufferFn g_createBuffer = nullptr;

// ---------------------------------------------------------------- per-thread draw state
struct ThreadVs
{
    ID3D11DeviceContext* context = nullptr;
    bool patched = false;
    VsInfo info;
};
thread_local ThreadVs t_vs;
struct DrawArgs
{
    bool indexed = false;
    UINT count = 0, start = 0, instances = 1;
    INT baseVertex = 0;
};
thread_local DrawArgs t_args;

// ---------------------------------------------------------------- tuning
struct Params
{
    float speed = 1.0f, strength = 1.0f, vert = 1.0f, phase = 1.0f, timeOffset = 0.0f;
    bool dirOverride = false;
    float angle = 0.0f, dirScale = 1.0f; // degrees, multiple of |vanilla dir| (1 = same strength)
    bool Vanilla() const
    {
        return speed == 1.0f && strength == 1.0f && vert == 1.0f && phase == 1.0f && timeOffset == 0.0f && !dirOverride;
    }
};
struct Saved
{
    Params p;
    std::string map; // ini section it came from
};
std::shared_mutex g_paramMutex;
std::unordered_map<uint64_t, Saved> g_saved;
std::unordered_map<uint64_t, Params> g_live; // unsaved edits (Foliage mode)
std::atomic<bool> g_haveParams{ false };

// ---------------------------------------------------------------- pieces seen
struct Seen
{
    uint64_t key = 0;
    bool persistent = false, colour = false;
    uint32_t frame = 0, posFrame = 0;
    float dist = 1e9f, pos[3]{};
    float wind[8]{}; // vanilla cb0[5], cb0[6]
    bool haveWind = false;
    UINT indexCount = 0, startIndex = 0, stride = 0, offset = 0, vbBytes = 0, instances = 1;
    INT baseVertex = 0;
    uint32_t passes = 0; // draws of this piece in the last counted frame (all passes)
};
std::mutex g_seenMutex;
std::unordered_map<uint64_t, Seen> g_seen;
std::atomic<uint32_t> g_frame{ 1 };
std::atomic<uint32_t> g_reconLogged{ 0 };
std::atomic<uint32_t> g_draws{ 0 }, g_bound{ 0 }, g_noVb{ 0 };
std::atomic<uint32_t> g_b5Busy{ 0 }; // wind draws that found something already bound at VS b5 (must stay 0)

// ---------------------------------------------------------------- Foliage mode state (present thread)
std::atomic<uint32_t> g_toolFrame{ 0 }; // last frame the window was drawn
std::atomic<uint64_t> g_selected{ 0 };
std::atomic<bool> g_highlight{ true }, g_tintAll{ false };
std::vector<Seen> g_list; // colour-pass pieces on screen, nearest first (present thread)
std::string g_note;
uint64_t g_noteAt = 0;
bool g_nextWas = false, g_prevWas = false;

// per-context b5 buffers
std::mutex g_bufferMutex;
std::unordered_map<ID3D11DeviceContext*, ComPtr<ID3D11Buffer>> g_buffers;

void Log(const std::string& line)
{
    if (g_log)
        g_log("[foliage] " + line);
}

std::string Hex(uint64_t v)
{
    char t[24];
    std::snprintf(t, sizeof(t), "%016llX", static_cast<unsigned long long>(v));
    return t;
}

std::string F(float v, int p = 2)
{
    std::ostringstream s;
    s << std::fixed << std::setprecision(p) << v;
    return s.str();
}

uint64_t NowMs() { return GetTickCount64(); }

uint64_t Mix(uint64_t h, uint64_t v)
{
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    h *= 0xFF51AFD7ED558CCDull;
    return h ^ (h >> 33);
}

uint64_t HashBytes(const void* data, size_t n)
{
    const auto* p = static_cast<const uint8_t*>(data);
    uint64_t h = 0xCBF29CE484222325ull ^ n;
    size_t i = 0;
    for (; i + 8 <= n; i += 8)
    {
        uint64_t w;
        std::memcpy(&w, p + i, 8);
        h = (h ^ w) * 0x100000001B3ull;
        h ^= h >> 29;
    }
    for (; i < n; ++i)
        h = (h ^ p[i]) * 0x100000001B3ull;
    return Mix(h, n) | 1; // never 0 (0 = no identity)
}

bool ToolActive() { return g_frame.load() - g_toolFrame.load() < 5; }

bool Active()
{
    return g_enabled.load(std::memory_order_relaxed) &&
        (g_haveParams.load(std::memory_order_relaxed) || g_recon.load(std::memory_order_relaxed) || ToolActive());
}

// ---------------------------------------------------------------- DXBC
bool ParseVs(const void* bytecode, size_t length, bool* patched, bool* colour)
{
    *patched = *colour = false;
    const auto* b = static_cast<const uint8_t*>(bytecode);
    if (!b || length < 32 || std::memcmp(b, "DXBC", 4) != 0)
        return false;
    uint32_t count = 0;
    std::memcpy(&count, b + 28, 4);
    for (uint32_t i = 0; i < count && 32 + 4 * i + 4 <= length; ++i)
    {
        uint32_t off = 0;
        std::memcpy(&off, b + 32 + 4 * i, 4);
        if (off + 8 > length)
            continue;
        uint32_t size = 0;
        std::memcpy(&size, b + off + 4, 4);
        const uint8_t* body = b + off + 8;
        if (off + 8 + size > length)
            continue;
        if (std::memcmp(b + off, "SHEX", 4) == 0 || std::memcmp(b + off, "SHDR", 4) == 0)
        {
            const uint32_t* t = reinterpret_cast<const uint32_t*>(body);
            const uint32_t n = std::min<uint32_t>(t[1], size / 4);
            for (uint32_t p = 2; p < n;)
            {
                const uint32_t op = t[p] & 0x7FF;
                const uint32_t len = op == 0x35 ? t[p + 1] : (t[p] >> 24) & 0x7F;
                if (len == 0)
                    break;
                if (op == 0x59 && p + 2 < n && t[p + 2] == kSlot) // dcl_constantbuffer cb5
                    *patched = true;
                const bool decl = (op >= 0x58 && op <= 0x6A) || (op >= 0x8F && op <= 0xA2) || op == 0x35;
                if (!decl)
                    break;
                p += len;
            }
        }
        else if (std::memcmp(b + off, "OSGN", 4) == 0 && size >= 8)
        {
            uint32_t n = 0;
            std::memcpy(&n, body, 4);
            for (uint32_t e = 0; e < n && 8 + 24 * e + 24 <= size; ++e)
            {
                uint32_t nameOff = 0, semIndex = 0;
                std::memcpy(&nameOff, body + 8 + 24 * e, 4);
                std::memcpy(&semIndex, body + 8 + 24 * e + 4, 4);
                if (nameOff < size && semIndex == 0 &&
                    std::strncmp(reinterpret_cast<const char*>(body + nameOff), "COLOR", 6) == 0)
                    *colour = true;
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------- ini
std::wstring Widen(const std::string& s) { return std::wstring(s.begin(), s.end()); }
std::string Narrow(const std::wstring& s)
{
    std::string out;
    for (wchar_t c : s)
        out += static_cast<char>(c < 128 ? c : '?');
    return out;
}

bool ParseParams(const std::wstring& text, Params* p)
{
    float v[8]{ 1, 1, 1, 1, 0, 0, 0, 1 };
    const int n = swscanf_s(text.c_str(), L"%f,%f,%f,%f,%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6],
        &v[7]);
    if (n < 4)
        return false;
    p->speed = v[0];
    p->strength = v[1];
    p->vert = v[2];
    p->phase = v[3];
    p->timeOffset = v[4];
    p->dirOverride = v[5] != 0.0f;
    p->angle = v[6];
    p->dirScale = v[7];
    return true;
}

std::wstring FormatParams(const Params& p)
{
    wchar_t t[256];
    swprintf_s(t, L"%.3f,%.3f,%.3f,%.3f,%.3f,%d,%.1f,%.3f", p.speed, p.strength, p.vert, p.phase, p.timeOffset,
        p.dirOverride ? 1 : 0, p.angle, p.dirScale);
    return t;
}

void LoadSaved()
{
    std::unordered_map<uint64_t, Saved> saved;
    std::vector<wchar_t> names(65536);
    const DWORD got = GetPrivateProfileSectionNamesW(names.data(), static_cast<DWORD>(names.size()), g_ini.c_str());
    for (const wchar_t* s = names.data(); s < names.data() + got && *s; s += wcslen(s) + 1)
    {
        if (_wcsicmp(s, L"Foliage") == 0)
            continue;
        std::vector<wchar_t> body(131072);
        const DWORD n = GetPrivateProfileSectionW(s, body.data(), static_cast<DWORD>(body.size()), g_ini.c_str());
        for (const wchar_t* line = body.data(); line < body.data() + n && *line; line += wcslen(line) + 1)
        {
            const wchar_t* eq = wcschr(line, L'=');
            if (!eq || eq - line != 16)
                continue; // "<key>_info" lines and anything else
            const uint64_t key = wcstoull(std::wstring(line, eq).c_str(), nullptr, 16);
            Params p;
            if (key && ParseParams(eq + 1, &p))
                saved[key] = Saved{ p, Narrow(s) };
        }
    }
    std::unique_lock lock(g_paramMutex);
    g_saved = std::move(saved);
    g_haveParams = !g_saved.empty() || !g_live.empty();
    Log("loaded " + std::to_string(g_saved.size()) + " saved piece(s) from dsr_foliage.ini");
}

void ReadSettings()
{
    g_enabled = GetPrivateProfileIntW(L"Foliage", L"Enabled", 1, g_ini.c_str()) != 0;
    g_recon = GetPrivateProfileIntW(L"Foliage", L"Recon", 0, g_ini.c_str()) != 0;
    g_nextKey = static_cast<int>(GetPrivateProfileIntW(L"Foliage", L"NextKey", 0xDD, g_ini.c_str()));
    g_prevKey = static_cast<int>(GetPrivateProfileIntW(L"Foliage", L"PrevKey", 0xDB, g_ini.c_str()));
}

void WriteDefaultIni()
{
    if (GetFileAttributesW(g_ini.c_str()) != INVALID_FILE_ATTRIBUTES)
        return;
    WritePrivateProfileStringW(L"Foliage", L"Enabled", L"1", g_ini.c_str());
    WritePrivateProfileStringW(L"Foliage", L"Recon", L"0", g_ini.c_str());
    WritePrivateProfileStringW(L"Foliage", L"NextKey", L"221", g_ini.c_str()); // ]
    WritePrivateProfileStringW(L"Foliage", L"PrevKey", L"219", g_ini.c_str()); // [
}

// ---------------------------------------------------------------- CreateBuffer (when the lights module does not own it)
HRESULT STDMETHODCALLTYPE CreateBufferHook(ID3D11Device* device, const D3D11_BUFFER_DESC* desc,
    const D3D11_SUBRESOURCE_DATA* initial, ID3D11Buffer** buffer)
{
    const HRESULT hr = g_createBuffer(device, desc, initial, buffer);
    if (SUCCEEDED(hr) && buffer && *buffer)
        OnCreateBuffer(desc, initial, *buffer);
    return hr;
}

// ---------------------------------------------------------------- per draw
bool Effective(uint64_t key, Params* out)
{
    std::shared_lock lock(g_paramMutex);
    const auto live = g_live.find(key);
    if (live != g_live.end())
    {
        *out = live->second;
        return true;
    }
    const auto saved = g_saved.find(key);
    if (saved != g_saved.end())
    {
        *out = saved->second.p;
        return true;
    }
    return false;
}

void Note(const std::string& text)
{
    g_note = text;
    g_noteAt = NowMs();
}

std::string KeyText(int vk)
{
    if (vk == 0xDD)
        return "]";
    if (vk == 0xDB)
        return "[";
    wchar_t name[64]{};
    const UINT scan = MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
    if (scan && GetKeyNameTextW(static_cast<LONG>(scan << 16), name, 64) > 0)
        return Narrow(name);
    return "vk " + std::to_string(vk);
}

bool GameFocused()
{
    DWORD process = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &process);
    return process == GetCurrentProcessId();
}

void Select(int step)
{
    if (g_list.empty())
    {
        Note("No wind-shaded pieces on screen");
        return;
    }
    const uint64_t cur = g_selected.load();
    int index = -1;
    for (size_t i = 0; i < g_list.size(); ++i)
        if (g_list[i].key == cur)
            index = static_cast<int>(i);
    const int n = static_cast<int>(g_list.size());
    index = index < 0 ? (step > 0 ? 0 : n - 1) : ((index + step) % n + n) % n;
    g_selected = g_list[static_cast<size_t>(index)].key;
}

int DrawWindowImpl(float scale, bool interactive);
} // namespace

// ==================================================================================================== public
void Configure(const std::filesystem::path& root, LogFn log, ConstantsFn constants)
{
    g_log = log;
    g_constants = constants;
    g_ini = (root / L"dsr_foliage.ini").wstring();
    WriteDefaultIni();
    ReadSettings();
    LoadSaved();
    menu::RegisterTool("Foliage mode", "Developer",
        "Pick foliage that sways in the wind (wind vertex shaders) and tune its sway per map piece: speed, strength, "
        "direction, time. Saved in dsr_foliage.ini per map.",
        [](float scale, bool interactive) { return DrawWindowImpl(scale, interactive); });
    Log(std::string("configured: ") + (g_enabled ? "on" : "off") + ", recon " + (g_recon ? "on" : "off") +
        ", keys " + KeyText(g_prevKey) + " / " + KeyText(g_nextKey));
}

void HookDevice(ID3D11Device* device, bool createBufferOwnedElsewhere)
{
    if (createBufferOwnedElsewhere || g_createBuffer || !device)
    {
        Log(createBufferOwnedElsewhere ? "CreateBuffer forwarded by the lights module" : "CreateBuffer already hooked");
        return;
    }
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED)
        return;
    void** vtable = *reinterpret_cast<void***>(device);
    const bool ok = MH_CreateHook(vtable[3], reinterpret_cast<void*>(&CreateBufferHook),
                        reinterpret_cast<void**>(&g_createBuffer)) == MH_OK &&
        MH_EnableHook(vtable[3]) == MH_OK;
    Log(ok ? "CreateBuffer hooked (vertex buffer identities)" : "CreateBuffer hook FAILED: pieces cannot be saved");
}

void OnCreateVertexShader(ID3D11VertexShader* shader, const void* bytecode, size_t length)
{
    if (!shader)
        return;
    bool patched = false, colour = false;
    ParseVs(bytecode, length, &patched, &colour);
    std::unique_lock lock(g_vsMutex);
    if (patched)
    {
        g_vs[shader] = VsInfo{ colour };
        g_patchedCreated.fetch_add(1, std::memory_order_relaxed);
    }
    else
        g_vs.erase(shader); // address reuse
}

void OnCreateBuffer(const D3D11_BUFFER_DESC* desc, const D3D11_SUBRESOURCE_DATA* initial, ID3D11Buffer* buffer)
{
    if (!desc || !buffer || !(desc->BindFlags & D3D11_BIND_VERTEX_BUFFER))
        return;
    VbInfo info;
    info.bytes = desc->ByteWidth;
    if (initial && initial->pSysMem && desc->ByteWidth)
    {
        info.hash = HashBytes(initial->pSysMem, desc->ByteWidth);
        g_vbHashed.fetch_add(1, std::memory_order_relaxed);
    }
    else
        g_vbNoData.fetch_add(1, std::memory_order_relaxed);
    std::unique_lock lock(g_vbMutex);
    g_vb[buffer] = info;
}

void OnCreateInputLayout(const D3D11_INPUT_ELEMENT_DESC* elements, UINT count, ID3D11InputLayout* layout)
{
    if (!layout)
        return;
    std::ostringstream s;
    for (UINT i = 0; i < count && elements; ++i)
    {
        const auto& e = elements[i];
        s << (i ? " " : "") << (e.SemanticName ? e.SemanticName : "?") << e.SemanticIndex << "@s" << e.InputSlot << "+"
          << (e.AlignedByteOffset == D3D11_APPEND_ALIGNED_ELEMENT ? -1 : static_cast<int>(e.AlignedByteOffset)) << ":f"
          << e.Format << (e.InputSlotClass == D3D11_INPUT_PER_INSTANCE_DATA ? "i" : "");
    }
    std::lock_guard lock(g_layoutMutex);
    g_layouts[layout] = s.str();
}

void OnVSSetShader(ID3D11DeviceContext* context, ID3D11VertexShader* shader)
{
    t_vs.context = context;
    t_vs.patched = false;
    if (!shader || !g_enabled.load(std::memory_order_relaxed))
        return;
    std::shared_lock lock(g_vsMutex);
    const auto found = g_vs.find(shader);
    if (found != g_vs.end())
    {
        t_vs.patched = true;
        t_vs.info = found->second;
    }
}

void SetDrawArgs(bool indexed, UINT count, UINT start, INT baseVertex, UINT instances)
{
    t_args.indexed = indexed;
    t_args.count = count;
    t_args.start = start;
    t_args.baseVertex = baseVertex;
    t_args.instances = instances;
}

DrawScope::DrawScope(ID3D11DeviceContext* context)
{
    if (!context || !Active())
        return;
    if (t_vs.context != context)
    {
        // VSSetShader was recorded on another thread for this context: ask the context.
        ComPtr<ID3D11VertexShader> vs;
        context->VSGetShader(&vs, nullptr, nullptr);
        OnVSSetShader(context, vs.Get());
    }
    if (!t_vs.patched)
        return;
    const VsInfo info = t_vs.info;
    const DrawArgs args = t_args;
    g_draws.fetch_add(1, std::memory_order_relaxed);
    if (g_recon.load(std::memory_order_relaxed))
    {
        ComPtr<ID3D11Buffer> b5;
        context->VSGetConstantBuffers(kSlot, 1, &b5);
        if (b5 && g_b5Busy.fetch_add(1) == 0)
            Log("WARNING: VS b5 already bound by someone else at a wind draw: untuned pieces would read it");
    }

    ComPtr<ID3D11Buffer> vb;
    UINT stride = 0, offset = 0;
    context->IAGetVertexBuffers(0, 1, &vb, &stride, &offset);
    if (!vb)
    {
        g_noVb.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    VbInfo vbi;
    {
        std::shared_lock lock(g_vbMutex);
        const auto found = g_vb.find(vb.Get());
        if (found != g_vb.end())
            vbi = found->second;
    }
    const bool persistent = vbi.hash != 0;
    uint64_t key = persistent ? vbi.hash : Mix(0x5E55105Eull, reinterpret_cast<uintptr_t>(vb.Get()));
    key = Mix(key, offset);
    key = Mix(key, (static_cast<uint64_t>(args.start) << 32) | args.count);
    key = Mix(key, static_cast<uint32_t>(args.baseVertex));
    key = persistent ? (key | 1) : (key & ~1ull); // low bit: saveable

    const uint32_t frame = g_frame.load(std::memory_order_relaxed);
    const bool tool = ToolActive();
    if (tool || g_recon.load(std::memory_order_relaxed))
    {
        bool fresh = false, wantPos = false;
        {
            std::lock_guard lock(g_seenMutex);
            Seen& s = g_seen[key];
            if (s.key == 0)
            {
                fresh = true;
                s.key = key;
                s.persistent = persistent;
                s.indexCount = args.count;
                s.startIndex = args.start;
                s.baseVertex = args.baseVertex;
                s.stride = stride;
                s.offset = offset;
                s.vbBytes = vbi.bytes;
                s.instances = args.instances;
            }
            if (s.frame != frame)
                s.passes = 0;
            s.frame = frame;
            ++s.passes;
            s.colour = s.colour || info.colour;
            wantPos = info.colour && s.posFrame + 10 < frame;
            if (wantPos)
                s.posFrame = frame;
        }
        if ((wantPos || fresh) && g_constants)
        {
            ComPtr<ID3D11Buffer> cb0;
            context->VSGetConstantBuffers(0, 1, &cb0);
            float c[32 * 4]{}; // c0..c31: camera c4, wind c5/c6, LocalWorld[0] c28..c30
            if (cb0 && g_constants(cb0.Get(), c, sizeof(c)))
            {
                const float wx = c[28 * 4 + 3], wy = c[29 * 4 + 3], wz = c[30 * 4 + 3];
                const float dx = wx - c[16], dy = wy - c[17], dz = wz - c[18];
                std::lock_guard lock(g_seenMutex);
                Seen& s = g_seen[key];
                s.pos[0] = wx;
                s.pos[1] = wy;
                s.pos[2] = wz;
                s.dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                std::memcpy(s.wind, c + 20, sizeof(s.wind));
                s.haveWind = true;
            }
        }
        if (fresh && g_recon.load(std::memory_order_relaxed) && g_reconLogged.fetch_add(1) < 400)
        {
            ComPtr<ID3D11InputLayout> layout;
            context->IAGetInputLayout(&layout);
            std::string layoutText = "?";
            {
                std::lock_guard lock(g_layoutMutex);
                const auto found = layout ? g_layouts.find(layout.Get()) : g_layouts.end();
                if (found != g_layouts.end())
                    layoutText = found->second;
            }
            Seen copy;
            {
                std::lock_guard lock(g_seenMutex);
                copy = g_seen[key];
            }
            std::ostringstream t;
            t << "piece " << Hex(key) << (persistent ? "" : " (no vb hash: session only)") << " vb " << vb.Get()
              << " bytes " << vbi.bytes << " stride " << stride << " off " << offset << " | "
              << (args.indexed ? "idx " : "verts ") << args.count << " start " << args.start << " base "
              << args.baseVertex << " inst " << args.instances << " | " << (info.colour ? "colour" : "other")
              << " pass | ctx " << context << " | wind " << F(copy.wind[0]) << " " << F(copy.wind[1]) << " "
              << F(copy.wind[2]) << " " << F(copy.wind[3]) << " / " << F(copy.wind[4]) << " " << F(copy.wind[5]) << " "
              << F(copy.wind[6]) << " " << F(copy.wind[7]) << " | pos " << F(copy.pos[0], 1) << " " << F(copy.pos[1], 1)
              << " " << F(copy.pos[2], 1) << " dist " << F(copy.dist, 1) << " | layout " << layoutText;
            Log(t.str());
        }
    }

    Params p;
    const bool tuned = g_haveParams.load(std::memory_order_relaxed) && Effective(key, &p);
    float h = 0.0f;
    if (tool && info.colour)
    {
        if (g_highlight.load(std::memory_order_relaxed) && key == g_selected.load(std::memory_order_relaxed))
            h = 0.55f + 0.35f * std::sin(static_cast<float>(NowMs() % 100000) * 0.008f);
        else if (g_tintAll.load(std::memory_order_relaxed))
            h = 0.3f;
    }
    if (!tuned && h == 0.0f)
        return;

    float cb[8][4]{};
    if (tuned)
    {
        const float m = p.dirOverride ? -1.0f : 0.0f;
        cb[0][0] = m;
        cb[0][1] = m;
        cb[0][2] = p.speed - 1.0f;
        cb[0][3] = p.speed - 1.0f; // previous-frame speed (velocity pass) scaled alike
        if (p.dirOverride)
        {
            const float a = p.angle * kPi / 180.0f;
            cb[1][0] = std::cos(a) * p.dirScale;
            cb[1][1] = std::sin(a) * p.dirScale;
        }
        cb[2][1] = p.strength - 1.0f;
        cb[2][2] = p.vert - 1.0f;
        cb[2][3] = p.phase - 1.0f;
        cb[3][0] = p.timeOffset;
    }
    if (h > 0.0f)
    {
        const bool selected = key == g_selected.load(std::memory_order_relaxed);
        const float col[3] = { selected ? 1.0f : 0.1f, selected ? 0.1f : 0.9f, selected ? 1.0f : 1.0f };
        for (int i = 0; i < 3; ++i)
            cb[4][i] = col[i] * h;
        cb[5][0] = -h;
    }

    ID3D11Buffer* ours = nullptr;
    {
        std::lock_guard lock(g_bufferMutex);
        ComPtr<ID3D11Buffer>& buf = g_buffers[context];
        if (!buf)
        {
            ComPtr<ID3D11Device> device;
            context->GetDevice(&device);
            D3D11_BUFFER_DESC d{};
            d.ByteWidth = sizeof(cb);
            d.Usage = D3D11_USAGE_DYNAMIC;
            d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (!device || FAILED(device->CreateBuffer(&d, nullptr, &buf)))
                return;
        }
        // every draw: a deferred context needs the dynamic buffer written in each command list
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(buf.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            return;
        std::memcpy(mapped.pData, cb, sizeof(cb));
        context->Unmap(buf.Get(), 0);
        ours = buf.Get();
    }
    context->VSGetConstantBuffers(kSlot, 1, &m_restore);
    context->VSSetConstantBuffers(kSlot, 1, &ours);
    m_context = context;
    g_bound.fetch_add(1, std::memory_order_relaxed);
}

DrawScope::~DrawScope()
{
    if (!m_context)
        return;
    m_context->VSSetConstantBuffers(kSlot, 1, &m_restore);
    if (m_restore)
        m_restore->Release();
}

void OnPresent()
{
    const uint32_t frame = g_frame.fetch_add(1) + 1;
    const bool tool = ToolActive();
    if (tool && !menu::IsOpen() && GameFocused())
    {
        const bool next = (GetAsyncKeyState(g_nextKey) & 0x8000) != 0;
        const bool prev = (GetAsyncKeyState(g_prevKey) & 0x8000) != 0;
        if (next && !g_nextWas)
            Select(+1);
        if (prev && !g_prevWas)
            Select(-1);
        g_nextWas = next;
        g_prevWas = prev;
    }
    if (frame % 15 == 0)
    {
        std::vector<Seen> list;
        {
            std::lock_guard lock(g_seenMutex);
            for (auto it = g_seen.begin(); it != g_seen.end();)
            {
                if (frame - it->second.frame > 600 && !g_recon.load()) // recon keeps them: each logs once
                {
                    it = g_seen.erase(it);
                    continue;
                }
                if (it->second.colour && frame - it->second.frame < 30)
                    list.push_back(it->second);
                ++it;
            }
        }
        std::sort(list.begin(), list.end(), [](const Seen& a, const Seen& b) { return a.dist < b.dist; });
        g_list = std::move(list);
    }
    static IniStamp stamp;
    if (frame % 120 == 0 && stamp.Changed(g_ini))
        ReadSettings(); // menu edits of [Foliage] Enabled / Recon / keys apply live
    size_t known = 0;
    {
        std::lock_guard lock(g_seenMutex);
        known = g_seen.size();
    }
    if (frame % 1800 == 0 && (g_recon.load() || tool))
        Log("summary: patched VS created " + std::to_string(g_patchedCreated.load()) + ", vertex buffers hashed " +
            std::to_string(g_vbHashed.load()) + " / without data " + std::to_string(g_vbNoData.load()) +
            ", wind draws " + std::to_string(g_draws.exchange(0)) + " (b5 bound " + std::to_string(g_bound.exchange(0)) +
            ", no vb " + std::to_string(g_noVb.exchange(0)) + ", b5 already bound " + std::to_string(g_b5Busy.load()) +
            ") in the last 1800 frames, pieces known " +
            std::to_string(known) + ", on screen " + std::to_string(g_list.size()));
}

// ==================================================================================================== window
namespace
{
bool SliderRow(const char* label, float* v, float mn, float mx, const char* fmt, const char* tip)
{
    ImGui::SetNextItemWidth(220.0f * ImGui::GetFontSize() / 16.0f);
    const bool changed = ImGui::SliderFloat(label, v, mn, mx, fmt);
    if (tip && ImGui::BeginItemTooltip())
    {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26.0f);
        ImGui::TextUnformatted(tip);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
    return changed;
}

int DrawWindowImpl(float scale, bool interactive)
{
    g_toolFrame = g_frame.load();
    int result = 0;
    const ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(24.0f * scale, io.DisplaySize.y * 0.18f), ImGuiCond_Appearing);
    ImGui::SetNextWindowSize(ImVec2(470.0f * scale, 0.0f), ImGuiCond_Appearing);
    ImGui::SetNextWindowBgAlpha(interactive ? 0.92f : 0.55f);
    bool open = true;
    if (!ImGui::Begin("Foliage mode###dsr_foliage", interactive ? &open : nullptr,
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::End();
        return open ? 0 : 2;
    }
    const ImVec4 muted(0.62f, 0.62f, 0.68f, 1.0f), yellow(1.0f, 0.82f, 0.25f, 1.0f), green(0.45f, 0.85f, 0.55f, 1.0f);
    const std::string map = menu::CurrentMapKey();
    ImGui::Text("Map: %s", map.empty() ? "(unknown)" : map.c_str());
    if (g_patchedCreated.load() == 0)
        ImGui::TextColored(yellow, "No patched wind shaders loaded. Install the wind shader bundle (wind_patch.py) "
                                   "and restart the game.");
    if (!g_enabled.load())
        ImGui::TextColored(yellow, "Foliage is off ([Foliage] Enabled=0).");
    ImGui::TextColored(muted, "%s / %s: previous / next piece while playing.  %s: %s.", KeyText(g_prevKey).c_str(),
        KeyText(g_nextKey).c_str(), menu::HotkeyName().c_str(),
        interactive ? "back to the game (window stays)" : "edit the sliders");
    ImGui::Separator();

    const uint64_t sel = g_selected.load();
    int index = -1;
    for (size_t i = 0; i < g_list.size(); ++i)
        if (g_list[i].key == sel)
            index = static_cast<int>(i);
    Seen cur;
    bool haveCur = false;
    if (sel)
    {
        std::lock_guard lock(g_seenMutex);
        const auto found = g_seen.find(sel);
        if (found != g_seen.end())
        {
            cur = found->second;
            haveCur = true;
        }
    }
    ImGui::Text("Wind-shaded pieces on screen: %d", static_cast<int>(g_list.size()));
    if (interactive)
    {
        ImGui::SameLine();
        if (ImGui::SmallButton("< Prev"))
            Select(-1);
        ImGui::SameLine();
        if (ImGui::SmallButton("Next >"))
            Select(+1);
    }
    bool hl = g_highlight.load(), tint = g_tintAll.load();
    ImGui::BeginDisabled(!interactive);
    if (ImGui::Checkbox("Highlight selected", &hl))
        g_highlight = hl;
    ImGui::SameLine();
    if (ImGui::Checkbox("Tint all wind pieces", &tint))
        g_tintAll = tint;
    ImGui::EndDisabled();

    if (!haveCur)
    {
        ImGui::TextColored(muted, sel ? "Selected piece is not drawn right now." : "No piece selected: press %s.",
            KeyText(g_nextKey).c_str());
    }
    else
    {
        Params p;
        bool saved = false, live = false;
        std::string savedMap;
        {
            std::shared_lock lock(g_paramMutex);
            if (const auto l = g_live.find(sel); l != g_live.end())
            {
                p = l->second;
                live = true;
            }
            if (const auto s = g_saved.find(sel); s != g_saved.end())
            {
                if (!live)
                    p = s->second.p;
                saved = true;
                savedMap = s->second.map;
            }
        }
        ImGui::Text("Piece %d of %d   %s", index + 1, static_cast<int>(g_list.size()), Hex(sel).c_str());
        ImGui::TextColored(muted, "%.1f m away, %u indices, %u passes/frame%s", cur.dist, cur.indexCount, cur.passes,
            cur.persistent ? "" : "  (no stable id: cannot be saved)");
        if (cur.haveWind)
            ImGui::TextColored(muted, "Vanilla wind: dir %.2f %.2f  speed %.2f  strength %.2f  vert %.2f  phase %.2f",
                cur.wind[0], cur.wind[1], cur.wind[2], cur.wind[5], cur.wind[6], cur.wind[7]);
        if (live)
            ImGui::TextColored(yellow, "Unsaved changes");
        else if (saved)
            ImGui::TextColored(green, "Saved (%s)", savedMap.c_str());
        else
            ImGui::TextColored(muted, "Vanilla");

        ImGui::BeginDisabled(!interactive);
        Params e = p;
        bool changed = false;
        changed |= SliderRow("Speed", &e.speed, 0.0f, 3.0f, "%.2fx", "How fast the sway cycles (1 = vanilla).");
        changed |= SliderRow("Strength", &e.strength, 0.0f, 4.0f, "%.2fx", "How far the leaves move (1 = vanilla).");
        changed |= SliderRow("Vertical", &e.vert, 0.0f, 4.0f, "%.2fx", "Up-and-down part of the motion.");
        changed |= SliderRow("Phase spread", &e.phase, 0.0f, 4.0f, "%.2fx",
            "How much different vertices are out of step (per-vertex phase offset).");
        changed |= SliderRow("Time offset", &e.timeOffset, -20.0f, 20.0f, "%.2f",
            "Shifts this piece's sway in time, so neighbours do not move in lockstep.");
        changed |= ImGui::Checkbox("Override wind direction", &e.dirOverride);
        if (e.dirOverride && !p.dirOverride && cur.haveWind)
        {
            e.angle = std::atan2(cur.wind[1], cur.wind[0]) * 180.0f / kPi;
            if (e.angle < 0.0f)
                e.angle += 360.0f;
            e.dirScale = 1.0f;
        }
        ImGui::BeginDisabled(!e.dirOverride);
        changed |= SliderRow("Direction", &e.angle, 0.0f, 360.0f, "%.0f deg", "Wind heading (0 = +X, 90 = +Z).");
        changed |= SliderRow("Direction strength", &e.dirScale, 0.0f, 3.0f, "%.2f",
            "Length of the wind vector (scales the horizontal sway and the travelling wave).");
        ImGui::EndDisabled();
        if (changed)
        {
            std::unique_lock lock(g_paramMutex);
            g_live[sel] = e;
            g_haveParams = true;
        }

        ImGui::BeginDisabled(!cur.persistent || map.empty());
        if (ImGui::Button("Save for this map"))
        {
            const std::wstring section = Widen(map);
            const std::wstring k = Widen(Hex(sel));
            const bool ok = WritePrivateProfileStringW(section.c_str(), k.c_str(), FormatParams(e).c_str(),
                                g_ini.c_str()) != FALSE;
            wchar_t info[160];
            swprintf_s(info, L"%u indices, start %u, stride %u, vb %u bytes", cur.indexCount, cur.startIndex,
                cur.stride, cur.vbBytes);
            WritePrivateProfileStringW(section.c_str(), (k + L"_info").c_str(), info, g_ini.c_str());
            if (ok)
            {
                std::unique_lock lock(g_paramMutex);
                g_saved[sel] = Saved{ e, map };
                g_live.erase(sel);
                g_haveParams = true;
            }
            Note(ok ? "Saved to dsr_foliage.ini [" + map + "]" : "Save failed");
            Log((ok ? "saved " : "save FAILED ") + Hex(sel) + " [" + map + "] " + Narrow(FormatParams(e)));
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!live);
        if (ImGui::Button("Revert"))
        {
            std::unique_lock lock(g_paramMutex);
            g_live.erase(sel);
            g_haveParams = !g_saved.empty() || !g_live.empty();
            Note("Reverted to the saved values");
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!live && !saved);
        if (ImGui::Button("Reset to vanilla"))
        {
            std::string from;
            {
                std::unique_lock lock(g_paramMutex);
                g_live.erase(sel);
                if (const auto s = g_saved.find(sel); s != g_saved.end())
                {
                    from = s->second.map;
                    g_saved.erase(s);
                }
                g_haveParams = !g_saved.empty() || !g_live.empty();
            }
            if (!from.empty())
            {
                const std::wstring section = Widen(from), k = Widen(Hex(sel));
                WritePrivateProfileStringW(section.c_str(), k.c_str(), nullptr, g_ini.c_str());
                WritePrivateProfileStringW(section.c_str(), (k + L"_info").c_str(), nullptr, g_ini.c_str());
            }
            Note(from.empty() ? "Back to vanilla" : "Removed from [" + from + "]");
        }
        ImGui::EndDisabled();
        ImGui::EndDisabled(); // !interactive
    }

    ImGui::Separator();
    if (interactive)
    {
        if (ImGui::Button("Back to settings"))
            result = 1;
        ImGui::SameLine();
        if (ImGui::Button("Exit Foliage mode"))
            result = 2;
    }
    if (!g_note.empty() && NowMs() - g_noteAt < 3000)
    {
        if (interactive)
            ImGui::SameLine();
        ImGui::TextColored(green, "%s", g_note.c_str());
    }
    ImGui::End();
    if (!open)
        result = 2;
    return result;
}
} // namespace
} // namespace foliage
