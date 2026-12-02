// In-game menu catalog (lane 1): every user-facing ini key of dsrfix.dll as static tables (include/menu_schema.h).
// Key-by-key audit, defaults, ranges, live/restart behaviour and the keys left out: docs/menu-settings.md.
//
// Conventions (see the doc, "Conventions for the overlay"):
//  - defaultValue is the DLL's built-in default (the value used when the key or the file is absent), verbatim.
//  - min/max are the code's clamp where it has one; where the code has no clamp the slider range is editorial (the
//    doc marks those). Every value in the user's current inis lies inside the ranges below.
//  - Apply::Live tooltips say how fast the module picks the value up. Three [RCMerge] keys (Blend,
//    OcclusionStrength, BounceGain) are re-read only when the End key is pressed: tagged Live, tooltip says so.
//  - Type::Hotkey: defaultValue = display name of the default key ("F9", "Shift+F4"). file/section/key are nullptr
//    for keys hard-coded in the DLL; when set, that ini key holds a decimal virtual-key code that overrides it.
//  - step is the slider / drag increment, not a snap grid: defaults such as LogInterval 240 (min 1, step 60) are
//    not on min + k*step, so the overlay must not round values to it.
//  - Preset values are Bool / Int / Choice texts (and two whole-number floats); compare them numerically.
#include "menu_schema.h"

#include <iterator>

namespace menu
{
namespace
{
constexpr Apply L = Apply::Live;
constexpr Apply R = Apply::Restart;

// Files
constexpr const wchar_t* kCoreIni = L"dsrfix.ini";
constexpr const wchar_t* kRcIni = L"dsr_rc.ini";
constexpr const wchar_t* kTraceIni = L"dsr_rc_trace.ini";
constexpr const wchar_t* kSssrIni = L"dsr_sssr.ini";
constexpr const wchar_t* kVolIni = L"dsr_vol.ini";
constexpr const wchar_t* kReflectIni = L"dsr_reflect.ini";
constexpr const wchar_t* kPshadowIni = L"dsr_pointshadow.ini";
constexpr const wchar_t* kShadowIni = L"dsr_shadow.ini";
constexpr const wchar_t* kTonemapIni = L"dsr_tonemap.ini";
constexpr const wchar_t* kLightsIni = L"dsr_lights.ini";
constexpr const wchar_t* kProfIni = L"dsr_prof.ini";
constexpr const wchar_t* kDofIni = L"dsr_dof.ini";
constexpr const wchar_t* kBonfireIni = L"dsr_bonfire.ini";
constexpr const wchar_t* kFoliageIni = L"dsr_foliage.ini"; // [Foliage] (src/foliage.cpp)
constexpr const wchar_t* kTaaIni = L"dsr_taa.ini"; // [TAA] (src/taa.cpp) and [CAS] (src/cas.cpp)

// Categories (display order in kCategories below)
constexpr const char* kAA = "Anti-aliasing & Upscaling";
constexpr const char* kGI = "Global Illumination";
constexpr const char* kAO = "Ambient Occlusion";
constexpr const char* kShadows = "Shadows";
constexpr const char* kReflections = "Reflections";
constexpr const char* kFog = "Atmosphere & Fog";
constexpr const char* kLights = "Lights";
constexpr const char* kWeather = "Weather";
constexpr const char* kTone = "Tone & Exposure";
constexpr const char* kPost = "Post-processing";
constexpr const char* kEffects = "Effects";
constexpr const char* kPerf = "Performance";
constexpr const char* kHotkeys = "Hotkeys";
constexpr const char* kDev = "Developer";

constexpr const char* const kCategories[] = { kAA, kGI, kAO, kShadows, kReflections, kFog, kLights, kWeather, kTone,
    kPost, kEffects, kPerf, kHotkeys, kDev };

// Row builders (the Setting aggregate has 18 fields; these keep the table readable).
constexpr Setting B(const char* id, const char* cat, const char* grp, const char* label, const char* tip,
    const wchar_t* file, const wchar_t* sec, const wchar_t* key, Apply a, const wchar_t* def, bool adv = false)
{
    return Setting{ id, cat, grp, label, tip, file, sec, key, Type::Bool, a, 0.0f, 1.0f, 1.0f, nullptr, def, nullptr, 0,
        adv };
}

constexpr Setting I(const char* id, const char* cat, const char* grp, const char* label, const char* tip,
    const wchar_t* file, const wchar_t* sec, const wchar_t* key, Apply a, float mn, float mx, float step,
    const wchar_t* def, bool adv = false)
{
    return Setting{ id, cat, grp, label, tip, file, sec, key, Type::Int, a, mn, mx, step, nullptr, def, nullptr, 0, adv };
}

constexpr Setting F(const char* id, const char* cat, const char* grp, const char* label, const char* tip,
    const wchar_t* file, const wchar_t* sec, const wchar_t* key, Apply a, float mn, float mx, float step,
    const char* fmt, const wchar_t* def, bool adv = false)
{
    return Setting{ id, cat, grp, label, tip, file, sec, key, Type::Float, a, mn, mx, step, fmt, def, nullptr, 0, adv };
}

template <int N>
constexpr Setting C(const char* id, const char* cat, const char* grp, const char* label, const char* tip,
    const wchar_t* file, const wchar_t* sec, const wchar_t* key, Apply a, const ChoiceItem (&items)[N],
    const wchar_t* def, bool adv = false)
{
    return Setting{ id, cat, grp, label, tip, file, sec, key, Type::Choice, a, 0.0f, 0.0f, 0.0f, nullptr, def, items, N,
        adv };
}

// Hotkeys: read-only rows. file/section/key = the ini key holding the virtual-key code, or nullptr (hard-coded).
constexpr Setting H(const char* id, const char* grp, const char* label, const char* tip, const wchar_t* file,
    const wchar_t* sec, const wchar_t* key, const wchar_t* keyName)
{
    return Setting{ id, kHotkeys, grp, label, tip, file, sec, key, Type::Hotkey, R, 0.0f, 0.0f, 0.0f, nullptr, keyName,
        nullptr, 0, false };
}

// ---------------------------------------------------------------------------------------------------- choices
constexpr ChoiceItem kGIEnvLight[] = { { "Game default (GI probes)", L"-1" }, { "GI probes", L"1" },
    { "Legacy area cubes (brighter)", L"0" } };
constexpr ChoiceItem kJitterBoundary[] = { { "When TAA is recorded (old)", L"0" }, { "At Present", L"1" },
    { "After TAA executes (default)", L"2" } };
constexpr ChoiceItem kFeatureLevel[] = { { "Game's request (11_0)", L"0" }, { "11_1", L"1" }, { "12_0", L"2" },
    { "12_1 (default)", L"3" } };
constexpr ChoiceItem kVoxelSize[] = { { "0.125 m (sharper, shorter reach)", L"0.125" }, { "0.25 m (default)", L"0.25" },
    { "0.5 m", L"0.5" }, { "1 m (coarse, longest reach)", L"1" } };
constexpr ChoiceItem kVoxelLevels[] = { { "3 levels", L"3" }, { "4 levels (default)", L"4" } };
constexpr ChoiceItem kAlphaCasters[] = { { "Skip (default)", L"0" }, { "Thin", L"1" }, { "Solid", L"2" } };
constexpr ChoiceItem kShadowScale[] = { { "Vanilla", L"1" }, { "2x (double)", L"2" }, { "4x (quadruple)", L"4" } };
constexpr ChoiceItem kFarCascades[] = { { "Farthest cascade", L"8" }, { "Two farthest", L"12" },
    { "Three farthest", L"14" }, { "All four", L"15" } };
constexpr ChoiceItem kShadowMinSize[] = { { "256", L"256" }, { "512 (default)", L"512" }, { "1024", L"1024" },
    { "2048", L"2048" } };
constexpr ChoiceItem kCascades[] = { { "None", L"0" }, { "Nearest cascade", L"1" }, { "Two nearest", L"3" },
    { "Three nearest", L"7" }, { "All four", L"15" } };
constexpr ChoiceItem kCubeSize[] = { { "256", L"256" }, { "512 (default)", L"512" }, { "1024", L"1024" },
    { "2048", L"2048" } };
constexpr ChoiceItem kFacingCull[] = { { "Off (default)", L"0" }, { "+1 (drop one side)", L"1" },
    { "-1 (drop the other side)", L"-1" } };
constexpr ChoiceItem kPlayerLight[] = { { "On (vanilla)", L"0" }, { "Off", L"1" } };
constexpr ChoiceItem kTraceVariant[] = { { "FFX stock", L"0" }, { "Strict hits", L"1" },
    { "Strict hits + grazing clamp", L"2" }, { "Mirror rays + strict hits (default)", L"3" } };
constexpr ChoiceItem kSamplesPerQuad[] = { { "1 (default)", L"1" }, { "2", L"2" }, { "4", L"4" } };
constexpr ChoiceItem kSssrOverlay[] = { { "Never", L"0" }, { "After hotkeys / in debug views (default)", L"1" },
    { "Always", L"2" } };
constexpr ChoiceItem kReflectScale[] = { { "Vanilla (quarter res)", L"1" }, { "Half res", L"2" },
    { "Full res (default)", L"4" } };
constexpr ChoiceItem kSunColor[] = { { "Map sun colour", L"auto" }, { "Sky scatter tint (default)", L"scatter" },
    { "Specular light colour", L"spclight" } };
constexpr ChoiceItem kCasRamp[] = { { "AMD knob (default)", L"0" }, { "Continuous from off", L"1" } };
constexpr ChoiceItem kCurve[] = { { "Vanilla", L"0" }, { "GT7", L"1" }, { "PTDE (hard clip)", L"2" } };
constexpr ChoiceItem kBloomMode[] = { { "DSR default", L"0" }, { "PTDE", L"1" } };
constexpr ChoiceItem kTaaMode[] = { { "Vanilla", L"0" }, { "New", L"1" } };
constexpr ChoiceItem kTaaDebug[] = { { "Off", L"0" }, { "Velocity", L"1" }, { "Current-frame weight", L"2" },
    { "History rejection", L"3" } };
constexpr ChoiceItem kDofMode[] ={ { "Vanilla", L"0" }, { "PTDE-matched blur width", L"1" } };
constexpr ChoiceItem kPcssDebug[] = { { "Off", L"0" }, { "Coverage (all PCSS pixels shadowed)", L"1" },
    { "Penumbra size", L"2" } };
constexpr ChoiceItem kAoMode[] = { { "Vanilla (game SSAO)", L"0" }, { "GTAO (visibility bitmask)", L"1" },
    { "CORTAO (circular occluder)", L"2" }, { "LVF-AO (layered visibility field)", L"3" } };
constexpr ChoiceItem kCortaoSamples[] = { { "4 (Minimal)", L"4" }, { "6 (Very low)", L"6" }, { "8 (Low)", L"8" },
    { "12 (Medium, default)", L"12" }, { "16 (High)", L"16" }, { "24 (Very high)", L"24" }, { "32 (Ultra)", L"32" } };
constexpr ChoiceItem kCortaoFilter[] = { { "Off", L"0" }, { "Fast 5-tap (default)", L"1" },
    { "Large 13-tap", L"2" } };

// ---------------------------------------------------------------------------------------------------- settings
constexpr Setting kSettings[] = {
    // ===== Anti-aliasing & Upscaling: dsr_taa.ini [TAA] (taa.cpp, live: re-read on menu writes and every 30 frames)
    C("taa.Mode", kAA, "TAA", "TAA mode",
        "Vanilla = the game's own TAA (no jitter). New = the mod's TAA resolve with subpixel jitter: sharper edges, "
        "less shimmer.",
        kTaaIni, L"TAA", L"Mode", L, kTaaMode, L"1"),
    F("taa.Blend", kAA, "TAA", "Temporal stability",
        "New TAA: the smallest share of the current frame. Lower = steadier and smoother, but more ghosting.",
        kTaaIni, L"TAA", L"Blend", L, 0.02f, 0.25f, 0.01f, "%.2f", L"0.06"),
    F("taa.BlendMax", kAA, "TAA", "Responsiveness in motion",
        "New TAA: share of the current frame for fast-moving pixels. Higher = less ghosting in motion, less smoothing.",
        kTaaIni, L"TAA", L"BlendMax", L, 0.02f, 1.0f, 0.01f, "%.2f", L"0.25", true),
    F("taa.Clip", kAA, "TAA", "History clamp width",
        "New TAA: how far the history may differ from the current frame. Lower = less ghosting, more flicker.",
        kTaaIni, L"TAA", L"Clip", L, 0.5f, 2.0f, 0.05f, "%.2f", L"1.0"),
    F("taa.HistorySharpness", kAA, "TAA", "History sharpness",
        "New TAA: how the history is resampled. 0 = soft (bilinear), 1 = sharp (Catmull-Rom).",
        kTaaIni, L"TAA", L"HistorySharpness", L, 0.0f, 1.0f, 0.05f, "%.2f", L"1.0"),
    F("taa.AntiFlicker", kAA, "TAA", "Anti-flicker",
        "New TAA: damps flicker on small bright details (bonfire sparks, specular highlights).",
        kTaaIni, L"TAA", L"AntiFlicker", L, 0.0f, 1.0f, 0.05f, "%.2f", L"0.5"),
    F("taa.ThinLock", kAA, "TAA", "Thin detail lock",
        "New TAA: holds thin, still details (railings, wires, grass blades) steady. 0 = off.",
        kTaaIni, L"TAA", L"ThinLock", L, 0.0f, 1.0f, 0.05f, "%.2f", L"1.0"),
    F("taa.Reactive", kAA, "TAA", "Particle responsiveness",
        "New TAA: lets sparks, embers and fog react faster instead of smearing. 0 = off, 2 = strongest.",
        kTaaIni, L"TAA", L"Reactive", L, 0.0f, 2.0f, 0.05f, "%.2f", L"0.5"),
    F("taa.VelRef", kAA, "TAA", "Motion reference (px/frame)",
        "New TAA: the screen motion at which the resolve fully switches to its moving-pixel settings.",
        kTaaIni, L"TAA", L"VelRef", L, 1.0f, 64.0f, 0.5f, "%.1f", L"8", true),
    F("taa.JitterWeight", kAA, "TAA", "Jitter sample weighting",
        "New TAA: weights each frame by how close its jittered sample is to the pixel centre. 0 = off.",
        kTaaIni, L"TAA", L"JitterWeight", L, 0.0f, 1.0f, 0.05f, "%.2f", L"0.5", true),
    F("taa.SpatialFallback", kAA, "TAA", "Disocclusion reconstruction",
        "New TAA: rebuilds newly revealed pixels from their neighbours instead of the raw jittered sample. 0 = off.",
        kTaaIni, L"TAA", L"SpatialFallback", L, 0.0f, 1.0f, 0.05f, "%.2f", L"1.0", true),
    F("taa.ClipGammaMotion", kAA, "TAA", "Clamp width in motion",
        "New TAA: history clamp width multiplier for moving pixels. Lower = less ghosting while moving.",
        kTaaIni, L"TAA", L"ClipGammaMotion", L, 0.25f, 2.0f, 0.05f, "%.2f", L"0.75", true),
    F("taa.DisoccTol", kAA, "TAA", "Disocclusion depth tolerance",
        "New TAA: relative depth change that counts as newly revealed. 0 = off.",
        kTaaIni, L"TAA", L"DisoccTol", L, 0.0f, 0.5f, 0.01f, "%.2f", L"0.1", true),
    F("taa.LockFrames", kAA, "TAA", "Thin lock lifetime (frames)",
        "New TAA: how long a thin-detail lock holds.",
        kTaaIni, L"TAA", L"LockFrames", L, 2.0f, 32.0f, 1.0f, "%.0f", L"12", true),
    F("taa.LockMaxVel", kAA, "TAA", "Thin lock motion limit",
        "New TAA: screen motion (px/frame) above which thin-detail locks let go.",
        kTaaIni, L"TAA", L"LockMaxVel", L, 0.0f, 8.0f, 0.1f, "%.1f", L"1.5", true),
    B("taa.UnjitterObjectMotion", kAA, "TAA", "Correct character motion",
        "New TAA: remove the camera jitter from the game's character motion vectors. Turn off if moving characters "
        "look smeared or doubled.",
        kTaaIni, L"TAA", L"UnjitterObjectMotion", L, L"1", true),
    I("taa.JitterPhases", kAA, "TAA", "Jitter sequence length",
        "New TAA: number of subpixel positions (Halton 2,3) before the pattern repeats.",
        kTaaIni, L"TAA", L"JitterPhases", L, 4.0f, 32.0f, 1.0f, L"8", true),
    F("taa.JitterScale", kAA, "TAA", "Jitter amount",
        "New TAA: subpixel jitter strength. 0 = no jitter (the new resolve still runs).",
        kTaaIni, L"TAA", L"JitterScale", L, 0.0f, 1.0f, 0.05f, "%.2f", L"1.0", true),
    C("taa.Debug", kAA, "TAA", "TAA debug view",
        "New TAA: show what the resolve does instead of the image.",
        kTaaIni, L"TAA", L"Debug", L, kTaaDebug, L"0", true),

    // ----- Core keys in dsrfix.ini [Core] (read once at startup by core.cpp LoadConfig).
    B("core.Jitter", kAA, "TAA", "Subpixel jitter",
        "Subpixel camera jitter for the new TAA; the vanilla TAA never jitters. F10 "
        "toggles it while playing.",
        kCoreIni, L"Core", L"Jitter", R, L"1"),
    C("core.JitterBoundary", kAA, "TAA", "Jitter advance point",
        "When the subpixel jitter steps to the next sample. F6 cycles it while playing.",
        kCoreIni, L"Core", L"JitterBoundary", R, kJitterBoundary, L"2", true),
    B("core.ForceVsync", kAA, "Display", "Force vsync",
        "Present with vsync. The game asks for none, which can show as a horizontal tear.",
        kCoreIni, L"Core", L"ForceVsync", R, L"1"),
    // ----- CAS sharpening (lane taa-cas): dsr_taa.ini [CAS], src/cas.cpp, live (file write time checked every 15
    // presents). The pass runs after the final tonemap, before the HUD, with the new and with the game's TAA.
    F("cas.Sharpness", kAA, "Sharpening", "Sharpening (CAS)",
        "AMD FidelityFX CAS on the final image, before the HUD. 0 = off (no cost), 1 = CAS's maximum. Applies "
        "within a quarter second.",
        kTaaIni, L"CAS", L"Sharpness", L, 0.0f, 1.0f, 0.05f, "%.2f", L"0.5"),
    C("cas.Ramp", kAA, "Sharpening", "Sharpening scale",
        "AMD knob: any value above 0 starts at CAS's own lowest strength. Continuous: strength rises from nothing "
        "(0.62 = AMD's lowest, 1 = maximum either way).",
        kTaaIni, L"CAS", L"Ramp", L, kCasRamp, L"0", true),
    // ----- end CAS

    // ===== Global Illumination: [RC] (rc.cpp, startup), [RCMerge] (rc_merge.cpp, startup / End key)
    B("rc.Enabled", kGI, "Radiance Cascades", "Radiance Cascades GI",
        "Bounce lighting from Radiance Cascades. 0 = vanilla ambient lighting and no GI cost.",
        kRcIni, L"RC", L"Enabled", R, L"1"),
    B("rc.Active", kGI, "Radiance Cascades", "GI on at startup",
        "Start with GI running. Home toggles it while playing (needs GI enabled).",
        kRcIni, L"RC", L"Active", R, L"1"),
    F("rcm.Blend", kGI, "Balance", "GI strength",
        "0 = vanilla ambient, 1 = full Radiance Cascades ambient. Applied when you press End (reload key).",
        kRcIni, L"RCMerge", L"Blend", L, 0.0f, 1.0f, 0.05f, "%.2f", L"1"),
    F("rcm.BounceGain", kGI, "Balance", "Bounce light strength",
        "Multiplier on the bounced light. Applied when you press End (reload key).",
        kRcIni, L"RCMerge", L"BounceGain", L, 0.0f, 8.0f, 0.1f, "%.2f", L"1"),
    F("rcm.OcclusionStrength", kGI, "Balance", "GI occlusion strength",
        "How much GI darkens occluded areas: 0 = none, 1 = full. Applied when you press End (reload key).",
        kRcIni, L"RCMerge", L"OcclusionStrength", L, 0.0f, 1.0f, 0.05f, "%.2f", L"0.25"),
    B("rcm.Enabled", kGI, "Radiance Cascades", "Apply GI to lighting",
        "Feed the GI result into the patched lit shaders. 0 = GI is computed but not shown.",
        kRcIni, L"RCMerge", L"Enabled", R, L"1", true),
    F("rc.MaxDistance", kGI, "Probes", "GI distance",
        "Metres of view depth beyond which surfaces get no GI probes.",
        kRcIni, L"RC", L"MaxDistance", R, 10.0f, 2000.0f, 10.0f, "%.0f m", L"400", true),
    F("rc.C0CellPixels", kGI, "Probes", "Probe size (min px)",
        "Smallest screen size of a near probe cell in pixels. It grows up to the max when the probe pool is full.",
        kRcIni, L"RC", L"C0CellPixels", R, 4.0f, 256.0f, 1.0f, "%.0f px", L"24", true),
    F("rc.C0CellPixelsMax", kGI, "Probes", "Probe size (max px)",
        "Largest screen size of a near probe cell. Set equal to the min to lock the probe size.",
        kRcIni, L"RC", L"C0CellPixelsMax", R, 4.0f, 512.0f, 1.0f, "%.0f px", L"128", true),
    I("rc.Lifetime", kGI, "Probes", "Probe lifetime",
        "Frames an unseen probe survives. Lower frees the pool faster during fast turns.",
        kRcIni, L"RC", L"Lifetime", R, 2.0f, 1000.0f, 1.0f, L"32", true),
    B("rc.SeedCharacters", kGI, "Probes", "Probes on characters",
        "Place GI probes on moving characters. 0 avoids ghost trails while panning.",
        kRcIni, L"RC", L"SeedCharacters", R, L"1", true),
    B("rc.EarlyEvict", kGI, "Probes", "Early probe eviction",
        "Evict stale probes at 80% pool occupancy instead of only after allocation failures.",
        kRcIni, L"RC", L"EarlyEvict", R, L"1", true),
    B("rcm.SkyVisibility", kGI, "Composite", "Sky visibility",
        "Vanilla ambient is kept in proportion to how much sky GI sees. Off = GI adds light only.",
        kRcIni, L"RCMerge", L"SkyVisibility", R, L"1", true),
    I("rcm.VisibilityCascades", kGI, "Composite", "Occlusion range (cascades)",
        "Sky visibility counts occluders in cascades 0..N-1 only (4 = all, smaller = shorter, AO-like range).",
        kRcIni, L"RCMerge", L"VisibilityCascades", R, 1.0f, 4.0f, 1.0f, L"4", true),
    B("rcm.CompositeCharacters", kGI, "Composite", "GI on characters",
        "Apply GI to characters too. 0 = characters keep vanilla ambient.",
        kRcIni, L"RCMerge", L"CompositeCharacters", R, L"1", true),
    B("rcm.BackgroundFill", kGI, "Composite", "Background fill",
        "Moving objects take the history of the background behind them (no trail where they uncover it).",
        kRcIni, L"RCMerge", L"BackgroundFill", R, L"1", true),
    F("rcm.DynamicMotionPx", kGI, "Composite", "Dynamic motion threshold",
        "Own motion in pixels that marks a pixel as dynamic. 0 = any motion.",
        kRcIni, L"RCMerge", L"DynamicMotionPx", R, 0.0f, 64.0f, 0.5f, "%.1f px", L"0", true),
    B("rct.Enabled", kGI, "Tracer", "GI light tracer",
        "The tracer that gathers light for the probes. 0 = GI receives no light.",
        kTraceIni, L"RCTrace", L"Enabled", R, L"1", true),
    B("rct.Voxels", kGI, "Tracer", "Off-screen tracing (voxels)",
        "Trace off-screen geometry through a voxel grid. 0 = screen-space tracing only.",
        kTraceIni, L"RCTrace", L"Voxels", R, L"1", true),
    C("rct.Levels", kGI, "Tracer", "Voxel levels",
        "Number of nested 128^3 voxel grids around the camera.",
        kTraceIni, L"RCTrace", L"Levels", R, kVoxelLevels, L"4", true),
    C("rct.VoxelSize", kGI, "Tracer", "Voxel size",
        "Size of the finest voxels. Rounded to a power of two between 1/16 and 2 m.",
        kTraceIni, L"RCTrace", L"VoxelSize", R, kVoxelSize, L"0.25", true),
    C("rct.AlphaCasters", kGI, "Tracer", "Foliage in voxels",
        "Alpha-tested casters (grass, foliage, fences): skip them, voxelize them thin, or as solid blocks.",
        kTraceIni, L"RCTrace", L"AlphaCasters", R, kAlphaCasters, L"0", true),
    B("rct.Sun", kGI, "Tracer", "Sun in bounce light",
        "Light off-screen surfaces hit by GI rays with the sun.",
        kTraceIni, L"RCTrace", L"Sun", R, L"1", true),
    F("rct.SunIntensity", kGI, "Tracer", "Sun bounce intensity",
        "Sun strength on off-screen surfaces hit by GI rays.",
        kTraceIni, L"RCTrace", L"SunIntensity", R, 0.0f, 8.0f, 0.05f, "%.2f", L"1", true),
    B("rct.PointLights", kGI, "Tracer", "Point lights in bounce light",
        "Light off-screen surfaces hit by GI rays with nearby point lights.",
        kTraceIni, L"RCTrace", L"PointLights", R, L"1", true),
    F("rct.UnseenAlbedo", kGI, "Tracer", "Off-screen albedo",
        "Assumed surface brightness (albedo) of off-screen geometry.",
        kTraceIni, L"RCTrace", L"UnseenAlbedo", R, 0.0f, 1.0f, 0.01f, "%.2f", L"0.35", true),
    F("rct.Ambient", kGI, "Tracer", "Off-screen ambient",
        "Ambient light assumed on off-screen geometry.",
        kTraceIni, L"RCTrace", L"Ambient", R, 0.0f, 1.0f, 0.01f, "%.2f", L"0.05", true),
    F("rct.ResetDistance", kGI, "Tracer", "Voxel reset distance",
        "A camera jump of this many metres (teleport, load) clears the voxel grid.",
        kTraceIni, L"RCTrace", L"ResetDistance", R, 1.0f, 1000.0f, 1.0f, "%.0f m", L"50", true),

    // ===== Ambient Occlusion: dsr_rc.ini [AO] (ao.cpp), live: immediate on menu write, else every 120 frames
    C("ao.Enabled", kAO, "Ambient occlusion", "AO method",
        "Vanilla = the game's built-in SSAO. GTAO = mod visibility-bitmask AO. CORTAO = Circular Occluder "
        "Ray-Traced AO (physically based, slanted-surface accurate). LVF-AO = screen-space near field times a voxel "
        "far field (LvfFeedsRC=1, needs the GI tracer's voxels), both in the AO texture like GTAO / CORTAO; no GI "
        "split. Live.",
        kRcIni, L"AO", L"Enabled", L, kAoMode, L"3"),
    F("ao.Power", kAO, "Ambient occlusion", "Intensity (power)",
        "AO^Power: higher darkens creases and contact areas more than open ground (GTAO, CORTAO and LVF-AO). Live.",
        kRcIni, L"AO", L"Power", L, 0.1f, 8.0f, 0.1f, "%.1f", L"1"),
    F("ao.Strength", kAO, "Ambient occlusion", "Strength",
        "Blend from no AO (0) to full AO (1) (GTAO, CORTAO and LVF-AO). Live.",
        kRcIni, L"AO", L"Strength", L, 0.0f, 1.0f, 0.05f, "%.2f", L"1"),
    F("ao.Radius", kAO, "Ambient occlusion", "Radius",
        "Distance in metres at which geometry still occludes (GTAO, CORTAO and LVF-AO; in LVF-AO scales near and far "
        "field radii relative to 1.5 m). Live.",
        kRcIni, L"AO", L"Radius", L, 0.05f, 20.0f, 0.05f, "%.2f m", L"0.94"),
    F("ao.FadeDistance", kAO, "Ambient occlusion", "Fade distance",
        "AO fades out over the last quarter of this distance (m). 0 = no fade (GTAO, CORTAO and LVF-AO). Live.",
        kRcIni, L"AO", L"FadeDistance", L, 0.0f, 1000.0f, 10.0f, "%.0f m", L"200"),
    B("ao.FamilyB", kAO, "Ambient occlusion", "AO on all materials",
        "Also give AO to the material family that has none in vanilla (needs the matching shader bundle). Live.",
        kRcIni, L"AO", L"FamilyB", L, L"1"),
    F("ao.PlayerLight", kAO, "Player light", "Player light AO (diffuse)",
        "How strongly AO darkens the player light's diffuse light (0 = off). Uses the active AO (GTAO, CORTAO, "
        "LVF-AO near-only V_near, or the game's SSAO). Needs the player-AO shader bundle and GI running. Live.",
        kRcIni, L"AO", L"PlayerLight", L, 0.0f, 1.0f, 0.05f, "%.2f", L"0"),
    F("ao.PlayerLightSpec", kAO, "Player light", "Player light AO (specular)",
        "How strongly AO darkens the player light's specular highlights (0 = off). Needs the player-AO shader "
        "bundle and GI running. Live.",
        kRcIni, L"AO", L"PlayerLightSpec", L, 0.0f, 1.0f, 0.05f, "%.2f", L"0"),
    // CORTAO settings (active when AO method = CORTAO)
    C("ao.CortaoSamples", kAO, "CORTAO", "Samples per pixel",
        "Primary CORTAO quality/performance knob (compiled as an unrolled permutation). 12 is recommended. Live.",
        kRcIni, L"AO", L"CortaoSamples", L, kCortaoSamples, L"12"),
    C("ao.CortaoFilter", kAO, "CORTAO", "Spatial prefilter",
        "Depth-slope and normal-aware sparse prefilter designed to feed TAA. Fast 5-tap is recommended. Live.",
        kRcIni, L"AO", L"CortaoFilter", L, kCortaoFilter, L"1"),
    B("ao.CortaoTemporal", kAO, "CORTAO", "Temporal jitter",
        "Randomize the sample pattern each frame for TAA denoising. Disable if playing without temporal AA. Live.",
        kRcIni, L"AO", L"CortaoTemporal", L, L"1"),
    B("ao.CortaoFilterSymmetry", kAO, "CORTAO", "Symmetrical filter weights",
        "Enforce symmetric kernel weights to keep contact shadows sharp (slightly more noise near edges). Live.",
        kRcIni, L"AO", L"CortaoFilterSymmetry", L, L"1", true),
    F("ao.CortaoMaxScreenRadius", kAO, "CORTAO", "Max screen radius",
        "Cap on CORTAO's sampling radius as a fraction of screen height (0.10-0.25 recommended). Live.",
        kRcIni, L"AO", L"CortaoMaxScreenRadius", L, 0.01f, 0.50f, 0.01f, "%.2f", L"0.20", true),
    F("ao.CortaoMipBias", kAO, "CORTAO", "Packed depth mip bias",
        "Mip level bias when sampling the packed depth/normal pyramid (-4 default; lower = sharper, slower). Live.",
        kRcIni, L"AO", L"CortaoMipBias", L, -8.0f, 0.0f, 0.25f, "%.2f", L"-4.0", true),
    F("ao.CortaoSlopeCompensation", kAO, "CORTAO", "Max slope compensation",
        "Max occluder enlargement on grazing surfaces (4 default; 1 disables compensation). Live.",
        kRcIni, L"AO", L"CortaoSlopeCompensation", L, 1.0f, 16.0f, 0.5f, "%.1f", L"4.0", true),
    F("ao.CortaoBackfaceThreshold", kAO, "CORTAO", "Backface threshold",
        "Heuristic threshold separating front-facing and back-facing occluders (0.5 default). Live.",
        kRcIni, L"AO", L"CortaoBackfaceThreshold", L, 0.0f, 1.0f, 0.05f, "%.2f", L"0.5", true),
    F("ao.CortaoBackfaceBoost", kAO, "CORTAO", "Backface boost",
        "Boosts backface occluder radii to reduce light leaking through thin walls (0 = most accurate, 1 = higher contrast). Live.",
        kRcIni, L"AO", L"CortaoBackfaceBoost", L, 0.0f, 1.0f, 0.05f, "%.2f", L"0.0", true),
    F("ao.CortaoFilterDepthSens", kAO, "CORTAO", "Filter depth sensitivity",
        "Higher values blur less across depth discontinuities (512 default; 0 disables depth test). Live.",
        kRcIni, L"AO", L"CortaoFilterDepthSens", L, 0.0f, 2048.0f, 16.0f, "%.0f", L"512", true),
    F("ao.CortaoFilterNormalSens", kAO, "CORTAO", "Filter normal sensitivity",
        "Higher values blur less across normal creases (128 default; 0 disables normal test). Live.",
        kRcIni, L"AO", L"CortaoFilterNormalSens", L, 0.0f, 512.0f, 8.0f, "%.0f", L"128", true),
    // LVF-AO settings (active when AO method = LVF-AO)
    F("ao.LvfNearRadius", kAO, "LVF-AO", "Near field radius",
        "LVF-AO: base radius of the screen-space near field in metres (also the near/far split distance), scaled by "
        "Radius / 1.5 m (at Radius = 1.5 m it is exact). t8, Family B t28, and PlayerLight always receive near-only "
        "V_near (never darkened by far-field occlusion). Live.",
        kRcIni, L"AO", L"LvfNearRadius", L, 0.1f, 8.0f, 0.1f, "%.1f m", L"1.0"),
    F("ao.LvfFarRadius", kAO, "LVF-AO", "Far field radius",
        "LVF-AO: base reach of the voxel far field in metres, scaled by Radius / 1.5 m (at Radius = 1.5 m it is "
        "exact; 0 = near field only). Multiplied into the AO when LvfFeedsRC=1; needs the GI tracer's voxel grid, "
        "else no far field. Live.",
        kRcIni, L"AO", L"LvfFarRadius", L, 0.0f, 32.0f, 0.5f, "%.1f m", L"8"),
    I("ao.LvfFarRays", kAO, "LVF-AO", "Far field rays",
        "LVF-AO: rays per half-resolution pixel and frame (more = less noise, slower). Live.",
        kRcIni, L"AO", L"LvfFarRays", L, 1.0f, 4.0f, 1.0f, L"3"),
    F("ao.LvfConeRatio", kAO, "LVF-AO", "Far field cone ratio",
        "LVF-AO: far rays switch to coarser voxel levels as distance x this ratio grows (higher = faster, blurrier). Live.",
        kRcIni, L"AO", L"LvfConeRatio", L, 0.01f, 0.5f, 0.01f, "%.2f", L"0.08", true),
    F("ao.LvfFarTemporal", kAO, "LVF-AO", "Far field temporal blend",
        "LVF-AO: weight of the current frame in the far field history (lower = smoother but laggier). Live.",
        kRcIni, L"AO", L"LvfFarTemporal", L, 0.02f, 1.0f, 0.02f, "%.2f", L"0.1", true),
    I("ao.LvfSlices", kAO, "LVF-AO", "Near field directions",
        "LVF-AO: near field directions sampled per pixel. Cost is about directions x steps. Live.",
        kRcIni, L"AO", L"LvfSlices", L, 1.0f, 8.0f, 1.0f, L"2", true),
    I("ao.LvfSteps", kAO, "LVF-AO", "Near field steps",
        "LVF-AO: near field samples per side of each direction. Live.",
        kRcIni, L"AO", L"LvfSteps", L, 1.0f, 32.0f, 1.0f, L"6", true),
    B("ao.LvfFeedsRC", kAO, "LVF-AO", "Far field",
        "LVF-AO: 1 = the voxel far field (LvfNearRadius .. LvfFarRadius, from the GI tracer's voxels) is multiplied "
        "into the AO texture this frame, so it also darkens characters and the player light like GTAO / CORTAO. "
        "No GI split (the old split ghosted while panning). 0 = near field only. Live.",
        kRcIni, L"AO", L"LvfFeedsRC", L, L"1", true),
    // GTAO settings (active when AO method = GTAO)
    I("ao.Slices", kAO, "GTAO quality", "Directions",
        "GTAO: directions sampled per pixel. Cost is about directions x steps. Live.",
        kRcIni, L"AO", L"Slices", L, 1.0f, 8.0f, 1.0f, L"2", true),
    I("ao.Steps", kAO, "GTAO quality", "Steps",
        "GTAO: samples per side of each direction. Live.",
        kRcIni, L"AO", L"Steps", L, 1.0f, 32.0f, 1.0f, L"4", true),
    F("ao.MaxRadius", kAO, "GTAO quality", "Max screen radius",
        "GTAO: cap on the AO radius as a fraction of screen height (limits it close to the camera). Live.",
        kRcIni, L"AO", L"MaxRadius", L, 0.01f, 1.0f, 0.01f, "%.2f", L"0.35", true),
    F("ao.ThicknessMin", kAO, "GTAO quality", "Occluder thickness",
        "GTAO: assumed occluder thickness in metres (plus Thickness scale x depth). Live.",
        kRcIni, L"AO", L"ThicknessMin", L, 0.0f, 2.0f, 0.01f, "%.2f m", L"0.15", true),
    F("ao.ThicknessScale", kAO, "GTAO quality", "Thickness scale",
        "GTAO: extra occluder thickness per metre of depth. Live.",
        kRcIni, L"AO", L"ThicknessScale", L, 0.0f, 0.5f, 0.005f, "%.3f", L"0.03", true),
    F("ao.BlurTolerance", kAO, "GTAO quality", "Blur depth tolerance",
        "GTAO: relative depth difference at which the depth-aware blur stops mixing pixels. Live.",
        kRcIni, L"AO", L"BlurTolerance", L, 0.001f, 1.0f, 0.005f, "%.3f", L"0.05", true),
    F("ao.MipOffset", kAO, "GTAO quality", "Depth mip offset",
        "GTAO: far samples read coarser depth (faster). 32 = always full-resolution depth. Live.",
        kRcIni, L"AO", L"MipOffset", L, 0.0f, 32.0f, 0.1f, "%.1f", L"3.3", true),
    B("ao.NearSplit", kAO, "GI split (GTAO)", "Near/far split with GI",
        "GTAO only (LVF-AO never splits): while GI runs, AO covers only the near range and GI the rest. Known to "
        "flash on small props near walls and to leave dark copies while panning fast. Live.",
        kRcIni, L"AO", L"NearSplit", L, L"1", true),
    I("ao.NearSteps", kAO, "GI split (GTAO)", "Near split samples",
        "GTAO: samples per side of the extra near slice used by the split. Live.",
        kRcIni, L"AO", L"NearSteps", L, 1.0f, 16.0f, 1.0f, L"3", true),

    // ===== Shadows
    // PCSS: dsr_rc.ini [Shadows] (pcss.cpp), live every 120 presents
    B("pcss.PCSS", kShadows, "Soft sun shadows (PCSS)", "PCSS soft shadows",
        "Contact-hardening soft sun shadows (needs a PCSS shader bundle). 0 = the game's PCF. Live, about 2 s.",
        kRcIni, L"Shadows", L"PCSS", L, L"1"),
    F("pcss.LightAngle", kShadows, "Soft sun shadows (PCSS)", "Sun size",
        "Angular diameter of the sun in degrees; larger = softer shadows (the real sun is about 0.53). "
        "Live, about 2 s.",
        kRcIni, L"Shadows", L"LightAngle", L, 0.0f, 20.0f, 0.1f, "%.1f deg", L"1.5"),
    F("pcss.MaxPenumbra", kShadows, "Soft sun shadows (PCSS)", "Max softness",
        "Largest blur radius in metres (also the blocker search radius). Live, about 2 s.",
        kRcIni, L"Shadows", L"MaxPenumbra", L, 0.0f, 10.0f, 0.05f, "%.2f m", L"0.25"),
    I("pcss.BlockerSamples", kShadows, "Soft sun shadows (PCSS)", "Blocker samples",
        "Taps used to find shadow casters. Live, about 2 s.",
        kRcIni, L"Shadows", L"BlockerSamples", L, 1.0f, 64.0f, 1.0f, L"16", true),
    I("pcss.PcfSamples", kShadows, "Soft sun shadows (PCSS)", "Filter samples",
        "Taps of the soft filter (more = smoother, slower). Live, about 2 s.",
        kRcIni, L"Shadows", L"PcfSamples", L, 1.0f, 64.0f, 1.0f, L"16", true),
    F("pcss.MinRadius", kShadows, "Soft sun shadows (PCSS)", "Min filter radius",
        "Smallest filter radius in shadow-map texels (the game's 3x3 PCF is about 1.5). Live, about 2 s.",
        kRcIni, L"Shadows", L"MinRadius", L, 0.0f, 64.0f, 0.1f, "%.1f", L"1.5", true),
    F("pcss.MaxRadius", kShadows, "Soft sun shadows (PCSS)", "Max filter radius",
        "Largest filter radius in texels (cost bound; at least the min radius). Live, about 2 s.",
        kRcIni, L"Shadows", L"MaxRadius", L, 0.0f, 128.0f, 1.0f, "%.0f", L"48", true),
    F("pcss.Bias", kShadows, "Soft sun shadows (PCSS)", "Depth bias",
        "Metres a texel must lie in front to count as a blocker. Live, about 2 s.",
        kRcIni, L"Shadows", L"Bias", L, 0.0f, 2.0f, 0.005f, "%.3f m", L"0.03", true),
    F("pcss.SlopeBias", kShadows, "Soft sun shadows (PCSS)", "Slope bias",
        "Extra depth bias per metre of lateral tap offset. Live, about 2 s.",
        kRcIni, L"Shadows", L"SlopeBias", L, 0.0f, 20.0f, 0.1f, "%.1f", L"1", true),
    B("pcss.Jitter", kShadows, "Soft sun shadows (PCSS)", "Rotate samples per frame",
        "Rotate the sample pattern every frame (the TAA averages it). Live, about 2 s.",
        kRcIni, L"Shadows", L"Jitter", L, L"1", true),
    // Shadow-map resolution: dsr_shadow.ini [Shadow] (shadow_scale.cpp), startup
    C("shadow.Scale", kShadows, "Shadow map", "Shadow map resolution",
        "Sun shadow-map resolution multiplier (applied when the game creates its shadow maps).",
        kShadowIni, L"Shadow", L"Scale", R, kShadowScale, L"2"),
    C("shadow.MinSize", kShadows, "Shadow map", "Smallest scaled map",
        "Smallest power-of-two depth texture treated as a shadow map.",
        kShadowIni, L"Shadow", L"MinSize", R, kShadowMinSize, L"512", true),
    // Far-cascade cache: dsr_shadow.ini [Shadow] FarCascade* (sun_cache.cpp), live every 120 presents
    B("shadow.FarCascadeCache", kShadows, "Far cascade cache", "Cache far sun cascades",
        "Redraws the chosen sun-shadow cascades only every few frames and reuses their depth in between (faster in "
        "open views). Shadows in those cascades, moving characters included, lag by up to the interval; while the "
        "camera turns they are redrawn every frame. Off = the shadow pass is exactly as before. Live, about 2 s.",
        kShadowIni, L"Shadow", L"FarCascadeCache", L, L"1"),
    C("shadow.FarCascadeMask", kShadows, "Far cascade cache", "Cached cascades",
        "Which sun cascades are cached (farthest first). Near cascades show the lag more. Live, about 2 s.",
        kShadowIni, L"Shadow", L"FarCascadeMask", L, kFarCascades, L"8"),
    I("shadow.FarCascadeInterval", kShadows, "Far cascade cache", "Redraw every N frames",
        "Frames from one redraw of a cached cascade to the next. 1 = every frame (no gain). Live, about 2 s.",
        kShadowIni, L"Shadow", L"FarCascadeInterval", L, 1.0f, 30.0f, 1.0f, L"4"),
    F("shadow.FarCascadeSlack", kShadows, "Far cascade cache", "Edge slack",
        "Shadow-map texels the live cascade may reach past the cached one before a forced redraw (the edge texel "
        "is repeated there). Larger = fewer redraws while the camera turns, more smearing at the cascade's edge. "
        "Live, about 2 s.",
        kShadowIni, L"Shadow", L"FarCascadeSlack", L, 0.0f, 256.0f, 1.0f, "%.0f texels", L"16", true),
    F("shadow.FarCascadeMaxScale", kShadows, "Far cascade cache", "Max density change",
        "Largest change of shadow-map texel density between the cached and the live cascade before a forced "
        "redraw. Live, about 2 s.",
        kShadowIni, L"Shadow", L"FarCascadeMaxScale", L, 1.05f, 4.0f, 0.05f, "%.2f", L"1.5", true),
    F("shadow.FarCascadeBias", kShadows, "Far cascade cache", "Restore depth bias",
        "Depth bias added to reused texels, in millionths of the depth range. Raise it only if reused cascades "
        "show flickering shadow acne. Live, about 2 s.",
        kShadowIni, L"Shadow", L"FarCascadeBias", L, 0.0f, 2000.0f, 5.0f, "%.0f", L"0", true),
    // Sun direction offset: dsr_shadow.ini [SunDir] (sun_dir.cpp)
    I("sundir.PitchOffset", kShadows, "Sun direction", "Sun elevation offset",
        "Degrees added to the area's sun elevation (ShadowBank lightDegRotX, kept within -89..89). Rotates the "
        "dynamic sun shadows only; baked lighting stays. The log lists each row's angle before and after. Live, "
        "about 0.5 s.",
        kShadowIni, L"SunDir", L"PitchOffset", L, -90.0f, 90.0f, 1.0f, L"0"),
    I("sundir.YawOffset", kShadows, "Sun direction", "Sun heading offset",
        "Degrees added to the area's sun heading (ShadowBank lightDegRotY). Rotates the dynamic sun shadows only. "
        "Live, about 0.5 s.",
        kShadowIni, L"SunDir", L"YawOffset", L, -180.0f, 180.0f, 1.0f, L"0"),
    // Two-sided sun casters: dsr_pointshadow.ini (point_shadow.cpp); needs [PointShadow] Enabled=1
    B("pshadow.SunTwoSided", kShadows, "Two-sided casters", "Two-sided sun casters",
        "Back faces also cast sun shadows (fixes light leaking through thin walls). Needs the point-light shadow "
        "system enabled (Lights). Shift+F4 toggles it while playing.",
        kPshadowIni, L"PointShadow", L"SunTwoSided", R, L"1"),
    B("pshadow.SunTwoSidedAlpha", kShadows, "Two-sided casters", "Two-sided alpha casters",
        "Alpha-tested casters (tree leaves, foliage cards, grates) also cast from their back faces. Live every 120 "
        "frames while the point-light shadow system is enabled.",
        kPshadowIni, L"PointShadow", L"SunTwoSidedAlpha", L, L"0"),
    C("pshadow.SunTwoSidedCascades", kShadows, "Two-sided casters", "Two-sided cascades",
        "Which sun cascades get the back faces (nearest first); fewer = faster. Live every 120 frames while the "
        "point-light shadow system is enabled.",
        kPshadowIni, L"PointShadow", L"SunTwoSidedCascades", L, kCascades, L"3"),
    F("pshadow.SunTwoSidedMaxDistance", kShadows, "Two-sided casters", "Two-sided distance",
        "Back faces cast only within this many metres. Live every 120 frames while the point-light shadow system "
        "is enabled.",
        kPshadowIni, L"PointShadow", L"SunTwoSidedMaxDistance", L, 0.0f, 2000.0f, 10.0f, "%.0f m", L"500", true),

    // ===== Reflections
    // dsr_lights.ini [DebugVars] (dbgvars.cpp), live (~0.5 s)
    C("dbg.GIEnvLightMode", kReflections, "Character reflections", "Character env reflections",
        "QLOC debug switch EnableChr_GIEnvLight. 'Legacy area cubes' sends characters to the per-area env cubes, which "
        "the engine feeds 3x brighter (brighter, coarser armour reflections).",
        kLightsIni, L"DebugVars", L"GIEnvLightMode", L, kGIEnvLight, L"0"),
    // dsr_lights.ini [Gloss] (gloss.cpp), live (~0.5 s); needs the gloss-patched fpo bundle (gloss_patch.py)
    F("gloss.MetalGloss", kReflections, "Metal", "Metal gloss",
        "How glossy metal is: divides the roughness of metal texels (armour plates, weapons, metal props). "
        "1 = as installed, 2 = half as rough (sharper, brighter reflections), 0.5 = twice as rough. Leather and "
        "cloth are not affected.",
        kLightsIni, L"Gloss", L"MetalGloss", L, 0.25f, 4.0f, 0.05f, "%.2f", L"0.5"),
    F("gloss.MetalDiffuse", kReflections, "Metal", "Metal diffuse",
        "How much plain albedo colour metal shows. 0 = physically based (metal colour comes only from reflections of "
        "the area), 1 = PTDE-style full albedo on metal (brighter, flatter, more painted).",
        kLightsIni, L"Gloss", L"MetalDiffuse", L, 0.0f, 1.0f, 0.05f, "%.2f", L"0.5"),
    F("gloss.PtdeSpec", kReflections, "Metal", "PTDE spec strength",
        "PTDE-style metal reflection on armour and weapons: reflection strength comes from the PTDE spec map, not "
        "from albedo brightness (so PTDE-dark albedos still shine). 0 = off (as before). 2.5 = PTDE's own metal "
        "spec power. Higher = stronger reflections everywhere. Needs the PTDE spec mode shaders.",
        kLightsIni, L"Gloss", L"PtdeSpec", L, 0.0f, 8.0f, 0.05f, "%.2f", L"2.16"),
    F("gloss.PtdeGamma", kReflections, "Metal", "PTDE spec contrast",
        "Contrast between bright metal edges and darker plate faces in PTDE spec mode. 2.2 = PTDE (its spec was in "
        "gamma space). Higher = darker faces with the same bright edges, lower = flatter.",
        kLightsIni, L"Gloss", L"PtdeGamma", L, 0.5f, 4.0f, 0.05f, "%.2f", L"2.2"),
    // SSSR: dsr_sssr.ini [SSSR] (sssr.cpp), startup
    B("sssr.Active", kReflections, "Screen-space reflections", "SSSR at startup",
        "Screen-space reflections replace the game's probe reflections. F1 toggles them while playing.",
        kSssrIni, L"SSSR", L"Active", R, L"1"),
    B("sssr.Enabled", kReflections, "Screen-space reflections", "SSSR system",
        "Creates the G-buffer that both SSSR and GI read. Keep on; use 'SSSR at startup' to turn reflections off.",
        kSssrIni, L"SSSR", L"Enabled", R, L"1", true),
    B("sssr.Filter", kReflections, "Screen-space reflections", "Roughness blur",
        "Blur reflections by surface roughness (no trail behind a moving player; forces 4 samples per quad). "
        "0 = FFX temporal denoiser.",
        kSssrIni, L"SSSR", L"Filter", R, L"1"),
    F("sssr.FilterSoftness", kReflections, "Screen-space reflections", "Blur softness",
        "0 = sharp mirror, 1 = default, 2 = twice as soft.",
        kSssrIni, L"SSSR", L"FilterSoftness", R, 0.0f, 8.0f, 0.1f, "%.1f", L"1"),
    I("sssr.FilterMaxRadius", kReflections, "Screen-space reflections", "Blur max radius",
        "Largest blur radius in pixels.",
        kSssrIni, L"SSSR", L"FilterMaxRadius", R, 1.0f, 32.0f, 1.0f, L"12", true),
    F("sssr.CompositeStrength", kReflections, "Screen-space reflections", "Reflection strength",
        "Blend from the game's probe reflection (0) to SSSR (1).",
        kSssrIni, L"SSSR", L"CompositeStrength", R, 0.0f, 1.0f, 0.05f, "%.2f", L"1"),
    F("sssr.CompositeGain", kReflections, "Screen-space reflections", "Reflection brightness",
        "Multiplier on SSSR reflections (1 = physically matched; above 1 imitates the game's art boost).",
        kSssrIni, L"SSSR", L"CompositeGain", R, 0.0f, 16.0f, 0.05f, "%.2f", L"1"),
    F("sssr.RoughnessThreshold", kReflections, "Screen-space reflections", "Max roughness",
        "Linear roughness below which rays are traced; rougher surfaces keep the probe reflection.",
        kSssrIni, L"SSSR", L"RoughnessThreshold", R, 0.0f, 1.0f, 0.01f, "%.2f", L"0.2"),
    B("sssr.CompositeCharacters", kReflections, "Screen-space reflections", "SSSR on characters",
        "1 = SSSR on armour and other animated objects too; 0 = they keep the vanilla probe reflection.",
        kSssrIni, L"SSSR", L"CompositeCharacters", R, L"0", true),
    B("sssr.TraceCharacters", kReflections, "Screen-space reflections", "Characters block rays",
        "1 = characters appear in reflections (old behaviour); 0 = rays pass through them.",
        kSssrIni, L"SSSR", L"TraceCharacters", R, L"0", true),
    C("sssr.SamplesPerQuad", kReflections, "Screen-space reflections", "Rays per 2x2 quad",
        "More rays = less noise, more cost. The roughness blur forces 4.",
        kSssrIni, L"SSSR", L"SamplesPerQuad", R, kSamplesPerQuad, L"1", true),
    C("sssr.TraceVariant", kReflections, "Screen-space reflections", "Trace variant",
        "Ray tracing variant. F11 cycles it while playing.",
        kSssrIni, L"SSSR", L"TraceVariant", R, kTraceVariant, L"3", true),
    F("sssr.DepthThickness", kReflections, "Screen-space reflections", "Depth thickness",
        "How far (about metres) a hit may lie behind the depth surface.",
        kSssrIni, L"SSSR", L"DepthThickness", R, 0.0f, 1.0f, 0.005f, "%.3f", L"0.05", true),
    I("sssr.MaxIntersections", kReflections, "Screen-space reflections", "Max ray steps",
        "Traversal steps per ray.",
        kSssrIni, L"SSSR", L"MaxIntersections", R, 8.0f, 512.0f, 8.0f, L"128", true),
    F("sssr.CompositeGlintClamp", kReflections, "Screen-space reflections", "Sparkle clamp",
        "Limits a pixel's reflection to N x its 5x5 neighbourhood mean (tile-grout sparkles). 0 = off.",
        kSssrIni, L"SSSR", L"CompositeGlintClamp", R, 0.0f, 64.0f, 0.5f, "%.1f", L"2", true),
    B("sssr.Trace", kReflections, "Screen-space reflections", "Run the trace",
        "0 = skip the FFX trace passes entirely.",
        kSssrIni, L"SSSR", L"Trace", R, L"1", true),
    B("sssr.Denoise", kReflections, "Screen-space reflections", "FFX denoiser",
        "Run the FFX reflection denoiser after the trace (used when the roughness blur is off).",
        kSssrIni, L"SSSR", L"Denoise", R, L"1", true),
    B("sssr.Composite", kReflections, "Screen-space reflections", "Composite into shaders",
        "Lit shaders replace their probe reflection with SSSR. 0 = traced but not shown.",
        kSssrIni, L"SSSR", L"Composite", R, L"1", true),
    F("sssr.CompositeDepthTolerance", kReflections, "Screen-space reflections", "History depth tolerance",
        "Relative depth match needed to reuse last frame's reflection at a pixel.",
        kSssrIni, L"SSSR", L"CompositeDepthTolerance", R, 0.001f, 0.5f, 0.005f, "%.3f", L"0.03", true),
    F("sssr.CompositeFade", kReflections, "Screen-space reflections", "Roughness fade width",
        "Linear-roughness width of the fade to the probe reflection below the max roughness.",
        kSssrIni, L"SSSR", L"CompositeFade", R, 0.0001f, 0.5f, 0.005f, "%.3f", L"0.05", true),
    F("sssr.CompositeGamma", kReflections, "Screen-space reflections", "Shader gamma",
        "Colour-space conversion between the lit shaders and the scene colour. Calibration; leave at 2.2.",
        kSssrIni, L"SSSR", L"CompositeGamma", R, 0.1f, 10.0f, 0.1f, "%.1f", L"2.2", true),
    F("sssr.CompositeExposure", kReflections, "Screen-space reflections", "Shader exposure",
        "Colour-space conversion scale. Calibration; leave at 1.",
        kSssrIni, L"SSSR", L"CompositeExposure", R, 0.0001f, 8.0f, 0.05f, "%.2f", L"1", true),
    // Planar (water) reflections: dsr_reflect.ini [Reflect], live every 120 presents
    C("reflect.Scale", kReflections, "Water reflections", "Water reflection resolution",
        "Resolution of the planar water reflection. Live, about 2 s.",
        kReflectIni, L"Reflect", L"Scale", L, kReflectScale, L"4"),
    B("reflect.ClipOffset", kReflections, "Water reflections", "Clip plane fix",
        "Lowers the reflection's cut plane per water area so wall bottoms are not cut away and the sky stops "
        "showing through. Ctrl+Numpad -/+/* adjust the current area. Live, about 2 s.",
        kReflectIni, L"Reflect", L"ClipOffset", L, L"1"),
    F("reflect.DefaultOffset", kReflections, "Water reflections", "Default cut offset",
        "Metres the cut is lowered in water areas without their own offset. Live, about 2 s.",
        kReflectIni, L"Reflect", L"DefaultOffset", L, -1.0f, 2.0f, 0.01f, "%.2f m", L"0", true),
    F("reflect.StepCm", kReflections, "Water reflections", "Hotkey step",
        "Centimetres per Ctrl+Numpad -/+ press. Live, about 2 s.",
        kReflectIni, L"Reflect", L"StepCm", L, 0.1f, 50.0f, 0.5f, "%.1f cm", L"5", true),

    // ===== Atmosphere & Fog: dsr_vol.ini [Vol] (vol_probe.cpp / vol_fog.cpp), re-read about 1 s after saving
    B("vol.Fog", kFog, "Volumetric fog", "Volumetric fog",
        "Froxel volumetric fog lit by the map's sun (light shafts). Live, about 1 s after saving.",
        kVolIni, L"Vol", L"Fog", L, L"1"),
    B("vol.Sun", kFog, "Volumetric fog", "Light shafts",
        "Sun in-scattering (the shafts). 0 = ambient fog only. Live, about 1 s.",
        kVolIni, L"Vol", L"Sun", L, L"1"),
    F("vol.Density", kFog, "Volumetric fog", "Density",
        "Fog thickness at the base height (1/m; 0.003 = 26% over 100 m). Lower = less milky. Live, about 1 s.",
        kVolIni, L"Vol", L"Density", L, 0.0f, 0.1f, 0.0001f, "%.4f", L"0.003"),
    F("vol.SunIntensity", kFog, "Volumetric fog", "Shaft brightness",
        "Brightness of sunlit air (the shafts), in units measured from the scene. Live, about 1 s.",
        kVolIni, L"Vol", L"SunIntensity", L, 0.0f, 20.0f, 0.05f, "%.2f", L"0.75"),
    F("vol.AmbientIntensity", kFog, "Volumetric fog", "Ambient fill",
        "Even fill light in shadowed air and rooms. Live, about 1 s.",
        kVolIni, L"Vol", L"AmbientIntensity", L, 0.0f, 20.0f, 0.005f, "%.3f", L"0.5"),
    F("vol.Anisotropy", kFog, "Volumetric fog", "Forward scattering",
        "Higher = shafts glow more when looking toward the sun. Live, about 1 s.",
        kVolIni, L"Vol", L"Anisotropy", L, -0.9f, 0.9f, 0.05f, "%.2f", L"0.4"),
    F("vol.UncoveredSun", kFog, "Volumetric fog", "Distant sun glow",
        "Sun on air beyond the shadow map's reach (0 dark, 1 fully lit). Live, about 1 s.",
        kVolIni, L"Vol", L"UncoveredSun", L, 0.0f, 1.0f, 0.01f, "%.2f", L"0.15"),
    F("vol.HeightFalloff", kFog, "Volumetric fog", "Height falloff",
        "How fast the fog thins with height (1/m). Live, about 1 s.",
        kVolIni, L"Vol", L"HeightFalloff", L, 0.0f, 1.0f, 0.005f, "%.3f", L"0.04"),
    F("vol.HeightOffset", kFog, "Volumetric fog", "Base height",
        "Fog base height in metres relative to the (smoothed) camera height. Live, about 1 s.",
        kVolIni, L"Vol", L"HeightOffset", L, -200.0f, 200.0f, 1.0f, "%.0f m", L"0", true),
    F("vol.MaxDistance", kFog, "Volumetric fog", "Fog distance",
        "Depth of the fog volume in metres; sky and far pixels clamp here. Live, about 1 s.",
        kVolIni, L"Vol", L"MaxDistance", L, 20.0f, 1000.0f, 5.0f, "%.0f m", L"150", true),
    C("vol.SunColor", kFog, "Sun colour", "Sun colour source",
        "Where the fog's sun tint comes from. The ini also accepts an r,g,b override. Live, about 1 s.",
        kVolIni, L"Vol", L"SunColor", L, kSunColor, L"scatter"),
    F("vol.SunChroma", kFog, "Sun colour", "Sun tint strength",
        "0 = white, 1 = the map's full sun colour, 2 = exaggerated (map sun / specular sources). Live, about 1 s.",
        kVolIni, L"Vol", L"SunChroma", L, 0.0f, 2.0f, 0.05f, "%.2f", L"1"),
    F("vol.SunChromaMax", kFog, "Sun colour", "Sun tint cap",
        "Caps the tint's saturation: only strongly tinted suns are pulled toward white. 1 = no cap. "
        "Live, about 1 s.",
        kVolIni, L"Vol", L"SunChromaMax", L, 0.0f, 1.0f, 0.05f, "%.2f", L"1"),
    F("vol.SunSaturation", kFog, "Sun colour", "Scatter tint strength",
        "Tint strength for the 'Sky scatter tint' source only (0 = white). Live, about 1 s.",
        kVolIni, L"Vol", L"SunSaturation", L, 0.0f, 1.0f, 0.05f, "%.2f", L"0.35", true),
    B("vol.TintFromFog", kFog, "Sun colour", "Ambient uses map fog colour",
        "Ambient fog colour = the map's fog colour (1) or neutral grey (0). Live, about 1 s.",
        kVolIni, L"Vol", L"TintFromFog", L, L"1", true),
    F("vol.Noise", kFog, "Detail", "Noise",
        "Density noise amplitude (drifting wisps). Live, about 1 s.",
        kVolIni, L"Vol", L"Noise", L, 0.0f, 1.0f, 0.05f, "%.2f", L"0.3"),
    F("vol.NoiseScale", kFog, "Detail", "Noise size",
        "Noise feature size in metres. Live, about 1 s.",
        kVolIni, L"Vol", L"NoiseScale", L, 1.0f, 200.0f, 1.0f, "%.0f m", L"12", true),
    F("vol.WindX", kFog, "Detail", "Wind X",
        "Noise drift speed along X (m/s). Live, about 1 s.",
        kVolIni, L"Vol", L"WindX", L, -20.0f, 20.0f, 0.05f, "%.2f", L"0.6", true),
    F("vol.WindY", kFog, "Detail", "Wind Y (up)",
        "Noise drift speed upward (m/s). Live, about 1 s.",
        kVolIni, L"Vol", L"WindY", L, -20.0f, 20.0f, 0.05f, "%.2f", L"0", true),
    F("vol.WindZ", kFog, "Detail", "Wind Z",
        "Noise drift speed along Z (m/s). Live, about 1 s.",
        kVolIni, L"Vol", L"WindZ", L, -20.0f, 20.0f, 0.05f, "%.2f", L"0.25", true),
    F("vol.FarAmount", kFog, "Distance", "Far fog amount",
        "Fog strength at and beyond the fog distance (sky, vistas). Live, about 1 s.",
        kVolIni, L"Vol", L"FarAmount", L, 0.0f, 1.0f, 0.05f, "%.2f", L"1", true),
    F("vol.FarFadeStart", kFog, "Distance", "Far fade start",
        "Metres where the medium starts to thin; 0 = automatic (shadow reach). Live, about 1 s.",
        kVolIni, L"Vol", L"FarFadeStart", L, 0.0f, 1000.0f, 5.0f, "%.0f m", L"0", true),
    F("vol.FarFadeLength", kFog, "Distance", "Far fade length",
        "Length of the thinning ramp in metres. Live, about 1 s.",
        kVolIni, L"Vol", L"FarFadeLength", L, 1.0f, 500.0f, 1.0f, "%.0f m", L"25", true),
    F("vol.FarDensity", kFog, "Distance", "Far density",
        "Density factor past the ramp (1 = no far fade). Live, about 1 s.",
        kVolIni, L"Vol", L"FarDensity", L, 0.0f, 1.0f, 0.05f, "%.2f", L"0.25", true),
    F("vol.FarFadeNoSun", kFog, "Distance", "Far fade start (no sun)",
        "Ramp start in metres on sunless maps and menus. Live, about 1 s.",
        kVolIni, L"Vol", L"FarFadeNoSun", L, 1.0f, 1000.0f, 5.0f, "%.0f m", L"40", true),
    B("vol.Calibrate", kFog, "Calibration", "Measured light units",
        "1 = brightness sliders are multiples of light measured in the scene; 0 = absolute units. "
        "Live, about 1 s.",
        kVolIni, L"Vol", L"Calibrate", L, L"1", true),
    F("vol.CalibrationTime", kFog, "Calibration", "Calibration smoothing",
        "Seconds of smoothing of the measured light units. Live, about 1 s.",
        kVolIni, L"Vol", L"CalibrationTime", L, 0.5f, 60.0f, 0.5f, "%.1f s", L"4", true),
    B("vol.UseExposure", kFog, "Calibration", "Use game exposure",
        "Absolute units only: multiply sun and ambient by the game's exposure. Live, about 1 s.",
        kVolIni, L"Vol", L"UseExposure", L, L"1", true),
    B("vol.Filter", kFog, "Quality", "Smooth upsampling",
        "Cubic upsampling of the fog volume (smoother, slightly slower). Live, about 1 s.",
        kVolIni, L"Vol", L"Filter", L, L"1"),
    F("vol.History", kFog, "Quality", "Temporal smoothing",
        "Weight of last frame's fog (more = smoother, more lag). Live, about 1 s.",
        kVolIni, L"Vol", L"History", L, 0.0f, 0.98f, 0.01f, "%.2f", L"0.9", true),
    B("vol.Jitter", kFog, "Quality", "Froxel jitter",
        "Per-frame jitter of the fog grid (needs temporal smoothing above 0). Live, about 1 s.",
        kVolIni, L"Vol", L"Jitter", L, L"1", true),
    F("vol.EdgeFade", kFog, "Quality", "Cascade edge fade",
        "Fraction of a shadow cascade over which sun visibility fades at its edge. Live, about 1 s.",
        kVolIni, L"Vol", L"EdgeFade", L, 0.01f, 0.5f, 0.01f, "%.2f", L"0.1", true),
    I("vol.GridX", kFog, "Quality", "Grid columns",
        "Froxel columns. A change rebuilds the volume. Live, about 1 s.",
        kVolIni, L"Vol", L"GridX", L, 32.0f, 320.0f, 8.0f, L"320", true),
    I("vol.GridY", kFog, "Quality", "Grid rows",
        "Froxel rows. A change rebuilds the volume. Live, about 1 s.",
        kVolIni, L"Vol", L"GridY", L, 16.0f, 180.0f, 2.0f, L"180", true),
    I("vol.GridZ", kFog, "Quality", "Grid depth slices",
        "Froxel depth slices. A change rebuilds the volume. Live, about 1 s.",
        kVolIni, L"Vol", L"GridZ", L, 16.0f, 128.0f, 8.0f, L"96", true),
    B("vol.Enabled", kFog, "Volumetric fog", "Volumetrics module",
        "Master switch of the whole volumetrics module. Turning it off is live, turning it back on fully needs "
        "a restart. Use 'Volumetric fog' for a normal on/off.",
        kVolIni, L"Vol", L"Enabled", R, L"1", true),

    // ===== Lights: point-light cube shadows (dsr_pointshadow.ini, startup) and the player light (dsr_rc_trace.ini)
    C("rct.DisablePlayerLight", kLights, "Player light", "Player light",
        "The light that follows the player. Applied while GI runs (the GI tracer edits the light buffer).",
        kTraceIni, L"RCTrace", L"DisablePlayerLight", R, kPlayerLight, L"0"),
    F("rct.PlayerLightStrength", kLights, "Player light", "Player light brightness",
        "Multiplies the brightness (colour) of the light that follows the player; its reach is unchanged. "
        "1 = vanilla, 0 = dark (much like turning it off), up to 4x. No effect while the player light is Off "
        "(Off itself only applies while GI runs). Works with or without GI. Live, about 2 s.",
        kTraceIni, L"RCTrace", L"PlayerLightStrength", L, 0.0f, 4.0f, 0.05f, "%.2f", L"1.0"),
    B("rct.PlayerLightPlace", kLights, "Player light", "Hero placement",
        "Moves the player light to a fixed spot next to the character that turns with the camera (shoulder / "
        "rim lighting) instead of the game's spot. Off = vanilla position. Live, about 2 s.",
        kTraceIni, L"RCTrace", L"PlayerLightPlace", L, L"1"),
    F("rct.PlayerLightBack", kLights, "Player light", "Hero light: back",
        "Metres toward the camera from the character. Negative = past the character, a rim light from behind. "
        "Live, about 2 s.",
        kTraceIni, L"RCTrace", L"PlayerLightBack", L, -1.5f, 1.5f, 0.05f, "%.2f m", L"0.8"),
    F("rct.PlayerLightUp", kLights, "Player light", "Hero light: height",
        "Metres up from the game's light spot. Live, about 2 s.",
        kTraceIni, L"RCTrace", L"PlayerLightUp", L, -1.5f, 1.5f, 0.05f, "%.2f m", L"0.7"),
    F("rct.PlayerLightSide", kLights, "Player light", "Hero light: side",
        "Metres across the view (sign = left or right). 0 = centred behind the character. Live, about 2 s.",
        kTraceIni, L"RCTrace", L"PlayerLightSide", L, -1.5f, 1.5f, 0.05f, "%.2f m", L"-0.16"),
    B("pshadow.Enabled", kLights, "Point-light shadows", "Point-light shadow system",
        "Cube shadows for up to 4 nearby point lights. Also required by two-sided sun casters; set the distance "
        "to 0 to keep cube shadows off. F4 toggles the cubes while playing.",
        kPshadowIni, L"PointShadow", L"Enabled", R, L"1"),
    F("pshadow.MaxDistance", kLights, "Point-light shadows", "Shadowed light distance",
        "Lights farther than this many metres stay unshadowed. 0 = no point-light cube shadows.",
        kPshadowIni, L"PointShadow", L"MaxDistance", R, 0.0f, 100.0f, 1.0f, "%.0f m", L"0"),
    C("pshadow.Size", kLights, "Point-light shadows", "Cube resolution",
        "Resolution of each cube face.",
        kPshadowIni, L"PointShadow", L"Size", R, kCubeSize, L"512"),
    F("pshadow.MinCasterDistance", kLights, "Point-light shadows", "Ignore light fixture",
        "Drop caster triangles entirely within this distance (m) of the light (its own fixture).",
        kPshadowIni, L"PointShadow", L"MinCasterDistance", R, 0.0f, 2.0f, 0.05f, "%.2f m", L"0.5", true),
    C("pshadow.FacingCull", kLights, "Point-light shadows", "Facing cull",
        "Drop triangles facing one way relative to the light (try both if a light shadows itself).",
        kPshadowIni, L"PointShadow", L"FacingCull", R, kFacingCull, L"0", true),
    I("pshadow.CascadeMask", kLights, "Point-light shadows", "Caster cascades (bits)",
        "Sun cascades whose casters are replayed into the cubes (bit per cascade, 15 = all, 1 = cheapest).",
        kPshadowIni, L"PointShadow", L"CascadeMask", R, 0.0f, 15.0f, 1.0f, L"15", true),
    B("rct.LitShadows", kLights, "Traced light shadows", "Voxel-traced light shadows",
        "Alternative point-light shadows traced through the GI voxels. Only used while the point-light shadow "
        "system is off (they share the light tags), so it cannot be combined with two-sided sun casters.",
        kTraceIni, L"RCTrace", L"LitShadows", R, L"0", true),
    B("rcm.LitShadows", kLights, "Traced light shadows", "Show traced light shadows",
        "Bind the traced shadow mask for the lit shaders (has no effect unless voxel-traced shadows run).",
        kRcIni, L"RCMerge", L"LitShadows", R, L"1", true),
    B("rct.ExcludePlayerLight", kLights, "Traced light shadows", "Exclude player light",
        "Never give the player's own light a shadow slot.",
        kTraceIni, L"RCTrace", L"ExcludePlayerLight", R, L"1", true),
    // dsr_lights.ini [Skin] (skin.cpp), live (~0.5 s); needs the skin-patched fpo bundle (skin_patch.py) and the
    // baked skin thickness maps (skin_sss/bake.py)
    B("skin.Enabled", kLights, "Skin", "Skin subsurface scattering",
        "Light passing through thin skin: ears, nostrils, eyelids, fingers glow warm when lit from behind. Player and "
        "human NPC bodies, heads and faces (characters with their own models keep vanilla skin).",
        kLightsIni, L"Skin", L"Enabled", L, L"1"),
    F("skin.Wetness", kLights, "Skin", "Skin wetness",
        "How glossy / wet skin looks, human and hollow: divides the skin roughness. 1 = vanilla (dry, matte), "
        "2 = half as rough (sharper, brighter highlights). Works with SSS on or off.",
        kLightsIni, L"Skin", L"Wetness", L, 0.5f, 4.0f, 0.05f, "%.2f", L"0.76"),
    F("skin.Intensity", kLights, "Skin", "Skin SSS intensity",
        "Overall strength of the light that comes through skin. 0 = none, 1 = default.",
        kLightsIni, L"Skin", L"Intensity", L, 0.0f, 3.0f, 0.05f, "%.2f", L"1"),
    F("skin.Thickness", kLights, "Skin", "Skin thickness",
        "Scales the baked skin thickness. Higher = thicker skin, light only gets through the thinnest parts; lower = "
        "more of the head and hands glow.",
        kLightsIni, L"Skin", L"Thickness", L, 0.25f, 4.0f, 0.05f, "%.2f", L"1"),
    F("skin.PointLights", kLights, "Skin", "Torch / bonfire transmission",
        "How strongly bonfires, torches and the player light shine through skin from behind. 0 = ambient light only.",
        kLightsIni, L"Skin", L"PointLights", L, 0.0f, 3.0f, 0.05f, "%.2f", L"1"),
    F("skin.Wrap", kLights, "Skin", "Transmission wrap",
        "How far round from the back the torch / bonfire transmission reaches. 0 = only directly behind, 1 = also "
        "from the side.",
        kLightsIni, L"Skin", L"Wrap", L, 0.0f, 1.0f, 0.05f, "%.2f", L"0.3", true),
    F("skin.Limit", kLights, "Skin", "Ambient transmission cap",
        "Soft cap on the ambient light coming through skin, so bright skies don't make heads glow. 0 = no cap.",
        kLightsIni, L"Skin", L"Limit", L, 0.0f, 4.0f, 0.05f, "%.2f", L"0.6", true),
    F("skin.AO", kLights, "Skin", "Skin SSS ambient occlusion",
        "How much the game's ambient occlusion darkens light coming through skin. 1 = fully, 0 = ignore AO.",
        kLightsIni, L"Skin", L"AO", L, 0.0f, 1.0f, 0.05f, "%.2f", L"1", true),

    // ===== Weather: dsr_lights.ini [Wetness] (wet.cpp), live (~0.5 s); needs the wet-patched fpo bundle
    // (wet_patch.py). Per-map: saved in map profiles; a profile without wet.* keys resets them to these defaults.
    B("wet.Enabled", kWeather, "Wetness", "Scene wetness",
        "Makes the whole scene wetter or drier: stone, wood, earth and cloth darken and turn glossy when wet, "
        "standing water collects on flat ground; dry turns surfaces matte and dusty. Save per map with the map "
        "profile's Save button.",
        kLightsIni, L"Wetness", L"Enabled", L, L"1"),
    F("wet.Amount", kWeather, "Wetness", "Wetness",
        "-1 = bone dry (matte, dusty), 0 = as the game looks, +0.5 = rained on (dark, glossy), +1 = soaked with "
        "puddles.",
        kLightsIni, L"Wetness", L"Amount", L, -1.0f, 1.0f, 0.05f, "%+.2f", L"0"),
    F("wet.Darkening", kWeather, "Wetness", "Wet darkening",
        "How much porous surfaces (stone, wood, earth, cloth) darken when wet. Metal never darkens.",
        kLightsIni, L"Wetness", L"Darkening", L, 0.0f, 2.0f, 0.05f, "%.2f", L"1"),
    F("wet.Gloss", kWeather, "Wetness", "Wet gloss",
        "How glossy wet surfaces get. 1 = fully wet surfaces reach the wet roughness below.",
        kLightsIni, L"Wetness", L"Gloss", L, 0.0f, 2.0f, 0.05f, "%.2f", L"1"),
    F("wet.WetRoughness", kWeather, "Wetness", "Wet roughness",
        "Roughness of a fully wet surface. Lower = sharper, mirror-like reflections.",
        kLightsIni, L"Wetness", L"WetRoughness", L, 0.02f, 0.6f, 0.01f, "%.2f", L"0.12", true),
    B("wet.Puddles", kWeather, "Puddles", "Puddles",
        "Standing water on flat, up-facing ground once wetness passes 'Puddles start'.",
        kLightsIni, L"Wetness", L"Puddles", L, L"1"),
    F("wet.PuddleAmount", kWeather, "Puddles", "Puddle amount",
        "How much standing water collects.",
        kLightsIni, L"Wetness", L"PuddleAmount", L, 0.0f, 2.0f, 0.05f, "%.2f", L"1"),
    F("wet.PuddleStart", kWeather, "Puddles", "Puddles start",
        "Wetness at which puddles begin to form (0.5 = halfway to soaked).",
        kLightsIni, L"Wetness", L"PuddleStart", L, 0.0f, 0.95f, 0.05f, "%.2f", L"0.5"),
    F("wet.PuddleBreakup", kWeather, "Puddles", "Puddle breakup",
        "0 = whole flat surfaces flood, 1 = water only in the darkest texels (cracks, grout, hollows).",
        kLightsIni, L"Wetness", L"PuddleBreakup", L, 0.0f, 1.0f, 0.05f, "%.2f", L"0.5"),
    F("wet.PuddleSlope", kWeather, "Puddles", "Puddle slope limit",
        "How flat ground must be for water to stand. Higher = only level floors; lower = also gentle slopes.",
        kLightsIni, L"Wetness", L"PuddleSlope", L, 0.5f, 0.99f, 0.01f, "%.2f", L"0.9", true),
    F("wet.PuddleFlatten", kWeather, "Puddles", "Puddle mirror",
        "Puddles are level water: 1 = flat, mirror-like surface over the stone; 0 = the water follows the bumps of the "
        "ground. (Alpha-tested pieces such as grates and the point-shadow variants always keep the bumps.)",
        kLightsIni, L"Wetness", L"PuddleFlatten", L, 0.0f, 1.0f, 0.05f, "%.2f", L"1"),
    F("wet.PuddleRoughness", kWeather, "Puddles", "Puddle roughness",
        "Roughness of standing water. Lowest = still mirror puddles.",
        kLightsIni, L"Wetness", L"PuddleRoughness", L, 0.02f, 0.3f, 0.01f, "%.2f", L"0.03", true),
    F("wet.DryRoughness", kWeather, "Dry", "Dry matte",
        "On the dry side of Wetness: how matte surfaces become.",
        kLightsIni, L"Wetness", L"DryRoughness", L, 0.0f, 1.0f, 0.05f, "%.2f", L"1"),
    F("wet.Dust", kWeather, "Dry", "Dust",
        "On the dry side of Wetness: desaturates and lightens colours towards a dusty look.",
        kLightsIni, L"Wetness", L"Dust", L, 0.0f, 1.0f, 0.05f, "%.2f", L"0.5"),
    B("wet.Debug", kWeather, "Debug", "Show wetness masks",
        "Paints the masks instead of colour: red = wet porous surface, green = puddle, blue = up-facing.",
        kLightsIni, L"Wetness", L"Debug", L, L"0", true),

    // ===== Tone & Exposure: dsr_tonemap.ini [Tonemap] (tonemap.cpp), live every 120 presents
    F("tonemap.ExposureEV", kTone, "Exposure", "Exposure (EV)",
        "Stops on top of the game's own exposure: +1 = twice as bright, -1 = half. 0 = vanilla. Live, about 2 s.",
        kTonemapIni, L"Tonemap", L"ExposureEV", L, -4.0f, 4.0f, 0.1f, "%+.1f EV", L"0"),
    F("tonemap.Saturation", kTone, "Colour", "Saturation",
        "Colour saturation after the game's colour grade, in every tone curve: 1 = vanilla, 0 = greyscale, "
        "above 1 = more vivid. Live, about 2 s.",
        kTonemapIni, L"Tonemap", L"Saturation", L, 0.0f, 2.0f, 0.05f, "%.2f", L"1.15"),
    C("tonemap.Curve", kTone, "Tone curve", "Tone curve",
        "Vanilla = the game's own tonemap. GT7 = Gran Turismo 7 curve (bloom, grade and grain stay the game's). "
        "PTDE = Prepare to Die Edition: no curve, exposure as a plain gain and a hard clip, so highlights burn to "
        "white; mid-tones stay where Vanilla shows them. Live, about 2 s.",
        kTonemapIni, L"Tonemap", L"Curve", L, kCurve, L"1"),
    F("tonemap.PTDEShoulder", kTone, "Tone curve", "PTDE shoulder",
        "PTDE only: 0 = PTDE's hard clip. Higher = a soft knee that rounds off the clip (0.1 = gentle). "
        "Live, about 2 s.",
        kTonemapIni, L"Tonemap", L"PTDEShoulder", L, 0.0f, 0.5f, 0.01f, "%.2f", L"0.5"),
    F("tonemap.PTDEBleach", kTone, "Tone curve", "PTDE bleach (not PTDE)",
        "PTDE only, NOT in PTDE: when one colour channel is past white, pull the others toward white too, so "
        "bright tinted sky turns white sooner. 0 = off. Live, about 2 s.",
        kTonemapIni, L"Tonemap", L"PTDEBleach", L, 0.0f, 10.0f, 0.1f, "%.1f", L"0", true),
    F("tonemap.GT7PeakNits", kTone, "Tone curve", "GT7 peak (nits)",
        "GT7 only: curve peak. For SDR keep it equal to paper white. Live, about 2 s.",
        kTonemapIni, L"Tonemap", L"GT7PeakNits", L, 100.0f, 10000.0f, 10.0f, "%.0f", L"393"),
    F("tonemap.GT7PaperWhiteNits", kTone, "Tone curve", "GT7 paper white (nits)",
        "GT7 only: luminance shown as display white. Live, about 2 s.",
        kTonemapIni, L"Tonemap", L"GT7PaperWhiteNits", L, 50.0f, 10000.0f, 10.0f, "%.0f", L"393"),
    B("tonemap.GT7MatchMidGrey", kTone, "Tone curve", "GT7 match vanilla brightness",
        "GT7 only: match mid-grey to the vanilla curve (compare shape, not brightness). 0 = use GT7 gain. "
        "Live, about 2 s.",
        kTonemapIni, L"Tonemap", L"GT7MatchMidGrey", L, L"1"),
    F("tonemap.GT7Blend", kTone, "Tone curve", "GT7 colour preservation",
        "GT7 only: share of the hue-preserving result in the final blend (0 = per-channel curve). Live, about 2 s.",
        kTonemapIni, L"Tonemap", L"GT7Blend", L, 0.0f, 1.0f, 0.05f, "%.2f", L"1"),
    F("tonemap.GT7Gain", kTone, "Tone curve", "GT7 gain",
        "GT7 only, with 'match vanilla brightness' off: scene to GT7 units (1 = 100 nits). Live, about 2 s.",
        kTonemapIni, L"Tonemap", L"GT7Gain", L, 0.01f, 100.0f, 0.05f, "%.2f", L"1.0", true),

    // ===== Tone & Exposure / Auto exposure: dsr_tonemap.ini [AutoExposure] (tonemap.cpp, include/autoexp_model.h),
    // live every 120 presents. Defaults = the game's own adaptation, nothing rewritten.
    B("autoexp.Enabled", kTone, "Auto exposure", "Apply auto-exposure sliders",
        "Off = ignore the sliders below and use the game's own eye adaptation (for A/B). At their defaults the "
        "sliders change nothing either way. Live, about 2 s.",
        kTonemapIni, L"AutoExposure", L"Enabled", L, L"1"),
    B("autoexp.Lock", kTone, "Auto exposure", "Lock exposure",
        "Freeze the eye adaptation where it is now: the exposure stops following the scene until unticked. "
        "Live, about 2 s.",
        kTonemapIni, L"AutoExposure", L"Lock", L, L"0"),
    F("autoexp.AdaptSpeed", kTone, "Auto exposure", "Adaptation speed",
        "How fast the eye adapts after the scene gets brighter or darker (the game has one speed for both). "
        "1 = the area's own speed, 2 = twice as fast, 0.5 = half. Mostly visible after widening the range below: "
        "in many areas the game's range is so narrow that the exposure sits at a limit. Live, about 2 s.",
        kTonemapIni, L"AutoExposure", L"AdaptSpeed", L, 0.05f, 10.0f, 0.05f, "x%.2f", L"1.0"),
    F("autoexp.MinEV", kTone, "Auto exposure", "Bright-scene limit (EV)",
        "Stops on the darkest exposure the game may use, reached in bright scenes. -1 = bright scenes may darken "
        "one stop further (less washed out), +1 = one stop less. 0 = the area's own limit. Live, about 2 s.",
        kTonemapIni, L"AutoExposure", L"MinEV", L, -4.0f, 4.0f, 0.1f, "%+.1f EV", L"-2"),
    F("autoexp.MaxEV", kTone, "Auto exposure", "Dark-scene limit (EV)",
        "Stops on the brightest exposure the game may use, reached in dark scenes. +1 = dark scenes may brighten "
        "one stop further, -1 = one stop less (darker dungeons). 0 = the area's own limit. Live, about 2 s.",
        kTonemapIni, L"AutoExposure", L"MaxEV", L, -4.0f, 4.0f, 0.1f, "%+.1f EV", L"2"),

    // ===== Tone & Exposure / Bloom: dsr_tonemap.ini [Bloom] (tonemap.cpp), live every 120 presents
    C("bloom.Mode", kTone, "Bloom", "Bloom style",
        "DSR default = Dark Souls Remastered's own bloom, exactly as the game draws it. PTDE = Prepare to Die "
        "Edition bloom: bright parts of the image as you see it glow, added on top of the tone-mapped picture, wide "
        "and soft, with PTDE's per-area amounts. The sliders below work in both. Live, about 2 s.",
        kTonemapIni, L"Bloom", L"Mode", L, kBloomMode, L"0"),
    F("bloom.Strength", kTone, "Bloom", "Bloom strength",
        "Multiplies the area's bloom amount. 1 = the style's own (DSR default: the game's; PTDE: PTDE's for the "
        "same area). 0 = no bloom. Live, about 2 s.",
        kTonemapIni, L"Bloom", L"Strength", L, 0.0f, 10.0f, 0.05f, "%.2f", L"1.0"),
    F("bloom.NearStrength", kTone, "Bloom", "Near bloom strength",
        "Multiplies the bloom of things close to the camera (the area's near setting), on top of Bloom strength. "
        "Live, about 2 s.",
        kTonemapIni, L"Bloom", L"NearStrength", L, 0.0f, 10.0f, 0.05f, "%.2f", L"1.0"),
    F("bloom.FarStrength", kTone, "Bloom", "Far bloom strength",
        "Multiplies the bloom of distant things (the area's far setting), on top of Bloom strength. Live, about 2 s.",
        kTonemapIni, L"Bloom", L"FarStrength", L, 0.0f, 10.0f, 0.05f, "%.2f", L"1.0"),
    F("bloom.ThresholdBias", kTone, "Bloom", "Bloom threshold",
        "Raises (+) or lowers (-) how bright a pixel must be before it glows. 0 = the area's own threshold. PTDE: "
        "in brightness as you see it (0.1 = a tenth of white). DSR default: in the game's scene brightness, "
        "which is much finer (try steps of 0.01..0.05). Live, about 2 s.",
        kTonemapIni, L"Bloom", L"ThresholdBias", L, -1.0f, 1.0f, 0.01f, "%+.2f", L"0.0"),
    F("bloom.Radius", kTone, "Bloom", "Bloom radius",
        "Glow width. 1 = the style's own (DSR default: the game's blur; PTDE: PTDE's width on screen, wider). "
        "Live, about 2 s.",
        kTonemapIni, L"Bloom", L"Radius", L, 0.1f, 4.0f, 0.05f, "%.2f", L"1.0"),
    F("bloom.RefWidth", kTone, "Bloom", "Bloom reference width",
        "PTDE only: PTDE's internal render width the glow width is matched to (1024 without DSfix). "
        "Live, about 2 s.",
        kTonemapIni, L"Bloom", L"RefWidth", L, 64.0f, 8192.0f, 16.0f, "%.0f", L"1024", true),
    F("bloom.RefHeight", kTone, "Bloom", "Bloom reference height",
        "PTDE only: PTDE's internal render height (720 without DSfix). Live, about 2 s.",
        kTonemapIni, L"Bloom", L"RefHeight", L, 64.0f, 8192.0f, 16.0f, "%.0f", L"720", true),
    F("bloom.EngineMul", kTone, "Bloom", "Engine bloom multiplier",
        "PTDE only: the engine's hidden bloom factor to undo. 0 = read it from the game (0.16). "
        "Live, about 2 s.",
        kTonemapIni, L"Bloom", L"EngineMul", L, 0.0f, 10.0f, 0.01f, "%.2f", L"0", true),

    // ===== Post-processing / Depth of field: dsr_dof.ini [Dof] (dof.cpp), live every 120 presents
    C("dof.Mode", kPost, "Depth of field", "Depth of field style",
        "Vanilla = the game's depth of field. PTDE-matched = the blur as wide on screen as in Prepare to Die "
        "Edition (the game's blur is defined in pixels, so it gets narrower at higher resolutions). Live, about 2 s.",
        kDofIni, L"Dof", L"Mode", L, kDofMode, L"0"),
    F("dof.Radius", kPost, "Depth of field", "Blur width",
        "Multiplies the blur width on top of the style (1 = the style's width). Live, about 2 s.",
        kDofIni, L"Dof", L"Radius", L, 0.25f, 4.0f, 0.05f, "%.2f", L"1.0"),
    F("dof.Strength", kPost, "Depth of field", "Strength",
        "Multiplies the area's blur amount (near and far) after the map's setting is read. 0 = no depth of field, "
        "1 = the map's own. Live, about 2 s.",
        kDofIni, L"Dof", L"Strength", L, 0.0f, 4.0f, 0.05f, "%.2f", L"0.37"),
    F("dof.NearStrength", kPost, "Depth of field", "Near strength",
        "Multiplies the blur of things close to the camera. Live, about 2 s.",
        kDofIni, L"Dof", L"NearStrength", L, 0.0f, 4.0f, 0.05f, "%.2f", L"1.0"),
    F("dof.FarStrength", kPost, "Depth of field", "Far strength",
        "Multiplies the blur of distant things. Live, about 2 s.",
        kDofIni, L"Dof", L"FarStrength", L, 0.0f, 4.0f, 0.05f, "%.2f", L"1.0"),
    F("dof.FocusDistanceScale", kPost, "Depth of field", "Focus distance scale",
        "Multiplies where the sharp zone ends (and where near blur starts): above 1 keeps more of the scene "
        "sharp. Live, about 2 s.",
        kDofIni, L"Dof", L"FocusDistanceScale", L, 0.1f, 10.0f, 0.05f, "%.2f", L"1.0"),
    F("dof.FocusDistanceOffset", kPost, "Depth of field", "Focus distance offset (m)",
        "Moves the start of the distant blur by this many metres (+ = further away). Live, about 2 s.",
        kDofIni, L"Dof", L"FocusDistanceOffset", L, -100.0f, 500.0f, 1.0f, "%+.0f m", L"0.0"),
    F("dof.TransitionScale", kPost, "Depth of field", "Transition length",
        "Multiplies the distance over which the blur fades in (below 1 = sharper cut-off). Live, about 2 s.",
        kDofIni, L"Dof", L"TransitionScale", L, 0.1f, 10.0f, 0.05f, "%.2f", L"1.0"),
    F("dof.MaxBlur", kPost, "Depth of field", "Maximum blur",
        "Caps how blurred any pixel can get (1 = no cap). Live, about 2 s.",
        kDofIni, L"Dof", L"MaxBlur", L, 0.0f, 1.0f, 0.05f, "%.2f", L"1.0"),
    B("dof.Autofocus", kPost, "Depth of field", "Autofocus",
        "Focus on whatever is at the centre of the screen instead of the map's fixed focus distance; the blur "
        "transitions keep the map's lengths. Live, about 2 s.",
        kDofIni, L"Dof", L"Autofocus", L, L"1"),
    F("dof.AutofocusSpeed", kPost, "Depth of field", "Autofocus speed",
        "How fast the focus follows (per second; 0 = instant). Live, about 2 s.",
        kDofIni, L"Dof", L"AutofocusSpeed", L, 0.0f, 30.0f, 0.5f, "%.1f", L"4.0"),
    F("dof.AutofocusRegion", kPost, "Depth of field", "Autofocus area",
        "Size of the centre square that is measured, as a fraction of the screen height. Live, about 2 s.",
        kDofIni, L"Dof", L"AutofocusRegion", L, 0.01f, 0.5f, 0.01f, "%.2f", L"0.1"),
    F("dof.AutofocusMin", kPost, "Depth of field", "Autofocus nearest (m)",
        "Never focus closer than this. Live, about 2 s.",
        kDofIni, L"Dof", L"AutofocusMin", L, 0.3f, 100.0f, 0.1f, "%.1f m", L"1.0"),
    F("dof.AutofocusMax", kPost, "Depth of field", "Autofocus farthest (m)",
        "Never focus further than this (also used when only sky is in the centre). Live, about 2 s.",
        kDofIni, L"Dof", L"AutofocusMax", L, 1.0f, 5000.0f, 10.0f, "%.0f m", L"500"),
    F("dof.AutofocusNearRatio", kPost, "Depth of field", "Autofocus near limit",
        "With autofocus, near blur starts no further than this fraction of the focus distance, so the focused "
        "object never gets near blur. Live, about 2 s.",
        kDofIni, L"Dof", L"AutofocusNearRatio", L, 0.0f, 1.0f, 0.05f, "%.2f", L"0.5", true),
    F("dof.RefWidth", kPost, "Depth of field", "PTDE reference width",
        "PTDE-matched only: PTDE's internal render width the blur width is matched to (1024). Live, about 2 s.",
        kDofIni, L"Dof", L"RefWidth", L, 64.0f, 8192.0f, 16.0f, "%.0f", L"1024", true),
    F("dof.RefHeight", kPost, "Depth of field", "PTDE reference height",
        "PTDE-matched only: PTDE's internal render height (720). Live, about 2 s.",
        kDofIni, L"Dof", L"RefHeight", L, 64.0f, 8192.0f, 16.0f, "%.0f", L"720", true),
    B("dof.Recon", kDev, "Depth of field", "DoF log",
        "Write the depth-of-field passes, sizes and constants to dsrfix.log every LogSeconds. Live, about 2 s.",
        kDofIni, L"Dof", L"Recon", L, L"0", true),

    // ===== Performance
    B("rct.Replay", kPerf, "GI voxelization", "Voxelize by caster replay",
        "Build GI voxels by replaying the sun shadow casters (main voxel source, costly in dense areas). "
        "Live every 120 frames while GI runs.",
        kTraceIni, L"RCTrace", L"Replay", L, L"1"),
    I("rct.ReplaySpread", kPerf, "GI voxelization", "Replay spread (frames)",
        "Spread the cascades' replay over this many frames. Live every 120 frames while GI runs.",
        kTraceIni, L"RCTrace", L"ReplaySpread", L, 1.0f, 8.0f, 1.0f, L"1", true),
    I("rct.ReplayStride", kPerf, "GI voxelization", "Replay stride",
        "Replay 1 of every N caster draws per frame. Live every 120 frames while GI runs.",
        kTraceIni, L"RCTrace", L"ReplayStride", L, 1.0f, 256.0f, 1.0f, L"32", true),
    I("rct.ReplayMaxPerFrame", kPerf, "GI voxelization", "Replay budget (draws/frame)",
        "Upper bound for replayed caster draws per frame: in heavy views the stride grows instead (each caster is "
        "still replayed, just less often). 0 = no bound. Live every 120 frames while GI runs.",
        kTraceIni, L"RCTrace", L"ReplayMaxPerFrame", L, 0.0f, 4096.0f, 16.0f, L"0", true),
    I("rct.CascadeMask", kPerf, "GI voxelization", "Replay cascades (bits)",
        "Sun cascades replayed into the voxels (bit per cascade, 15 = all). Live every 120 frames while GI runs.",
        kTraceIni, L"RCTrace", L"CascadeMask", L, 0.0f, 15.0f, 1.0f, L"15", true),
    I("rct.UpdateFrames", kPerf, "GI voxelization", "Voxel update period",
        "Frames over which the voxel grid's lighting is refreshed.",
        kTraceIni, L"RCTrace", L"UpdateFrames", R, 1.0f, 1024.0f, 1.0f, L"32", true),
    I("rct.VoxelSteps", kPerf, "GI tracing", "Voxel ray steps",
        "Step budget of off-screen GI rays.",
        kTraceIni, L"RCTrace", L"VoxelSteps", R, 8.0f, 1024.0f, 8.0f, L"96", true),
    I("rct.ShadowSteps", kPerf, "GI tracing", "Light visibility steps",
        "Step budget of light-visibility rays at off-screen hits.",
        kTraceIni, L"RCTrace", L"ShadowSteps", R, 4.0f, 512.0f, 4.0f, L"48", true),
    I("rct.MaxLightsPerHit", kPerf, "GI tracing", "Lights per hit",
        "Point lights tested per off-screen hit.",
        kTraceIni, L"RCTrace", L"MaxLightsPerHit", R, 0.0f, 64.0f, 1.0f, L"4", true),
    B("pshadow.CompactGs", kPerf, "Point-light / two-sided replay", "Compact cube replay",
        "Geometry-shader instances only for lights in use. Live every 120 frames while the point-light shadow "
        "system is enabled.",
        kPshadowIni, L"PointShadow", L"CompactGs", L, L"1", true),
    I("pshadow.SunTwoSidedFused", kPerf, "Point-light / two-sided replay", "Two-sided in one draw",
        "0 = two-sided sun casters are drawn twice (game draw + back-face replay). 1 = once, front and back faces "
        "together. 2 = once, and the helper shader stays bound from one caster to the next (fastest). Same shadows "
        "in all three. Live every 120 frames while the point-light shadow system is enabled.",
        kPshadowIni, L"PointShadow", L"SunTwoSidedFused", L, 0.0f, 2.0f, 1.0f, L"0", true),
    B("pshadow.CopyActiveOnly", kPerf, "Point-light / two-sided replay", "Copy used cubes only",
        "Per-frame copy of used cubes only. Live every 120 frames while the point-light shadow system is enabled.",
        kPshadowIni, L"PointShadow", L"CopyActiveOnly", L, L"1", true),
    I("pshadow.StaticRefresh", kPerf, "Point-light / two-sided replay", "Static cache refresh",
        "Frames between static-geometry refreshes of a light's cube (each is a one-frame spike).",
        kPshadowIni, L"PointShadow", L"StaticRefresh", R, 60.0f, 7200.0f, 60.0f, L"1800", true),

    // ===== Hotkeys (read-only). Hard-coded keys: file/section/key nullptr.
    H("hotkey.jitter", "Anti-aliasing", "Toggle jitter", "Subpixel jitter on/off.",
        nullptr, nullptr, nullptr, L"F10"),
    H("hotkey.split", "Anti-aliasing", "Toggle command-list split", "Developer: the command-list split at the TAA draw.",
        nullptr, nullptr, nullptr, L"F7"),
    H("hotkey.mvec", "Anti-aliasing", "Toggle full motion vectors", "Developer: full motion vectors (SSSR denoiser).",
        nullptr, nullptr, nullptr, L"F8"),
    H("hotkey.boundary", "Anti-aliasing", "Cycle jitter boundary", "Developer: when the jitter advances.",
        nullptr, nullptr, nullptr, L"F6"),
    H("hotkey.sssr", "Reflections", "Toggle SSSR", "SSSR fully on / off (vanilla probe reflections).",
        kSssrIni, L"SSSR", L"ActiveKey", L"F1"),
    H("hotkey.sssrDebug", "Reflections", "Cycle SSSR debug view", "Developer.",
        kSssrIni, L"SSSR", L"DebugKey", L"F2"),
    H("hotkey.sssrVariant", "Reflections", "Cycle SSSR trace variant", "Developer.",
        kSssrIni, L"SSSR", L"VariantKey", L"F11"),
    H("hotkey.clipLower", "Reflections", "Lower water cut plane", "Ctrl + Numpad minus (current water area).",
        kReflectIni, L"Reflect", L"KeyLower", L"Ctrl+Numpad -"),
    H("hotkey.clipRaise", "Reflections", "Raise water cut plane", "Ctrl + Numpad plus (current water area).",
        kReflectIni, L"Reflect", L"KeyRaise", L"Ctrl+Numpad +"),
    H("hotkey.clipReset", "Reflections", "Reset water cut plane", "Ctrl + Numpad star (current water area).",
        kReflectIni, L"Reflect", L"KeyReset", L"Ctrl+Numpad *"),
    H("hotkey.reflectCapture", "Reflections", "Reflection capture", "Developer: only with [Reflect] Recon=1.",
        kReflectIni, L"Reflect", L"CaptureKey", L"Shift+F12"),
    H("hotkey.rcActive", "Global Illumination", "Toggle GI", "Radiance Cascades on/off. Unbound by default (Home opens this menu).",
        kRcIni, L"RC", L"ActiveKey", L"None"),
    H("hotkey.rcDebug", "Global Illumination", "Cycle GI probe debug view", "Developer.",
        kRcIni, L"RC", L"DebugKey", L"Insert"),
    H("hotkey.rcmReload", "Global Illumination", "Reload GI balance",
        "Re-reads GI strength, bounce strength and occlusion strength from dsr_rc.ini.",
        kRcIni, L"RCMerge", L"ReloadKey", L"End"),
    H("hotkey.rcmDebug", "Global Illumination", "Cycle GI merge debug view", "Developer.",
        kRcIni, L"RCMerge", L"DebugKey", L"Page Down"),
    H("hotkey.rctDebug", "Global Illumination", "Cycle GI tracer debug view", "Developer.",
        kTraceIni, L"RCTrace", L"DebugKey", L"Page Up"),
    H("hotkey.pshadow", "Shadows", "Toggle point-light shadows", "Only with the point-light shadow system on.",
        nullptr, nullptr, nullptr, L"F4"),
    H("hotkey.twoSided", "Shadows", "Toggle two-sided sun casters", "Only with the point-light shadow system on.",
        nullptr, nullptr, nullptr, L"Shift+F4"),
    H("hotkey.pshadowDebug", "Shadows", "Debug-clear light cubes", "Developer: every shadowed light goes dark.",
        nullptr, nullptr, nullptr, L"F3"),
    H("hotkey.volDebug", "Atmosphere", "Cycle fog debug view", "Developer.",
        kVolIni, L"Vol", L"DebugKey", L"Delete"),
    H("hotkey.lightsCapture", "Developer", "Light buffer capture", "Developer: only with [Lights] Recon=1.",
        nullptr, nullptr, nullptr, L"F5"),
    H("hotkey.foliageNext", "Developer", "Foliage mode: next piece",
        "Developer: selects the next wind-shaded piece (nearest first) while the Foliage mode window is shown.",
        kFoliageIni, L"Foliage", L"NextKey", L"]"),
    H("hotkey.foliagePrev", "Developer", "Foliage mode: previous piece",
        "Developer: selects the previous wind-shaded piece while the Foliage mode window is shown.",
        kFoliageIni, L"Foliage", L"PrevKey", L"["),

    // ===== Developer (all advanced)
    // Render pipeline (dsrfix.ini [Core])
    B("core.Effects", kDev, "Pipeline", "Run the mod's effects",
        "1 = GI, AO, reflections and fog run before the TAA (normal). 0 = they all switch off (for comparisons).",
        kCoreIni, L"Core", L"Effects", R, L"1", true),
    B("core.SplitCommandList", kDev, "Pipeline", "Split command list",
        "Split the post-process command list at the TAA draw so the effects and the new TAA run in "
        "the right place. Leave on. F7 toggles.",
        kCoreIni, L"Core", L"SplitCommandList", R, L"1", true),
    B("core.FullMotionVectors", kDev, "Pipeline", "Full motion vectors",
        "Object motion + depth reprojection for the SSSR denoiser, built only on frames it uses them. "
        "0 = the game's raw object-only buffer. F8 toggles.",
        kCoreIni, L"Core", L"FullMotionVectors", R, L"1", true),
    C("core.MaxFeatureLevel", kDev, "Pipeline", "Max D3D11 feature level",
        "Highest feature level requested for the game's device (falls back if creation fails).",
        kCoreIni, L"Core", L"MaxFeatureLevel", R, kFeatureLevel, L"3", true),
    // Foliage mode (the window itself opens from the button at the top of this category)
    B("foliage.Enabled", kDev, "Foliage", "Per-piece wind tuning",
        "Applies the wind settings saved in Foliage mode (dsr_foliage.ini). Needs the patched wind shaders.",
        kFoliageIni, L"Foliage", L"Enabled", L, L"1", true),
    B("foliage.Recon", kDev, "Foliage", "Foliage log",
        "Logs every new wind-shaded piece once to dsrfix.log (vertex buffer, input layout, vanilla wind values).",
        kFoliageIni, L"Foliage", L"Recon", L, L"0", true),
    // RC diagnostics
    B("rc.Diagnostics", kDev, "GI", "GI diagnostics",
        "GPU timers and periodic [rc] / [rcmerge] / [rctrace] log lines (costs performance).",
        kRcIni, L"RC", L"Diagnostics", R, L"0", true),
    I("rc.DebugView", kDev, "GI", "Probe debug view",
        "0 off, 1-4 = cascade 0-3 probe ids, 5 = c0 LOD level. Insert cycles.",
        kRcIni, L"RC", L"DebugView", R, 0.0f, 5.0f, 1.0f, L"0", true),
    I("rc.LogInterval", kDev, "GI", "Probe log interval",
        "Frames between [rc] stats lines (with diagnostics on).",
        kRcIni, L"RC", L"LogInterval", R, 1.0f, 3600.0f, 60.0f, L"240", true),
    I("rcm.DebugView", kDev, "GI", "Merge debug view",
        "0 off .. 10 (8 = composite off A/B, 9 = term shares, 10 = flicker causes). Page Down cycles.",
        kRcIni, L"RCMerge", L"DebugView", R, 0.0f, 10.0f, 1.0f, L"0", true),
    F("rcm.DebugScale", kDev, "GI", "Merge debug scale",
        "Display scale of the merge debug views.",
        kRcIni, L"RCMerge", L"DebugScale", R, 0.0f, 16.0f, 0.1f, "%.1f", L"1", true),
    B("rcm.Stats", kDev, "GI", "Merge stats",
        "[rcmerge] stats lines (needs GI diagnostics).",
        kRcIni, L"RCMerge", L"Stats", R, L"1", true),
    B("rcm.Analysis", kDev, "GI", "Flicker analysis",
        "Per-frame flicker-cause classifier and log lines (needs GI diagnostics).",
        kRcIni, L"RCMerge", L"Analysis", R, L"0", true),
    I("rcm.LogInterval", kDev, "GI", "Merge log interval",
        "Frames between [rcmerge] lines.",
        kRcIni, L"RCMerge", L"LogInterval", R, 1.0f, 3600.0f, 60.0f, L"240", true),
    I("rct.Debug", kDev, "GI", "Tracer debug view",
        "0 off, 1-7 tracer views (voxels, occupancy, trace kind, radiance, light / sun visibility). Page Up cycles.",
        kTraceIni, L"RCTrace", L"Debug", R, 0.0f, 7.0f, 1.0f, L"0", true),
    I("rct.DebugLevel", kDev, "GI", "Tracer debug voxel level",
        "Voxel level shown by the occupancy slice view.",
        kTraceIni, L"RCTrace", L"DebugLevel", R, 0.0f, 3.0f, 1.0f, L"0", true),
    I("rct.TraceStats", kDev, "GI", "Tracer deposit stats",
        "Deposit diagnostics every Nth frame (0 off; needs GI diagnostics).",
        kTraceIni, L"RCTrace", L"TraceStats", R, 0.0f, 1000.0f, 1.0f, L"0", true),
    I("rct.LogInterval", kDev, "GI", "Tracer log interval",
        "Frames between [rctrace] lines.",
        kTraceIni, L"RCTrace", L"LogInterval", R, 1.0f, 3600.0f, 60.0f, L"240", true),
    I("rct.SampleEvery", kDev, "GI", "Tracer sample interval",
        "Frames between lit-constant samples.",
        kTraceIni, L"RCTrace", L"SampleEvery", R, 1.0f, 3600.0f, 1.0f, L"60", true),
    // Shadows / lights diagnostics
    C("pcss.Debug", kDev, "Shadows", "PCSS debug view",
        "Coverage or penumbra-size view of the PCSS shadows. Live, about 2 s.",
        kRcIni, L"Shadows", L"Debug", L, kPcssDebug, L"0", true),
    B("shadow.FarCascadeStats", kDev, "Shadows", "Far-cascade cache statistics",
        "Logs the [suncache] line every 600 frames with the cache off too: caster draws per sun cascade, origin "
        "votes and how far each cascade moves per frame. Live, about 2 s.",
        kShadowIni, L"Shadow", L"FarCascadeStats", L, L"0", true),
    I("shadow.LogLimit", kDev, "Shadows", "Shadow-map log lines",
        "Max log lines per category of the shadow-map scaler.",
        kShadowIni, L"Shadow", L"LogLimit", R, 0.0f, 1000.0f, 1.0f, L"64", true),
    I("pshadow.LogEvery", kDev, "Shadows", "Point-shadow log interval",
        "Frames between [pshadow] status lines.",
        kPshadowIni, L"PointShadow", L"LogEvery", R, 0.0f, 36000.0f, 60.0f, L"600", true),
    B("lights.Recon", kDev, "Lights recon", "Light buffer recon",
        "Read-only point-light / shadow-pass recon; F5 captures the light buffers to dsr_lights_dump.csv.",
        kLightsIni, L"Lights", L"Recon", R, L"0", true),
    I("lights.BurstFrames", kDev, "Lights recon", "Capture frames",
        "Frames captured per F5 press.",
        kLightsIni, L"Lights", L"BurstFrames", R, 1.0f, 600.0f, 1.0f, L"60", true),
    I("lights.SummaryEvery", kDev, "Lights recon", "Summary interval",
        "Frames between pass summaries in dsrfix.log (0 = off).",
        kLightsIni, L"Lights", L"SummaryEvery", R, 0.0f, 36000.0f, 60.0f, L"600", true),
    I("lights.LogLimit", kDev, "Lights recon", "Buffer log lines",
        "Max buffer-creation log lines.",
        kLightsIni, L"Lights", L"LogLimit", R, 0.0f, 1000.0f, 1.0f, L"48", true),
    // SSSR diagnostics
    I("sssr.Debug", kDev, "Reflections", "SSSR debug view",
        "0 off .. 13 (normals, roughness, coverage, raw trace, hit distance, composite weight, ...). F2 cycles.",
        kSssrIni, L"SSSR", L"Debug", R, 0.0f, 13.0f, 1.0f, L"0", true),
    C("sssr.Overlay", kDev, "Reflections", "Status overlay",
        "Top-right SSSR / GI status text.",
        kSssrIni, L"SSSR", L"Overlay", R, kSssrOverlay, L"1", true),
    I("sssr.LogLimit", kDev, "Reflections", "SSSR log lines",
        "Max recon log lines.",
        kSssrIni, L"SSSR", L"LogLimit", R, 0.0f, 1000.0f, 1.0f, L"48", true),
    B("reflect.Recon", kDev, "Reflections", "Reflection recon",
        "Read-only [reflect] capture reports in dsrfix.log. Shift+F12 captures now.",
        kReflectIni, L"Reflect", L"Recon", R, L"0", true),
    I("reflect.CaptureFrames", kDev, "Reflections", "Recon capture frames",
        "Presents per capture.",
        kReflectIni, L"Reflect", L"CaptureFrames", R, 1.0f, 30.0f, 1.0f, L"2", true),
    I("reflect.FirstCapture", kDev, "Reflections", "Recon first capture",
        "Frame of the first automatic capture.",
        kReflectIni, L"Reflect", L"FirstCapture", R, 0.0f, 36000.0f, 60.0f, L"600", true),
    I("reflect.Every", kDev, "Reflections", "Recon capture interval",
        "Frames between automatic captures (0 = only the first and the hotkey).",
        kReflectIni, L"Reflect", L"Every", R, 0.0f, 36000.0f, 60.0f, L"3600", true),
    // Fog diagnostics
    B("vol.Diagnostics", kDev, "Fog", "Fog diagnostics",
        "GPU timers and per-frame match stats every 600 frames. Live, about 1 s.",
        kVolIni, L"Vol", L"Diagnostics", L, L"0", true),
    I("vol.Debug", kDev, "Fog", "Fog debug view",
        "0 off, 1-3 shadow gates, 4 fog only, 5 transmittance, 6 sun visibility. Delete cycles. Live, about 1 s.",
        kVolIni, L"Vol", L"Debug", L, 0.0f, 6.0f, 1.0f, L"0", true),
    I("vol.BurstFrames", kDev, "Fog", "Probe burst frames",
        "Frames of full per-draw inspection per burst. Live, about 1 s.",
        kVolIni, L"Vol", L"BurstFrames", L, 1.0f, 64.0f, 1.0f, L"6", true),
    I("vol.PeriodFrames", kDev, "Fog", "Probe burst period",
        "A burst every N frames (0 = only on scene change / hotkey). Live, about 1 s.",
        kVolIni, L"Vol", L"PeriodFrames", L, 0.0f, 36000.0f, 60.0f, L"1800", true),
    F("vol.JumpMeters", kDev, "Fog", "Scene-change jump",
        "Camera jump in metres that counts as a scene change (probe and fog history reset). Live, about 1 s.",
        kVolIni, L"Vol", L"JumpMeters", L, 1.0f, 1000.0f, 1.0f, "%.0f m", L"40", true),
    I("vol.LoadGapFrames", kDev, "Fog", "Loading-screen gap",
        "Frames without lit draws that count as a loading screen. Live, about 1 s.",
        kVolIni, L"Vol", L"LoadGapFrames", L, 2.0f, 1000.0f, 1.0f, L"20", true),
    // Tonemap recon
    B("tonemap.Recon", kDev, "Tonemap", "Tonemap recon",
        "Log [tonemap] lines (luminance, adaptation, exposure). Live, about 2 s.",
        kTonemapIni, L"Tonemap", L"Recon", L, L"0", true),
    F("tonemap.LogSeconds", kDev, "Tonemap", "Tonemap log interval",
        "Seconds between [tonemap] lines. Live, about 2 s.",
        kTonemapIni, L"Tonemap", L"LogSeconds", L, 0.1f, 60.0f, 0.1f, "%.1f s", L"1.0", true),
    // ===== Effects: dsr_bonfire.ini [Bonfire], read once at startup (bonfire.cpp)
    B("bonfire.PTDEBonfire", kEffects, "Bonfire", "PTDE bonfire fire",
        "1 = the original Prepare to Die Edition bonfire flames, embers, kindling, resting and warp effects and "
        "their firelight; 0 = Remastered's own. Needs sfx\\FRPG_SfxBnd_CommonEffects_ptdebonfire.ffxbnd.dcx. "
        "Restart the game to apply.",
        kBonfireIni, L"Bonfire", L"PTDEBonfire", R, L"1"),
    // Profiler: dsr_prof.ini [Prof], live every 120 presents
    B("prof.Enabled", kDev, "Profiler", "GPU profiler",
        "Sample GPU timings and log a [prof] table to dsrfix.log. Live, about 2 s.",
        kProfIni, L"Prof", L"Enabled", L, L"0", true),
    I("prof.Frames", kDev, "Profiler", "Frames per window",
        "Consecutive frames per sample window. Live, about 2 s.",
        kProfIni, L"Prof", L"Frames", L, 4.0f, 240.0f, 1.0f, L"32", true),
    I("prof.Every", kDev, "Profiler", "Window interval",
        "Frames from one window start to the next (at least frames + 8). Live, about 2 s.",
        kProfIni, L"Prof", L"Every", L, 12.0f, 100000.0f, 60.0f, L"600", true),
    I("prof.Top", kDev, "Profiler", "Report rows",
        "Labels in the report. Live, about 2 s.",
        kProfIni, L"Prof", L"Top", L, 5.0f, 200.0f, 1.0f, L"40", true),
    B("prof.Stats", kDev, "Profiler", "Pipeline statistics",
        "0 = timestamps only (no draw / PS / overdraw columns). Live, about 2 s.",
        kProfIni, L"Prof", L"Stats", L, L"1", true),
    B("prof.Cpu", kDev, "Profiler", "CPU timers",
        "[prof] cpu lines: frame period, time blocked in Present, draw-hook time, sun pass recording time per "
        "cascade. Live, about 2 s.",
        kProfIni, L"Prof", L"Cpu", L, L"1", true),
    I("prof.ReplayScopes", kDev, "Profiler", "Replay segments (bits)",
        "Own profiler rows for per-draw replays: 1 = GI voxel replays, 2 = sun back-face replays, 3 = both. Adds "
        "two GPU queries per replay, so only while measuring. Live, about 2 s.",
        kProfIni, L"Prof", L"ReplayScopes", L, 0.0f, 3.0f, 1.0f, L"0", true),
};

// ---------------------------------------------------------------------------------------------------- presets
template <int N>
constexpr PresetOption O(const char* label, const PresetValue (&values)[N])
{
    return PresetOption{ label, values, N };
}

template <int N>
constexpr Preset P(const char* id, const char* cat, const char* label, const char* tip, const PresetOption (&options)[N])
{
    return Preset{ id, cat, label, tip, options, N };
}

// AA
constexpr PresetValue kAaNewTaa[] = { { "taa.Mode", L"1" } };
constexpr PresetValue kAaVanillaTaa[] = { { "taa.Mode", L"0" } };
constexpr PresetOption kAaOptions[] = { O("New TAA", kAaNewTaa), O("Vanilla TAA", kAaVanillaTaa) };

// GI
constexpr PresetValue kGiVanilla[] = { { "rc.Enabled", L"0" } };
constexpr PresetValue kGiRc[] = { { "rc.Enabled", L"1" }, { "rc.Active", L"1" }, { "rcm.Enabled", L"1" },
    { "rct.Enabled", L"1" } };
constexpr PresetOption kGiOptions[] = { O("Vanilla", kGiVanilla), O("Radiance Cascades", kGiRc) };

// AO
constexpr PresetValue kAoVanilla[] = { { "ao.Enabled", L"0" } };
constexpr PresetValue kAoGtao[] = { { "ao.Enabled", L"1" }, { "ao.Power", L"1" } };
constexpr PresetValue kAoGtaoStrong[] = { { "ao.Enabled", L"1" }, { "ao.Power", L"2" } };
constexpr PresetValue kAoCortao[] = { { "ao.Enabled", L"2" }, { "ao.Power", L"1" } };
constexpr PresetValue kAoCortaoStrong[] = { { "ao.Enabled", L"2" }, { "ao.Power", L"2" } };
constexpr PresetValue kAoLvf[] = { { "ao.Enabled", L"3" }, { "ao.Power", L"1" } };
constexpr PresetValue kAoLvfStrong[] = { { "ao.Enabled", L"3" }, { "ao.Power", L"2" } };
constexpr PresetOption kAoOptions[] = { O("Vanilla (game SSAO)", kAoVanilla), O("GTAO", kAoGtao),
    O("GTAO (strong)", kAoGtaoStrong), O("CORTAO", kAoCortao), O("CORTAO (strong)", kAoCortaoStrong),
    O("LVF-AO", kAoLvf), O("LVF-AO (strong)", kAoLvfStrong) };

// Sun shadows
constexpr PresetValue kShVanilla[] = { { "pcss.PCSS", L"0" } };
constexpr PresetValue kShPcss[] = { { "pcss.PCSS", L"1" } };
constexpr PresetOption kShOptions[] = { O("Vanilla", kShVanilla), O("PCSS soft", kShPcss) };

// Two-sided sun casters
constexpr PresetValue kTwoOff[] = { { "pshadow.SunTwoSided", L"0" } };
constexpr PresetValue kTwoNear[] = { { "pshadow.Enabled", L"1" }, { "pshadow.SunTwoSided", L"1" },
    { "pshadow.SunTwoSidedCascades", L"3" } };
constexpr PresetValue kTwoAll[] = { { "pshadow.Enabled", L"1" }, { "pshadow.SunTwoSided", L"1" },
    { "pshadow.SunTwoSidedCascades", L"15" } };
constexpr PresetOption kTwoOptions[] = { O("Off (vanilla)", kTwoOff), O("Near cascades", kTwoNear),
    O("All cascades", kTwoAll) };

// Point-light shadows
constexpr PresetValue kPlOff[] = { { "pshadow.MaxDistance", L"0" }, { "rct.LitShadows", L"0" } };
constexpr PresetValue kPlCube[] = { { "pshadow.Enabled", L"1" }, { "pshadow.MaxDistance", L"30" },
    { "rct.LitShadows", L"0" } };
constexpr PresetOption kPlOptions[] = { O("Off", kPlOff), O("Cube shadows (30 m)", kPlCube) };

// Screen-space reflections
constexpr PresetValue kReflVanilla[] = { { "sssr.Active", L"0" } };
constexpr PresetValue kReflSssr[] = { { "sssr.Enabled", L"1" }, { "sssr.Active", L"1" } };
constexpr PresetOption kReflOptions[] = { O("Vanilla (probes)", kReflVanilla), O("SSSR", kReflSssr) };

// Water reflections
constexpr PresetValue kWaterVanilla[] = { { "reflect.Scale", L"1" }, { "reflect.ClipOffset", L"0" } };
constexpr PresetValue kWaterHalf[] = { { "reflect.Scale", L"2" }, { "reflect.ClipOffset", L"1" } };
constexpr PresetValue kWaterFull[] = { { "reflect.Scale", L"4" }, { "reflect.ClipOffset", L"1" } };
constexpr PresetOption kWaterOptions[] = { O("Vanilla", kWaterVanilla), O("Fixed, half resolution", kWaterHalf),
    O("Fixed, full resolution", kWaterFull) };

// Fog
constexpr PresetValue kFogOff[] = { { "vol.Fog", L"0" } };
constexpr PresetValue kFogOn[] = { { "vol.Fog", L"1" } };
constexpr PresetOption kFogOptions[] = { O("Off", kFogOff), O("On", kFogOn) };

// Fog resolution
constexpr PresetValue kFogResDefault[] = { { "vol.GridX", L"160" }, { "vol.GridY", L"90" }, { "vol.GridZ", L"64" } };
constexpr PresetValue kFogResHigh[] = { { "vol.GridX", L"320" }, { "vol.GridY", L"180" }, { "vol.GridZ", L"96" } };
constexpr PresetOption kFogResOptions[] = { O("Standard (160x90x64)", kFogResDefault),
    O("High (320x180x96, default)", kFogResHigh) };

// Tone curve
constexpr PresetValue kCurveVanilla[] = { { "tonemap.Curve", L"0" } };
constexpr PresetValue kCurveGt7[] = { { "tonemap.Curve", L"1" } };
constexpr PresetValue kCurvePtde[] = { { "tonemap.Curve", L"2" } };
constexpr PresetOption kCurveOptions[] = { O("Vanilla", kCurveVanilla), O("GT7", kCurveGt7), O("PTDE", kCurvePtde) };

// Auto exposure: back to the game's own adaptation ("Custom" once a slider moves)
constexpr PresetValue kAeGame[] = { { "autoexp.Enabled", L"1" }, { "autoexp.Lock", L"0" },
    { "autoexp.AdaptSpeed", L"1" }, { "autoexp.MinEV", L"0" }, { "autoexp.MaxEV", L"0" } };
constexpr PresetValue kAeWide[] = { { "autoexp.Enabled", L"1" }, { "autoexp.Lock", L"0" },
    { "autoexp.AdaptSpeed", L"1" }, { "autoexp.MinEV", L"-2" }, { "autoexp.MaxEV", L"2" } };
constexpr PresetOption kAeOptions[] = { O("Game default", kAeGame), O("Wide range (-2 / +2 EV)", kAeWide) };

// Bloom: picking an option also resets the bloom sliders to the style's own look ("Custom" once a slider moves)
constexpr PresetValue kBloomDsr[] = { { "bloom.Mode", L"0" }, { "bloom.Strength", L"1" },
    { "bloom.NearStrength", L"1" }, { "bloom.FarStrength", L"1" }, { "bloom.ThresholdBias", L"0" },
    { "bloom.Radius", L"1" } };
constexpr PresetValue kBloomPtde[] = { { "bloom.Mode", L"1" }, { "bloom.Strength", L"1" },
    { "bloom.NearStrength", L"1" }, { "bloom.FarStrength", L"1" }, { "bloom.ThresholdBias", L"0" },
    { "bloom.Radius", L"1" } };
constexpr PresetOption kBloomOptions[] = { O("DSR default", kBloomDsr), O("PTDE", kBloomPtde) };

constexpr Preset kPresets[] = {
    P("preset.aa", kAA, "Anti-aliasing",
        "New TAA (the mod's resolve with jitter) or the game's vanilla TAA: live.",
        kAaOptions),
    P("preset.gi", kGI, "Global illumination",
        "Vanilla ambient lighting or Radiance Cascades bounce lighting. Restart to apply; Home toggles GI "
        "meanwhile when it is enabled.",
        kGiOptions),
    P("preset.ao", kAO, "Ambient occlusion",
        "The game's SSAO or the mod's full-resolution AO (normal or strong). Live, about 2 s.", kAoOptions),
    P("preset.shadows", kShadows, "Sun shadows", "The game's hard PCF shadows or contact-hardening PCSS. Live.",
        kShOptions),
    P("preset.twoSided", kShadows, "Two-sided sun casters",
        "Back faces also cast sun shadows (stops light leaking through thin walls). Turning it on enables the "
        "point-light shadow system; set Lights > point-light shadows to Off to keep cube shadows off. Restart.",
        kTwoOptions),
    P("preset.pointShadows", kLights, "Point-light shadows",
        "Cube shadows for up to 4 nearby point lights (bonfires, torches). Off keeps the system for two-sided "
        "casters. Restart to apply.",
        kPlOptions),
    P("preset.reflections", kReflections, "Screen-space reflections",
        "The game's probe reflections or SSSR. Restart to apply; F1 switches meanwhile.", kReflOptions),
    P("preset.water", kReflections, "Water reflections",
        "Vanilla quarter-resolution water reflections, or the clip-plane fix at half or full resolution. Live.",
        kWaterOptions),
    P("preset.fog", kFog, "Volumetric fog", "Volumetric fog and light shafts. Live, about 1 s.", kFogOptions),
    P("preset.fogQuality", kFog, "Fog resolution", "Froxel grid of the fog volume (High is sharper, slower). Live.",
        kFogResOptions),
    P("preset.toneCurve", kTone, "Tone curve", "The game's tone curve, Gran Turismo 7's, or PTDE's hard clip. Live, about 2 s.",
        kCurveOptions),
    P("preset.autoExposure", kTone, "Auto exposure (reset)",
        "Game default = the game's own eye adaptation, every auto-exposure slider back at its default. Wide range = "
        "the game's adaptation allowed two stops further each way (dark areas brighter, bright areas darker). "
        "Shows 'Custom' while a slider is moved. Live, about 2 s.",
        kAeOptions),
    P("preset.bloom", kTone, "Bloom (reset)",
        "DSR default or PTDE bloom with every bloom slider back at 1 (threshold 0): pick one to reset after "
        "experimenting. Shows 'Custom' while a slider is moved. Live, about 2 s.",
        kBloomOptions),
};
} // namespace

const Setting* Settings(int* count)
{
    if (count)
        *count = static_cast<int>(std::size(kSettings));
    return kSettings;
}

const Preset* Presets(int* count)
{
    if (count)
        *count = static_cast<int>(std::size(kPresets));
    return kPresets;
}

const char* const* CategoryOrder(int* count)
{
    if (count)
        *count = static_cast<int>(std::size(kCategories));
    return kCategories;
}
} // namespace menu
