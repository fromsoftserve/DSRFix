#pragma once
// In-game settings menu (lane 2: overlay). Renders the catalog of include/menu_schema.h with Dear ImGui
// into the back buffer from the Present hook, and edits the feature inis with WritePrivateProfileStringW.
// Own settings: dsr_menu.ini [Menu] (Enabled, Hotkey, Opacity, ShowAdvanced, Category, FontScale,
// BlockGamepad), created with defaults when missing. Enabled=0 turns every part of the menu off.

#include "menu_schema.h"

#include <filesystem>
#include <string>

struct IDXGISwapChain;

namespace menu
{
using LogFn = void (*)(const std::string&);

// DLL start (after the feature modules read their inis): reads/creates dsr_menu.ini and remembers the
// startup value of every catalog key, so Apply::Restart settings can show "Restart the game to apply".
void Configure(const std::filesystem::path& root, LogFn log);

// Present / Present1 hook, after every other effect and overlay, before the real Present. While the menu
// is closed this is one GetAsyncKeyState poll; everything else (ImGui, input hooks) is created on first open.
void OnPresent(IDXGISwapChain* swapChain);

// Undoes the window subclass and the input hooks and frees ImGui (pending ini writes are flushed).
void Shutdown();

// True while the menu is shown. The mod's own hotkey threads check it so they do not fire while the user types.
bool IsOpen();
void SetOpen(bool open); // same as pressing the hotkey (ignored when [Menu] Enabled=0)

// Called after each successful ini write by the menu (file name as in the catalog, e.g. L"dsr_rc.ini"), so a module
// that re-reads a key only on a hotkey can be told to re-read it now.
using WriteListener = void (*)(const wchar_t* file, const wchar_t* section, const wchar_t* key);
void SetWriteListener(WriteListener listener);

// Per-map settings profiles: dsr_maps\<mAA_BB>.ini in the game root (map list in map_names.h), one per map, each
// holding the menu's live settings (not Developer / Hotkeys / startup-only keys / dsr_prof.ini). dsr_menu.ini
// [Profiles] Enabled (1), Seeded (set once every map got a profile from the settings at that first start).
// Any thread: the map the player is in now (nullptr / "" = unknown). On the next Present, when it differs from
// the map last applied, that map's saved settings are written into the inis (only keys whose value differs) and
// the menu's map dropdown selects it. The same map again (bonfire rest, death, warp within the map) does nothing.
// guessed = the detector has no confirmed current-map field yet (the dropdown marks the map "(here?)").
void SetCurrentMap(const char* mapKey, bool guessed = false);

// Tool windows (foliage.cpp "Foliage mode"): an "Open <label>" button at the top of `category`. While a tool is
// active the overlay draws its window instead of the settings: interactive while the menu is open (hotkey), and
// passive while it is closed (drawn every frame, no input, the game keeps the mouse and keyboard). `draw` returns
// 0 = keep, 1 = back to the settings, 2 = exit the tool. Register from module Configure (any time before use).
using ToolDrawFn = int (*)(float scale, bool interactive);
void RegisterTool(const char* label, const char* category, const char* tooltip, ToolDrawFn draw);
std::string CurrentMapKey(); // present thread: map whose profile was last applied ("" = unknown)
std::string HotkeyName();    // the menu hotkey, e.g. "Home"
int HotkeyVk();              // the menu hotkey's virtual-key code (0 when the menu is disabled)

// Present hooks construct one of these around the call to the real Present, so a Present nested inside
// it (e.g. a proxy swapchain presenting the native one) does not draw the menu a second time.
struct PresentNesting
{
    PresentNesting();
    ~PresentNesting();
    PresentNesting(const PresentNesting&) = delete;
    PresentNesting& operator=(const PresentNesting&) = delete;
};

// Offline harness hooks (tools/menu_harness). Cheap no-ops in the game.
namespace test
{
struct Catalog
{
    const Setting* settings; int settingCount;
    const Preset* presets; int presetCount;
    const char* const* categories; int categoryCount;
};
void OverrideCatalog(const Catalog* catalog); // nullptr = the linked catalog; call before Configure
void RecordRects(bool on);                     // remember widget rects by id while drawing
// Rect (client pixels, x0 y0 x1 y1) of a widget drawn last frame. Ids: "cat.<category>", "set.<settingId>",
// "reset.<settingId>", "preset.<presetId>", "opt.<n>" (open combo items), "opacity", "advanced",
// "resetcat", "resetcat.confirm", "close".
bool ItemRect(const std::string& id, float rect[4]);
std::wstring Value(const char* settingId);      // effective value (pending edit, ini text or default)
std::string PresetLabel(const char* presetId);  // matched option label or "Custom"
bool RestartPending(const char* settingId);
int RestartPendingCount();
float Opacity();
std::string Category();
bool Enabled();
void SetCtrl(bool down);                        // queue a Ctrl key event (Ctrl+click typing)
void ForceReread();                             // re-read every ini now
unsigned HooksInstalled();                      // bit 0 wndproc, 1 dinput, 2 xinput, 3 user32, 4 raw input, 5 message loop
void TreatAllCallersAsGame(bool on);            // the harness's own calls count as the game's (message loop, raw input)
// Runs the raw-input neutralisation the GetRawInputData (bufferLayout false, one RAWINPUT) or GetRawInputBuffer
// (bufferLayout true, count records) hook applies while the menu blocks input. Returns mouse records changed.
unsigned FilterRawInput(void* data, unsigned count, bool bufferLayout);
bool FrozenCursor(long xy[2]);                  // the position game callers of GetCursorPos get while blocked
unsigned DiagTotal(const char* name);           // cumulative diagnostic count, e.g. "PeekMessage(mouse msg)"
// Per-map profiles. Widget ids: "map" (dropdown), "mapopt.<key>" (open dropdown items), "map.save", "map.create"
// (the "use the current settings" button of the no-profile prompt), "map.cancel".
std::string ActiveMap();                        // map whose profile was last applied by a map change
std::string SelectedMap();                      // map shown in the dropdown
std::wstring ProfilePath(const char* mapKey);
bool ProfileModified();                         // live settings differ from the selected map's saved ones
void ApplyDetectedMapNow();                     // the Present-thread step SetCurrentMap waits for
} // namespace test
} // namespace menu
