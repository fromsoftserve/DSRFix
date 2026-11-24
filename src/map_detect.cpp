// Current-map detection for the per-map settings profiles. See include/map_detect.h.

#include "map_detect.h"

#include "bonfire.h"
#include "map_names.h"
#include "menu.h"

#include <MinHook.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <mutex>
#include <vector>

namespace mapdetect
{
namespace
{
struct MapRoom
{
    int map; // index into maps::kMaps
    float minX, minY, minZ, maxX, maxY, maxZ;
};
#include "map_rooms.inc"

constexpr uint64_t kTickMs = 250;
constexpr uint64_t kStableMs = 1500;  // a map must hold this long before the menu hears of it (room borders)
constexpr uint64_t kSettleMs = 1000;  // after a loading screen
constexpr uint64_t kPreLoadMs = 3000; // MSBs opened this long before the player pointer went null count for that load

LogFn g_log = nullptr;
bool g_enabled = false;

void Log(const std::string& s)
{
    if (g_log)
        g_log("[maps] " + s);
}

// Offline test (tools/map_detect_test): a fake clock and a fake player position instead of the game's.
uint64_t g_fakeNow = 0;
bool g_fake = false;
bool g_fakeLoaded = false;
float g_fakePos[3]{};

uint64_t NowMs() { return g_fakeNow ? g_fakeNow : GetTickCount64(); }

std::string Hex(uint64_t v)
{
    char t[32];
    std::snprintf(t, sizeof(t), "0x%llX", static_cast<unsigned long long>(v));
    return t;
}

std::string MapText(int index)
{
    if (index < 0 || index >= maps::kMapCount)
        return "unknown";
    return std::string(maps::kMaps[index].key) + " (" + maps::kMaps[index].name + ")";
}

std::string PosText(const float p[3])
{
    char t[96];
    std::snprintf(t, sizeof(t), "(%.1f, %.1f, %.1f)", p[0], p[1], p[2]);
    return t;
}

// ---------------------------------------------------------------------------------------------------------
// Room lookup: the smallest room box (of the maps in `pool`, a bit per map) that contains p; -1 = none.

int Classify(const float p[3], uint32_t pool)
{
    int best = -1;
    float bestVolume = 0.0f;
    for (const MapRoom& r : kMapRooms)
    {
        if (!(pool & (1u << r.map)))
            continue;
        if (p[0] < r.minX || p[0] > r.maxX || p[1] < r.minY || p[1] > r.maxY || p[2] < r.minZ || p[2] > r.maxZ)
            continue;
        const float volume = (r.maxX - r.minX) * (r.maxY - r.minY) * (r.maxZ - r.minZ);
        if (best < 0 || volume < bestVolume)
        {
            best = r.map;
            bestVolume = volume;
        }
    }
    return best;
}

// ---------------------------------------------------------------------------------------------------------
// MSB loads (any thread)

struct MsbOpen
{
    int map;
    uint64_t time;
};
std::mutex g_msbMutex;
std::vector<MsbOpen> g_msbOpens; // since the last loading screen started (minus kPreLoadMs)
std::atomic_uint32_t g_msbLogged{ 0 };

using CreateFileWFn = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using CreateFileAFn = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
CreateFileWFn o_CreateFileW = nullptr;
CreateFileAFn o_CreateFileA = nullptr;

// "...\MapStudio\m10_01_00_00.msb" -> map index (variants map to their mAA_BB entry)
int ParseMsb(LPCWSTR path)
{
    if (!path)
        return -1;
    const size_t n = std::wcslen(path);
    if (n < 16 || _wcsicmp(path + n - 4, L".msb") != 0)
        return -1;
    const wchar_t* name = path + n - 16; // m10_01_00_00.msb
    if ((name[0] != L'm' && name[0] != L'M') || name[3] != L'_' || name[6] != L'_')
        return -1;
    auto digit2 = [](const wchar_t* p) {
        return (p[0] >= L'0' && p[0] <= L'9' && p[1] >= L'0' && p[1] <= L'9') ? (p[0] - L'0') * 10 + (p[1] - L'0') : -1;
    };
    const int a = digit2(name + 1), b = digit2(name + 4);
    if (a < 0 || b < 0)
        return -1;
    for (int i = 0; i < maps::kMapCount; ++i)
        if (maps::kMaps[i].area == a && maps::kMaps[i].block == b)
            return i;
    return -1;
}

// Every file the game opens (CreateFileW/A, ours or the bonfire module's hook). The same MSB again within 1 s
// (A -> W forwarding, retries) is one open.
void OnFileOpen(LPCWSTR name)
{
    const int map = ParseMsb(name);
    if (map < 0)
        return;
    {
        std::lock_guard lock(g_msbMutex);
        const uint64_t now = NowMs();
        if (!g_msbOpens.empty() && g_msbOpens.back().map == map && now - g_msbOpens.back().time < 1000)
            return;
        g_msbOpens.push_back({ map, now });
    }
    if (g_msbLogged.fetch_add(1) < 400)
        Log("MSB opened: " + MapText(map));
}

HANDLE WINAPI H_CreateFileW(LPCWSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disposition,
    DWORD flags, HANDLE templ)
{
    OnFileOpen(name);
    return o_CreateFileW(name, access, share, sa, disposition, flags, templ);
}

HANDLE WINAPI H_CreateFileA(LPCSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disposition,
    DWORD flags, HANDLE templ)
{
    wchar_t wide[MAX_PATH * 2]{};
    if (name && MultiByteToWideChar(CP_ACP, 0, name, -1, wide, static_cast<int>(std::size(wide))) > 0)
        OnFileOpen(wide);
    return o_CreateFileA(name, access, share, sa, disposition, flags, templ);
}

bool HookApi(HMODULE module, const char* name, void* detour, void** original)
{
    void* target = module ? reinterpret_cast<void*>(GetProcAddress(module, name)) : nullptr;
    const MH_STATUS created = target ? MH_CreateHook(target, detour, original) : MH_ERROR_FUNCTION_NOT_FOUND;
    const MH_STATUS enabled = created == MH_OK ? MH_EnableHook(target) : created;
    if (enabled != MH_OK)
        Log(std::string(name) + " hook failed (" + MH_StatusToString(enabled) + ")");
    return enabled == MH_OK;
}

// ---------------------------------------------------------------------------------------------------------
// Player position: WorldChrManImp -> +0x68 PlayerIns -> +0x68 -> +0x28 -> floats at +0x10 (SoulMemory / DSR-Gadget
// chain for DSR 1.03; null on loading screens and the title screen)

bool SafeRead(uintptr_t address, void* out, size_t size)
{
    if (address < 0x10000)
        return false;
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(address), out, size, &got) && got == size;
}

uintptr_t ReadPtr(uintptr_t address)
{
    uintptr_t v = 0;
    return SafeRead(address, &v, sizeof(v)) ? v : 0;
}

// Finds a RIP-relative "mov reg, [rip+disp32]" (disp at +3, 7 bytes) and returns the global it reads.
uintptr_t ScanRelative(const char* pattern)
{
    std::vector<int> bytes;
    for (const char* p = pattern; *p;)
    {
        while (*p == ' ')
            ++p;
        if (!*p)
            break;
        if (*p == '?')
        {
            bytes.push_back(-1);
            while (*p == '?')
                ++p;
        }
        else
        {
            bytes.push_back(static_cast<int>(std::strtoul(p, nullptr, 16)));
            p += 2;
        }
    }
    const auto module = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
    const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(module + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    constexpr DWORD kReadable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
        PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    for (unsigned s = 0; s < nt->FileHeader.NumberOfSections; ++s, ++section)
    {
        if ((section->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0)
            continue;
        const uint8_t* const sectionEnd = module + section->VirtualAddress + section->Misc.VirtualSize;
        // The exe is packed: scan only committed, readable regions (a match across two regions is not found).
        for (const uint8_t* region = module + section->VirtualAddress; region < sectionEnd;)
        {
            MEMORY_BASIC_INFORMATION mbi{};
            if (!VirtualQuery(region, &mbi, sizeof(mbi)) || mbi.RegionSize == 0)
                break;
            const uint8_t* const regionEnd =
                std::min(sectionEnd, static_cast<const uint8_t*>(mbi.BaseAddress) + mbi.RegionSize);
            const bool readable = mbi.State == MEM_COMMIT && (mbi.Protect & kReadable) && !(mbi.Protect & PAGE_GUARD);
            const size_t size = static_cast<size_t>(regionEnd - region);
            for (size_t i = 0; readable && i + bytes.size() <= size; ++i)
            {
                bool match = true;
                for (size_t k = 0; k < bytes.size(); ++k)
                    if (bytes[k] >= 0 && region[i + k] != bytes[k])
                    {
                        match = false;
                        break;
                    }
                if (!match)
                    continue;
                int32_t disp = 0;
                std::memcpy(&disp, region + i + 3, 4);
                return reinterpret_cast<uintptr_t>(region + i + 7) + static_cast<intptr_t>(disp);
            }
            region = regionEnd;
        }
    }
    return 0;
}

uintptr_t g_worldChrGlobal = 0;
int g_scanAttempts = 0;
uint64_t g_lastScan = 0;

void ResolveGlobals()
{
    if (g_fake || g_worldChrGlobal || g_scanAttempts >= 5 || NowMs() - g_lastScan < 3000)
        return;
    g_lastScan = NowMs();
    ++g_scanAttempts;
    // SoulMemory (DSR) and DSR-Gadget patterns for the WorldChrManImp static.
    const uintptr_t a = ScanRelative("48 8b 0d ? ? ? ? 0f 28 f1 48 85 c9 74 ? 48 89 7c");
    const uintptr_t b = ScanRelative("48 8B 05 ? ? ? ? 48 8B 48 68 48 85 C9 0F 84 ? ? ? ? 48 39 5E 10 0F 84 ? ? ? ? 48");
    g_worldChrGlobal = a ? a : b;
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (g_worldChrGlobal)
        Log("WorldChrManImp static at exe+" + Hex(g_worldChrGlobal - base) + " (patterns: " + (a ? Hex(a - base) : "-") +
            ", " + (b ? Hex(b - base) : "-") + (a && b && a != b ? ": DISAGREE, using the first" : "") + ")");
    else if (g_scanAttempts == 1)
        Log("WorldChrManImp pattern not found (attempt 1 of 5)");
    else if (g_scanAttempts == 5)
        Log("WorldChrManImp pattern not found after 5 attempts: map detection is off for this session (no automatic "
            "profile switching; the menu's map dropdown still works)");
}

// false = no player (loading screen, title screen) or an unreadable / non-finite position
bool PlayerPosition(float pos[3])
{
    if (g_fake)
    {
        std::memcpy(pos, g_fakePos, sizeof(g_fakePos));
        return g_fakeLoaded;
    }
    if (!g_worldChrGlobal)
        return false;
    const uintptr_t man = ReadPtr(g_worldChrGlobal);
    const uintptr_t player = man ? ReadPtr(man + 0x68) : 0;
    const uintptr_t ctrl = player ? ReadPtr(player + 0x68) : 0;
    const uintptr_t posData = ctrl ? ReadPtr(ctrl + 0x28) : 0;
    if (!posData || !SafeRead(posData + 0x10, pos, sizeof(float) * 3))
        return false;
    return std::isfinite(pos[0]) && std::isfinite(pos[1]) && std::isfinite(pos[2]) &&
        std::fabs(pos[0]) < 1e5f && std::fabs(pos[1]) < 1e5f && std::fabs(pos[2]) < 1e5f;
}

// ---------------------------------------------------------------------------------------------------------
// State machine (Present thread)

uint64_t g_lastTick = 0;
bool g_playerValid = false;
uint64_t g_playerSince = 0;
uint64_t g_nullSince = 0;
int g_pending = -1; // result waiting to be stable
uint64_t g_pendingSince = 0;
int g_reported = -1;
uint64_t g_lastOutsideLog = 0;

uint32_t LoadedMaps()
{
    std::lock_guard lock(g_msbMutex);
    uint32_t bits = 0;
    const uint64_t from = g_nullSince > kPreLoadMs ? g_nullSince - kPreLoadMs : 0;
    for (const MsbOpen& o : g_msbOpens)
        if (o.time >= from)
            bits |= 1u << o.map;
    return bits;
}

std::string MapList(uint32_t bits)
{
    std::string s;
    for (int i = 0; i < maps::kMapCount; ++i)
        if (bits & (1u << i))
            s += (s.empty() ? "" : " ") + std::string(maps::kMaps[i].key);
    return s.empty() ? "none seen" : s;
}
} // namespace

bool PlayerWorldPosition(float pos[3])
{
    return PlayerPosition(pos);
}

void Configure(const std::filesystem::path& root, LogFn log)
{
    g_log = log;
    const std::wstring menuIni = (root / "dsr_menu.ini").wstring();
    wchar_t buffer[128]{};
    GetPrivateProfileStringW(L"Menu", L"Enabled", L"1", buffer, 128, menuIni.c_str());
    const bool menuOn = std::wcstol(buffer, nullptr, 10) != 0;
    GetPrivateProfileStringW(L"Profiles", L"Enabled", L"1", buffer, 128, menuIni.c_str());
    const bool profilesOn = std::wcstol(buffer, nullptr, 10) != 0;
    GetPrivateProfileStringW(L"Profiles", L"Detect", L"1", buffer, 128, menuIni.c_str());
    g_enabled = menuOn && profilesOn && std::wcstol(buffer, nullptr, 10) != 0;
    if (!g_enabled)
    {
        Log("off (dsr_menu.ini [Menu] Enabled / [Profiles] Enabled / Detect)");
        return;
    }
    Log("player position + " + std::to_string(std::size(kMapRooms)) + " map room boxes (.mcp) name the current map");
    if (bonfire::SetCreateFileObserver(&OnFileOpen))
        Log("MSB loads seen through the bonfire module's CreateFile hook");
    else
    {
        HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
        if (!kb)
            kb = GetModuleHandleW(L"kernel32.dll");
        const bool w = HookApi(kb, "CreateFileW", reinterpret_cast<void*>(&H_CreateFileW), reinterpret_cast<void**>(&o_CreateFileW));
        HookApi(kb, "CreateFileA", reinterpret_cast<void*>(&H_CreateFileA), reinterpret_cast<void**>(&o_CreateFileA));
        if (!w)
            Log("MSB loads are not seen (CreateFileW not hooked): every map's rooms are searched");
    }
    g_nullSince = NowMs();
}

void Tick()
{
    if (!g_enabled)
        return;
    const uint64_t now = NowMs();
    if (now - g_lastTick < kTickMs)
        return;
    g_lastTick = now;
    ResolveGlobals();

    float pos[3]{};
    if (!PlayerPosition(pos))
    {
        if (g_playerValid)
        {
            g_playerValid = false;
            g_nullSince = now;
            std::lock_guard lock(g_msbMutex);
            const uint64_t from = now > kPreLoadMs ? now - kPreLoadMs : 0;
            g_msbOpens.erase(std::remove_if(g_msbOpens.begin(), g_msbOpens.end(), [&](const MsbOpen& o) { return o.time < from; }),
                g_msbOpens.end());
        }
        g_pending = -1;
        return;
    }
    const uint32_t loaded = LoadedMaps();
    if (!g_playerValid)
    {
        g_playerValid = true;
        g_playerSince = now;
        Log("player loaded at " + PosText(pos) + " after " + std::to_string((now - g_nullSince) / 1000) +
            " s; maps loaded: " + MapList(loaded));
    }
    if (now - g_playerSince < kSettleMs)
        return;

    // Only maps the game has loaded (other worlds share coordinates: the Painted World lies inside Anor Londo's
    // box); every map when no MSB load was seen. Outside every room: keep the last map.
    const uint32_t all = (1u << maps::kMapCount) - 1u;
    const int map = Classify(pos, loaded ? loaded : all);
    if (map < 0)
    {
        if (now - g_lastOutsideLog > 30000)
        {
            g_lastOutsideLog = now;
            Log("player at " + PosText(pos) + " is in no room of the loaded maps (" + MapList(loaded) +
                "); keeping " + MapText(g_reported));
        }
        g_pending = -1;
        return;
    }
    if (map != g_pending)
    {
        g_pending = map;
        g_pendingSince = now;
        return;
    }
    if (map == g_reported || now - g_pendingSince < kStableMs)
        return;
    g_reported = map;
    Log("current map: " + MapText(map) + " at " + PosText(pos));
    menu::SetCurrentMap(maps::kMaps[map].key);
}

namespace test
{
void UseFake(bool on)
{
    g_fake = on;
    g_enabled = on;
}
void SetNow(uint64_t ms) { g_fakeNow = ms; }
void SetPlayer(bool loaded, float x, float y, float z)
{
    g_fakeLoaded = loaded;
    g_fakePos[0] = x;
    g_fakePos[1] = y;
    g_fakePos[2] = z;
}
void MsbOpened(const wchar_t* path) { OnFileOpen(path); }
int ParseMsbPath(const wchar_t* path) { return ParseMsb(path); }
int ClassifyPoint(float x, float y, float z, uint32_t pool)
{
    const float p[3]{ x, y, z };
    return Classify(p, pool);
}
int RoomCount() { return static_cast<int>(std::size(kMapRooms)); }
} // namespace test
} // namespace mapdetect
