# In-game menu: settings catalog

Lane 1 of the in-game menu. The menu is an ini editor: `src/menu/menu_catalog.cpp` lists every user-facing ini key
of `dsrfix.dll` as `menu::Setting` rows, using the contract in `include/menu_schema.h`. It also defines the quality
dropdowns (`menu::Preset`) and the category order. This document covers:

- every key the DLL reads, audited from the code at `ingame-menu` (cut from `vol-chroma-cap` bb1eda0);
- what is in the menu, and what was left out and why;
- the inconsistencies the audit found.

Totals: 230 rows. That is 208 settings (105 live, 103 restart, 150 advanced) plus 22 hotkey rows, together with 11 presets
(45 preset values) and 11 categories.

## Conventions for the overlay

- **Default.** `defaultValue` is the DLL's built-in default, used when the key or the whole file is absent. This
  is not always the user's value. Example: `[PointShadow] Enabled` defaults to 0, but the user's ini sets 1.
- **Ranges.** `min`/`max` are the code's clamp where the code has one. Where the code has no clamp, the range is
  editorial (marked `*` below). Every value in the user's current inis was checked to lie inside the catalog ranges
  and choices: a scratch validator read the live inis read-only.
- **Live / Restart.** These match the code exactly. The contract has no `note` field, so the re-read speed is
  written in each tooltip ("Live, about 2 s").
  - "120 frames / presents" is about 2 s at 60 fps and 4 s at 30 fps.
  - `dsr_vol.ini` is different: it is re-read only when its mtime changes, checked every 60 presents.
- **End-key keys.** `[RCMerge] Blend`, `OcclusionStrength` and `BounceGain` are tagged Live, but the module re-reads
  them only when the user presses End (the `ReloadKey`). Their tooltips say so. A menu write is invisible until End
  is pressed. Fixing that needs a change in `rc_merge.cpp`, either a periodic re-read or an exported reload call,
  which neither lane owns.
- **Hotkey rows** (`Type::Hotkey`):
  - `defaultValue` is the display name of the default key (`"F10"`, `"Shift+F4"`).
  - `file`/`section`/`key` are `nullptr` for keys hard-coded in the DLL. Skip ini I/O for those rows.
  - When `file`/`section`/`key` are set, that ini key holds a **decimal virtual-key code** that overrides the
    default (for example `ActiveKey=112` = F1). Convert it to a name for display.
- **Step.** `step` is the slider / drag increment, not a snap grid. Several defaults are not on `min + k*step`
  (LogInterval 240 with min 1 and step 60, `prof.Every` 600, `vol.FarFadeNoSun` 40), so the overlay must not round
  values to that grid.
- **Preset values** are Bool, Int or Choice texts, plus two whole-number floats (`pshadow.MaxDistance` 0 / 30).
  Compare them **numerically** against the ini (`"30"` vs `"30.0"`). Choice values compare case-insensitively.
- **Unmatched Choice values.** A Choice whose ini value matches no item should show the raw value, not an empty
  dropdown. This happens with `SunTwoSidedCascades=5`, `SunColor=1,0.9,0.8` or `VoxelSize=0.3`.
- **Text only.** All strings are ASCII.

## Notes lane 2 must know

1. **Insert is NOT free.** It is the default `[RC] DebugKey`, which cycles the GI probe debug view (`rc.cpp`). See
   "Menu hotkey" below.
2. **Hotkeys flip runtime state without writing the ini.** These are F10 (jitter), F6/F7/F8, ActiveKey (GI, unbound by default),
   F1 (SSSR), F11 (SSSR variant), F4 (point shadows), Shift+F4 (two-sided casters) and the debug-view keys. After a
   hotkey press the ini, and so the menu, no longer reflects the game. For Restart keys the ini is the value at the
   next start, which is what the menu should show. Label those rows "at startup".
3. **Writing `dsr_vol.ini` is not free.** Every reload does three things:
   - resets the fog history, so the fog snaps for a frame;
   - starts a 6-frame per-draw inspection burst;
   - resets the fog debug view to the ini's `Debug`.

   Write on slider release or edit end, not on every drag tick.
4. **Missing files.** All 11 inis exist in the user's game root today. Only `dsrfix.ini` is auto-created, with
   a template, by the DLL (from the old `dsr_dlaa.ini [DLAA]` values when that file exists).
   - `WritePrivateProfileStringW` creates a missing file or section, so writes just work.
   - A missing file means code defaults, which are sometimes surprising:
     - `[Reflect] Recon=1` with `Every=3600`: recon logging is on.
     - `[Shadow] Scale=1`: vanilla shadow maps.
     - `[RCTrace] DisablePlayerLight=1`: the player light is off.
     - `[PointShadow] Enabled=0`: no two-sided casters.
5. **Mod hotkeys stay active while the menu is open.** All of them poll `GetAsyncKeyState` on their own threads
   whenever the game window has focus. The menu cannot swallow them, so typing in an ImGui text field can trigger
   them. Avoid text fields, or warn the user.
6. **Settings that depend on other modules.** Tag these in the UI or the tooltip.
   - **Two-sided sun casters**, and everything in `dsr_pointshadow.ini`, need `[PointShadow] Enabled=1`. The live
     re-read of `SunTwoSidedCascades`, `SunTwoSidedMaxDistance`, `SunTwoSidedFused`, `CompactGs` and `CopyActiveOnly` only runs while
     that system is ready.
   - **The player-light switch and point-light tagging** only act once the GI tracer has run, because
     `rcv::LoadSettings` is called from the first trace pass. With GI disabled (`[RC] Enabled=0`, `Active=0`, or
     `[Core] Effects=0`), the player light stays vanilla and point-light cube shadows get no
     lights. The exception is `[RCTrace] PlayerLightStrength`: `OnLightWrite` applies it before that check and
     reads it on its own every 2 s, so the brightness slider works with GI off.
   - **`[SSSR] Enabled=0`** also removes the G-buffer that GI reads for normals. The catalog marks it advanced,
     and the reflections preset uses `Active=0` for "Vanilla".
   - **`[Vol] Enabled=0`** is live going off, but turning it back on fully needs a restart (shaders created while
     it was off are not classified). The catalog tags it Restart. The fog preset uses `Fog` instead.

## Menu hotkey

Keys the DLL already polls:

- F1 to F11, plus Shift+F4.
- Shift+F12, only with `[Reflect] Recon=1`. Plain F12 is also Steam's default screenshot key.
- F5, only with `[Lights] Recon=1`.
- Insert, Home (the menu itself), End, Delete, Page Up and Page Down.
- Ctrl+Numpad minus, plus and star.

**Default: Home (`VK_HOME`, 0x24)**, configurable in `dsr_menu.ini`. It was `~`/backtick (`VK_OEM_3`) until 2026-12-02, but that VK code is a different physical key on non-US layouts (UK, DE, FR, ...), so the menu was unreachable there; `Hotkey=192` is migrated to 36 at load. `[RC] ActiveKey` (GI on/off) moved from Home to unbound (0), and RC ignores an ActiveKey equal to the menu key.

- The DLL does not poll it. Whether Dark Souls' default keyboard bindings use it is not verified: check in game,
  and keep the key configurable.
- Alternatives: Scroll Lock (`VK_SCROLL`, missing on many laptops) and Pause (`VK_PAUSE`).
- Avoid every key above, including combinations that contain them. The mod's pollers check only the plain key, so
  Ctrl+F1 still toggles SSSR.
- If Insert must stay, add `DebugKey=0` under `[RC]` to free it. This is not recommended: it silently disables the
  GI probe debug view.

## Categories and presets

Category order: Anti-aliasing & Upscaling, Global Illumination, Ambient Occlusion, Shadows, Reflections,
Atmosphere & Fog, Lights, Tone & Exposure, Effects, Performance, Hotkeys, Developer. Every Developer row is advanced.

| Preset id | Category | Options and the keys each sets | Apply |
|---|---|---|---|
| `preset.aa` | AA | New TAA: `taa.Mode=1`. Vanilla TAA: `taa.Mode=0` | Live |
| `preset.gi` | GI | Vanilla: `rc.Enabled=0` (no RC pack, so `rc_merge.cpp` `OnSceneTargets` binds nothing and the patched shaders run vanilla). Radiance Cascades: `rc.Enabled=1`, `rc.Active=1`, `rcm.Enabled=1`, `rct.Enabled=1` | Restart |
| `preset.ao` | AO | Vanilla (game SSAO): `ao.Enabled=0`. Mod AO: `ao.Enabled=1`, `ao.Power=1`. Mod AO (strong): `ao.Enabled=1`, `ao.Power=2` (the user's current choice) | Live |
| `preset.shadows` | Shadows | Vanilla: `pcss.PCSS=0`. PCSS soft: `pcss.PCSS=1` | Live |
| `preset.twoSided` | Shadows | Off: `pshadow.SunTwoSided=0`. Near cascades: `pshadow.Enabled=1`, `SunTwoSided=1`, `SunTwoSidedCascades=3` (the user's current choice). All: the same with `15` | Restart (cascades live) |
| `preset.pointShadows` | Lights | Off: `pshadow.MaxDistance=0`, `rct.LitShadows=0` (the user's recipe; keeps `Enabled=1` for two-sided casters). Cube shadows: `pshadow.Enabled=1`, `MaxDistance=30`, `rct.LitShadows=0` | Restart |
| `preset.reflections` | Reflections | Vanilla (probes): `sssr.Active=0`. SSSR: `sssr.Enabled=1`, `sssr.Active=1` | Restart (F1 meanwhile) |
| `preset.water` | Reflections | Vanilla: `reflect.Scale=1`, `ClipOffset=0`. Fixed, half resolution: `2` / `1`. Fixed, full resolution: `4` / `1` | Live |
| `preset.fog` | Atmosphere & Fog | Off: `vol.Fog=0`. On: `vol.Fog=1` | Live (about 1 s) |
| `preset.fogQuality` | Atmosphere & Fog | Default: Grid 160x90x64. High: 320x180x96 (the user's current choice) | Live (rebuilds the volume) |
| `preset.toneCurve` | Tone & Exposure | Vanilla: `tonemap.Curve=0`. GT7: `tonemap.Curve=1` | Live |
| `preset.autoExposure` | Tone & Exposure | Game default: `autoexp.Enabled=1`, `Lock=0`, `AdaptSpeed=1`, `MinEV=0`, `MaxEV=0`. Wide range: same with `MinEV=-2`, `MaxEV=2` | Live |

Considered but not made presets:

- **"Voxel-traced point-light shadows" as a third point-light option.** It needs `[PointShadow] Enabled=0`, which
  turns off two-sided sun casters.
- **Shadow-map resolution, water resolution and player light.** These are a single Choice each, so they need no
  preset.

## Key audit

Defaults (the catalog's reset value and the code fallback) are the tuned in-game settings shipped with 1.0 pre-alpha 4
(2026-12-02). Only the profiler keys and the foliage hotkey notation were left as they were.

Legend:

- **Apply**: L = live (with the re-read interval), R = read once at startup, End = re-read on the End key.
- **Range**: the code clamp. `*` = no clamp in the code, so the range shown is the menu's editorial range.
- **Menu**: the setting id (advanced rows marked `adv`), or `out` with the reason.

### dsrfix.ini `[Core]` (core.cpp `LoadConfig`, at startup; created with a template if missing)

On the first start after the rename the template takes its values from the old `dsr_dlaa.ini [DLAA]` (`Effects`
from `EffectsWithoutDlaa`); the old file is left in place and no longer read. `[DLAA] Enabled`, `UpgradeSwapchain`
and `JitterFlipX/Y` were removed with DLAA.

| Key | Type | Range | Default | Apply | Category | Menu |
|---|---|---|---|---|---|---|
| Effects | bool | | 1 | R | Developer, group "Pipeline" | `core.Effects` adv |
| Jitter | bool | | 1 | R (F10 live) | AA, group "TAA" | `core.Jitter` |
| ForceVsync | bool | | 1 | R | AA, group "Display" | `core.ForceVsync` |
| JitterBoundary | choice | 0..2 | 2 | R (F6 live) | AA, group "TAA" | `core.JitterBoundary` adv |
| SplitCommandList | bool | | 1 | R (F7 live) | Developer, group "Pipeline" | `core.SplitCommandList` adv |
| FullMotionVectors | bool | | 1 | R (F8 live; the pass runs only for the SSSR denoiser) | Developer, group "Pipeline" | `core.FullMotionVectors` adv |
| MaxFeatureLevel | choice | 0..3 | 3 | R | Developer, group "Pipeline" | `core.MaxFeatureLevel` adv |

### dsr_taa.ini `[CAS]` (cas.cpp, live: the file's write time is checked every 15 presents; lane taa-cas)

The file may be absent (built-in defaults below); taa.cpp writes a default one at start-up when it is missing. `[TAA]` in
the same file is taa-core's (keys and defaults: docs/taa-contract.md §7). Its menu row `taa.Mode` (TAA mode,
Vanilla/New) defaults to **New** (`Mode=1`).

| Key | Type | Range | Default | Apply | Category | Menu |
|---|---|---|---|---|---|---|
| Sharpness | float | 0..1 (code clamp) | 0.5 | L | AA | `cas.Sharpness` "Sharpening (CAS)", step 0.05 |
| Ramp | choice | 0 / 1 | 0 | L | AA | `cas.Ramp` adv |

Sharpness 0 skips the pass (no copy, no draw). Ramp 0: the value is AMD's CasSetup sharpness (0+ = lobe -1/8, 1 = -1/5).
Ramp 1: lobe = -Sharpness/5 (continuous from off; 1 is still -1/5). See docs/cas-integration.md.

### dsr_rc.ini `[RC]` (rc.cpp `Configure`, at startup)

| Key | Type | Range | Default | Apply | Category | Menu |
|---|---|---|---|---|---|---|
| Enabled | bool | | 1 | R | GI | `rc.Enabled`, preset.gi |
| Active | bool | | 1 | R (ActiveKey live) | GI | `rc.Active` |
| MaxDistance | float m | 1..100000 (menu 10..2000) | 400 | R | GI | `rc.MaxDistance` adv |
| C0CellPixels | float px | 4..256 | 24 | R | GI | `rc.C0CellPixels` adv |
| C0CellPixelsMax | float px | C0CellPixels..512 | 128 | R | GI | `rc.C0CellPixelsMax` adv |
| Lifetime | int | 2..1000 | 32 | R | GI | `rc.Lifetime` adv |
| SeedCharacters | bool | | 1 | R | GI | `rc.SeedCharacters` adv |
| EarlyEvict | bool | | 1 | R | GI | `rc.EarlyEvict` adv |
| Diagnostics | bool | | 0 | R | Developer | `rc.Diagnostics` adv. Also read by rc_merge.cpp and rc_voxel.cpp, the same way |
| DebugView | int | 0..5 | 0 | R (Insert cycles) | Developer | `rc.DebugView` adv |
| LogInterval | int | >= 1 (menu 1..3600) | 240 | R | Developer | `rc.LogInterval` adv |
| DebugKey | VK | | 45 (Insert) | R | Hotkeys | `hotkey.rcDebug` |
| ActiveKey | VK | | 0 (none; Home = menu) | R | Hotkeys | `hotkey.rcActive` |

### dsr_rc.ini `[RCMerge]` (rc_merge.cpp `Configure`, on the first merge pass; balance keys also on End)

| Key | Type | Range | Default | Apply | Category | Menu |
|---|---|---|---|---|---|---|
| Enabled | bool | | 1 | R | GI | `rcm.Enabled` adv |
| Blend | float | 0..1 | 1 | End | GI | `rcm.Blend` |
| OcclusionStrength | float | 0..1 | 0.25 | End | GI | `rcm.OcclusionStrength` |
| BounceGain | float | >= 0 (menu 0..8) | 1 (falls back to CompositeGain) | End | GI | `rcm.BounceGain` |
| CompositeGain | float | >= 0 | 1 | End | | out: older name of BounceGain, read only when BounceGain is absent |
| SkyVisibility | bool | | 1 | R | GI | `rcm.SkyVisibility` adv |
| VisibilityCascades | int | 1..4 | 4 | R | GI | `rcm.VisibilityCascades` adv |
| CompositeCharacters | bool | | 1 | R | GI | `rcm.CompositeCharacters` adv |
| BackgroundFill | bool | | 1 | R | GI | `rcm.BackgroundFill` adv |
| DynamicMotionPx | float px | 0..64 | 0 | R | GI | `rcm.DynamicMotionPx` adv |
| LitShadows | bool | | 1 | R | Lights | `rcm.LitShadows` adv (see inconsistency 1) |
| NeutralDynamic | bool | | 1 | R | | out: correctness fix (review fix D), no user-visible trade-off |
| FillFallback | float | 0..1 | 1 | R | | out: internal history-fill weight |
| CountWeight | bool | | 1 | R | | out: internal merge weighting |
| LodOverlap | float | 0..1 | 1 | R | | out: must equal `[RCTrace] LodOverlap` in the other file, so a single slider would break the pair |
| NormalOffset | float cells | 0..2 | 0.25 | R | | out: internal gather offset |
| CompositeGamma | float | 0.1..10 | 1 | R | | out: colour-space calibration (docs/rc-merge.md) |
| CompositeExposure | float | >= 1e-6 | 1 | R | | out: colour-space calibration |
| CompositeDepthTolerance | float | 0.001..1 | 0.03 | R | | out: internal reprojection test |
| JitterCompensation | bool | | 1 | R | | out: correctness fix (review fix F) |
| ExactEye | bool | | 1 | R | | out: correctness fix |
| UpsampleTolerance | float | 0.001..1 | 0.05 | R | | out: internal |
| DebugView | int | 0..10 | 0 | R (PgDn cycles) | Developer | `rcm.DebugView` adv |
| DebugScale | float | >= 0 (menu 0..16) | 1 | R | Developer | `rcm.DebugScale` adv |
| LogInterval | int | >= 1 | 240 | R | Developer | `rcm.LogInterval` adv |
| Stats | bool | | 1 (forced 0 without `[RC] Diagnostics`) | R | Developer | `rcm.Stats` adv |
| Analysis | bool | | 0 (forced 0 without Diagnostics) | R | Developer | `rcm.Analysis` adv |
| AnalysisJump / AnalysisFloor | float | 0.001..1 / 1e-4..10 | 0.1 / 0.02 | R | | out: classifier thresholds of a developer analysis |
| DebugKey | VK | | 34 (Page Down) | R | Hotkeys | `hotkey.rcmDebug` |
| ReloadKey | VK | > 0 | 35 (End) | R | Hotkeys | `hotkey.rcmReload` |

### dsr_rc.ini `[AO]` (ao.cpp, live: re-read every 120 runs of the game's SSAO prepare pass, i.e. about every 120 frames)

| Key | Type | Range | Default | Apply | Category | Menu |
|---|---|---|---|---|---|---|
| Enabled | bool | | 3 | L 120 f | AO | `ao.Enabled`, preset.ao |
| Power | float | 0.1..8 | 1 | L | AO | `ao.Power`, preset.ao |
| Strength | float | 0..1 | 1 | L | AO | `ao.Strength` |
| Radius | float m | 0.05..20 | 0.94 | L | AO | `ao.Radius` |
| FadeDistance | float m | >= 0 (menu 0..1000) | 200 | L | AO | `ao.FadeDistance` |
| FamilyB | bool | | 1 | L | AO | `ao.FamilyB` |
| PlayerLight | float | 0..1 | 0 | L | AO | `ao.PlayerLight` (branch player-ao 8561992; see note) |
| PlayerLightSpec | float | 0..1 | 0 | L | AO | `ao.PlayerLightSpec` (branch player-ao 8561992; see note) |
| Slices | int | 1..8 | 2 | L | AO | `ao.Slices` adv |
| Steps | int | 1..32 | 4 | L | AO | `ao.Steps` adv |
| MaxRadius | float | 0.01..1 | 0.35 | L | AO | `ao.MaxRadius` adv |
| ThicknessMin | float m | >= 0 (menu 0..2) | 0.15 | L | AO | `ao.ThicknessMin` adv |
| ThicknessScale | float | >= 0 (menu 0..0.5) | 0.03 | L | AO | `ao.ThicknessScale` adv |
| BlurTolerance | float | 0.001..1 | 0.05 | L | AO | `ao.BlurTolerance` adv |
| MipOffset | float | 0..32 | 3.3 | L | AO | `ao.MipOffset` adv |
| NearSplit | bool | | 1 | L | AO | `ao.NearSplit` adv (user: 0, because of pot flashes) |
| NearSteps | int | 1..16 | 3 | L | AO | `ao.NearSteps` adv |

**PlayerLight / PlayerLightSpec.** These two keys come from branch `player-ao` (8561992) and are not yet in this
worktree, so until that merge the DLL ignores them.

- They are read with the other `[AO]` keys, whether or not `[AO] Enabled` is on. With the mod AO off, the game's
  SSAO is used.
- They are applied by `rc_voxel.cpp` `TagPlayerLight`, inside `OnLightWrite`. That function returns until the GI
  tracer has loaded its settings, so the keys only act while GI runs (the same dependency as `DisablePlayerLight`).
- They need a `--player-ao` shader bundle.
- They have no visible effect while the player light is disabled (`DisablePlayerLight=1`).

### dsr_rc.ini `[Shadows]` (pcss.cpp, live: every 120 presents)

| Key | Type | Range | Default | Apply | Category | Menu |
|---|---|---|---|---|---|---|
| PCSS | bool | | 1 | L 120 p | Shadows | `pcss.PCSS`, preset.shadows |
| LightAngle | float deg | 0..20 | 1.5 | L | Shadows | `pcss.LightAngle` |
| MaxPenumbra | float m | 0..10 | 0.25 | L | Shadows | `pcss.MaxPenumbra` |
| BlockerSamples | int | 1..64 | 16 | L | Shadows | `pcss.BlockerSamples` adv |
| PcfSamples | int | 1..64 | 16 | L | Shadows | `pcss.PcfSamples` adv |
| MinRadius | float texels | 0..64 | 1.5 | L | Shadows | `pcss.MinRadius` adv |
| MaxRadius | float texels | MinRadius..128 | 48 | L | Shadows | `pcss.MaxRadius` adv |
| Bias | float m | 0..2 | 0.03 | L | Shadows | `pcss.Bias` adv |
| SlopeBias | float | 0..20 | 1 | L | Shadows | `pcss.SlopeBias` adv |
| Jitter | bool | | 1 | L | Shadows | `pcss.Jitter` adv |
| Debug | choice | 0..2 | 0 | L | Developer | `pcss.Debug` adv |

### dsr_rc_trace.ini `[RCTrace]` (rc_voxel.cpp `LoadSettings`, once on the first GI trace pass; 5 replay keys live)

The five replay keys (Replay, ReplaySpread, ReplayStride, ReplayMaxPerFrame, CascadeMask) are re-read every 120 frames, but only while
the GI tracer runs.

`PlayerLightStrength` is not read by `LoadSettings`. `OnLightWrite` (rc_voxel.cpp `ScalePlayerLight`, at the t18
light-buffer Unmap) reads it every 2 s, whether or not GI is on. It only needs core.cpp's Map/Unmap hooks, which the device
path installs at device creation. `[Core] Effects` does not gate them. It multiplies the RGB of every light the slot-0 rule (`IsPlayerLight`) matches, after the
`DisablePlayerLight` pass and before the tags. Radius, position and the other bytes are untouched, and at exactly 1
nothing is written. While `DisablePlayerLight=1` is applied (GI running) it does nothing. With GI off,
`DisablePlayerLight` is not applied, so the light is on and the slider acts. The scale is applied before the
tracer reads the buffer, so with GI on the player light's bounce scales too. The count is an upper bound: the loop
walks the whole buffer, including stale entries past the game's light count. The log shows `[rc] [playerlight] strength X`
when the value changes, and a count of scaled lights about every 30 s while it scales.

**Hero placement** (2026-11-23, branch hero-light). `OnLightWrite` first calls `PlacePlayerLight`
(include/player_light.h `PlaceLight`): every entry `IsPlayerLight` matches is moved by Back / Up / Side in the camera's
horizontal frame. The axis is the entry's own horizontal camera-relative position (camera = origin), so the move is
same-frame and turns with the camera; under 0.3 m the last axis is kept. Each axis is clamped to 1.5 m and the total
move to 2 m, because the game's CPU cluster lists come from the original sphere. It runs before the disable, scale and
tags, so the GI tracer sees the moved light. While GI runs the log shows, about every 10 s, `[playerlight] vanilla
light - player` (the game's spot relative to the player's world position, before the move).

**Boss hero light** (2026-11-28, rc_voxel.cpp `PlaceBossLights`, read live with the player-light keys). The
GameParam in the assets zip gives Ornstein, Smough and the Stray Demon (NpcParam 527000, 527100, 236000, 236001,
223000) spEffect 99001, which shows FFX 90006 (the PTDE bonfire light, patched to R 15 in
`sfx/FRPG_SfxBnd_CommonEffects_ptdebonfire.ffxbnd.dcx`) on dummy 220. Every FFX 90006 light is matched to the
character within 3 m horizontally. Characters come from a pointer walk plus a background heap scan for character
vtables (about 2 s, at most every 15 s, only while a light is unmatched). The light is set in front of the boss
(yaw field + `BossLightYawOffset`), on the camera's side, with a fixed colour. It goes when the boss dies, because the
spEffect goes. The tier comes from the boss's NpcParam id (int32 at ChrIns+0xC8) in `BossLightNpcNormal` /
`BossLightNpcTall` / `BossLightNpcHuge`. For other bosses it comes from the light's smoothed height above the boss's
feet (`BossLightTallAboveFeet`, `BossLightHugeAboveFeet`). A light that no character carries after a heap scan
(a bonfire) gets its vanilla R 5 back. `BossLight=0` restores every FFX 90006 light to vanilla.

| Key | Default | Notes |
|---|---|---|
| BossLight | 1 | |
| BossLightFacing | 1 | 0: camera-frame placement like the player light |
| BossLightYawOffset / BossLightYawMirror | 180 / 0 | yaw field + 180 deg = facing |
| BossLightNpcNormal / _Tall / _Huge | 527000,527100 / 236000,236001 / 223000 | comma lists |
| BossLightTallAboveFeet / HugeAboveFeet | 2.35 / 3.0 | fallback for bosses that aren't listed |
| BossLightTallAbove | 3.3 | unmatched lights: height above the player's feet |
| BossLightScale, Strength, Saturation, Down, Reach, Front, Up, Side | 1.4, 0.27, 0.4, 0, 10, 1.2, 0.4, 0.8 | normal tier |
| same with `_Tall` | 1.4, 0.6, 0.4, 0.5, 12, 1.6, 0.4, 1.0 | |
| same with `_Huge` | 2.0, 0.8, 0.4, 0.8, 13, 2.4, 0.6, 1.5 | |

There is no radius scale. Float 7 is the radius, but attenuation is `sat(((R - d) * w)^3)`, so w would have to
change with it. `IsPlayerLight` also tests R and w, and the game builds its cluster light lists on the CPU from the
unscaled radius, so a larger radius would be cut off at cluster cell edges.

| Key | Type | Range | Default | Apply | Category | Menu |
|---|---|---|---|---|---|---|
| Enabled | bool | | 1 | R | GI | `rct.Enabled` adv, preset.gi |
| Voxels | bool | | 1 | R | GI | `rct.Voxels` adv |
| Levels | choice | 3..4 | 4 | R | GI | `rct.Levels` adv |
| VoxelSize | float m | power of 2 x 1/64, 1/16..2 | 0.25 | R | GI | `rct.VoxelSize` adv (choice 0.125 / 0.25 / 0.5 / 1) |
| AlphaCasters | choice | 0..2 | 0 | R | GI | `rct.AlphaCasters` adv |
| Sun | bool | | 1 | R | GI | `rct.Sun` adv |
| SunIntensity | float | >= 0 (menu 0..8) | 1 | R | GI | `rct.SunIntensity` adv |
| PointLights | bool | | 1 | R | GI | `rct.PointLights` adv |
| UnseenAlbedo | float | 0..1 | 0.35 | R | GI | `rct.UnseenAlbedo` adv |
| Ambient | float | >= 0 (menu 0..1) | 0.05 | R | GI | `rct.Ambient` adv |
| ResetDistance | float m | >= 1 (menu 1..1000) | 50 | R | GI | `rct.ResetDistance` adv |
| Replay | bool | | 1 | L 120 f | Performance | `rct.Replay` |
| ReplaySpread | int | 1..8 | 1 | L 120 f | Performance | `rct.ReplaySpread` adv |
| ReplayStride | int | 1..256 | 32 | L 120 f | Performance | `rct.ReplayStride` adv |
| ReplayMaxPerFrame | int | 0..100000 (menu 0..4096) | 0 | L 120 f | Performance | `rct.ReplayMaxPerFrame` adv. 0 = off. Otherwise the stride in use grows to ceil(caster draws / this), never below ReplayStride (`include/rc_replay_budget.h`); suggested 128 (burg40, 2026-11-22) |
| CascadeMask | int bits | 0..15 | 15 | L 120 f | Performance | `rct.CascadeMask` adv |
| UpdateFrames | int | 1..1024 | 32 | R | Performance | `rct.UpdateFrames` adv |
| VoxelSteps | int | 8..1024 | 96 | R | Performance | `rct.VoxelSteps` adv |
| ShadowSteps | int | 4..512 | 48 | R | Performance | `rct.ShadowSteps` adv |
| MaxLightsPerHit | int | 0..64 | 4 | R | Performance | `rct.MaxLightsPerHit` adv |
| DisablePlayerLight | choice | 0/1 | **0** (player light ON) | R | Lights | `rct.DisablePlayerLight` (On = 0, Off = 1; user: 0) |
| PlayerLightStrength | float | 0..4 | 1 (vanilla) | L 2 s, also with GI off | Lights | `rct.PlayerLightStrength` |
| PlayerLightPlace | bool | | 1 | L 2 s, also with GI off | Lights | `rct.PlayerLightPlace` (0 = vanilla position) |
| PlayerLightBack | float m | -1.5..1.5 | 0.8 | L 2 s, also with GI off | Lights | `rct.PlayerLightBack` (+ toward the camera, - rim) |
| PlayerLightUp | float m | -1.5..1.5 | 0.7 | L 2 s, also with GI off | Lights | `rct.PlayerLightUp` |
| PlayerLightSide | float m | -1.5..1.5 | -0.16 | L 2 s, also with GI off | Lights | `rct.PlayerLightSide` |
| LitShadows | bool | | 0 | R | Lights | `rct.LitShadows` adv (see inconsistency 1) |
| ExcludePlayerLight | bool | | 1 | R | Lights | `rct.ExcludePlayerLight` adv |
| Debug | int | 0..7 | 0 | R (PgUp cycles) | Developer | `rct.Debug` adv |
| DebugLevel | int | 0..3 | 0 | R | Developer | `rct.DebugLevel` adv |
| TraceStats | int | 0..100000 (needs Diagnostics) | 0 | R | Developer | `rct.TraceStats` adv |
| SampleEvery | int | 1..100000 | 60 | R | Developer | `rct.SampleEvery` adv |
| LogInterval | int | 1..100000 | 240 | R | Developer | `rct.LogInterval` adv |
| DebugKey | VK | | 33 (Page Up) | R | Hotkeys | `hotkey.rctDebug` |
| SunColor / SunDir / SkyColor | vec3 "r,g,b" | | 1,1,1 / none (auto) / 0,0,0 | R | | out: three-component values; the contract has no vec3 type |
| SkipSkinned | bool | | 1 | R | | out: tracer internal (characters out of the voxels) |
| SkipVsCbSlot / SkipVsCbMinBytes | int | -1..3 / >= 0 | -1 / 0 | R | | out: tracer internal |
| CasterCameraLead | float frames | -2..2 | 0 | R | | out: tracer internal |
| Conservative | bool | | 1 | R | | out: rasterizer capability switch |
| Inject / InjectAlpha | bool / float | / 0.01..1 | 1 / 0.1 | R | | out: tracer internal |
| InjectOccupancy / InjectOccupancyMinDistance | bool / float m | / 0..1000 | 1 / 40 | R | | out: tracer internal |
| Carve / CarveMargin / CarveMarginScale | bool / float / float | / 0..10 / 0..1 | 1 / 0.05 / 0.02 | R | | out: tracer internal |
| CharactersPass | bool | | 1 | R | | out: tracer internal (trace flag) |
| HiZIterations | int | 8..512 | 64 | R | | out: screen-march internal |
| ThicknessMin / ThicknessScale | float | 0..100 / 0..10 | 0.15 / 0.03 | R | | out: screen-march internal |
| MinTMin / BackoffExtra | float | 0..10 / 0..10 | 0.02 / 0 | R | | out: march internal |
| ConeRatio / SelfSkip / NormalOffset | float | 0..1 / 0..8 / 0..8 | 0.08 / 1.5 / 1.5 | R | | out: voxel-march internal |
| ShadowCone / LightClearRadius | float | 0..1 / 0..10 | 0.02 / 0.75 | R | | out: visibility-ray internal |
| OutsideIsExit / VerifyScreenMiss | bool | | 0 / 0 | R | | out: debug switches |
| SunCacheSteps / SunCacheCone | int / float | 4..512 / 0..1 | 48 / 0.06 | R | | out: tracer internal |
| LeadSkip | int | 0..8 | 2 | R | | out: tracer internal |
| DepositUpper / LodOverlap | bool / float | / 0..1 | 1 / 1 | R | | out: LodOverlap must equal `[RCMerge] LodOverlap` |
| Exposure / Gamma | float | >= 0 / 1..3 | 1 / 2.2 | R | | out: calibration (Exposure multiplies the sampled game exposure) |
| LitShadowSteps | int | 4..512 | 96 | R | | out: step budget of an off-by-default feature and of debug views |

### dsr_sssr.ini `[SSSR]` (sssr.cpp `Configure`, at startup)

| Key | Type | Range | Default | Apply | Category | Menu |
|---|---|---|---|---|---|---|
| Active | bool | | 1 | R (F1 live) | Reflections | `sssr.Active`, preset.reflections |
| Enabled | bool | | 1 | R | Reflections | `sssr.Enabled` adv (also the G-buffer GI reads) |
| Filter | bool | | 1 | R | Reflections | `sssr.Filter` |
| FilterSoftness | float | 0..8 | 1 | R | Reflections | `sssr.FilterSoftness` |
| FilterMaxRadius | int px | 1..32 | 12 | R | Reflections | `sssr.FilterMaxRadius` adv |
| CompositeStrength | float | 0..1 | 1 | R | Reflections | `sssr.CompositeStrength` |
| CompositeGain | float | 0..16 | 1 | R | Reflections | `sssr.CompositeGain` |
| RoughnessThreshold | float | * (menu 0..1) | 0.2 | R | Reflections | `sssr.RoughnessThreshold` |
| CompositeCharacters | bool | | 0 | R | Reflections | `sssr.CompositeCharacters` adv |
| TraceCharacters | bool | | 0 | R | Reflections | `sssr.TraceCharacters` adv |
| SamplesPerQuad | choice | 1/2/4 (else 1) | 1 | R | Reflections | `sssr.SamplesPerQuad` adv |
| TraceVariant | choice | 0..3 (mod 4) | 3 | R (F11 live) | Reflections | `sssr.TraceVariant` adv |
| DepthThickness | float | * (menu 0..1) | 0.05 | R | Reflections | `sssr.DepthThickness` adv |
| MaxIntersections | int | * (menu 8..512) | 128 | R | Reflections | `sssr.MaxIntersections` adv |
| CompositeGlintClamp | float | 0..64 | 2 | R | Reflections | `sssr.CompositeGlintClamp` adv |
| Trace / Denoise / Composite | bool | | 1 / 1 / 1 | R | Reflections | `sssr.Trace` / `Denoise` / `Composite` adv |
| CompositeDepthTolerance | float | * (menu 0.001..0.5) | 0.03 | R | Reflections | `sssr.CompositeDepthTolerance` adv |
| CompositeFade | float | >= 1e-4 (menu ..0.5) | 0.05 | R | Reflections | `sssr.CompositeFade` adv |
| CompositeGamma | float | 0.1..10 | 2.2 | R | Reflections | `sssr.CompositeGamma` adv |
| CompositeExposure | float | >= 1e-4 (menu ..8) | 1 | R | Reflections | `sssr.CompositeExposure` adv |
| Debug | int | 0..13 (mod 14) | 0 | R (F2 cycles) | Developer | `sssr.Debug` adv |
| Overlay | choice | 0/1/2 | 1 | R | Developer | `sssr.Overlay` adv |
| LogLimit | int | * | 48 | R | Developer | `sssr.LogLimit` adv |
| ActiveKey / DebugKey / VariantKey | VK | | 112 F1 / 113 F2 / 122 F11 | R | Hotkeys | `hotkey.sssr` / `sssrDebug` / `sssrVariant` |

### dsr_reflect.ini `[Reflect]` (reflect_scale.cpp, reflect_clip.cpp: live every 120 presents; reflect_recon.cpp: startup)

| Key | Type | Range | Default | Apply | Category | Menu |
|---|---|---|---|---|---|---|
| Scale | choice | 1..4 (3 means 2) | 4 | L 120 p | Reflections | `reflect.Scale`, preset.water |
| ClipOffset | bool | | 1 | L 120 p | Reflections | `reflect.ClipOffset`, preset.water |
| DefaultOffset | float m | * (menu -1..2) | 0 | L 120 p | Reflections | `reflect.DefaultOffset` adv |
| StepCm | float cm | >= 0.1 (menu ..50) | 5 | L 120 p | Reflections | `reflect.StepCm` adv |
| KeyLower / KeyRaise / KeyReset | VK, used with Ctrl | | 109 / 107 / 106 (Numpad - + *) | R | Hotkeys | `hotkey.clipLower` / `clipRaise` / `clipReset` |
| Recon | bool | | **0** | R | Developer | `reflect.Recon` adv (user: 0) |
| CaptureFrames | int | 1..30 | 2 | R | Developer | `reflect.CaptureFrames` adv |
| FirstCapture | int | * | 600 | R | Developer | `reflect.FirstCapture` adv |
| Every | int | * | 3600 | R | Developer | `reflect.Every` adv |
| CaptureKey | VK, with Shift | | 123 (F12) | R | Hotkeys | `hotkey.reflectCapture` |

`[Offsets]` `<plane height>=<metres>` is out of the menu: its keys are per water area, created at runtime and
written by the Ctrl+Numpad hotkeys (the only `WritePrivateProfileStringW` in the DLL). The values are re-read every
120 presents.

### dsr_vol.ini `[Vol]` (vol_probe.cpp + vol_fog.cpp: live, re-read when the file's mtime changes, checked every 60 presents)

| Key | Type | Range | Default | Apply | Category | Menu |
|---|---|---|---|---|---|---|
| Fog | bool | | 1 | L about 1 s | Fog | `vol.Fog`, preset.fog |
| Sun | bool | | 1 | L | Fog | `vol.Sun` |
| Density | float 1/m | 0..0.1 | 0.003 | L | Fog | `vol.Density` (step 0.0001, user 0.0005) |
| SunIntensity | float | 0..20 | 0.75 | L | Fog | `vol.SunIntensity` |
| AmbientIntensity | float | 0..20 | 0.5 | L | Fog | `vol.AmbientIntensity` (step 0.005, user 0.005) |
| Anisotropy | float | -0.9..0.9 | 0.4 | L | Fog | `vol.Anisotropy` |
| UncoveredSun | float | 0..1 | 0.15 | L | Fog | `vol.UncoveredSun` |
| HeightFalloff | float 1/m | 0..1 | 0.04 | L | Fog | `vol.HeightFalloff` |
| HeightOffset | float m | -200..200 | 0 | L | Fog | `vol.HeightOffset` adv |
| MaxDistance | float m | 20..1000 | 150 | L | Fog | `vol.MaxDistance` adv |
| SunColor | choice / r,g,b | auto / scatter / spclight / r,g,b | scatter | L | Fog | `vol.SunColor` (an r,g,b override shows as the raw value) |
| SunChroma | float | 0..2 | 1 | L | Fog | `vol.SunChroma` |
| SunChromaMax | float | 0..1 | 1 | L | Fog | `vol.SunChromaMax` (user 0.35) |
| SunSaturation | float | 0..1 | 0.35 | L | Fog | `vol.SunSaturation` adv (SunColor=scatter only) |
| TintFromFog | bool | | 1 | L | Fog | `vol.TintFromFog` adv |
| Noise | float | 0..1 | 0.3 | L | Fog | `vol.Noise` |
| NoiseScale | float m | 1..200 | 12 | L | Fog | `vol.NoiseScale` adv |
| WindX / WindY / WindZ | float m/s | -20..20 | 0.6 / 0 / 0.25 | L | Fog | `vol.WindX/Y/Z` adv |
| FarAmount | float | 0..1 | 1 | L | Fog | `vol.FarAmount` adv |
| FarFadeStart | float m | 0..1000 | 0 (auto) | L | Fog | `vol.FarFadeStart` adv |
| FarFadeLength | float m | 1..500 | 25 | L | Fog | `vol.FarFadeLength` adv |
| FarDensity | float | 0..1 | 0.25 | L | Fog | `vol.FarDensity` adv |
| FarFadeNoSun | float m | 1..1000 | 40 | L | Fog | `vol.FarFadeNoSun` adv |
| Calibrate | bool | | 1 | L | Fog | `vol.Calibrate` adv |
| CalibrationTime | float s | 0.5..60 | 4 | L | Fog | `vol.CalibrationTime` adv |
| UseExposure | bool | | 1 | L | Fog | `vol.UseExposure` adv |
| Filter | bool | | 1 | L | Fog | `vol.Filter` (user has `filter=0`, which works because keys are case-insensitive) |
| History | float | 0..0.98 | 0.9 | L | Fog | `vol.History` adv |
| Jitter | bool | | 1 | L | Fog | `vol.Jitter` adv |
| EdgeFade | float | 0.01..0.5 | 0.1 | L | Fog | `vol.EdgeFade` adv |
| GridX / GridY / GridZ | int | 32..320 / 16..180 / 16..128 | 160 / 90 / 64 | L (rebuilds the volume) | Fog | `vol.GridX/Y/Z` adv, preset.fogQuality |
| Enabled | bool | | 1 | R (off is live; on needs a restart) | Fog | `vol.Enabled` adv |
| Diagnostics | bool | | 0 | L | Developer | `vol.Diagnostics` adv |
| Debug | int | 0..6 | 0 | L (Delete cycles) | Developer | `vol.Debug` adv |
| BurstFrames | int | 1..64 | 6 | L | Developer | `vol.BurstFrames` adv |
| PeriodFrames | int | >= 0 (menu ..36000) | 1800 | L | Developer | `vol.PeriodFrames` adv |
| JumpMeters | float m | probe >= 1; fog 1..10000 (menu 1..1000) | 40 | L | Developer | `vol.JumpMeters` adv (read by both modules) |
| LoadGapFrames | int | 2..1000 | 20 | L | Developer | `vol.LoadGapFrames` adv |
| DebugKey | VK | | 46 (Delete) | L | Hotkeys | `hotkey.volDebug` |

### dsr_pointshadow.ini `[PointShadow]` (point_shadow.cpp `Configure` at startup; 5 keys live)

The five live keys (SunTwoSidedCascades, SunTwoSidedMaxDistance, SunTwoSidedFused, CompactGs, CopyActiveOnly) are re-read every
120 presents in `OnPresent`, but only while the system is ready (`Enabled=1` and resources created).

| Key | Type | Range | Default | Apply | Category | Menu |
|---|---|---|---|---|---|---|
| Enabled | bool | | 1 | R | Lights | `pshadow.Enabled`, preset.pointShadows / twoSided |
| MaxDistance | float m | * (menu 0..100) | 0 | R | Lights | `pshadow.MaxDistance` (0 = cubes off, the release default) |
| Size | choice | 64..4096 | 512 | R | Lights | `pshadow.Size` (choice 256..2048) |
| MinCasterDistance | float m | * (menu 0..2) | 0.5 | R | Lights | `pshadow.MinCasterDistance` adv |
| FacingCull | choice | -1/0/1 (float) | 0 | R | Lights | `pshadow.FacingCull` adv |
| CascadeMask | int bits | & 15 | 15 | R | Lights | `pshadow.CascadeMask` adv |
| SunTwoSided | bool | | 1 | R (Shift+F4 live) | Shadows | `pshadow.SunTwoSided`, preset.twoSided |
| SunTwoSidedCascades | choice bits | & 15 | 3 | L 120 p | Shadows | `pshadow.SunTwoSidedCascades` (user 3) |
| SunTwoSidedMaxDistance | float m | * (menu 0..2000) | 500 | L 120 p | Shadows | `pshadow.SunTwoSidedMaxDistance` adv |
| CompactGs | bool | | 1 | L 120 p | Performance | `pshadow.CompactGs` adv |
| SunTwoSidedFused | int | 0..2 | 0 | L 120 p | Performance | `pshadow.SunTwoSidedFused` adv. 0 = the game's draw plus a back-face replay. 1 = one draw per two-sided caster (the game's state + the fused GS, unbound after each draw). 2 = the same with the GS kept bound from caster to caster. Identical depth map in all three on the 4060 Ti (`burg40_test`, `burg40_fakegame`). Suggested 2 after an in-game check (burg40, 2026-11-22) |
| CopyActiveOnly | bool | | 1 | L 120 p | Performance | `pshadow.CopyActiveOnly` adv |
| StaticRefresh | int frames | * (menu 60..7200) | 1800 | R | Performance | `pshadow.StaticRefresh` adv |
| LogEvery | int | * | 600 | R | Developer | `pshadow.LogEvery` adv |
| DynamicCascadeMask | int bits | | 1 if CascadeMask has bit 0, else CascadeMask | R | | out: the default depends on another key, so the menu cannot state a single default |
| Spread | int | 1..8 | 1 | R | | out: read only for the log ("ignored: static cache") |

### dsr_shadow.ini `[Shadow]` (shadow_scale.cpp, at startup)

| Key | Type | Range | Default | Apply | Category | Menu |
|---|---|---|---|---|---|---|
| Scale | choice | >= 4 means 4, >= 2 means 2, else 1 | **2** | R | Shadows | `shadow.Scale` (user 2) |
| MinSize | choice | * | 512 | R | Shadows | `shadow.MinSize` adv |
| LogLimit | int | * | 64 | R | Developer | `shadow.LogLimit` adv |

The same section holds the far-cascade cache keys (sun_cache.cpp, live: re-read every 120 presents). With
`FarCascadeCache=0` and `FarCascadeStats=0` the module does nothing. Write-up: `dsrr shader mod/far-cascade-cache.md`.

| Key | Type | Range | Default | Apply | Category | Menu |
|---|---|---|---|---|---|---|
| FarCascadeCache | bool | | 1 | L 120 p | Shadows | `shadow.FarCascadeCache` |
| FarCascadeMask | choice bits | 8 / 12 / 14 / 15 (any 0..15 in the ini) | 8 | L | Shadows | `shadow.FarCascadeMask` (bit per atlas quadrant, 8 = farthest) |
| FarCascadeInterval | int frames | 1..30 (ini up to 100000) | 4 | L | Shadows | `shadow.FarCascadeInterval` |
| FarCascadeSlack | float texels | 0..256 (ini up to 100000) | 16 | L | Shadows | `shadow.FarCascadeSlack` adv |
| FarCascadeMaxScale | float | 1.05..4 (ini 1.01..1000) | 1.5 | L | Shadows | `shadow.FarCascadeMaxScale` adv |
| FarCascadeBias | float 1e-6 depth | 0..2000 | 0 | L | Shadows | `shadow.FarCascadeBias` adv |
| FarCascadeStats | bool | | 0 | L | Developer | `shadow.FarCascadeStats` adv |

### dsr_bonfire.ini `[Bonfire]` (bonfire.cpp, once at startup)

| Key | Type | Range | Default | Apply | Category | Menu |
|---|---|---|---|---|---|---|
| PTDEBonfire | bool | | 1 | R | Effects | `bonfire.PTDEBonfire` (1 = serve sfx/FRPG_SfxBnd_CommonEffects_ptdebonfire.ffxbnd.dcx for the common effects bnd; 0 = no hook) |

### dsr_tonemap.ini `[Tonemap]` (tonemap.cpp, live: every 120 presents)

| Key | Type | Range | Default | Apply | Category | Menu |
|---|---|---|---|---|---|---|
| ExposureEV | float EV | -4..4 | 0 | L 120 p | Tone | `tonemap.ExposureEV` (user 2) |
| Curve | choice | 0..1 | 1 | L | Tone | `tonemap.Curve`, preset.toneCurve |
| GT7PeakNits | float | 100..10000 | 393 | L | Tone | `tonemap.GT7PeakNits` |
| GT7PaperWhiteNits | float | 50..10000 | 393 | L | Tone | `tonemap.GT7PaperWhiteNits` |
| GT7MatchMidGrey | bool | | 1 | L | Tone | `tonemap.GT7MatchMidGrey` |
| GT7Blend | float | 0..1 | 1 | L | Tone | `tonemap.GT7Blend` |
| GT7Gain | float | 0.01..100 | 1.0 | L | Tone | `tonemap.GT7Gain` adv |
| Recon | bool | | 0 | L | Developer | `tonemap.Recon` adv |
| LogSeconds | float s | > 0.05, else 1 | 1.0 | L | Developer | `tonemap.LogSeconds` adv |

### dsr_tonemap.ini `[AutoExposure]` (tonemap.cpp + include/autoexp_model.h, live: every 120 presents)

Neutral at the defaults: no rewrite. Values reach the game only through the cb0 it already sends (CalcAdaptedLum_PBL
c54.x = adaptSpeed, ColAdj c56.z/w = min/maxAdaptedLum). See "dsrr shader mod/auto-exposure-sliders.md".

| Key | Type | Range | Default | Apply | Category | Menu row |
|---|---|---|---|---|---|---|
| Enabled | bool | | 1 | L 120 p | Tone | `autoexp.Enabled`, preset.autoExposure |
| Lock | bool | | 0 | L | Tone | `autoexp.Lock` (adapt c54.x = 0: the adapted value is frozen), preset.autoExposure |
| AdaptSpeed | float x | 0.05..10 | 1.0 | L | Tone | `autoexp.AdaptSpeed` (x adaptSpeed; one rate both ways, as the game), preset.autoExposure |
| MinEV | float EV | -4..4 | -2 | L | Tone | `autoexp.MinEV` ("Bright-scene limit": stops on key / maxAdaptedLum), preset.autoExposure |
| MaxEV | float EV | -4..4 | 2 | L | Tone | `autoexp.MaxEV` ("Dark-scene limit": stops on key / minAdaptedLum), preset.autoExposure |

`preset.autoExposure` "Auto exposure (reset)": Game default = 1 / 0 / 1 / 0 / 0; Wide range = MinEV -2, MaxEV +2.
No key slider: it would equal ExposureEV (both scale ColAdj c54.x).

### dsr_tonemap.ini `[Bloom]` (tonemap.cpp, live: every 120 presents)

| Key | Type | Range | Default | Apply | Category | Setting |
|---|---|---|---|---|---|---|
| Mode | choice | 0..1 | 0 | L 120 p | Tone | `bloom.Mode` (0 DSR default, 1 PTDE); preset `preset.bloom` = style + sliders reset |
| Strength | float | 0..10 | 1.0 | L | Tone | `bloom.Strength` (both modes) |
| NearStrength | float | 0..10 | 1.0 | L | Tone | `bloom.NearStrength` (both modes) |
| FarStrength | float | 0..10 | 1.0 | L | Tone | `bloom.FarStrength` (both modes) |
| ThresholdBias | float | -1..1 | 0.0 | L | Tone | `bloom.ThresholdBias` (both; display units in PTDE, scene units in DSR default) |
| Radius | float | 0.1..4 | 1.0 | L | Tone | `bloom.Radius` (both; x the game's blur in DSR default, x PTDE's width in PTDE) |
| RefWidth | float px | 64..8192 | 1024 | L | Tone | `bloom.RefWidth` adv |
| RefHeight | float px | 64..8192 | 720 | L | Tone | `bloom.RefHeight` adv |
| EngineMul | float | 0..10 (0 = live debug var) | 0 | L | Tone | `bloom.EngineMul` adv |

### dsr_lights.ini `[Lights]` (light_recon.cpp, at startup)

| Key | Type | Range | Default | Apply | Category | Menu |
|---|---|---|---|---|---|---|
| Recon | bool | | 0 | R | Developer | `lights.Recon` adv |
| BurstFrames | int | 1..600 | 60 | R | Developer | `lights.BurstFrames` adv |
| SummaryEvery | int | * (0 = off) | 600 | R | Developer | `lights.SummaryEvery` adv |
| LogLimit | int | * | 48 | R | Developer | `lights.LogLimit` adv |

### dsr_prof.ini `[Prof]` (prof.cpp, live: every 120 presents)

| Key | Type | Range | Default | Apply | Category | Menu |
|---|---|---|---|---|---|---|
| Enabled | bool | | 0 | L 120 p | Developer | `prof.Enabled` adv |
| Frames | int | 4..240 | 32 | L | Developer | `prof.Frames` adv |
| Every | int | Frames+8..100000 | 600 | L | Developer | `prof.Every` adv |
| Top | int | 5..200 | 40 | L | Developer | `prof.Top` adv |
| Stats | bool | | 1 | L | Developer | `prof.Stats` adv |
| Cpu | bool | | 1 | L | Developer | `prof.Cpu` adv. `[prof] cpu` lines (only while Enabled=1) |
| ReplayScopes | int bits | 0..3 | 0 | L | Developer | `prof.ReplayScopes` adv. 1 = RC voxel replays, 2 = sun back-face replays as their own rows |

### Hard-coded hotkeys (no ini key)

| Key | Action | Condition |
|---|---|---|
| F10 | jitter | always |
| F7 / F8 | command-list split / full motion vectors | always |
| F6 | cycle the jitter boundary | always |
| F4 | point-light cube shadows | `[PointShadow] Enabled=1` |
| Shift+F4 | two-sided sun casters | `[PointShadow] Enabled=1` |
| F3 | debug-clear the cubes | `[PointShadow] Enabled=1` |
| F5 | light-buffer capture | `[Lights] Recon=1` |

## Restart-only keys (as tagged in the catalog)

These are startup-read keys; the menu should show "Restart the game to apply" for them.

- **dsrfix.ini**: the whole `[Core]` section. F10, F6, F7 and F8 change the running state without the ini.
- **dsr_rc.ini `[RC]`**: Enabled, Active, MaxDistance, C0CellPixels, C0CellPixelsMax, Lifetime, SeedCharacters,
  EarlyEvict, Diagnostics, DebugView, LogInterval.
- **dsr_rc.ini `[RCMerge]`**: everything except Blend, OcclusionStrength and BounceGain (End key). In the menu:
  Enabled, SkyVisibility, VisibilityCascades, CompositeCharacters, BackgroundFill, DynamicMotionPx, LitShadows,
  DebugView, DebugScale, Stats, Analysis, LogInterval.
- **dsr_rc_trace.ini**: everything except Replay, ReplaySpread, ReplayStride, ReplayMaxPerFrame and CascadeMask. In the menu:
  Enabled, Voxels, Levels, VoxelSize, AlphaCasters, Sun, SunIntensity, PointLights, UnseenAlbedo, Ambient,
  ResetDistance, UpdateFrames, VoxelSteps, ShadowSteps, MaxLightsPerHit, DisablePlayerLight, LitShadows,
  ExcludePlayerLight, Debug, DebugLevel, TraceStats, SampleEvery, LogInterval.
- **dsr_sssr.ini**: the whole `[SSSR]` section. F1, F2 and F11 change the running state.
- **dsr_pointshadow.ini**: Enabled, MaxDistance, Size, MinCasterDistance, FacingCull, CascadeMask, SunTwoSided
  (Shift+F4 live), StaticRefresh, LogEvery.
- **dsr_shadow.ini**: Scale, MinSize, LogLimit (the FarCascade* keys in the same section are live).
- **dsr_reflect.ini**: Recon, CaptureFrames, FirstCapture, Every (and the hotkey VKs).
- **dsr_lights.ini**: the whole file.
- **dsr_vol.ini**: Enabled (turning it back on).

Live keys:

- all of `[AO]`, `[Shadows]` (PCSS), `dsr_vol.ini` (except Enabled), `dsr_tonemap.ini` and `dsr_prof.ini`;
- `[Reflect]` Scale, ClipOffset, DefaultOffset and StepCm;
- `[RCTrace]` Replay, ReplaySpread, ReplayStride, ReplayMaxPerFrame and CascadeMask;
- `[PointShadow]` SunTwoSidedCascades, SunTwoSidedMaxDistance, SunTwoSidedFused, CompactGs and CopyActiveOnly;
- `[Shadow]` FarCascadeCache, FarCascadeMask, FarCascadeInterval, FarCascadeSlack, FarCascadeMaxScale,
  FarCascadeBias and FarCascadeStats;
- `[RCMerge]` Blend, OcclusionStrength and BounceGain, on the End key.

## Not adjustable in the menu (baked into shaders)

These features have no ini key or constant-buffer toggle in the DLL. A grep of `src` and `include` for POM,
parallax, PTDE and roughness finds only SSSR's own roughness constants. They are on or off depending on the installed
shader bundle (`FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx`, built by `patch_shaders.py`):

- parallax occlusion mapping (POM; `pom_patch.py` post-pass);
- PTDE armour specular masks (`--ptde-mask`) and the metal-roughness / specular gate (`--k`, `--spc-gate`,
  `--sun-spec`);
- the no-lightmap variant (`--no-lightmap`).

Several menu features also need the matching bundle and do nothing without it. They are PCSS (`--pcss`), family B
AO (`--rc-ao-b`), point-light cubes (pcube bundle), the GI composite and lit shadows (`--rc-composite`,
`--rc-lit-shadow`) and the SSSR composite (`--sssr-*`).

## Inconsistencies found

1. **`LitShadows` is two different keys, not one key with two defaults.**
   - `[RCTrace] LitShadows` (dsr_rc_trace.ini, rc_voxel.cpp, default 0) is the producer. It makes the tracer tag up
     to 4 lights and trace their visibility into the t20 mask. `rc_trace.cpp` runs it only while
     `[PointShadow] Enabled=0`, because both systems write the same tag bytes.
   - `[RCMerge] LitShadows` (dsr_rc.ini, rc_merge.cpp, default 1) is the consumer. It binds that mask, if one
     exists, at PS t20 for the lit shaders, so its default of 1 is harmless.
   - The effective switch is `[RCTrace] LitShadows`. Both are startup-only.
   - With the user's `[PointShadow] Enabled=1`, voxel-traced light shadows cannot run at all, whatever the two keys
     say.
2. **Player light and point-light tagging depend on GI.** `DisablePlayerLight` defaults to **1** (player light
   off), and the user's ini sets 0. It, the cube-shadow light tags and `ExcludePlayerLight` all live in
   `rc_voxel.cpp`, whose settings load on the first GI trace pass (`OnLightWrite` returns until then). So with GI
   off, the player light stays vanilla and point-light cube shadows get no lights. The comment in point_shadow.h
   ("the RC tracer's tagger ... runs when pshadow is enabled") omits this condition. `PlayerLightStrength` is the
   exception: it is applied before the check and works with GI off.
3. **`BounceGain` falls back to `CompositeGain`** (its older name) when absent. The other balance keys have no
   fallback.
4. **`JumpMeters` is read by two modules.** vol_probe.cpp uses default 40 and min 1 with no max; vol_fog.cpp uses
   default 40 and clamps to 1..10000. The defaults agree.
5. **`SunColor=auto`.** The dsr_vol.ini comment says "auto = the map's light bank sun (SpcLightCol)", but the code
   uses EnvDifMapMulCol for `auto`; `spclight` is SpcLightCol. docs/vol-fog.md section 8 also has two problems:
   - It lists SunColor as `auto | r,g,b` (missing `scatter` / `spclight`).
   - It describes SunSaturation as the LsSunColor tint; SunSaturation now applies only to `scatter`, and
     SunChroma / SunChromaMax drive `auto` / `spclight`.
6. **`Spread` in `[PointShadow]`.** dsr_pointshadow.ini describes it as a working refresh window. The code reads it
   only for the log ("Spread N ignored: static cache").
7. **Missing-file defaults differ from the documented examples.**
   - `[Reflect] Recon` defaults to **1** (with `Every=3600`), so a fresh install logs recon reports. The user's
     ini sets 0.
   - `[Shadow] Scale` defaults to **1**, while shadow_scale.h's example shows `Scale=2`.
   - `[PointShadow] Enabled` defaults to 0, while point_shadow.h's example line shows `Enabled=1`.
8. **Stale "needs DLAA on" comments: resolved (2026-11-28).** DLAA was removed. The headers and the game-folder inis
   no longer say it, and the `dsrfix.ini` template names GI, AO, SSSR and fog. The SSSR trace debug views (4/7/8/9)
   now draw into the TAA input like the other views.
9. **The AO re-read interval.** ao.h says "every 120 frames". It is every 120 runs of the game's SSAO prepare pass:
   the same in practice, but it would stop if that pass stopped.
10. **dsr_sssr.ini comments.**
    - TraceVariant 3 is labelled "(debug)", but it is the code default and the user-approved mode.
    - The CompositeGain comment sits above `CompositeGlintClamp`, not above `CompositeGain`.
11. **The `[RCTrace] Exposure` description.** docs/rc-tracer.md section 10 says exposure "is replaced by the
    sampled cb0[88].x". rc_trace.cpp multiplies the ini value by the sampled exposure.
12. **`[RC] Diagnostics` is read in three places** (rc.cpp, rc_merge.cpp, rc_voxel.cpp), all with default 0 and
    all at startup. This is consistent, so the menu has one row.
13. **Insert hotkey.** The menu plan assumed Insert, but it is `[RC] DebugKey` (see "Menu hotkey").
