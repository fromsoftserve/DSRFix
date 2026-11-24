#include "bonfire.h"

#include <windows.h>
#include <MinHook.h>

#include <atomic>
#include <cwctype>
#include <iterator>
#include <mutex>
#include <string>

// PTDE bonfire effects: file redirect for sfx\FRPG_SfxBnd_CommonEffects.ffxbnd.dcx (see bonfire.h).
// The game reaches the file through its virtual path "ffxbnd:/FRPG_SfxBnd_CommonEffects.ffxbnd" (alias
// dvdbnd0:/sfx, ".dcx" appended) and finally opens it with the Win32 file APIs. Every path whose file name is
// FRPG_SfxBnd_CommonEffects.ffxbnd.dcx (any case, either slash) is served from
// FRPG_SfxBnd_CommonEffects_ptdebonfire.ffxbnd.dcx in the same folder, when that file exists there.
// Nothing else is touched.
namespace bonfire
{
namespace
{
constexpr const wchar_t* kVanillaName = L"frpg_sfxbnd_commoneffects.ffxbnd.dcx";
constexpr const wchar_t* kVariantName = L"FRPG_SfxBnd_CommonEffects_ptdebonfire.ffxbnd.dcx";

LogFn g_log = nullptr;
std::once_flag g_once;
std::atomic<int> g_redirects{ 0 };
std::atomic<void (*)(const wchar_t*)> g_openObserver{ nullptr }; // map_detect: sees every CreateFileW name
bool g_createFileHooked = false;

using CreateFileWFn = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using CreateFileAFn = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using GetFileAttributesWFn = DWORD(WINAPI*)(LPCWSTR);
using GetFileAttributesExWFn = BOOL(WINAPI*)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
using FindFirstFileWFn = HANDLE(WINAPI*)(LPCWSTR, LPWIN32_FIND_DATAW);
using FindFirstFileExWFn = HANDLE(WINAPI*)(LPCWSTR, FINDEX_INFO_LEVELS, LPVOID, FINDEX_SEARCH_OPS, LPVOID, DWORD);

CreateFileWFn g_createFileW = nullptr;
CreateFileAFn g_createFileA = nullptr;
GetFileAttributesWFn g_getFileAttributesW = nullptr;
GetFileAttributesExWFn g_getFileAttributesExW = nullptr;
FindFirstFileExWFn g_findFirstFileExW = nullptr;
FindFirstFileWFn g_findFirstFileW = nullptr;

bool IsSeparator(wchar_t c)
{
    return c == L'\\' || c == L'/';
}

// The redirected path when `path` names the vanilla common-effects bnd, else empty.
std::wstring Redirect(const wchar_t* path)
{
    if (!path)
        return {};
    const size_t length = wcslen(path);
    const size_t name = wcslen(kVanillaName);
    if (length < name)
        return {};
    const size_t nameStart = length - name;
    for (size_t i = 0; i < name; ++i)
        if (std::towlower(path[nameStart + i]) != kVanillaName[i])
            return {};
    // whole file name only (the name is unique; the folder form is whatever the game's resolver produced)
    if (nameStart > 0 && !IsSeparator(path[nameStart - 1]) && path[nameStart - 1] != L':')
        return {};
    std::wstring result(path, nameStart);
    result += kVariantName;
    // only where the variant sits next to the file asked for (another copy elsewhere is left alone)
    const DWORD attributes = g_getFileAttributesW ? g_getFileAttributesW(result.c_str())
                                                  : GetFileAttributesW(result.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY))
        return {};
    return result;
}

std::string Narrow(const std::wstring& text)
{
    if (text.empty())
        return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0,
        nullptr, nullptr);
    std::string result(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(), size, nullptr,
        nullptr);
    return result;
}

void Note(const char* api, const wchar_t* from, const std::wstring& to)
{
    const int n = ++g_redirects;
    if (g_log && n <= 8)
        g_log(std::string("Bonfire: ") + api + " " + Narrow(from) + " -> " + Narrow(to));
}

HANDLE WINAPI CreateFileWHook(LPCWSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security,
    DWORD disposition, DWORD flags, HANDLE templateFile)
{
    if (const auto observer = g_openObserver.load(std::memory_order_acquire))
        observer(name);
    const std::wstring redirected = Redirect(name);
    if (redirected.empty())
        return g_createFileW(name, access, share, security, disposition, flags, templateFile);
    Note("CreateFileW", name, redirected);
    return g_createFileW(redirected.c_str(), access, share, security, disposition, flags, templateFile);
}

HANDLE WINAPI CreateFileAHook(LPCSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security,
    DWORD disposition, DWORD flags, HANDLE templateFile)
{
    if (name)
    {
        wchar_t wide[MAX_PATH * 2]{};
        if (MultiByteToWideChar(CP_ACP, 0, name, -1, wide, static_cast<int>(std::size(wide))) > 0)
        {
            if (const auto observer = g_openObserver.load(std::memory_order_acquire))
                observer(wide);
            const std::wstring redirected = Redirect(wide);
            if (!redirected.empty())
            {
                Note("CreateFileA", wide, redirected);
                return g_createFileW(redirected.c_str(), access, share, security, disposition, flags, templateFile);
            }
        }
    }
    return g_createFileA(name, access, share, security, disposition, flags, templateFile);
}

DWORD WINAPI GetFileAttributesWHook(LPCWSTR name)
{
    const std::wstring redirected = Redirect(name);
    return g_getFileAttributesW(redirected.empty() ? name : redirected.c_str());
}

BOOL WINAPI GetFileAttributesExWHook(LPCWSTR name, GET_FILEEX_INFO_LEVELS level, LPVOID info)
{
    const std::wstring redirected = Redirect(name);
    return g_getFileAttributesExW(redirected.empty() ? name : redirected.c_str(), level, info);
}

// Find results carry the name the game asked for (sizes and times are the variant's).
void ReportAskedName(const wchar_t* name, WIN32_FIND_DATAW* found)
{
    const wchar_t* asked = name + wcslen(name) - wcslen(kVanillaName);
    wcsncpy_s(found->cFileName, asked, _TRUNCATE);
    found->cAlternateFileName[0] = L'\0';
}

HANDLE WINAPI FindFirstFileExWHook(LPCWSTR name, FINDEX_INFO_LEVELS level, LPVOID data, FINDEX_SEARCH_OPS op,
    LPVOID filter, DWORD flags)
{
    const std::wstring redirected = Redirect(name);
    if (redirected.empty())
        return g_findFirstFileExW(name, level, data, op, filter, flags);
    Note("FindFirstFileExW", name, redirected);
    const HANDLE handle = g_findFirstFileExW(redirected.c_str(), level, data, op, filter, flags);
    if (handle != INVALID_HANDLE_VALUE && data && level != FindExInfoMaxInfoLevel)
        ReportAskedName(name, static_cast<WIN32_FIND_DATAW*>(data));
    return handle;
}

HANDLE WINAPI FindFirstFileWHook(LPCWSTR name, LPWIN32_FIND_DATAW data)
{
    const std::wstring redirected = Redirect(name);
    if (redirected.empty())
        return g_findFirstFileW(name, data);
    Note("FindFirstFileW", name, redirected);
    const HANDLE handle = g_findFirstFileW(redirected.c_str(), data);
    if (handle != INVALID_HANDLE_VALUE && data)
        ReportAskedName(name, data);
    return handle;
}

bool Hook(HMODULE module, const char* name, void* detour, void** original)
{
    void* target = module ? reinterpret_cast<void*>(GetProcAddress(module, name)) : nullptr;
    if (!target)
    {
        g_log(std::string("Bonfire: ") + name + " not found; not hooked.");
        return false;
    }
    const MH_STATUS created = MH_CreateHook(target, detour, original);
    if (created != MH_OK)
    {
        g_log(std::string("Bonfire: MH_CreateHook failed for ") + name + ": " + MH_StatusToString(created));
        return false;
    }
    return true;
}

void InstallOnce(const std::filesystem::path& root)
{
    const std::wstring ini = (root / L"dsr_bonfire.ini").wstring();
    const bool enabled = GetPrivateProfileIntW(L"Bonfire", L"PTDEBonfire", 0, ini.c_str()) != 0;
    if (!enabled)
    {
        g_log("Bonfire: PTDEBonfire=0, DSR's own bonfire effects (no file hook).");
        return;
    }
    const std::filesystem::path variant = root / L"sfx" / kVariantName;
    std::error_code error;
    if (!std::filesystem::is_regular_file(variant, error))
    {
        g_log("Bonfire: PTDEBonfire=1 but " + Narrow(variant.wstring()) +
              " is missing; DSR's own bonfire effects are used.");
        return;
    }
    const MH_STATUS initialized = MH_Initialize();
    if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED)
    {
        g_log(std::string("Bonfire: MH_Initialize failed: ") + MH_StatusToString(initialized));
        return;
    }
    // KernelBase holds the implementations the kernel32 exports forward to, so one hook covers both import styles.
    HMODULE base = GetModuleHandleW(L"kernelbase.dll");
    if (!base)
        base = GetModuleHandleW(L"kernel32.dll");
    struct Entry { const char* name; void* detour; void** original; };
    const Entry entries[] = {
        { "CreateFileW", reinterpret_cast<void*>(&CreateFileWHook), reinterpret_cast<void**>(&g_createFileW) },
        { "CreateFileA", reinterpret_cast<void*>(&CreateFileAHook), reinterpret_cast<void**>(&g_createFileA) },
        { "GetFileAttributesW", reinterpret_cast<void*>(&GetFileAttributesWHook),
            reinterpret_cast<void**>(&g_getFileAttributesW) },
        { "GetFileAttributesExW", reinterpret_cast<void*>(&GetFileAttributesExWHook),
            reinterpret_cast<void**>(&g_getFileAttributesExW) },
        { "FindFirstFileExW", reinterpret_cast<void*>(&FindFirstFileExWHook),
            reinterpret_cast<void**>(&g_findFirstFileExW) },
        { "FindFirstFileW", reinterpret_cast<void*>(&FindFirstFileWHook),
            reinterpret_cast<void**>(&g_findFirstFileW) },
    };
    constexpr int kCount = static_cast<int>(std::size(entries));
    void* targets[kCount]{};
    for (int i = 0; i < kCount; ++i)
    {
        // CreateFileW is the one that matters; A/attribute/find hooks are best effort
        if (Hook(base, entries[i].name, entries[i].detour, entries[i].original))
        {
            targets[i] = reinterpret_cast<void*>(GetProcAddress(base, entries[i].name));
        }
        else if (i == 0)
        {
            g_log("Bonfire: CreateFileW could not be hooked; DSR's own bonfire effects are used.");
            return;
        }
    }
    int enabledCount = 0;
    for (int i = 0; i < kCount; ++i)
    {
        if (!targets[i])
            continue;
        const MH_STATUS status = MH_EnableHook(targets[i]);
        if (status == MH_OK)
        {
            ++enabledCount;
            g_createFileHooked |= i == 0;
        }
        else
            g_log(std::string("Bonfire: MH_EnableHook failed for ") + entries[i].name + ": " +
                  MH_StatusToString(status));
    }
    g_log("Bonfire: PTDEBonfire=1, " + std::to_string(enabledCount) + "/" + std::to_string(kCount) + " file hooks on; serving " +
          Narrow(variant.wstring()) + " for sfx\\FRPG_SfxBnd_CommonEffects.ffxbnd.dcx.");
}
} // namespace

void Install(const std::filesystem::path& root, LogFn log)
{
    std::call_once(g_once, [&] {
        g_log = log;
        InstallOnce(root);
    });
}

bool SetCreateFileObserver(void (*observer)(const wchar_t* name))
{
    if (!g_createFileHooked)
        return false;
    g_openObserver.store(observer, std::memory_order_release);
    return true;
}
} // namespace bonfire
