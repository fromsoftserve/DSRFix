#pragma once
// In-game menu contract (lead-owned; change only by agreement).
// The menu is an ini editor: every control reads/writes an existing ini key with
// GetPrivateProfileStringW / WritePrivateProfileStringW. The feature modules already
// re-read their inis live; startup-only keys are tagged Apply::Restart and the UI shows
// "Restart the game to apply" when such a value differs from the value read at startup.
//
// Lane 1 (catalog) fills src/menu/menu_catalog.cpp with the tables below.
// Lane 2 (overlay) renders them generically in src/menu/menu_overlay.cpp.

#include <cstdint>

namespace menu
{
enum class Type : uint8_t
{
    Bool,   // 0/1
    Int,    // slider, min..max, step
    Float,  // slider, min..max, step (format via fmt)
    Choice, // dropdown over ChoiceItem values written verbatim (e.g. "auto", "scatter", "0", "1")
    Hotkey, // read-only display of a hotkey (e.g. "F1"); not edited in v1
};

enum class Apply : uint8_t
{
    Live,    // module re-reads the ini while the game runs (state roughly how fast in `note`)
    Restart, // read only at startup
};

struct ChoiceItem
{
    const char* label; // shown in the dropdown
    const wchar_t* value; // written to the ini
};

// One ini key.
struct Setting
{
    const char* id;          // unique, stable, e.g. "vol.SunChromaMax"
    const char* category;    // top-level group, e.g. "Lighting", "Shadows", "Reflections", "Atmosphere", ...
    const char* group;       // sub-heading inside the category (may be "")
    const char* label;       // short UI label
    const char* tooltip;     // plain-language help, one or two sentences
    const wchar_t* file;     // ini file name in the game root, e.g. L"dsr_vol.ini"
    const wchar_t* section;  // e.g. L"Vol"
    const wchar_t* key;      // e.g. L"SunChromaMax"
    Type type;
    Apply apply;
    float minValue, maxValue, step; // Int/Float
    const char* fmt;                // Float display format, e.g. "%.2f" (nullptr = default)
    const wchar_t* defaultValue;    // the DLL's built-in default when the key is absent (verbatim ini text)
    const ChoiceItem* choices; int choiceCount; // Choice only
    bool advanced;                  // hidden unless "Show advanced" is ticked
};

// A "quality" dropdown that sets several keys at once (e.g. AO: Vanilla SSAO / Mod AO).
struct PresetValue
{
    const char* settingId; // Setting::id
    const wchar_t* value;
};
struct PresetOption
{
    const char* label;
    const PresetValue* values; int valueCount;
};
struct Preset
{
    const char* id;        // e.g. "preset.ao"
    const char* category;
    const char* label;     // e.g. "Ambient occlusion"
    const char* tooltip;
    const PresetOption* options; int optionCount;
    // The UI shows the option whose values all match the current ini; otherwise "Custom".
};

// Implemented by lane 1 in src/menu/menu_catalog.cpp.
const Setting* Settings(int* count);
const Preset* Presets(int* count);
const char* const* CategoryOrder(int* count); // display order of categories
} // namespace menu
