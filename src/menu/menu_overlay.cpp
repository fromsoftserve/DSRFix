// In-game settings menu: a Dear ImGui window drawn into the back buffer from the Present hook, rendering the
// catalog of include/menu_schema.h generically. It is an ini editor: controls read and write the feature
// inis with Get/WritePrivateProfileStringW, and the modules pick the changes up on their own.
//
// Input while the menu is open (see docs in the lane-2 report):
//  - the game window is subclassed; mouse/keyboard messages go to ImGui and not to the game;
//  - DSR reads keyboard and mouse through DirectInput 8 (dinput8 import) and the pad through XInput 1.3, and
//    imports GetAsyncKeyState / GetKeyboardState / GetCursorPos / ClipCursor: those are hooked (MinHook) and
//    report "nothing pressed / cursor still" to everyone but this file while the menu is open;
//  - the cursor is drawn by ImGui (io.MouseDrawCursor), so the game's ShowCursor count is never touched.
// Nothing of this exists until the menu is opened for the first time; while closed, OnPresent is one
// GetAsyncKeyState call.

#include "menu.h"
#include "d3d11_state.h"
#include "map_names.h"

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#include <xinput.h>
#include <intrin.h>
#include <wrl/client.h>

using QWORD = unsigned __int64; // NEXTRAWINPUTBLOCK (winuser.h) uses it; only some SDK headers define it

#include <MinHook.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace menu
{
namespace
{
using Microsoft::WRL::ComPtr;

constexpr int kDefaultHotkey = VK_HOME; // layout-independent (VK_OEM_3 is a different key outside US layouts)
constexpr long kOldDefaultHotkey = VK_OEM_3; // pre-2026-12-02 default; migrated to Home on load
constexpr uint64_t kWriteThrottleMs = 150; // dsr_menu.ini Opacity while dragging
constexpr uint64_t kRereadMs = 1000;
constexpr uint64_t kReleaseGraceMs = 1500;
constexpr float kBaseFontPx = 16.0f;

// ---------------------------------------------------------------------------------------------------------
// Config and state

LogFn g_log = nullptr;
std::filesystem::path g_root;
std::wstring g_menuIni;
bool g_configured = false;
bool g_enabled = false;
int g_hotkey = kDefaultHotkey;
float g_opacity = 0.75f;
float g_fontScale = 1.0f;
bool g_showAdvanced = false;
bool g_blockGamepad = true;
std::string g_category;

std::atomic_bool g_open{ false };
std::atomic_bool g_block{ false };       // game input blocked: menu open, or keys still held after closing
std::atomic_int g_request{ 0 };          // 1 = open, 2 = close (applied on the Present thread)
bool g_hotkeyWasDown = false;
uint64_t g_closedAt = 0;
bool g_initFailed = false;
thread_local int t_presentDepth = 0;

struct Tool
{
    std::string label, category, tooltip;
    ToolDrawFn draw = nullptr;
};
std::vector<Tool> g_tools;  // registered at module Configure (present thread afterwards)
int g_activeTool = -1;      // drawn instead of the settings while >= 0

const test::Catalog* g_override = nullptr;
bool g_recordRects = false;
std::map<std::string, ImVec4> g_rects;

void Log(const std::string& text)
{
    if (g_log)
        g_log("[menu] " + text);
}

uint64_t NowMs() { return GetTickCount64(); }

std::string Narrow(const std::wstring& w)
{
    if (w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Widen(const char* s)
{
    if (!s || !*s)
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(std::max(n - 1, 0)), L'\0');
    if (n > 1)
        MultiByteToWideChar(CP_UTF8, 0, s, -1, w.data(), n);
    return w;
}

std::wstring Trim(const std::wstring& s)
{
    const size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos)
        return {};
    const size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}

bool ParseDouble(const std::wstring& t, double& v)
{
    const std::wstring s = Trim(t);
    if (s.empty())
        return false;
    wchar_t* end = nullptr;
    v = std::wcstod(s.c_str(), &end);
    return end != s.c_str();
}

long ParseLong(const std::wstring& t, long fallback = 0)
{
    const std::wstring s = Trim(t);
    wchar_t* end = nullptr;
    const long v = std::wcstol(s.c_str(), &end, 10);
    return end == s.c_str() ? fallback : v;
}

// ---------------------------------------------------------------------------------------------------------
// Catalog model

struct Entry
{
    const Setting* s = nullptr;
    std::wstring path;
    std::wstring text;    // ini text, or the pending edit
    bool present = false; // key exists in the ini (or an edit is pending)
    std::wstring startup; // effective value when the DLL started (Apply::Restart notice)
    bool pending = false; // edit not written yet
    uint64_t lastWrite = 0;
    bool editing = false; // a value-before-edit is recorded for the log line
    std::wstring editFrom;
    bool active = false;  // its widget is being dragged / typed into
};

struct Group
{
    std::string name;
    std::vector<int> entries;
};

struct Category
{
    std::string name;
    std::vector<int> presets;
    std::vector<Group> groups;
};

struct FileStamp
{
    std::wstring path;
    bool exists = false;
    FILETIME time{};
    uint64_t size = 0;
};

std::vector<Entry> g_entries;
std::vector<const Preset*> g_presets;
std::vector<Category> g_cats;
std::unordered_map<std::string, int> g_byId;
std::vector<FileStamp> g_files;
uint64_t g_lastReread = 0;
uint32_t g_writeCount = 0;

std::wstring Effective(const Entry& e)
{
    if (e.present)
        return e.text;
    return e.s->defaultValue ? e.s->defaultValue : L"";
}

bool Same(const Setting& s, const std::wstring& a, const std::wstring& b)
{
    switch (s.type)
    {
    case Type::Bool:
        return (ParseLong(a) != 0) == (ParseLong(b) != 0);
    case Type::Int:
        return ParseLong(a) == ParseLong(b);
    case Type::Float:
    {
        double x = 0.0, y = 0.0;
        if (ParseDouble(a, x) && ParseDouble(b, y))
            return std::fabs(x - y) <= 1e-5 * std::max({ 1e-4, std::fabs(x), std::fabs(y) });
        break;
    }
    default:
    {
        double x = 0.0, y = 0.0;
        if (ParseDouble(a, x) && ParseDouble(b, y) && x == y)
            return true;
        break;
    }
    }
    return _wcsicmp(Trim(a).c_str(), Trim(b).c_str()) == 0;
}

bool RestartPendingAt(const Entry& e)
{
    return e.s->apply == Apply::Restart && e.s->type != Type::Hotkey && !Same(*e.s, Effective(e), e.startup);
}

bool DiffersFromDefault(const Entry& e)
{
    return e.s->type != Type::Hotkey && e.s->defaultValue && !Same(*e.s, Effective(e), e.s->defaultValue);
}

void ReadEntry(Entry& e)
{
    if (e.path.empty())
        return; // hard-coded hotkey: always its default display name
    static const wchar_t kAbsent[] = L"\x01\x02<absent>";
    wchar_t buffer[1024]{};
    GetPrivateProfileStringW(e.s->section, e.s->key, kAbsent, buffer, static_cast<DWORD>(std::size(buffer)),
        e.path.c_str());
    e.present = std::wcscmp(buffer, kAbsent) != 0;
    e.text = e.present ? buffer : L"";
}

bool StampOf(const std::wstring& path, FileStamp& out)
{
    WIN32_FILE_ATTRIBUTE_DATA d{};
    out.path = path;
    out.exists = GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d) != 0;
    out.time = out.exists ? d.ftLastWriteTime : FILETIME{};
    out.size = out.exists ? (static_cast<uint64_t>(d.nFileSizeHigh) << 32) | d.nFileSizeLow : 0;
    return out.exists;
}

bool FileExists(const std::wstring& path)
{
    if (path.empty())
        return true;
    for (const FileStamp& f : g_files)
        if (_wcsicmp(f.path.c_str(), path.c_str()) == 0)
            return f.exists;
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

// Re-reads the entries of inis that changed on disk (or all with force). Entries with an edit in flight
// keep the edit.
void Reread(bool force)
{
    for (FileStamp& f : g_files)
    {
        FileStamp now;
        StampOf(f.path, now);
        const bool changed = now.exists != f.exists || now.size != f.size ||
            CompareFileTime(&now.time, &f.time) != 0;
        f = now;
        if (!changed && !force)
            continue;
        for (Entry& e : g_entries)
            if (!e.pending && !e.active && _wcsicmp(e.path.c_str(), f.path.c_str()) == 0)
                ReadEntry(e);
    }
    g_lastReread = NowMs();
}

void BuildModel()
{
    g_entries.clear();
    g_presets.clear();
    g_cats.clear();
    g_byId.clear();
    g_files.clear();

    test::Catalog c{};
    if (g_override)
        c = *g_override;
    else
    {
        c.settings = Settings(&c.settingCount);
        c.presets = Presets(&c.presetCount);
        c.categories = CategoryOrder(&c.categoryCount);
    }
    if (!c.settings)
        c.settingCount = 0;
    if (!c.presets)
        c.presetCount = 0;
    if (!c.categories)
        c.categoryCount = 0;

    auto categoryIndex = [](const char* name) -> int {
        const std::string n = name ? name : "";
        for (size_t i = 0; i < g_cats.size(); ++i)
            if (g_cats[i].name == n)
                return static_cast<int>(i);
        g_cats.push_back({ n, {}, {} });
        return static_cast<int>(g_cats.size() - 1);
    };
    for (int i = 0; i < c.categoryCount; ++i)
        if (c.categories[i])
            categoryIndex(c.categories[i]);

    for (int i = 0; i < c.settingCount; ++i)
    {
        const Setting& s = c.settings[i];
        const bool hardCodedKey = s.type == Type::Hotkey && (!s.file || !s.section || !s.key);
        if (!s.id || (!hardCodedKey && (!s.file || !s.section || !s.key)))
        {
            Log("catalog entry " + std::to_string(i) + " skipped: missing id/file/section/key");
            continue;
        }
        if (g_byId.contains(s.id))
        {
            Log(std::string("catalog: duplicate setting id ") + s.id + " skipped");
            continue;
        }
        Entry e;
        e.s = &s;
        e.path = s.file && s.section && s.key ? (g_root / s.file).wstring() : std::wstring(); // empty: hard-coded hotkey
        const int index = static_cast<int>(g_entries.size());
        g_entries.push_back(std::move(e));
        g_byId[s.id] = index;
        Category& cat = g_cats[static_cast<size_t>(categoryIndex(s.category))];
        const std::string group = s.group ? s.group : "";
        auto it = std::find_if(cat.groups.begin(), cat.groups.end(), [&](const Group& g) { return g.name == group; });
        if (it == cat.groups.end())
        {
            cat.groups.push_back({ group, {} });
            it = cat.groups.end() - 1;
        }
        it->entries.push_back(index);
        if (!g_entries.back().path.empty() && std::none_of(g_files.begin(), g_files.end(),
                [&](const FileStamp& f) { return _wcsicmp(f.path.c_str(), g_entries.back().path.c_str()) == 0; }))
            g_files.push_back({ g_entries.back().path, false, {}, 0 });
    }
    for (int i = 0; i < c.presetCount; ++i)
    {
        const Preset& p = c.presets[i];
        if (!p.id || !p.options || p.optionCount <= 0)
            continue;
        for (int o = 0; o < p.optionCount; ++o)
            for (int v = 0; v < p.options[o].valueCount; ++v)
                if (!p.options[o].values || !p.options[o].values[v].settingId ||
                    !g_byId.contains(p.options[o].values[v].settingId))
                    Log(std::string("preset ") + p.id + ": unknown setting " +
                        (p.options[o].values && p.options[o].values[v].settingId ? p.options[o].values[v].settingId : "(null)") +
                        " ignored");
        g_cats[static_cast<size_t>(categoryIndex(p.category))].presets.push_back(static_cast<int>(g_presets.size()));
        g_presets.push_back(&p);
    }
    // Categories named in the order but without content are not shown.
    g_cats.erase(std::remove_if(g_cats.begin(), g_cats.end(),
                     [](const Category& k) { return k.groups.empty() && k.presets.empty(); }),
        g_cats.end());
}

int MatchPreset(const Preset& p)
{
    for (int o = 0; o < p.optionCount; ++o)
    {
        const PresetOption& option = p.options[o];
        int matched = 0;
        bool all = true;
        for (int v = 0; v < option.valueCount && option.values; ++v)
        {
            const auto it = option.values[v].settingId ? g_byId.find(option.values[v].settingId) : g_byId.end();
            if (it == g_byId.end() || !option.values[v].value)
                continue;
            const Entry& e = g_entries[static_cast<size_t>(it->second)];
            if (!Same(*e.s, Effective(e), option.values[v].value))
            {
                all = false;
                break;
            }
            ++matched;
        }
        if (all && matched > 0)
            return o;
    }
    return -1;
}

// ---------------------------------------------------------------------------------------------------------
// Writes

std::string Describe(const Entry& e)
{
    return Narrow(e.s->file) + " [" + Narrow(e.s->section) + "] " + Narrow(e.s->key);
}

WriteListener g_writeListener = nullptr;

void WriteEntry(Entry& e, bool final)
{
    if (e.pending && e.path.empty())
        e.pending = false; // hard-coded hotkeys are never written
    if (e.pending)
    {
        if (!WritePrivateProfileStringW(e.s->section, e.s->key, e.text.c_str(), e.path.c_str()))
            Log("write failed (error " + std::to_string(GetLastError()) + "): " + Describe(e) + "=" + Narrow(e.text));
        else if (g_writeListener)
            g_writeListener(e.s->file, e.s->section, e.s->key);
        e.pending = false;
        e.lastWrite = NowMs();
        ++g_writeCount;
    }
    if (final && e.editing)
    {
        Log("set " + Describe(e) + "=" + Narrow(e.text) + " (was " + Narrow(e.editFrom) + ")");
        e.editing = false;
    }
}

// onRelease = slider drag: written once when the slider is released (IsItemDeactivatedAfterEdit), since some
// modules restart work on every ini write (fog history reset + log burst in dsr_vol.ini).
void SetValue(int index, const std::wstring& value, bool onRelease)
{
    Entry& e = g_entries[static_cast<size_t>(index)];
    if (!e.editing)
    {
        e.editFrom = e.present ? e.text : L"(absent, default " + std::wstring(e.s->defaultValue ? e.s->defaultValue : L"") + L")";
        e.editing = true;
    }
    e.text = value;
    e.present = true;
    e.pending = true;
    if (!onRelease)
        WriteEntry(e, true);
}

// Writes edits whose widget is no longer held (release already wrote them; this catches the rest).
void FlushEntries(bool all)
{
    for (Entry& e : g_entries)
        if ((e.pending || e.editing) && (all || !e.active))
            WriteEntry(e, true);
}

std::wstring FormatFloat(const Setting& s, double v)
{
    int decimals = 3;
    if (s.fmt)
    {
        if (const char* dot = std::strchr(s.fmt, '.'))
            decimals = std::atoi(dot + 1);
    }
    else if (s.step > 0.0f)
        decimals = static_cast<int>(std::ceil(-std::log10(static_cast<double>(s.step)) - 1e-9));
    decimals = std::clamp(decimals, 0, 7);
    wchar_t text[64];
    swprintf_s(text, L"%.*f", decimals, v);
    std::wstring t = text;
    if (t.find(L'.') != std::wstring::npos)
    {
        while (!t.empty() && t.back() == L'0')
            t.pop_back();
        if (!t.empty() && t.back() == L'.')
            t.pop_back();
    }
    if (t == L"-0")
        t = L"0";
    return t;
}

// step is a drag increment, not a grid (catalog convention): values are only clamped.
double Clamp(const Setting& s, double v)
{
    return std::clamp(v, static_cast<double>(s.minValue), static_cast<double>(std::max(s.maxValue, s.minValue)));
}

// dsr_menu.ini

const wchar_t kMenuIniDefault[] =
    L"[Menu]\n"
    L"; In-game settings menu of dsrfix.dll. It edits the other dsr_*.ini files; most changes apply live.\n"
    L"; Enabled: 0 = the menu is fully off (read at game start).\n"
    L"Enabled=1\n"
    L"; Hotkey: virtual-key code that opens and closes the menu (Esc also closes it). Read at game start.\n"
    L"; 36 = Home (default). Insert (45) is the RC debug-view key. 19 = Pause, 145 = Scroll Lock.\n"
    L"; 192 is the ` ~ key on US layouts only (a different key elsewhere); it is migrated to 36 at load.\n"
    L"Hotkey=36\n"
    L"; Opacity: menu background opacity, 0.2-1.0 (also a slider in the menu).\n"
    L"Opacity=0.75\n"
    L"; ShowAdvanced: 1 = also list the advanced settings.\n"
    L"ShowAdvanced=0\n"
    L"; Category: the category shown when the menu opens (the last one used).\n"
    L"Category=\n"
    L"; FontScale: text size multiplier (the menu already scales with the window height).\n"
    L"FontScale=1\n"
    L"; BlockGamepad: 1 = the game ignores the controller while the menu is open.\n"
    L"BlockGamepad=1\n";

std::wstring ReadMenu(const wchar_t* key, const wchar_t* fallback)
{
    wchar_t buffer[256]{};
    GetPrivateProfileStringW(L"Menu", key, fallback, buffer, static_cast<DWORD>(std::size(buffer)), g_menuIni.c_str());
    return Trim(buffer);
}

void WriteMenu(const wchar_t* key, const std::wstring& value)
{
    if (!WritePrivateProfileStringW(L"Menu", key, value.c_str(), g_menuIni.c_str()))
        Log("write failed (error " + std::to_string(GetLastError()) + "): dsr_menu.ini " + Narrow(key));
}

std::wstring OpacityText(float v)
{
    wchar_t t[32];
    swprintf_s(t, L"%.2f", static_cast<double>(v));
    std::wstring s = t;
    while (s.size() > 1 && s.back() == L'0')
        s.pop_back();
    if (s.back() == L'.')
        s.pop_back();
    return s;
}

bool g_opacityPending = false;
uint64_t g_opacityWritten = 0;

void FlushOpacity(bool force)
{
    if (!g_opacityPending)
        return;
    if (!force && NowMs() - g_opacityWritten < kWriteThrottleMs)
        return;
    WriteMenu(L"Opacity", OpacityText(g_opacity));
    g_opacityPending = false;
    g_opacityWritten = NowMs();
}

void LoadMenuIni()
{
    g_menuIni = (g_root / "dsr_menu.ini").wstring();
    if (GetFileAttributesW(g_menuIni.c_str()) == INVALID_FILE_ATTRIBUTES)
    {
        std::ofstream out(g_root / "dsr_menu.ini", std::ios::binary);
        out << Narrow(kMenuIniDefault);
        Log(out ? "created dsr_menu.ini with defaults" : "could not create dsr_menu.ini; using defaults");
    }
    g_enabled = ParseLong(ReadMenu(L"Enabled", L"1"), 1) != 0;
    const std::wstring hotkey = ReadMenu(L"Hotkey", L"36");
    long vk = std::wcstol(hotkey.c_str(), nullptr, 0);
    if (vk == kOldDefaultHotkey)
    {
        // The old ` default is a different physical key (or unreachable) on non-US layouts.
        vk = kDefaultHotkey;
        WriteMenu(L"Hotkey", std::to_wstring(vk));
        Log("dsr_menu.ini Hotkey 192 (old ` default) migrated to 36 (Home)");
    }
    g_hotkey = vk > 0 && vk < 255 ? static_cast<int>(vk) : kDefaultHotkey;
    double v = 0.75;
    if (!ParseDouble(ReadMenu(L"Opacity", L"0.75"), v))
        v = 0.75;
    g_opacity = std::clamp(static_cast<float>(v), 0.2f, 1.0f);
    g_showAdvanced = ParseLong(ReadMenu(L"ShowAdvanced", L"0")) != 0;
    g_category = Narrow(ReadMenu(L"Category", L""));
    if (!ParseDouble(ReadMenu(L"FontScale", L"1"), v))
        v = 1.0;
    g_fontScale = std::clamp(static_cast<float>(v), 0.5f, 3.0f);
    g_blockGamepad = ParseLong(ReadMenu(L"BlockGamepad", L"1"), 1) != 0;
}

std::string KeyName(int vk)
{
    if (vk <= 0)
        return "None";
    if (vk >= VK_F1 && vk <= VK_F24)
        return "F" + std::to_string(vk - VK_F1 + 1);
    switch (vk)
    {
    case VK_INSERT: return "Insert";
    case VK_HOME: return "Home";
    case VK_END: return "End";
    case VK_DELETE: return "Delete";
    case VK_PRIOR: return "Page Up";
    case VK_NEXT: return "Page Down";
    case VK_PAUSE: return "Pause";
    case VK_SCROLL: return "Scroll Lock";
    case VK_OEM_3: return "` (tilde key)";
    case VK_ADD: return "Num +";
    case VK_SUBTRACT: return "Num -";
    case VK_MULTIPLY: return "Num *";
    case VK_DIVIDE: return "Num /";
    default: break;
    }
    if (vk > 0)
    {
        const UINT scan = MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
        wchar_t name[64]{};
        if (scan && GetKeyNameTextW(static_cast<LONG>(scan << 16), name, 64) > 0)
            return Narrow(name);
    }
    char t[16];
    std::snprintf(t, sizeof(t), "0x%X", static_cast<unsigned>(vk));
    return t;
}

// ---------------------------------------------------------------------------------------------------------
// Per-map profiles (menu.h SetCurrentMap): dsr_maps\<mAA_BB>.ini, [Settings] <setting id>=<ini text>

using ProfileValues = std::map<std::string, std::wstring>;

bool g_profilesOn = false;
std::string g_activeMap;   // map the inis were last loaded for by a detected map change
std::string g_selectedMap; // dropdown
std::mutex g_detectMutex;
std::string g_detected;
bool g_detectedGuess = false;
bool g_detectedNew = false;
bool g_activeGuess = false; // g_activeMap came from the detector's unconfirmed guess
std::map<std::string, std::optional<ProfileValues>> g_profileCache; // nullopt = no profile file
std::string g_askCreate;     // map of the "no saved settings" prompt
bool g_openAskCreate = false;
std::string g_profileNote;   // short status next to Save
uint64_t g_profileNoteAt = 0;

std::wstring ReadProfilesKey(const wchar_t* key, const wchar_t* fallback)
{
    wchar_t buffer[256]{};
    GetPrivateProfileStringW(L"Profiles", key, fallback, buffer, static_cast<DWORD>(std::size(buffer)), g_menuIni.c_str());
    return Trim(buffer);
}

// Settings a profile holds: live ini keys a player would tune per place. Startup-only keys would only ever show
// "Restart the game to apply"; Developer / Hotkeys / the profiler are tools, not looks.
bool InProfile(const Entry& e)
{
    const Setting& s = *e.s;
    if (e.path.empty() || s.type == Type::Hotkey || s.apply != Apply::Live)
        return false;
    if (s.category && (std::strcmp(s.category, "Developer") == 0 || std::strcmp(s.category, "Hotkeys") == 0))
        return false;
    if (std::strcmp(s.id, "wet.Debug") == 0) // a mask view, not a look
        return false;
    return !(s.file && _wcsicmp(s.file, L"dsr_prof.ini") == 0);
}

std::wstring ProfileFile(const std::string& key) { return (g_root / L"dsr_maps" / (Widen(key.c_str()) + L".ini")).wstring(); }

std::optional<ProfileValues> LoadProfile(const std::string& key)
{
    const std::wstring path = ProfileFile(key);
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
        return std::nullopt;
    std::vector<wchar_t> buffer(1 << 16);
    const DWORD n = GetPrivateProfileSectionW(L"Settings", buffer.data(), static_cast<DWORD>(buffer.size()), path.c_str());
    ProfileValues values;
    for (DWORD i = 0; i < n;)
    {
        const std::wstring line = buffer.data() + i;
        i += static_cast<DWORD>(line.size()) + 1;
        const size_t eq = line.find(L'=');
        if (line.empty() || line[0] == L';' || eq == std::wstring::npos)
            continue;
        values[Narrow(Trim(line.substr(0, eq)))] = Trim(line.substr(eq + 1));
    }
    return values;
}

const std::optional<ProfileValues>& CachedProfile(const std::string& key, bool reload)
{
    auto it = g_profileCache.find(key);
    if (it == g_profileCache.end() || reload)
        it = g_profileCache.insert_or_assign(key, LoadProfile(key)).first;
    return it->second;
}

bool ProfileExists(const std::string& key) { return CachedProfile(key, false).has_value(); }

void Note(const std::string& text)
{
    g_profileNote = text;
    g_profileNoteAt = NowMs();
}

bool WriteProfile(const std::string& key, const char* why)
{
    const maps::MapInfo* m = maps::Find(key.c_str());
    if (!m)
        return false;
    FlushEntries(true);
    std::error_code ec;
    std::filesystem::create_directories(g_root / "dsr_maps", ec);
    std::ostringstream o;
    o << "; Per-map settings of dsrfix.dll: " << m->name << " (" << key << ").\n"
      << "; Written by the in-game menu (Save). Applied when the player enters this map. Keys are the menu's\n"
      << "; setting ids (docs/menu-settings.md); a setting missing here keeps its current value.\n"
      << "[Profile]\nMap=" << key << "\nName=" << m->name << "\n\n[Settings]\n";
    ProfileValues values;
    int count = 0;
    for (const Entry& e : g_entries)
        if (InProfile(e))
        {
            const std::wstring v = Effective(e);
            o << e.s->id << "=" << Narrow(v) << "\n";
            values[e.s->id] = v;
            ++count;
        }
    const std::wstring path = ProfileFile(key), temp = path + L".tmp";
    {
        std::ofstream out(std::filesystem::path(temp), std::ios::binary | std::ios::trunc);
        out << o.str();
        if (!out)
        {
            Log("profile " + key + ": could not write " + Narrow(temp));
            return false;
        }
    }
    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
    {
        Log("profile " + key + ": could not replace " + Narrow(path) + " (error " + std::to_string(GetLastError()) + ")");
        DeleteFileW(temp.c_str());
        return false;
    }
    g_profileCache[key] = std::move(values);
    Log("profile " + key + " saved (" + why + "): " + std::to_string(count) + " settings -> dsr_maps\\" + key + ".ini");
    return true;
}

// Writes the map's saved values into the inis (only those that differ). Returns keys written, -1 = no profile.
// The value a profile gives a setting; nullopt = not in the profile (the current value stays). Scene wetness is a
// per-map look: a profile saved before it existed means "as authored", not "whatever the previous map had", so
// absent wet.* keys mean their defaults (Amount 0 = vanilla). Used by both ApplyProfile and ProfileDiffers.
std::optional<std::wstring> ProfileValue(const Entry& e, const ProfileValues& values)
{
    const auto it = values.find(e.s->id);
    if (it != values.end())
        return it->second;
    if (std::strncmp(e.s->id, "wet.", 4) == 0 && e.s->defaultValue)
        return std::wstring(e.s->defaultValue);
    return std::nullopt;
}

int ApplyProfile(const std::string& key, const char* why)
{
    const std::optional<ProfileValues>& values = CachedProfile(key, true);
    if (!values)
        return -1;
    FlushEntries(true);
    Reread(false); // the inis may have changed on disk while the menu was closed (hotkeys, hand edits)
    int writes = 0, absent = 0;
    for (Entry& e : g_entries)
    {
        if (!InProfile(e))
            continue;
        const std::optional<std::wstring> want = ProfileValue(e, *values);
        if (!want)
        {
            ++absent;
            continue;
        }
        if (Same(*e.s, Effective(e), *want))
            continue;
        e.text = *want;
        e.present = true;
        e.pending = true;
        WriteEntry(e, false); // one summary line instead of a "set" line per key
        ++writes;
    }
    Log("profile " + key + " applied (" + why + "): " + std::to_string(writes) + " keys written" +
        (absent ? ", " + std::to_string(absent) + " not in the profile (kept)" : ""));
    return writes;
}

bool ProfileDiffers(const std::string& key)
{
    const std::optional<ProfileValues>& values = CachedProfile(key, false);
    if (!values)
        return false;
    for (const Entry& e : g_entries)
    {
        if (!InProfile(e))
            continue;
        const std::optional<std::wstring> want = ProfileValue(e, *values);
        if (want && !Same(*e.s, Effective(e), *want))
            return true;
    }
    return false;
}

// Present thread: acts on SetCurrentMap.
void ProcessDetectedMap()
{
    std::string map;
    bool guessed = false;
    {
        std::lock_guard lock(g_detectMutex);
        if (!g_detectedNew)
            return;
        g_detectedNew = false;
        map = g_detected;
        guessed = g_detectedGuess;
    }
    if (!g_profilesOn || !maps::Find(map.c_str()))
        return;
    if (map == g_activeMap)
    {
        g_activeGuess = guessed; // same map, now confirmed (or not): nothing to load
        return;
    }
    const std::string previous = g_activeMap;
    g_activeMap = map;
    g_activeGuess = guessed;
    g_selectedMap = map;
    const int writes = ApplyProfile(map, ("entered from " + (previous.empty() ? std::string("start") : previous)).c_str());
    if (writes < 0)
        Log("map " + map + ": no saved settings (dsr_maps\\" + map + ".ini); the current settings stay");
}

// Every map without a profile gets one from the settings as they are now (first start with this feature).
void SeedProfiles()
{
    if (ParseLong(ReadProfilesKey(L"Seeded", L"0")) != 0)
        return;
    int made = 0;
    for (const maps::MapInfo& m : maps::kMaps)
        if (!ProfileExists(m.key) && WriteProfile(m.key, "seeded from the settings at first start"))
            ++made;
    WritePrivateProfileStringW(L"Profiles", L"Enabled", ReadProfilesKey(L"Enabled", L"1").c_str(), g_menuIni.c_str());
    WritePrivateProfileStringW(L"Profiles", L"Seeded", L"1", g_menuIni.c_str());
    Log("profiles seeded: " + std::to_string(made) + " of " + std::to_string(maps::kMapCount) +
        " maps got the current settings as their template (dsr_maps\\)");
}

// ---------------------------------------------------------------------------------------------------------
// Input isolation (installed on first open)

std::recursive_mutex g_imguiMutex; // ImGui input queue: window thread / game message loop vs Present thread
bool g_imguiReady = false;
uintptr_t g_selfBegin = 0, g_selfEnd = 0;
std::vector<void*> g_hookTargets;
unsigned g_hooksInstalled = 0;

bool g_allForeign = false; // harness: treat every caller as the game

bool FromSelf(const void* returnAddress)
{
    if (g_allForeign)
        return false;
    const auto a = reinterpret_cast<uintptr_t>(returnAddress);
    return a >= g_selfBegin && a < g_selfEnd;
}

// Input diagnostics: while the menu blocks input, every hooked input API counts the calls made by the game (not by
// this DLL) and remembers the last caller; one "[menu] input 1s:" line per second names what the game used.
enum Diag
{
    dRawData, dRawDataMouse, dRawBuffer, dRawBufferMouse, dPeekInput, dPeekMouse, dGetMsgInput, dGetMsgMouse,
    dGetCursorPos, dGetCursorInfo, dGetPhysicalCursorPos, dSetCursorPos, dClipCursor, dAsyncKey, dKeyboardState,
    dDiStateKeyboard, dDiStateMouse, dDiStateOther, dDiDataKeyboard, dDiDataMouse, dDiDataOther, dXInput, dDiagCount
};
const char* const kDiagNames[dDiagCount] = { "GetRawInputData", "GetRawInputData(mouse)", "GetRawInputBuffer",
    "GetRawInputBuffer(mouse records)", "PeekMessage(WM_INPUT)", "PeekMessage(mouse msg)", "GetMessage(WM_INPUT)",
    "GetMessage(mouse msg)", "GetCursorPos", "GetCursorInfo", "GetPhysicalCursorPos", "SetCursorPos", "ClipCursor",
    "GetAsyncKeyState", "GetKeyboardState", "DI GetDeviceState(keyboard)", "DI GetDeviceState(mouse)",
    "DI GetDeviceState(other)", "DI GetDeviceData(keyboard)", "DI GetDeviceData(mouse)", "DI GetDeviceData(other)",
    "XInputGetState" };
struct DiagSlot
{
    std::atomic<uint32_t> n{ 0 };
    std::atomic<uint32_t> total{ 0 };
    std::atomic<uintptr_t> caller{ 0 };
    std::atomic_bool blockLogged{ false };
};
DiagSlot g_diag[dDiagCount];
uint64_t g_lastDiagLog = 0;

std::string ModuleOf(uintptr_t address)
{
    HMODULE m = nullptr;
    if (!address || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                        reinterpret_cast<LPCWSTR>(address), &m))
        return "?";
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(m, path, MAX_PATH);
    return Narrow(std::filesystem::path(path).filename().wstring());
}

void Count(Diag d, const void* returnAddress)
{
    g_diag[d].n.fetch_add(1, std::memory_order_relaxed);
    g_diag[d].total.fetch_add(1, std::memory_order_relaxed);
    g_diag[d].caller.store(reinterpret_cast<uintptr_t>(returnAddress), std::memory_order_relaxed);
}

void FirstBlock(Diag d, const void* returnAddress, const char* what)
{
    if (!g_diag[d].blockLogged.exchange(true))
        Log(std::string("blocking ") + what + " for the game (first call from " +
            ModuleOf(reinterpret_cast<uintptr_t>(returnAddress)) + ")");
}

void DiagTick(bool force)
{
    const uint64_t now = NowMs();
    if (!force && now - g_lastDiagLog < 1000)
        return;
    g_lastDiagLog = now;
    std::string line;
    for (int i = 0; i < dDiagCount; ++i)
    {
        const uint32_t n = g_diag[i].n.exchange(0);
        if (n)
            line += std::string(line.empty() ? "" : ", ") + kDiagNames[i] + " " + std::to_string(n) + " (" +
                ModuleOf(g_diag[i].caller.load()) + ")";
    }
    Log("input 1s: " + (line.empty() ? std::string("no game calls to any hooked input API") : line));
}

bool Hook(void* target, void* detour, void** original, const char* name)
{
    if (!target)
        return false;
    MH_STATUS s = MH_CreateHook(target, detour, original);
    if (s == MH_ERROR_ALREADY_CREATED)
        return false; // shared function (e.g. DirectInput A/W): the other detour already covers it
    if (s == MH_OK)
        s = MH_EnableHook(target);
    if (s != MH_OK)
    {
        Log(std::string("hook ") + name + " failed: " + MH_StatusToString(s));
        return false;
    }
    g_hookTargets.push_back(target);
    return true;
}

// user32
using GetAsyncKeyStateFn = SHORT(WINAPI*)(int);
using GetKeyboardStateFn = BOOL(WINAPI*)(PBYTE);
using GetCursorPosFn = BOOL(WINAPI*)(LPPOINT);
using SetCursorPosFn = BOOL(WINAPI*)(int, int);
using ClipCursorFn = BOOL(WINAPI*)(const RECT*);
GetAsyncKeyStateFn o_GetAsyncKeyState = nullptr;
GetKeyboardStateFn o_GetKeyboardState = nullptr;
GetCursorPosFn o_GetCursorPos = nullptr;
SetCursorPosFn o_SetCursorPos = nullptr;
ClipCursorFn o_ClipCursor = nullptr;
POINT g_frozenCursor{};
std::mutex g_clipMutex;
bool g_gameClipRequested = false;
bool g_gameClipNull = false;
RECT g_gameClip{};
bool g_weClipped = false;
RECT g_savedClip{};

SHORT RealAsyncKey(int vk) { return o_GetAsyncKeyState ? o_GetAsyncKeyState(vk) : GetAsyncKeyState(vk); }
BOOL RealClip(const RECT* r) { return o_ClipCursor ? o_ClipCursor(r) : ClipCursor(r); }

SHORT WINAPI H_GetAsyncKeyState(int vk)
{
    if (g_block.load(std::memory_order_relaxed))
    {
        // the game and the mod's own hotkey threads see nothing pressed while the menu is open
        if (!FromSelf(_ReturnAddress()))
        {
            Count(dAsyncKey, _ReturnAddress());
            FirstBlock(dAsyncKey, _ReturnAddress(), "GetAsyncKeyState");
        }
        return 0;
    }
    return o_GetAsyncKeyState(vk);
}

BOOL WINAPI H_GetKeyboardState(PBYTE keys)
{
    const BOOL r = o_GetKeyboardState(keys);
    if (r && keys && g_block.load(std::memory_order_relaxed) && !FromSelf(_ReturnAddress()))
    {
        Count(dKeyboardState, _ReturnAddress());
        FirstBlock(dKeyboardState, _ReturnAddress(), "GetKeyboardState");
        for (int i = 0; i < 256; ++i)
            keys[i] &= 0x01; // keep toggle bits, drop "down"
    }
    return r;
}

BOOL WINAPI H_GetCursorPos(LPPOINT p)
{
    if (p && g_block.load(std::memory_order_relaxed) && !FromSelf(_ReturnAddress()))
    {
        Count(dGetCursorPos, _ReturnAddress());
        FirstBlock(dGetCursorPos, _ReturnAddress(), "GetCursorPos (frozen position)");
        *p = g_frozenCursor;
        return TRUE;
    }
    return o_GetCursorPos(p);
}

using GetCursorInfoFn = BOOL(WINAPI*)(PCURSORINFO);
GetCursorInfoFn o_GetCursorInfo = nullptr;
BOOL WINAPI H_GetCursorInfo(PCURSORINFO info)
{
    const BOOL r = o_GetCursorInfo(info);
    if (r && info && g_block.load(std::memory_order_relaxed) && !FromSelf(_ReturnAddress()))
    {
        Count(dGetCursorInfo, _ReturnAddress());
        FirstBlock(dGetCursorInfo, _ReturnAddress(), "GetCursorInfo (frozen position)");
        info->ptScreenPos = g_frozenCursor;
    }
    return r;
}

GetCursorPosFn o_GetPhysicalCursorPos = nullptr;
BOOL WINAPI H_GetPhysicalCursorPos(LPPOINT p)
{
    if (p && g_block.load(std::memory_order_relaxed) && !FromSelf(_ReturnAddress()))
    {
        Count(dGetPhysicalCursorPos, _ReturnAddress());
        FirstBlock(dGetPhysicalCursorPos, _ReturnAddress(), "GetPhysicalCursorPos (frozen position)");
        *p = g_frozenCursor;
        return TRUE;
    }
    return o_GetPhysicalCursorPos(p);
}

BOOL WINAPI H_SetCursorPos(int x, int y)
{
    if (g_block.load(std::memory_order_relaxed) && !FromSelf(_ReturnAddress()))
    {
        Count(dSetCursorPos, _ReturnAddress());
        FirstBlock(dSetCursorPos, _ReturnAddress(), "SetCursorPos (re-centring)");
        return TRUE; // no re-centring while the menu has the cursor
    }
    return o_SetCursorPos(x, y);
}

BOOL WINAPI H_ClipCursor(const RECT* r)
{
    if (g_block.load(std::memory_order_relaxed) && !FromSelf(_ReturnAddress()))
    {
        Count(dClipCursor, _ReturnAddress());
        FirstBlock(dClipCursor, _ReturnAddress(), "ClipCursor (deferred until close)");
        std::lock_guard lock(g_clipMutex);
        g_gameClipRequested = true;
        g_gameClipNull = r == nullptr;
        if (r)
            g_gameClip = *r;
        return TRUE; // applied when the menu lets go of the input
    }
    return o_ClipCursor(r);
}

// Raw input. The exe's code is encrypted at rest, so its import table does not prove which of these it uses.
using GetRawInputDataFn = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using GetRawInputBufferFn = UINT(WINAPI*)(PRAWINPUT, PUINT, UINT);
using RegisterRawInputDevicesFn = BOOL(WINAPI*)(PCRAWINPUTDEVICE, UINT, UINT);
GetRawInputDataFn o_GetRawInputData = nullptr;
GetRawInputBufferFn o_GetRawInputBuffer = nullptr;
RegisterRawInputDevicesFn o_RegisterRawInputDevices = nullptr;
std::atomic<uint64_t> g_lastLegacyMouse{ 0 }; // last legacy mouse message given to ImGui
std::atomic_bool g_absFrozen{ false };
std::atomic<LONG> g_absX{ 0 }, g_absY{ 0 };

// With legacy mouse messages present ImGui gets buttons and wheel from them; without (RIDEV_NOLEGACY) it gets
// them from the game's raw mouse records here, and the position from its own GetCursorPos polling.
void FeedRawMouse(const RAWMOUSE& m)
{
    if (!g_open.load(std::memory_order_relaxed) || !g_imguiReady || NowMs() - g_lastLegacyMouse.load() < 1000)
        return;
    const USHORT f = m.usButtonFlags;
    if (!f)
        return;
    std::lock_guard lock(g_imguiMutex);
    ImGuiIO& io = ImGui::GetIO();
    const USHORT downs[3] = { RI_MOUSE_LEFT_BUTTON_DOWN, RI_MOUSE_RIGHT_BUTTON_DOWN, RI_MOUSE_MIDDLE_BUTTON_DOWN };
    const USHORT ups[3] = { RI_MOUSE_LEFT_BUTTON_UP, RI_MOUSE_RIGHT_BUTTON_UP, RI_MOUSE_MIDDLE_BUTTON_UP };
    for (int b = 0; b < 3; ++b)
    {
        if (f & downs[b])
            io.AddMouseButtonEvent(b, true);
        if (f & ups[b])
            io.AddMouseButtonEvent(b, false);
    }
    if (f & RI_MOUSE_WHEEL)
        io.AddMouseWheelEvent(0.0f, static_cast<float>(static_cast<SHORT>(m.usButtonData)) / WHEEL_DELTA);
    if (f & RI_MOUSE_HWHEEL)
        io.AddMouseWheelEvent(-static_cast<float>(static_cast<SHORT>(m.usButtonData)) / WHEEL_DELTA, 0.0f);
}

// Neutralises one raw mouse record for the game: no motion, no buttons, no wheel (absolute devices keep the
// position they had when the block started). Returns true for mouse records.
bool NeutraliseRaw(RAWINPUT* ri)
{
    if (ri->header.dwType != RIM_TYPEMOUSE)
        return false;
    RAWMOUSE& m = ri->data.mouse;
    FeedRawMouse(m);
    if (m.usFlags & MOUSE_MOVE_ABSOLUTE)
    {
        if (!g_absFrozen.exchange(true))
        {
            g_absX = m.lLastX;
            g_absY = m.lLastY;
        }
        m.lLastX = g_absX;
        m.lLastY = g_absY;
    }
    else
    {
        m.lLastX = 0;
        m.lLastY = 0;
    }
    m.ulButtons = 0; // usButtonFlags + usButtonData
    m.ulRawButtons = 0;
    return true;
}

UINT WINAPI H_GetRawInputData(HRAWINPUT h, UINT command, LPVOID data, PUINT size, UINT headerSize)
{
    const UINT r = o_GetRawInputData(h, command, data, size, headerSize);
    if (!g_block.load(std::memory_order_relaxed) || FromSelf(_ReturnAddress()))
        return r;
    Count(dRawData, _ReturnAddress());
    if (command == RID_INPUT && data && r != static_cast<UINT>(-1) && r >= sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE) &&
        NeutraliseRaw(static_cast<RAWINPUT*>(data)))
    {
        Count(dRawDataMouse, _ReturnAddress());
        FirstBlock(dRawDataMouse, _ReturnAddress(), "raw-input mouse (GetRawInputData)");
    }
    return r;
}

void NeutraliseRawBuffer(RAWINPUT* data, UINT count, const void* returnAddress)
{
    RAWINPUT* p = data;
    for (UINT i = 0; i < count && p; ++i)
    {
        if (NeutraliseRaw(p))
        {
            Count(dRawBufferMouse, returnAddress);
            FirstBlock(dRawBufferMouse, returnAddress, "raw-input mouse (GetRawInputBuffer)");
        }
        p = NEXTRAWINPUTBLOCK(p);
    }
}

UINT WINAPI H_GetRawInputBuffer(PRAWINPUT data, PUINT size, UINT headerSize)
{
    const UINT r = o_GetRawInputBuffer(data, size, headerSize);
    if (!g_block.load(std::memory_order_relaxed) || FromSelf(_ReturnAddress()))
        return r;
    Count(dRawBuffer, _ReturnAddress());
    if (data && r != static_cast<UINT>(-1) && r > 0)
        NeutraliseRawBuffer(data, r, _ReturnAddress());
    return r;
}

std::string RawDeviceText(const RAWINPUTDEVICE& d)
{
    char t[160];
    std::snprintf(t, sizeof(t), "page 0x%X usage 0x%X%s flags 0x%X%s%s%s%s hwnd %p", d.usUsagePage, d.usUsage,
        d.usUsagePage == 1 && d.usUsage == 2 ? " (mouse)" : d.usUsagePage == 1 && d.usUsage == 6 ? " (keyboard)" : "",
        static_cast<unsigned>(d.dwFlags), (d.dwFlags & RIDEV_NOLEGACY) ? " NOLEGACY" : "", (d.dwFlags & RIDEV_INPUTSINK) ? " INPUTSINK" : "",
        (d.dwFlags & RIDEV_CAPTUREMOUSE) ? " CAPTUREMOUSE" : "", (d.dwFlags & RIDEV_REMOVE) ? " REMOVE" : "",
        static_cast<void*>(d.hwndTarget));
    return t;
}

BOOL WINAPI H_RegisterRawInputDevices(PCRAWINPUTDEVICE devices, UINT count, UINT size)
{
    const BOOL r = o_RegisterRawInputDevices(devices, count, size);
    for (UINT i = 0; devices && i < count && i < 8; ++i)
        Log("RegisterRawInputDevices by " + ModuleOf(reinterpret_cast<uintptr_t>(_ReturnAddress())) + ": " +
            RawDeviceText(devices[i]) + (r ? "" : " (failed)"));
    return r;
}

void LogRegisteredRawDevices(const char* when)
{
    UINT n = 0;
    GetRegisteredRawInputDevices(nullptr, &n, sizeof(RAWINPUTDEVICE));
    std::vector<RAWINPUTDEVICE> list(n);
    if (n && GetRegisteredRawInputDevices(list.data(), &n, sizeof(RAWINPUTDEVICE)) == static_cast<UINT>(-1))
        n = 0;
    std::string line;
    for (UINT i = 0; i < n; ++i)
        line += (i ? "; " : "") + RawDeviceText(list[i]);
    Log(std::string("raw input devices registered by this process (") + when + "): " + (n ? line : std::string("none")));
}

// Message loop: the game's own PeekMessage / GetMessage can see mouse messages and WM_INPUT before
// DispatchMessage reaches the window subclass. While blocked they reach ImGui here and the game gets WM_NULL.
bool IsMouseMessage(UINT m) { return m >= WM_MOUSEFIRST && m <= WM_MOUSELAST; }
HWND g_menuHwnd = nullptr; // window of the swapchain the menu draws into (set at init)

void DivertMessage(MSG* msg, bool removed, Diag inputDiag, Diag mouseDiag, const void* returnAddress)
{
    if (!msg || !g_block.load(std::memory_order_relaxed) || FromSelf(returnAddress))
        return;
    const UINT m = msg->message;
    if (m == WM_INPUT)
    {
        Count(inputDiag, returnAddress);
        FirstBlock(inputDiag, returnAddress, "WM_INPUT in the game's message loop");
        if (removed)
        {
            RAWINPUT ri{};
            UINT size = sizeof(ri);
            const auto read = o_GetRawInputData ? o_GetRawInputData : &GetRawInputData;
            if (read(reinterpret_cast<HRAWINPUT>(msg->lParam), RID_INPUT, &ri, &size, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1) &&
                ri.header.dwType == RIM_TYPEMOUSE)
                FeedRawMouse(ri.data.mouse);
            DefWindowProcW(msg->hwnd, WM_INPUT, msg->wParam, msg->lParam); // raw input cleanup the game would have done
        }
        msg->message = WM_NULL;
        return;
    }
    if (!IsMouseMessage(m) || (g_menuHwnd && msg->hwnd != g_menuHwnd))
        return;
    Count(mouseDiag, returnAddress);
    FirstBlock(mouseDiag, returnAddress, "mouse messages in the game's message loop");
    if (removed && g_open.load(std::memory_order_relaxed) && g_imguiReady)
    {
        g_lastLegacyMouse = NowMs();
        std::lock_guard lock(g_imguiMutex);
        ImGui_ImplWin32_WndProcHandler(msg->hwnd, m, msg->wParam, msg->lParam);
    }
    msg->message = WM_NULL;
}

using PeekMessageWFn = BOOL(WINAPI*)(LPMSG, HWND, UINT, UINT, UINT);
using GetMessageWFn = BOOL(WINAPI*)(LPMSG, HWND, UINT, UINT);
PeekMessageWFn o_PeekMessageW = nullptr, o_PeekMessageA = nullptr;
GetMessageWFn o_GetMessageW = nullptr, o_GetMessageA = nullptr;

BOOL WINAPI H_PeekMessageW(LPMSG msg, HWND hwnd, UINT lo, UINT hi, UINT flags)
{
    const BOOL r = o_PeekMessageW(msg, hwnd, lo, hi, flags);
    if (r && g_block.load(std::memory_order_relaxed))
        DivertMessage(msg, (flags & PM_REMOVE) != 0, dPeekInput, dPeekMouse, _ReturnAddress());
    return r;
}
BOOL WINAPI H_PeekMessageA(LPMSG msg, HWND hwnd, UINT lo, UINT hi, UINT flags)
{
    const BOOL r = o_PeekMessageA(msg, hwnd, lo, hi, flags);
    if (r && g_block.load(std::memory_order_relaxed))
        DivertMessage(msg, (flags & PM_REMOVE) != 0, dPeekInput, dPeekMouse, _ReturnAddress());
    return r;
}
BOOL WINAPI H_GetMessageW(LPMSG msg, HWND hwnd, UINT lo, UINT hi)
{
    const BOOL r = o_GetMessageW(msg, hwnd, lo, hi);
    if (r > 0 && g_block.load(std::memory_order_relaxed))
        DivertMessage(msg, true, dGetMsgInput, dGetMsgMouse, _ReturnAddress());
    return r;
}
BOOL WINAPI H_GetMessageA(LPMSG msg, HWND hwnd, UINT lo, UINT hi)
{
    const BOOL r = o_GetMessageA(msg, hwnd, lo, hi);
    if (r > 0 && g_block.load(std::memory_order_relaxed))
        DivertMessage(msg, true, dGetMsgInput, dGetMsgMouse, _ReturnAddress());
    return r;
}
// XInput (one detour per loaded xinput dll)
using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
template<int N>
struct XInputHook
{
    static inline XInputGetStateFn original = nullptr;
    static DWORD WINAPI Detour(DWORD user, XINPUT_STATE* state)
    {
        const DWORD r = original(user, state);
        if (r == ERROR_SUCCESS && state && g_blockGamepad && g_block.load(std::memory_order_relaxed) && !FromSelf(_ReturnAddress()))
        {
            Count(dXInput, _ReturnAddress());
            FirstBlock(dXInput, _ReturnAddress(), "XInputGetState (neutral pad)");
            state->dwPacketNumber ^= 0x80000000u; // a "new" packet, so the game does not keep the last one
            std::memset(&state->Gamepad, 0, sizeof(state->Gamepad));
        }
        return r;
    }
};

// DirectInput 8 (A and W device vtables)
using DiAcquireFn = HRESULT(STDMETHODCALLTYPE*)(IDirectInputDevice8W*);
using DiGetDeviceStateFn = HRESULT(STDMETHODCALLTYPE*)(IDirectInputDevice8W*, DWORD, LPVOID);
using DiGetDeviceDataFn = HRESULT(STDMETHODCALLTYPE*)(IDirectInputDevice8W*, DWORD, LPDIDEVICEOBJECTDATA, LPDWORD, DWORD);
std::mutex g_diMutex;
std::unordered_map<void*, BYTE> g_diType;
std::vector<IDirectInputDevice8W*> g_diReleased; // mice we unacquired while the menu is open (AddRef'd)
std::unordered_map<void*, int> g_diLogged;

BYTE DeviceType(IDirectInputDevice8W* d)
{
    std::lock_guard lock(g_diMutex);
    const auto it = g_diType.find(d);
    if (it != g_diType.end())
        return it->second;
    DIDEVCAPS caps{};
    caps.dwSize = sizeof(caps);
    // GetCapabilities has the same layout for the A and W interfaces.
    const BYTE type = SUCCEEDED(d->GetCapabilities(&caps)) ? static_cast<BYTE>(caps.dwDevType & 0xFF) : 0;
    g_diType[d] = type;
    if (g_log)
        Log("dinput device seen: type 0x" + [&] { char t[8]; std::snprintf(t, sizeof(t), "%02X", type); return std::string(t); }() +
            (type == DI8DEVTYPE_MOUSE ? " (mouse)" : type == DI8DEVTYPE_KEYBOARD ? " (keyboard)" : " (other: not blocked)"));
    return type;
}

void ReleaseMouse(IDirectInputDevice8W* d)
{
    std::lock_guard lock(g_diMutex);
    if (std::find(g_diReleased.begin(), g_diReleased.end(), d) != g_diReleased.end())
        return;
    d->AddRef();
    d->Unacquire(); // an exclusive DirectInput mouse would otherwise keep the cursor and the mouse messages
    g_diReleased.push_back(d);
}

bool IsReleased(IDirectInputDevice8W* d)
{
    std::lock_guard lock(g_diMutex);
    return std::find(g_diReleased.begin(), g_diReleased.end(), d) != g_diReleased.end();
}

template<int N>
struct DiHook
{
    static inline DiAcquireFn acquire = nullptr;
    static inline DiGetDeviceStateFn state = nullptr;
    static inline DiGetDeviceDataFn data = nullptr;

    static HRESULT STDMETHODCALLTYPE Acquire(IDirectInputDevice8W* d)
    {
        if (g_block.load(std::memory_order_relaxed) && IsReleased(d))
            return DIERR_OTHERAPPHASPRIO;
        return acquire(d);
    }
    static HRESULT STDMETHODCALLTYPE GetDeviceState(IDirectInputDevice8W* d, DWORD bytes, LPVOID out)
    {
        if (!g_block.load(std::memory_order_relaxed))
            return state(d, bytes, out);
        const BYTE type = DeviceType(d);
        const Diag diag = type == DI8DEVTYPE_KEYBOARD ? dDiStateKeyboard : type == DI8DEVTYPE_MOUSE ? dDiStateMouse : dDiStateOther;
        Count(diag, _ReturnAddress());
        if (type != DI8DEVTYPE_KEYBOARD && type != DI8DEVTYPE_MOUSE)
            return state(d, bytes, out);
        FirstBlock(diag, _ReturnAddress(), type == DI8DEVTYPE_MOUSE ? "DirectInput mouse state" : "DirectInput keyboard state");
        if (type == DI8DEVTYPE_MOUSE)
            ReleaseMouse(d);
        if (out)
            std::memset(out, 0, bytes);
        return DI_OK;
    }
    static HRESULT STDMETHODCALLTYPE GetDeviceData(IDirectInputDevice8W* d, DWORD stride, LPDIDEVICEOBJECTDATA events,
        LPDWORD inOut, DWORD flags)
    {
        if (!g_block.load(std::memory_order_relaxed))
            return data(d, stride, events, inOut, flags);
        const BYTE type = DeviceType(d);
        const Diag diag = type == DI8DEVTYPE_KEYBOARD ? dDiDataKeyboard : type == DI8DEVTYPE_MOUSE ? dDiDataMouse : dDiDataOther;
        Count(diag, _ReturnAddress());
        if (type != DI8DEVTYPE_KEYBOARD && type != DI8DEVTYPE_MOUSE)
            return data(d, stride, events, inOut, flags);
        FirstBlock(diag, _ReturnAddress(), type == DI8DEVTYPE_MOUSE ? "DirectInput mouse data" : "DirectInput keyboard data");
        if (type == DI8DEVTYPE_MOUSE)
        {
            ReleaseMouse(d);
            if (inOut)
                *inOut = 0;
            return DI_OK;
        }
        const HRESULT hr = data(d, stride, events, inOut, flags);
        if (SUCCEEDED(hr) && events && inOut && stride >= sizeof(DWORD) * 2 && !(flags & DIGDD_PEEK))
        {
            // Keep key-ups only, so keys held when the menu opened are released for the game.
            auto* bytes = reinterpret_cast<BYTE*>(events);
            DWORD kept = 0;
            for (DWORD i = 0; i < *inOut; ++i)
            {
                const auto* ev = reinterpret_cast<const DIDEVICEOBJECTDATA*>(bytes + static_cast<size_t>(i) * stride);
                if ((ev->dwData & 0x80) == 0)
                {
                    if (kept != i)
                        std::memmove(bytes + static_cast<size_t>(kept) * stride, ev, stride);
                    ++kept;
                }
            }
            *inOut = kept;
        }
        return hr;
    }
};

template<int N>
void HookDiVtable(void** vtable, const char* which)
{
    Hook(vtable[7], reinterpret_cast<void*>(&DiHook<N>::Acquire), reinterpret_cast<void**>(&DiHook<N>::acquire),
        (std::string("IDirectInputDevice8") + which + "::Acquire").c_str());
    Hook(vtable[9], reinterpret_cast<void*>(&DiHook<N>::GetDeviceState), reinterpret_cast<void**>(&DiHook<N>::state),
        (std::string("IDirectInputDevice8") + which + "::GetDeviceState").c_str());
    Hook(vtable[10], reinterpret_cast<void*>(&DiHook<N>::GetDeviceData), reinterpret_cast<void**>(&DiHook<N>::data),
        (std::string("IDirectInputDevice8") + which + "::GetDeviceData").c_str());
}

void InstallInputHooks()
{
    static bool done = false;
    if (done)
        return;
    done = true;
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&InstallInputHooks), &self);
    if (self)
    {
        const auto* base = reinterpret_cast<const BYTE*>(self);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        g_selfBegin = reinterpret_cast<uintptr_t>(base);
        g_selfEnd = g_selfBegin + nt->OptionalHeader.SizeOfImage;
    }
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED)
    {
        Log(std::string("MH_Initialize failed: ") + MH_StatusToString(init) + "; the game will also see menu input");
        return;
    }

    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    bool user = user32 != nullptr;
    user &= Hook(reinterpret_cast<void*>(GetProcAddress(user32, "GetAsyncKeyState")), reinterpret_cast<void*>(&H_GetAsyncKeyState),
        reinterpret_cast<void**>(&o_GetAsyncKeyState), "GetAsyncKeyState");
    user &= Hook(reinterpret_cast<void*>(GetProcAddress(user32, "GetKeyboardState")), reinterpret_cast<void*>(&H_GetKeyboardState),
        reinterpret_cast<void**>(&o_GetKeyboardState), "GetKeyboardState");
    user &= Hook(reinterpret_cast<void*>(GetProcAddress(user32, "GetCursorPos")), reinterpret_cast<void*>(&H_GetCursorPos),
        reinterpret_cast<void**>(&o_GetCursorPos), "GetCursorPos");
    user &= Hook(reinterpret_cast<void*>(GetProcAddress(user32, "SetCursorPos")), reinterpret_cast<void*>(&H_SetCursorPos),
        reinterpret_cast<void**>(&o_SetCursorPos), "SetCursorPos");
    user &= Hook(reinterpret_cast<void*>(GetProcAddress(user32, "ClipCursor")), reinterpret_cast<void*>(&H_ClipCursor),
        reinterpret_cast<void**>(&o_ClipCursor), "ClipCursor");
    user &= Hook(reinterpret_cast<void*>(GetProcAddress(user32, "GetCursorInfo")), reinterpret_cast<void*>(&H_GetCursorInfo),
        reinterpret_cast<void**>(&o_GetCursorInfo), "GetCursorInfo");
    // On current Windows GetPhysicalCursorPos can be the same code as GetCursorPos (then that detour covers it).
    if (!Hook(reinterpret_cast<void*>(GetProcAddress(user32, "GetPhysicalCursorPos")), reinterpret_cast<void*>(&H_GetPhysicalCursorPos),
            reinterpret_cast<void**>(&o_GetPhysicalCursorPos), "GetPhysicalCursorPos"))
        Log("GetPhysicalCursorPos not hooked separately (shares GetCursorPos's code or is missing)");
    if (user)
        g_hooksInstalled |= 8u;
    bool raw = user32 != nullptr;
    raw &= Hook(reinterpret_cast<void*>(GetProcAddress(user32, "GetRawInputData")), reinterpret_cast<void*>(&H_GetRawInputData),
        reinterpret_cast<void**>(&o_GetRawInputData), "GetRawInputData");
    raw &= Hook(reinterpret_cast<void*>(GetProcAddress(user32, "GetRawInputBuffer")), reinterpret_cast<void*>(&H_GetRawInputBuffer),
        reinterpret_cast<void**>(&o_GetRawInputBuffer), "GetRawInputBuffer");
    raw &= Hook(reinterpret_cast<void*>(GetProcAddress(user32, "RegisterRawInputDevices")), reinterpret_cast<void*>(&H_RegisterRawInputDevices),
        reinterpret_cast<void**>(&o_RegisterRawInputDevices), "RegisterRawInputDevices");
    if (raw)
        g_hooksInstalled |= 16u;
    bool loop = user32 != nullptr;
    loop &= Hook(reinterpret_cast<void*>(GetProcAddress(user32, "PeekMessageW")), reinterpret_cast<void*>(&H_PeekMessageW),
        reinterpret_cast<void**>(&o_PeekMessageW), "PeekMessageW");
    loop &= Hook(reinterpret_cast<void*>(GetProcAddress(user32, "PeekMessageA")), reinterpret_cast<void*>(&H_PeekMessageA),
        reinterpret_cast<void**>(&o_PeekMessageA), "PeekMessageA");
    loop &= Hook(reinterpret_cast<void*>(GetProcAddress(user32, "GetMessageW")), reinterpret_cast<void*>(&H_GetMessageW),
        reinterpret_cast<void**>(&o_GetMessageW), "GetMessageW");
    loop &= Hook(reinterpret_cast<void*>(GetProcAddress(user32, "GetMessageA")), reinterpret_cast<void*>(&H_GetMessageA),
        reinterpret_cast<void**>(&o_GetMessageA), "GetMessageA");
    if (loop)
        g_hooksInstalled |= 32u;

    // XInput: whichever versions the process already loaded (DSR imports xinput1_3.dll).
    const wchar_t* xinputs[] = { L"xinput1_3.dll", L"xinput1_4.dll", L"xinput9_1_0.dll" };
    void* const xdetours[] = { reinterpret_cast<void*>(&XInputHook<0>::Detour), reinterpret_cast<void*>(&XInputHook<1>::Detour),
        reinterpret_cast<void*>(&XInputHook<2>::Detour) };
    void** const xoriginals[] = { reinterpret_cast<void**>(&XInputHook<0>::original),
        reinterpret_cast<void**>(&XInputHook<1>::original), reinterpret_cast<void**>(&XInputHook<2>::original) };
    std::string xinputLog;
    for (int i = 0; i < 3; ++i)
        if (HMODULE m = GetModuleHandleW(xinputs[i]))
            if (Hook(reinterpret_cast<void*>(GetProcAddress(m, "XInputGetState")), xdetours[i], xoriginals[i], "XInputGetState"))
            {
                g_hooksInstalled |= 4u;
                xinputLog += (xinputLog.empty() ? "" : ", ") + Narrow(xinputs[i]);
            }

    // DirectInput 8: a throwaway keyboard device of each interface flavour yields the device vtables.
    HMODULE dinput = GetModuleHandleW(L"dinput8.dll");
    if (!dinput)
        dinput = LoadLibraryExW(L"dinput8.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    using CreateFn = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    const auto create = dinput ? reinterpret_cast<CreateFn>(GetProcAddress(dinput, "DirectInput8Create")) : nullptr;
    bool di = false;
    if (create)
    {
        ComPtr<IDirectInput8W> w;
        ComPtr<IDirectInputDevice8W> wd;
        if (SUCCEEDED(create(self, DIRECTINPUT_VERSION, IID_IDirectInput8W, reinterpret_cast<void**>(w.GetAddressOf()), nullptr)) &&
            SUCCEEDED(w->CreateDevice(GUID_SysKeyboard, &wd, nullptr)))
        {
            HookDiVtable<0>(*reinterpret_cast<void***>(wd.Get()), "W");
            di = true;
        }
        ComPtr<IDirectInput8A> a;
        ComPtr<IDirectInputDevice8A> ad;
        if (SUCCEEDED(create(self, DIRECTINPUT_VERSION, IID_IDirectInput8A, reinterpret_cast<void**>(a.GetAddressOf()), nullptr)) &&
            SUCCEEDED(a->CreateDevice(GUID_SysKeyboard, &ad, nullptr)))
        {
            HookDiVtable<1>(*reinterpret_cast<void***>(ad.Get()), "A");
            di = true;
        }
    }
    if (di)
        g_hooksInstalled |= 2u;
    Log(std::string("input hooks: user32 ") + (user ? "ok" : "FAILED") + ", raw input " + (raw ? "ok" : "FAILED") +
        ", message loop " + (loop ? "ok" : "FAILED") + ", xinput " +
        (xinputLog.empty() ? "none loaded" : xinputLog) + ", dinput8 " + (di ? "ok" : "FAILED"));
}

// Called when the menu lets go of the input (closed and every key released).
void EndBlock()
{
    g_block = false;
    {
        std::lock_guard lock(g_clipMutex);
        if (g_gameClipRequested)
            RealClip(g_gameClipNull ? nullptr : &g_gameClip);
        else if (g_weClipped)
            RealClip(&g_savedClip);
        g_gameClipRequested = false;
        g_weClipped = false;
    }
    std::vector<IDirectInputDevice8W*> released;
    {
        std::lock_guard lock(g_diMutex);
        released.swap(g_diReleased);
    }
    for (IDirectInputDevice8W* d : released)
    {
        d->Acquire(); // through our hook, which passes it on now; the game re-acquires on DIERR_NOTACQUIRED too
        d->Release();
    }
    if (!released.empty())
        Log("input returned to the game (" + std::to_string(released.size()) + " DirectInput mouse re-acquired)");
}

// ---------------------------------------------------------------------------------------------------------
// Window and ImGui

HWND g_hwnd = nullptr;
WNDPROC g_prevProc = nullptr;
bool g_win32Ready = false;
bool g_dx11Ready = false;
ComPtr<ID3D11Device> g_device;
ComPtr<ID3D11DeviceContext> g_context;
ImGuiStyle g_baseStyle;
float g_styleScale = 0.0f;
bool g_lastWantText = false;

bool IsInputMessage(UINT m)
{
    return (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST) || m == WM_KEYDOWN || m == WM_KEYUP || m == WM_CHAR ||
        m == WM_DEADCHAR || m == WM_UNICHAR || m == WM_INPUT || m == WM_MOUSEHOVER || m == WM_MOUSELEAVE;
}

LRESULT CALLBACK MenuWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (g_open.load(std::memory_order_relaxed) && g_imguiReady)
    {
        LRESULT r = 0;
        {
            std::lock_guard lock(g_imguiMutex);
            r = ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam);
        }
        if (msg == WM_SETCURSOR && r)
            return TRUE; // ImGui draws the cursor and hid the OS one
        if (IsInputMessage(msg))
            return msg == WM_INPUT ? DefWindowProcW(hwnd, msg, wParam, lParam) : 0;
    }
    else if (g_block.load(std::memory_order_relaxed) && IsInputMessage(msg))
        return msg == WM_INPUT ? DefWindowProcW(hwnd, msg, wParam, lParam) : 0; // keys still held after closing
    return CallWindowProcW(g_prevProc, hwnd, msg, wParam, lParam);
}

void Unsubclass()
{
    if (!g_hwnd || !g_prevProc)
        return;
    if (IsWindow(g_hwnd) && GetWindowLongPtrW(g_hwnd, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(&MenuWndProc))
        SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_prevProc));
    else
        Log("window procedure was replaced after ours; left in place");
    g_prevProc = nullptr;
}

bool Subclass(HWND hwnd)
{
    SetLastError(0);
    const LONG_PTR previous = SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&MenuWndProc));
    if (!previous && GetLastError() != 0)
    {
        Log("SetWindowLongPtrW(GWLP_WNDPROC) failed, error " + std::to_string(GetLastError()));
        return false;
    }
    g_prevProc = reinterpret_cast<WNDPROC>(previous);
    g_hooksInstalled |= 1u;
    return true;
}

void SetupStyle()
{
    ImGui::StyleColorsDark();
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 6.0f;
    s.ChildRounding = 4.0f;
    s.FrameRounding = 4.0f;
    s.PopupRounding = 4.0f;
    s.GrabRounding = 3.0f;
    s.TabRounding = 4.0f;
    s.WindowPadding = ImVec2(12, 10);
    s.FramePadding = ImVec2(8, 4);
    s.ItemSpacing = ImVec2(8, 6);
    s.Colors[ImGuiCol_WindowBg] = ImVec4(0.07f, 0.07f, 0.09f, 1.0f);
    s.Colors[ImGuiCol_PopupBg] = ImVec4(0.09f, 0.09f, 0.11f, 0.96f);
    s.Colors[ImGuiCol_TitleBgActive] = ImVec4(0.16f, 0.20f, 0.28f, 1.0f);
    s.Colors[ImGuiCol_Header] = ImVec4(0.26f, 0.36f, 0.52f, 0.55f);
    g_baseStyle = s;
    g_styleScale = 0.0f;
}

void ApplyScale(float scale)
{
    if (std::fabs(scale - g_styleScale) < 0.01f)
        return;
    ImGuiStyle& s = ImGui::GetStyle();
    s = g_baseStyle;
    s.ScaleAllSizes(scale);
    s.FontSizeBase = kBaseFontPx;
    s.FontScaleMain = scale;
    g_styleScale = scale;
}

bool EnsureInit(IDXGISwapChain* swapChain)
{
    DXGI_SWAP_CHAIN_DESC desc{};
    ComPtr<ID3D11Device> device;
    if (FAILED(swapChain->GetDesc(&desc)) || !desc.OutputWindow ||
        FAILED(swapChain->GetDevice(IID_PPV_ARGS(&device))) || !device)
    {
        Log("init failed: no swapchain window or D3D11 device");
        return false;
    }
    std::lock_guard lock(g_imguiMutex);
    if (!ImGui::GetCurrentContext())
    {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr; // nothing written to the game folder
        io.LogFilename = nullptr;
        io.MouseDrawCursor = true;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        char windows[MAX_PATH]{};
        GetWindowsDirectoryA(windows, MAX_PATH);
        const std::string font = std::string(windows) + "\\Fonts\\segoeui.ttf";
        if (GetFileAttributesA(font.c_str()) == INVALID_FILE_ATTRIBUTES || !io.Fonts->AddFontFromFileTTF(font.c_str(), kBaseFontPx))
            io.Fonts->AddFontDefault();
        SetupStyle();
    }
    if (desc.OutputWindow != g_hwnd)
    {
        if (g_win32Ready)
            ImGui_ImplWin32_Shutdown();
        Unsubclass();
        g_win32Ready = ImGui_ImplWin32_Init(desc.OutputWindow);
        g_hwnd = desc.OutputWindow;
        g_menuHwnd = g_hwnd;
        if (!g_win32Ready || !Subclass(g_hwnd))
        {
            Log("init failed: ImGui Win32 backend / window subclass");
            return false;
        }
    }
    if (device.Get() != g_device.Get())
    {
        if (g_dx11Ready)
            ImGui_ImplDX11_Shutdown();
        g_device = device;
        g_context.Reset();
        device->GetImmediateContext(&g_context);
        g_dx11Ready = g_context && ImGui_ImplDX11_Init(g_device.Get(), g_context.Get());
        if (!g_dx11Ready)
        {
            Log("init failed: ImGui DX11 backend");
            return false;
        }
    }
    g_imguiReady = true;
    InstallInputHooks();
    return true;
}

bool GameFocused()
{
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

void DoOpen(IDXGISwapChain* swapChain)
{
    if (!EnsureInit(swapChain))
    {
        g_initFailed = true;
        return;
    }
    g_initFailed = false;
    Reread(true);
    g_profileCache.clear(); // profile files may have been edited by hand
    {
        std::lock_guard lock(g_imguiMutex);
        ImGuiIO& io = ImGui::GetIO();
        io.ClearInputKeys();
        io.ClearInputMouse();
    }
    if (o_GetCursorPos)
        o_GetCursorPos(&g_frozenCursor);
    else
        GetCursorPos(&g_frozenCursor);
    // The game confines the cursor: keep it on the window's client area so all of the menu can be reached.
    RECT clip{};
    const RECT virtualScreen{ GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
        GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN),
        GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN) };
    {
        std::lock_guard lock(g_clipMutex);
        g_weClipped = false;
        g_gameClipRequested = false;
        if (GameFocused() && GetClipCursor(&clip) && !EqualRect(&clip, &virtualScreen))
        {
            RECT client{};
            GetClientRect(g_hwnd, &client);
            POINT a{ client.left, client.top }, b{ client.right, client.bottom };
            ClientToScreen(g_hwnd, &a);
            ClientToScreen(g_hwnd, &b);
            const RECT area{ a.x, a.y, b.x, b.y };
            g_savedClip = clip;
            g_weClipped = RealClip(&area) != FALSE;
        }
    }
    g_absFrozen = false;
    LogRegisteredRawDevices("menu opened");
    DiagTick(true); // start a fresh 1 s window
    g_block = true;
    g_open = true;
    Log("open (hotkey " + KeyName(g_hotkey) + ", " + std::to_string(g_entries.size()) + " settings, " +
        std::to_string(g_presets.size()) + " presets" + (g_weClipped ? ", cursor clip widened to the window" : "") + ")");
}

void DoClose(const char* why)
{
    if (!g_open)
        return;
    FlushEntries(true);
    FlushOpacity(true);
    g_open = false;
    g_closedAt = NowMs();
    DiagTick(true);
    Log(std::string("closed (") + why + ", " + std::to_string(g_writeCount) + " ini writes so far)");
}

// ---------------------------------------------------------------------------------------------------------
// UI

const ImVec4 kYellow(1.0f, 0.82f, 0.25f, 1.0f);
const ImVec4 kLive(0.45f, 0.85f, 0.55f, 1.0f);
const ImVec4 kMuted(0.6f, 0.6f, 0.65f, 1.0f);

void Rect(const std::string& id)
{
    if (!g_recordRects)
        return;
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    g_rects[id] = ImVec4(a.x, a.y, b.x, b.y);
}

void Tooltip(const Setting& s)
{
    if (!ImGui::BeginItemTooltip())
        return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
    if (s.tooltip && *s.tooltip)
        ImGui::TextUnformatted(s.tooltip);
    if (s.file && s.section && s.key)
        ImGui::TextColored(kMuted, "%s [%s] %s%s", Narrow(s.file).c_str(), Narrow(s.section).c_str(), Narrow(s.key).c_str(),
            s.defaultValue ? (" (default " + Narrow(s.defaultValue) + ")").c_str() : "");
    else
        ImGui::TextColored(kMuted, "Fixed in the DLL (not an ini key).");
    if (s.type != Type::Hotkey)
        ImGui::TextColored(kMuted, s.apply == Apply::Live ? "Applies live."
            : "Value used at startup: read once when the game starts. The menu shows the ini; an in-game hotkey "
              "can change the running state without writing the ini.");
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

void DrawControl(int index)
{
    Entry& e = g_entries[static_cast<size_t>(index)];
    const Setting& s = *e.s;
    const std::wstring value = Effective(e);
    const std::string rectId = std::string("set.") + s.id;
    ImGui::SetNextItemWidth(-FLT_MIN);
    switch (s.type)
    {
    case Type::Bool:
    {
        bool b = ParseLong(value) != 0;
        if (ImGui::Checkbox("##v", &b))
            SetValue(index, b ? L"1" : L"0", false);
        break;
    }
    case Type::Int:
    {
        int v = static_cast<int>(ParseLong(value, static_cast<long>(s.minValue)));
        const int lo = static_cast<int>(s.minValue), hi = static_cast<int>(s.maxValue);
        if (ImGui::SliderInt("##v", &v, lo, std::max(hi, lo), "%d", ImGuiSliderFlags_AlwaysClamp))
            SetValue(index, std::to_wstring(static_cast<long>(Clamp(s, v))), true);
        e.active = ImGui::IsItemActive();
        break;
    }
    case Type::Float:
    {
        double d = s.minValue;
        ParseDouble(value, d);
        float v = static_cast<float>(d);
        ImGuiSliderFlags flags = ImGuiSliderFlags_AlwaysClamp;
        if (s.minValue > 0.0f && s.maxValue / s.minValue >= 100.0f)
            flags |= ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_NoRoundToFormat;
        if (ImGui::SliderFloat("##v", &v, s.minValue, std::max(s.maxValue, s.minValue), s.fmt ? s.fmt : "%.3f", flags))
            SetValue(index, FormatFloat(s, Clamp(s, v)), true);
        e.active = ImGui::IsItemActive();
        break;
    }
    case Type::Choice:
    {
        int current = -1;
        for (int i = 0; i < s.choiceCount && s.choices; ++i)
            if (s.choices[i].value && Same(s, value, s.choices[i].value))
                current = i;
        const std::string preview = current >= 0 && s.choices[current].label ? s.choices[current].label
                                                                            : Narrow(value);
        if (ImGui::BeginCombo("##v", preview.c_str()))
        {
            for (int i = 0; i < s.choiceCount && s.choices; ++i)
            {
                ImGui::PushID(i);
                if (ImGui::Selectable(s.choices[i].label ? s.choices[i].label : "?", i == current) && i != current &&
                    s.choices[i].value)
                    SetValue(index, s.choices[i].value, false);
                Rect("opt." + std::to_string(i));
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        break;
    }
    case Type::Hotkey:
    {
        // ini key present: a decimal virtual-key code; absent or hard-coded: the default display name
        ImGui::AlignTextToFramePadding();
        double vk = 0.0;
        const std::string shown = e.present && ParseDouble(value, vk) ? KeyName(static_cast<int>(vk)) : Narrow(value);
        ImGui::TextUnformatted(shown.c_str());
        break;
    }
    }
    Rect(rectId);
    if (s.type == Type::Int || s.type == Type::Float)
        if (ImGui::IsItemDeactivatedAfterEdit())
            WriteEntry(e, true);
    Tooltip(s);
}

void ResetEntry(int index)
{
    Entry& e = g_entries[static_cast<size_t>(index)];
    if (e.s->type == Type::Hotkey || !DiffersFromDefault(e))
        return;
    SetValue(index, e.s->defaultValue, false);
}

void DrawSettingRow(int index)
{
    Entry& e = g_entries[static_cast<size_t>(index)];
    const Setting& s = *e.s;
    ImGui::PushID(s.id);
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(s.label ? s.label : s.id);
    Tooltip(s);
    ImGui::TableSetColumnIndex(1);
    DrawControl(index);
    ImGui::TableSetColumnIndex(2);
    ImGui::AlignTextToFramePadding();
    if (s.type == Type::Hotkey)
        ; // display only: no apply tag
    else if (s.apply == Apply::Live)
        ImGui::TextColored(kLive, "live");
    else
        ImGui::TextColored(kMuted, "value used at startup");
    ImGui::TableSetColumnIndex(3);
    if (s.type != Type::Hotkey && DiffersFromDefault(e))
    {
        if (ImGui::SmallButton("Reset"))
            ResetEntry(index);
        Rect(std::string("reset.") + s.id);
        if (ImGui::BeginItemTooltip())
        {
            ImGui::Text("Back to the default (%s)", Narrow(s.defaultValue).c_str());
            ImGui::EndTooltip();
        }
    }
    const bool restart = RestartPendingAt(e);
    const bool missing = !FileExists(e.path);
    if (restart || missing)
    {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(1);
        if (restart)
            ImGui::TextColored(kYellow, "Restart the game to apply (value used at startup: %s)", Narrow(e.startup).c_str());
        if (missing)
            ImGui::TextColored(kMuted, "%s is missing: the default is shown; a change creates it", Narrow(s.file).c_str());
    }
    ImGui::PopID();
}

void ApplyPreset(const Preset& p, int option)
{
    const PresetOption& o = p.options[option];
    int writes = 0;
    for (int v = 0; v < o.valueCount && o.values; ++v)
    {
        const auto it = o.values[v].settingId ? g_byId.find(o.values[v].settingId) : g_byId.end();
        if (it == g_byId.end() || !o.values[v].value)
            continue;
        const Entry& e = g_entries[static_cast<size_t>(it->second)];
        if (Same(*e.s, Effective(e), o.values[v].value))
            continue;
        SetValue(it->second, o.values[v].value, false);
        ++writes;
    }
    Log(std::string("preset ") + p.id + " -> " + (o.label ? o.label : "?") + " (" + std::to_string(writes) + " keys written)");
}

bool Visible(const Entry& e) { return g_showAdvanced || !e.s->advanced; }

bool BeginSettingsTable(const char* id, float scale)
{
    if (!ImGui::BeginTable(id, 4, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX))
        return false;
    ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthStretch, 0.42f);
    ImGui::TableSetupColumn("control", ImGuiTableColumnFlags_WidthStretch, 0.58f);
    ImGui::TableSetupColumn("tag", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("value used at startup").x);
    ImGui::TableSetupColumn("reset", ImGuiTableColumnFlags_WidthFixed, 52.0f * scale);
    return true;
}

void DrawCategory(const Category& cat, float scale)
{
    bool any = false;
    for (size_t t = 0; t < g_tools.size(); ++t)
    {
        if (g_tools[t].category != cat.name)
            continue;
        ImGui::PushID(static_cast<int>(t));
        if (ImGui::Button(("Open " + g_tools[t].label).c_str()))
        {
            g_activeTool = static_cast<int>(t);
            Log("tool \"" + g_tools[t].label + "\" opened");
        }
        if (!g_tools[t].tooltip.empty() && ImGui::BeginItemTooltip())
        {
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
            ImGui::TextUnformatted(g_tools[t].tooltip.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
        ImGui::PopID();
        any = true;
    }
    if (!cat.presets.empty())
    {
        ImGui::SeparatorText("Presets");
        if (BeginSettingsTable("presets", scale))
        {
            for (const int pi : cat.presets)
            {
                const Preset& p = *g_presets[static_cast<size_t>(pi)];
                ImGui::PushID(p.id);
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(p.label ? p.label : p.id);
                auto tip = [&] {
                    if (p.tooltip && *p.tooltip && ImGui::BeginItemTooltip())
                    {
                        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
                        ImGui::TextUnformatted(p.tooltip);
                        ImGui::PopTextWrapPos();
                        ImGui::EndTooltip();
                    }
                };
                tip();
                ImGui::TableSetColumnIndex(1);
                const int match = MatchPreset(p);
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::BeginCombo("##preset", match >= 0 && p.options[match].label ? p.options[match].label : "Custom"))
                {
                    for (int o = 0; o < p.optionCount; ++o)
                    {
                        ImGui::PushID(o);
                        if (ImGui::Selectable(p.options[o].label ? p.options[o].label : "?", o == match) && o != match)
                            ApplyPreset(p, o);
                        Rect("opt." + std::to_string(o));
                        ImGui::PopID();
                    }
                    ImGui::EndCombo();
                }
                Rect(std::string("preset.") + p.id);
                tip();
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        any = true;
    }
    for (const Group& g : cat.groups)
    {
        if (std::none_of(g.entries.begin(), g.entries.end(), [](int i) { return Visible(g_entries[static_cast<size_t>(i)]); }))
            continue;
        if (!g.name.empty())
            ImGui::SeparatorText(g.name.c_str());
        else if (any)
            ImGui::Separator();
        ImGui::PushID(g.name.c_str());
        if (BeginSettingsTable("settings", scale))
        {
            for (const int i : g.entries)
                if (Visible(g_entries[static_cast<size_t>(i)]))
                    DrawSettingRow(i);
            ImGui::EndTable();
        }
        ImGui::PopID();
        any = true;
    }
    if (!any)
    {
        ImGui::TextColored(kMuted, cat.groups.empty() ? "Nothing to set here." : "Only advanced settings here: tick \"Show advanced\".");
        return;
    }
    ImGui::Spacing();
    ImGui::Separator();
    if (ImGui::Button("Reset category to defaults"))
        ImGui::OpenPopup("reset_category");
    Rect("resetcat");
    if (ImGui::BeginPopupModal("reset_category", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar))
    {
        int count = 0;
        for (const Group& g : cat.groups)
            for (const int i : g.entries)
                if (Visible(g_entries[static_cast<size_t>(i)]) && g_entries[static_cast<size_t>(i)].s->type != Type::Hotkey &&
                    DiffersFromDefault(g_entries[static_cast<size_t>(i)]))
                    ++count;
        ImGui::Text("Reset %d %s setting%s of \"%s\" to the defaults?", count, g_showAdvanced ? "shown" : "shown (non-advanced)",
            count == 1 ? "" : "s", cat.name.c_str());
        if (ImGui::Button("Reset") )
        {
            for (const Group& g : cat.groups)
                for (const int i : g.entries)
                    if (Visible(g_entries[static_cast<size_t>(i)]))
                        ResetEntry(i);
            Log("category \"" + cat.name + "\" reset to defaults (" + std::to_string(count) + " keys)");
            ImGui::CloseCurrentPopup();
        }
        Rect("resetcat.confirm");
        ImGui::SameLine();
        if (ImGui::Button("Cancel"))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

void PickMap(const std::string& key)
{
    if (!ProfileExists(key))
    {
        g_askCreate = key;
        g_openAskCreate = true;
        return;
    }
    g_selectedMap = key;
    const int writes = ApplyProfile(key, "picked in the menu");
    Note(writes > 0 ? "Loaded (" + std::to_string(writes) + " changed)" : "Loaded (no changes)");
}

void SmallTip(const char* text)
{
    if (!ImGui::BeginItemTooltip())
        return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

void DrawMapControls(float scale)
{
    const maps::MapInfo* selected = maps::Find(g_selectedMap.c_str());
    const bool modified = selected && ProfileDiffers(g_selectedMap);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Map");
    ImGui::SameLine();
    std::string preview = selected ? selected->name : "Pick a map";
    if (selected && g_selectedMap == g_activeMap)
        preview += (g_activeGuess ? "  (here?)" : "  (here)");
    if (modified)
        preview += "  *";
    ImGui::SetNextItemWidth(260.0f * scale);
    if (ImGui::BeginCombo("##map", preview.c_str(), ImGuiComboFlags_HeightLarge))
    {
        for (const maps::MapInfo& m : maps::kMaps)
        {
            ImGui::PushID(m.key);
            std::string label = m.name;
            if (g_activeMap == m.key)
                label += (g_activeGuess ? "  (here?)" : "  (here)");
            const bool exists = ProfileExists(m.key);
            if (!exists)
                ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
            if (ImGui::Selectable((label + (exists ? "" : "  (no saved settings)")).c_str(), g_selectedMap == m.key) &&
                g_selectedMap != m.key)
                PickMap(m.key);
            if (!exists)
                ImGui::PopStyleColor();
            Rect(std::string("mapopt.") + m.key);
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    Rect("map");
    SmallTip("Settings are saved per map. Entering a map loads its saved settings; picking a map here loads that "
             "map's settings now. Edits apply live but stay unsaved (marked *) until you press Save; entering another "
             "map drops unsaved edits. \"(here?)\" = the map you are in is still a guess (map detection not confirmed).");
    ImGui::SameLine();
    ImGui::BeginDisabled(!selected);
    if (ImGui::Button("Save") && selected)
        Note(WriteProfile(g_selectedMap, "Save button") ? "Saved" : "Save failed (see dsrfix.log)");
    ImGui::EndDisabled();
    Rect("map.save");
    if (selected)
        SmallTip(("Save the current settings for " + std::string(selected->name) + ".").c_str());
    ImGui::SameLine();
    if (ImGui::Button("Save to all maps"))
        ImGui::OpenPopup("map_saveall");
    Rect("map.saveall");
    SmallTip("Save the current settings for every map (asks first; replaces each map's saved settings).");
    if (ImGui::BeginPopupModal("map_saveall", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar))
    {
        ImGui::Text("Save the current settings to all %d maps?", maps::kMapCount);
        ImGui::TextUnformatted("Every map's saved settings are replaced by what is set now.");
        if (ImGui::Button("Save to all maps##confirm"))
        {
            int saved = 0;
            for (const maps::MapInfo& m : maps::kMaps)
                saved += WriteProfile(m.key, "Save to all maps") ? 1 : 0;
            Log("profiles: saved to " + std::to_string(saved) + " of " + std::to_string(maps::kMapCount) + " maps");
            Note(saved == maps::kMapCount ? "Saved to all maps"
                                          : "Saved " + std::to_string(saved) + " of " + std::to_string(maps::kMapCount) +
                        " (see dsrfix.log)");
            ImGui::CloseCurrentPopup();
        }
        Rect("map.saveall.confirm");
        ImGui::SameLine();
        if (ImGui::Button("Cancel##saveall"))
            ImGui::CloseCurrentPopup();
        Rect("map.saveall.cancel");
        ImGui::EndPopup();
    }
    if (!g_profileNote.empty() && NowMs() - g_profileNoteAt < 3000)
    {
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(kLive, "%s", g_profileNote.c_str());
    }
    else if (modified)
    {
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(kYellow, "unsaved");
    }

    if (g_openAskCreate)
    {
        ImGui::OpenPopup("map_create");
        g_openAskCreate = false;
    }
    if (ImGui::BeginPopupModal("map_create", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar))
    {
        const maps::MapInfo* m = maps::Find(g_askCreate.c_str());
        ImGui::Text("No saved settings for %s.", m ? m->name : g_askCreate.c_str());
        ImGui::TextUnformatted("Use the current settings as the template for this map?");
        if (ImGui::Button("Use current settings"))
        {
            if (WriteProfile(g_askCreate, "created from the current settings"))
            {
                g_selectedMap = g_askCreate;
                Note("Created");
            }
            ImGui::CloseCurrentPopup();
        }
        Rect("map.create");
        ImGui::SameLine();
        if (ImGui::Button("Cancel"))
            ImGui::CloseCurrentPopup();
        Rect("map.cancel");
        ImGui::EndPopup();
    }
}

void DrawMenu(float scale)
{
    if (g_recordRects)
        g_rects.clear();
    for (Entry& e : g_entries)
        e.active = false; // set again by the widgets drawn this frame
    const ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowSize(ImVec2(std::min(io.DisplaySize.x * 0.92f, 940.0f * scale),
                                 std::min(io.DisplaySize.y * 0.88f, 660.0f * scale)), ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(g_opacity);
    bool open = true;
    if (ImGui::Begin("DSR mod settings###dsr_menu", &open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings))
    {
        if (ImGui::Checkbox("Show advanced", &g_showAdvanced))
            WriteMenu(L"ShowAdvanced", g_showAdvanced ? L"1" : L"0");
        Rect("advanced");
        ImGui::SameLine(0.0f, 24.0f * scale);
        ImGui::SetNextItemWidth(150.0f * scale);
        if (ImGui::SliderFloat("Opacity", &g_opacity, 0.2f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
            g_opacityPending = true;
        Rect("opacity");
        if (ImGui::IsItemDeactivatedAfterEdit())
            FlushOpacity(true);
        else if (!ImGui::IsItemActive())
            FlushOpacity(true);
        else
            FlushOpacity(false);
        if (g_profilesOn)
        {
            ImGui::SameLine(0.0f, 24.0f * scale);
            DrawMapControls(scale);
        }
        const std::string hint = KeyName(g_hotkey) + " / Esc closes";
        const float closeWidth = ImGui::CalcTextSize("Close").x + ImGui::GetStyle().FramePadding.x * 2.0f;
        ImGui::SameLine();
        const float hintWidth = ImGui::CalcTextSize(hint.c_str()).x + ImGui::GetStyle().ItemSpacing.x;
        const float avail = ImGui::GetContentRegionAvail().x;
        if (avail > hintWidth + closeWidth)
        {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - hintWidth - closeWidth);
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(kMuted, "%s", hint.c_str());
            ImGui::SameLine();
        }
        else if (avail > closeWidth)
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - closeWidth);
        if (ImGui::Button("Close"))
            open = false;
        Rect("close");

        int restartCount = 0;
        for (const Entry& e : g_entries)
            restartCount += RestartPendingAt(e) ? 1 : 0;
        if (restartCount > 0)
        {
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.35f, 0.27f, 0.05f, 0.55f));
            ImGui::BeginChild("banner", ImVec2(0, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
            ImGui::TextColored(kYellow, "Restart the game to apply %d changed setting%s (marked below).", restartCount,
                restartCount == 1 ? "" : "s");
            ImGui::EndChild();
            ImGui::PopStyleColor();
        }
        ImGui::Separator();

        if (g_cats.empty())
        {
            ImGui::TextColored(kMuted, "The settings catalog is empty.");
        }
        else
        {
            int selected = -1;
            for (size_t i = 0; i < g_cats.size(); ++i)
                if (g_cats[i].name == g_category)
                    selected = static_cast<int>(i);
            if (selected < 0)
            {
                selected = 0; // first category; written only when the user picks one
                g_category = g_cats[0].name;
            }
            float listWidth = 0.0f;
            for (const Category& c : g_cats)
                listWidth = std::max(listWidth, ImGui::CalcTextSize(c.name.c_str()).x);
            listWidth += ImGui::GetStyle().WindowPadding.x * 2.0f + 18.0f * scale;
            ImGui::BeginChild("categories", ImVec2(listWidth, 0), ImGuiChildFlags_Borders);
            for (size_t i = 0; i < g_cats.size(); ++i)
            {
                bool pending = false;
                for (const Group& g : g_cats[i].groups)
                    for (const int k : g.entries)
                        pending |= RestartPendingAt(g_entries[static_cast<size_t>(k)]);
                if (pending)
                    ImGui::PushStyleColor(ImGuiCol_Text, kYellow);
                if (ImGui::Selectable(g_cats[i].name.c_str(), static_cast<int>(i) == selected) && static_cast<int>(i) != selected)
                {
                    selected = static_cast<int>(i);
                    g_category = g_cats[i].name;
                    WriteMenu(L"Category", Widen(g_category.c_str()));
                }
                if (pending)
                    ImGui::PopStyleColor();
                Rect("cat." + g_cats[i].name);
            }
            ImGui::EndChild();
            ImGui::SameLine();
            ImGui::BeginChild("content", ImVec2(0, 0), ImGuiChildFlags_None);
            DrawCategory(g_cats[static_cast<size_t>(selected)], scale);
            ImGui::EndChild();
        }
    }
    ImGui::End();
    if (!open)
        g_request = 2;
}

void RenderFrame(IDXGISwapChain* swapChain)
{
    ComPtr<ID3D11Texture2D> backBuffer;
    if (FAILED(swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) || !backBuffer)
        return;
    D3D11_TEXTURE2D_DESC bd{};
    backBuffer->GetDesc(&bd);
    RECT client{};
    GetClientRect(g_hwnd, &client);
    const float cw = static_cast<float>(client.right - client.left), ch = static_cast<float>(client.bottom - client.top);
    if (bd.Width == 0 || bd.Height == 0 || cw <= 0.0f || ch <= 0.0f)
        return; // minimized
    DXGI_FORMAT format = bd.Format;
    switch (format)
    {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: format = DXGI_FORMAT_R8G8B8A8_UNORM; break;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: format = DXGI_FORMAT_B8G8R8A8_UNORM; break;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: format = DXGI_FORMAT_R10G10B10A2_UNORM; break;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: format = DXGI_FORMAT_R16G16B16A16_FLOAT; break;
    default: break;
    }
    D3D11_RENDER_TARGET_VIEW_DESC rvd{};
    rvd.Format = format;
    rvd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11RenderTargetView> rtv; // per frame: a held back-buffer reference would block ResizeBuffers
    if (FAILED(g_device->CreateRenderTargetView(backBuffer.Get(), &rvd, &rtv)))
    {
        static bool logged = false;
        if (!logged)
            Log("back buffer format " + std::to_string(bd.Format) + " is not render-targetable; menu not drawn");
        logged = true;
        return;
    }

    ImDrawData* drawData = nullptr;
    {
        std::lock_guard lock(g_imguiMutex);
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(cw, ch); // client pixels = mouse coordinates
        io.DisplayFramebufferScale = ImVec2(static_cast<float>(bd.Width) / cw, static_cast<float>(bd.Height) / ch);
        const float scale = std::clamp(ch / 1080.0f, 0.75f, 3.0f) * g_fontScale;
        ApplyScale(scale);
        // A tool drawn while the menu is closed gets no input and must not touch the game's cursor.
        const bool passive = !g_open.load();
        if (passive)
            io.ConfigFlags |= ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoMouseCursorChange;
        else
            io.ConfigFlags &= ~(ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoMouseCursorChange);
        ImGui::NewFrame();
        if (!passive && ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !g_lastWantText &&
            !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
            g_request = 2;
        if (g_activeTool >= 0 && g_activeTool < static_cast<int>(g_tools.size()))
        {
            const int r = g_tools[static_cast<size_t>(g_activeTool)].draw(scale, !passive);
            if (r != 0)
            {
                Log("tool \"" + g_tools[static_cast<size_t>(g_activeTool)].label + "\" " +
                    (r == 1 ? "-> back to the settings" : "exited"));
                g_activeTool = -1;
                if (r == 2 && !passive)
                    g_request = 2;
            }
        }
        else
            DrawMenu(scale);
        g_lastWantText = io.WantTextInput;
        FlushEntries(false);
        if (NowMs() - g_lastReread >= kRereadMs)
            Reread(false);
        ImGui::Render();
        drawData = ImGui::GetDrawData();
    }

    static D3D11State saved;
    saved.Capture(g_context.Get());
    ID3D11RenderTargetView* rt = rtv.Get();
    g_context->OMSetRenderTargets(1, &rt, nullptr);
    g_context->SetPredication(nullptr, FALSE);
    g_context->SOSetTargets(0, nullptr, nullptr);
    ImGui_ImplDX11_RenderDrawData(drawData);
    saved.Restore(g_context.Get());
}

bool AnyKeyDown()
{
    for (int vk = 1; vk < 255; ++vk)
    {
        if (vk == VK_CAPITAL || vk == VK_NUMLOCK || vk == VK_SCROLL)
            continue;
        if (RealAsyncKey(vk) & 0x8000)
            return true;
    }
    return false;
}
} // namespace

// -------------------------------------------------------------------------------------------------------------
// Public entry points

void Configure(const std::filesystem::path& root, LogFn log)
{
    g_log = log;
    g_root = root;
    LoadMenuIni();
    g_configured = true;
    if (!g_enabled)
    {
        Log("disabled ([Menu] Enabled=0 in dsr_menu.ini)");
        return;
    }
    BuildModel();
    Reread(true);
    // Input hooks go in now (pass-through until the menu opens) so RegisterRawInputDevices calls made later
    // are logged; the ones made before are listed by LogRegisteredRawDevices.
    InstallInputHooks();
    LogRegisteredRawDevices("startup");
    for (Entry& e : g_entries)
        e.startup = Effective(e);
    g_profilesOn = ParseLong(ReadProfilesKey(L"Enabled", L"1"), 1) != 0;
    if (g_profilesOn)
        SeedProfiles();
    else
        Log("per-map profiles off (dsr_menu.ini [Profiles] Enabled=0)");
    size_t missing = 0;
    for (const FileStamp& f : g_files)
        missing += f.exists ? 0 : 1;
    Log("ready: hotkey " + KeyName(g_hotkey) + " (vk " + std::to_string(g_hotkey) + "), " + std::to_string(g_entries.size()) +
        " settings in " + std::to_string(g_cats.size()) + " categories, " + std::to_string(g_presets.size()) + " presets, " +
        std::to_string(g_files.size()) + " inis (" + std::to_string(missing) + " missing), opacity " + Narrow(OpacityText(g_opacity)));
}

void OnPresent(IDXGISwapChain* swapChain)
{
    if (!g_enabled || !swapChain || t_presentDepth > 0)
        return;
    const bool down = (RealAsyncKey(g_hotkey) & 0x8000) != 0;
    if (down && !g_hotkeyWasDown && GameFocused())
        g_request = g_open ? 2 : 1;
    g_hotkeyWasDown = down;

    const int request = g_request.exchange(0);
    if (request == 1 && !g_open)
        DoOpen(swapChain);
    else if (request == 2)
        DoClose("closed by the user");

    ProcessDetectedMap();
    if (!g_open)
    {
        if (g_block && (!AnyKeyDown() || NowMs() - g_closedAt > kReleaseGraceMs))
            EndBlock();
        if (g_activeTool >= 0 && g_imguiReady)
            RenderFrame(swapChain); // passive tool window: the game keeps its input
        return;
    }
    DiagTick(false);
    RenderFrame(swapChain);
}

void Shutdown()
{
    if (g_open)
        DoClose("shutdown");
    if (g_block)
        EndBlock();
    {
        std::lock_guard lock(g_imguiMutex);
        g_imguiReady = false;
        Unsubclass();
        if (g_dx11Ready)
            ImGui_ImplDX11_Shutdown();
        if (g_win32Ready)
            ImGui_ImplWin32_Shutdown();
        if (ImGui::GetCurrentContext())
            ImGui::DestroyContext();
        g_dx11Ready = g_win32Ready = false;
        g_hwnd = nullptr;
        g_device.Reset();
        g_context.Reset();
    }
    // Input hooks stay installed (they pass through while closed); removing MinHook hooks while another
    // thread may be inside a detour is not safe.
    g_entries.clear();
    g_cats.clear();
    g_presets.clear();
    g_byId.clear();
    g_files.clear();
    g_profileCache.clear();
    g_activeMap.clear();
    g_selectedMap.clear();
    g_profilesOn = false;
    g_enabled = false;
    g_configured = false;
    Log("shut down");
}

bool IsOpen() { return g_open; }

void RegisterTool(const char* label, const char* category, const char* tooltip, ToolDrawFn draw)
{
    if (!label || !category || !draw)
        return;
    g_tools.push_back(Tool{ label, category, tooltip ? tooltip : "", draw });
}

std::string CurrentMapKey() { return g_activeMap; }

std::string HotkeyName() { return KeyName(g_hotkey); }
int HotkeyVk() { return g_enabled ? g_hotkey : 0; }

void SetCurrentMap(const char* mapKey, bool guessed)
{
    std::lock_guard lock(g_detectMutex);
    g_detected = mapKey ? mapKey : "";
    g_detectedGuess = guessed;
    g_detectedNew = true;
}

void SetWriteListener(WriteListener listener) { g_writeListener = listener; }

void SetOpen(bool open)
{
    if (!g_enabled)
        return;
    g_request = open ? 1 : 2;
}

PresentNesting::PresentNesting() { ++t_presentDepth; }
PresentNesting::~PresentNesting() { --t_presentDepth; }

namespace test
{
void OverrideCatalog(const Catalog* catalog) { g_override = catalog; }
void RecordRects(bool on) { g_recordRects = on; }
bool ItemRect(const std::string& id, float rect[4])
{
    const auto it = g_rects.find(id);
    if (it == g_rects.end())
        return false;
    rect[0] = it->second.x;
    rect[1] = it->second.y;
    rect[2] = it->second.z;
    rect[3] = it->second.w;
    return true;
}
std::wstring Value(const char* settingId)
{
    const auto it = g_byId.find(settingId);
    return it == g_byId.end() ? L"<unknown>" : Effective(g_entries[static_cast<size_t>(it->second)]);
}
std::string PresetLabel(const char* presetId)
{
    for (const Preset* p : g_presets)
        if (std::strcmp(p->id, presetId) == 0)
        {
            const int m = MatchPreset(*p);
            return m >= 0 ? p->options[m].label : "Custom";
        }
    return "<unknown>";
}
bool RestartPending(const char* settingId)
{
    const auto it = g_byId.find(settingId);
    return it != g_byId.end() && RestartPendingAt(g_entries[static_cast<size_t>(it->second)]);
}
int RestartPendingCount()
{
    int n = 0;
    for (const Entry& e : g_entries)
        n += RestartPendingAt(e) ? 1 : 0;
    return n;
}
float Opacity() { return g_opacity; }
std::string Category() { return g_category; }
bool Enabled() { return g_enabled; }
void SetCtrl(bool down)
{
    std::lock_guard lock(g_imguiMutex);
    if (!ImGui::GetCurrentContext())
        return;
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, down);
    ImGui::GetIO().AddKeyEvent(ImGuiKey_LeftCtrl, down);
}
void ForceReread() { Reread(true); }
std::string ActiveMap() { return g_activeMap; }
std::string SelectedMap() { return g_selectedMap; }
std::wstring ProfilePath(const char* mapKey) { return ProfileFile(mapKey ? mapKey : ""); }
bool ProfileModified() { return !g_selectedMap.empty() && ProfileDiffers(g_selectedMap); }
void ApplyDetectedMapNow() { ProcessDetectedMap(); }
unsigned HooksInstalled() { return g_hooksInstalled; }
void TreatAllCallersAsGame(bool on) { g_allForeign = on; }
unsigned FilterRawInput(void* data, unsigned count, bool bufferLayout)
{
    if (!g_block || !data)
        return 0;
    const uint32_t before = g_diag[dRawBufferMouse].total + g_diag[dRawDataMouse].total;
    if (bufferLayout)
        NeutraliseRawBuffer(static_cast<RAWINPUT*>(data), count, _ReturnAddress());
    else if (NeutraliseRaw(static_cast<RAWINPUT*>(data)))
        Count(dRawDataMouse, _ReturnAddress());
    return g_diag[dRawBufferMouse].total + g_diag[dRawDataMouse].total - before;
}
bool FrozenCursor(long xy[2])
{
    xy[0] = g_frozenCursor.x;
    xy[1] = g_frozenCursor.y;
    return g_block;
}
unsigned DiagTotal(const char* name)
{
    for (int i = 0; i < dDiagCount; ++i)
        if (std::strcmp(kDiagNames[i], name) == 0)
            return g_diag[i].total;
    return 0;
}
} // namespace test
} // namespace menu
