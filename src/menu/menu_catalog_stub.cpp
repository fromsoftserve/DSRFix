// Stub settings catalog for the in-game menu (lane 2 test data).
// Built into dsr_dlaa.dll only while lane 1's src/menu/menu_catalog.cpp does not exist (see CMakeLists.txt),
// and always into tools/menu_harness, whose checks rely on these exact entries. The keys are real keys of
// the game-root inis, but ranges and defaults here are placeholders, not the audited values.

#include "menu_schema.h"

namespace menu
{
namespace
{
const ChoiceItem kFeatureLevels[] = {
    { "Game's request (11_0)", L"0" }, { "11_1", L"1" }, { "12_0", L"2" }, { "12_1", L"3" } };
const ChoiceItem kBoundaries[] = {
    { "TAA record (old)", L"0" }, { "Present", L"1" }, { "After TAA (default)", L"2" } };
const ChoiceItem kCurves[] = { { "Vanilla", L"0" }, { "GT7", L"1" } };

const Setting kSettings[] = {
    // id, category, group, label, tooltip, file, section, key, type, apply, min, max, step, fmt, default, choices, count, advanced
    { "dlaa.Enabled", "Anti-aliasing", "DLAA", "DLAA at start", "1 = start with DLAA, 0 = the game's TAA. F9 switches in game.",
      L"dsr_dlaa.ini", L"DLAA", L"Enabled", Type::Bool, Apply::Restart, 0, 1, 1, nullptr, L"1", nullptr, 0, false },
    { "dlaa.ForceVsync", "Anti-aliasing", "DLAA", "Force vsync", "Present with vsync; the game asks for none, which tears.",
      L"dsr_dlaa.ini", L"DLAA", L"ForceVsync", Type::Bool, Apply::Restart, 0, 1, 1, nullptr, L"1", nullptr, 0, false },
    { "dlaa.MaxFeatureLevel", "Anti-aliasing", "Device", "Max feature level", "Highest D3D11 feature level requested for the game's device.",
      L"dsr_dlaa.ini", L"DLAA", L"MaxFeatureLevel", Type::Choice, Apply::Restart, 0, 0, 0, nullptr, L"3", kFeatureLevels, 4, true },
    { "dlaa.JitterBoundary", "Anti-aliasing", "Device", "Jitter boundary", "When the subpixel jitter advances.",
      L"dsr_dlaa.ini", L"DLAA", L"JitterBoundary", Type::Choice, Apply::Restart, 0, 0, 0, nullptr, L"2", kBoundaries, 3, true },

    { "ao.Enabled", "Lighting", "Ambient occlusion", "Mod AO", "Replace the vanilla SSAO with the mod's AO.",
      L"dsr_rc.ini", L"AO", L"Enabled", Type::Bool, Apply::Live, 0, 1, 1, nullptr, L"1", nullptr, 0, false },
    { "ao.Power", "Lighting", "Ambient occlusion", "AO power", "Contrast of the occlusion; higher = darker creases.",
      L"dsr_rc.ini", L"AO", L"Power", Type::Float, Apply::Live, 0.5f, 4.0f, 0.1f, "%.1f", L"2", nullptr, 0, false },
    { "ao.NearSteps", "Lighting", "Ambient occlusion", "Near steps", "Samples of the near split.",
      L"dsr_rc.ini", L"AO", L"NearSteps", Type::Int, Apply::Live, 4, 64, 4, nullptr, L"16", nullptr, 0, true },
    { "rcm.OcclusionStrength", "Lighting", "Radiance cascades", "RC occlusion", "0 = no RC darkening, 1 = full.",
      L"dsr_rc.ini", L"RCMerge", L"OcclusionStrength", Type::Float, Apply::Live, 0.0f, 1.0f, 0.05f, "%.2f", L"1", nullptr, 0, false },
    { "rcm.BounceGain", "Lighting", "Radiance cascades", "Bounce gain", "Strength of the bounced light.",
      L"dsr_rc.ini", L"RCMerge", L"BounceGain", Type::Float, Apply::Live, 0.0f, 8.0f, 0.1f, "%.1f", L"1", nullptr, 0, false },

    { "sssr.Enabled", "Reflections", "Screen-space reflections", "SSSR", "Stochastic screen-space reflections.",
      L"dsr_sssr.ini", L"SSSR", L"Enabled", Type::Bool, Apply::Restart, 0, 1, 1, nullptr, L"1", nullptr, 0, false },
    { "sssr.ActiveKey", "Reflections", "Screen-space reflections", "On/off key", "Toggles SSSR in game.",
      L"dsr_sssr.ini", L"SSSR", L"ActiveKey", Type::Hotkey, Apply::Restart, 0, 0, 0, nullptr, L"112", nullptr, 0, false },

    { "vol.Enabled", "Atmosphere", "Volumetric fog", "Volumetric fog", "Light shafts and fog.",
      L"dsr_vol.ini", L"Vol", L"Enabled", Type::Bool, Apply::Live, 0, 1, 1, nullptr, L"1", nullptr, 0, false },
    { "vol.Density", "Atmosphere", "Volumetric fog", "Density", "Overall thickness. Lower = less milky.",
      L"dsr_vol.ini", L"Vol", L"Density", Type::Float, Apply::Live, 0.0001f, 0.02f, 0.0001f, "%.4f", L"0.008", nullptr, 0, false },
    { "vol.SunIntensity", "Atmosphere", "Volumetric fog", "Sun intensity", "Brightness of sunlit air (the shafts).",
      L"dsr_vol.ini", L"Vol", L"SunIntensity", Type::Float, Apply::Live, 0.0f, 20.0f, 0.1f, "%.1f", L"6", nullptr, 0, false },
    { "vol.GridZ", "Atmosphere", "Grid", "Depth slices", "Froxel slices along the view.",
      L"dsr_vol.ini", L"Vol", L"GridZ", Type::Int, Apply::Restart, 32, 256, 16, nullptr, L"96", nullptr, 0, true },
    { "vol.Diagnostics", "Atmosphere", "Grid", "Diagnostics", "GPU timers and calibration log lines.",
      L"dsr_vol.ini", L"Vol", L"Diagnostics", Type::Bool, Apply::Live, 0, 1, 1, nullptr, L"0", nullptr, 0, true },

    { "tm.Curve", "Post-processing", "Tonemap", "Tone curve", "Vanilla or the GT7 curve.",
      L"dsr_tonemap.ini", L"Tonemap", L"Curve", Type::Choice, Apply::Live, 0, 0, 0, nullptr, L"0", kCurves, 2, false },
    { "tm.ExposureEV", "Post-processing", "Tonemap", "Exposure (EV)", "Exposure offset in stops.",
      L"dsr_tonemap.ini", L"Tonemap", L"ExposureEV", Type::Float, Apply::Live, -4.0f, 4.0f, 0.25f, "%.2f", L"0", nullptr, 0, false },

    { "test.Missing", "Test", "", "Missing file", "Key in an ini that does not exist (harness check).",
      L"dsr_menu_missing_test.ini", L"Test", L"Value", Type::Float, Apply::Live, 0.0f, 1.0f, 0.1f, "%.1f", L"0.5", nullptr, 0, true },
};

const PresetValue kAoVanilla[] = { { "ao.Enabled", L"0" } };
const PresetValue kAoMod[] = { { "ao.Enabled", L"1" }, { "ao.Power", L"2" } };
const PresetOption kAoOptions[] = { { "Vanilla SSAO", kAoVanilla, 1 }, { "Mod AO", kAoMod, 2 } };

const PresetValue kFogOff[] = { { "vol.Enabled", L"0" } };
const PresetValue kFogShafts[] = { { "vol.Enabled", L"1" }, { "vol.Density", L"0.0005" }, { "vol.SunIntensity", L"6" } };
const PresetValue kFogThick[] = { { "vol.Enabled", L"1" }, { "vol.Density", L"0.004" }, { "vol.SunIntensity", L"4" } };
const PresetOption kFogOptions[] = { { "Off", kFogOff, 1 }, { "Shafts", kFogShafts, 3 }, { "Thick", kFogThick, 3 } };

const Preset kPresets[] = {
    { "preset.ao", "Lighting", "Ambient occlusion", "Vanilla SSAO or the mod's AO.", kAoOptions, 2 },
    { "preset.fog", "Atmosphere", "Fog quality", "Fog look.", kFogOptions, 3 },
};

const char* const kCategories[] = { "Anti-aliasing", "Lighting", "Reflections", "Atmosphere", "Post-processing" };
} // namespace

const Setting* Settings(int* count) { *count = static_cast<int>(sizeof(kSettings) / sizeof(kSettings[0])); return kSettings; }
const Preset* Presets(int* count) { *count = static_cast<int>(sizeof(kPresets) / sizeof(kPresets[0])); return kPresets; }
const char* const* CategoryOrder(int* count) { *count = static_cast<int>(sizeof(kCategories) / sizeof(kCategories[0])); return kCategories; }
} // namespace menu
