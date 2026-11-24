// QLOC renderer debug variables from dsr_lights.ini [DebugVars] (include/dbgvars.h).
#include "dbgvars.h"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <sstream>

namespace dbgvars
{
namespace
{
constexpr uintptr_t kTableRva = 0x1A2A160, kTableStride = 0x70;
constexpr int kTableLen = 28;
constexpr uintptr_t kGIEnvLightModeRva = 0x1A2A0F4; // uint8, default 1

LogFn g_log = nullptr;
std::filesystem::path g_ini;
std::filesystem::file_time_type g_iniTime{};
int g_giEnvLightMode = -1; // -1 = leave
int g_verified = 0;        // 0 = not yet, 1 = ok, -1 = mismatch (never write)
int g_lastApplied = -2;

void Log(const std::string& s)
{
    if (g_log)
        g_log("[dbgvars] " + s);
}

bool Readable(const void* p, size_t n)
{
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;
    return reinterpret_cast<uintptr_t>(p) + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

// The exe's m_dbg table lists m_dbgGIEnvLightMode with a pointer to base + kGIEnvLightModeRva.
int Verify()
{
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    for (int i = 0; i < kTableLen; ++i)
    {
        const auto e = base + kTableRva + i * kTableStride;
        if (!Readable(reinterpret_cast<const void*>(e), kTableStride))
            return 0; // not mapped / not unpacked yet: try again later
        const auto* name = reinterpret_cast<const wchar_t*>(e);
        if (wcsncmp(name, L"m_dbgGIEnvLightMode", 0x30) == 0)
        {
            const auto ptr = *reinterpret_cast<const uintptr_t*>(e + 0x68);
            return ptr == base + kGIEnvLightModeRva ? 1 : -1;
        }
    }
    return -1;
}

void ReadIni(bool force)
{
    std::error_code ec;
    const bool exists = std::filesystem::exists(g_ini, ec);
    const auto t = exists ? std::filesystem::last_write_time(g_ini, ec) : std::filesystem::file_time_type{};
    if (!force && t == g_iniTime)
        return;
    g_iniTime = t;
    const int v = exists ? static_cast<int>(GetPrivateProfileIntW(L"DebugVars", L"GIEnvLightMode", -1, g_ini.c_str())) : -1;
    if (v != g_giEnvLightMode)
    {
        g_giEnvLightMode = v < 0 ? -1 : (v ? 1 : 0);
        std::ostringstream s;
        s << "configured: GIEnvLightMode " << g_giEnvLightMode << (g_giEnvLightMode < 0 ? " (leave the game's value)" : "");
        Log(s.str());
        g_lastApplied = -2;
    }
}

void Apply()
{
    if (g_giEnvLightMode < 0 || g_verified < 0)
        return;
    if (g_verified == 0)
    {
        g_verified = Verify();
        if (g_verified < 0)
        {
            Log("m_dbg table does not list m_dbgGIEnvLightMode at the expected address: other exe build, not writing");
            return;
        }
        if (g_verified == 0)
            return;
    }
    auto* p = reinterpret_cast<volatile uint8_t*>(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + kGIEnvLightModeRva);
    const uint8_t want = static_cast<uint8_t>(g_giEnvLightMode);
    if (*p != want)
    {
        const int before = *p;
        *p = want;
        if (g_lastApplied != g_giEnvLightMode)
        {
            std::ostringstream s;
            s << "GIEnvLightMode " << before << " -> " << int(want);
            Log(s.str());
        }
    }
    g_lastApplied = g_giEnvLightMode;
}
} // namespace

void Configure(const std::filesystem::path& root, LogFn log)
{
    g_log = log;
    g_ini = root / "dsr_lights.ini";
    ReadIni(true);
}

void OnPresent()
{
    static uint64_t frame = 0;
    if (frame++ % 30 != 0)
        return;
    ReadIni(false);
    Apply();
}
} // namespace dbgvars
