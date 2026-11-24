# PTDE bonfire effects in DSR (bonfire_port/)

Status 2026-11-22: built and verified offline, **not installed**. The toggle is `[Bonfire] PTDEBonfire=1` in
`dsr_bonfire.ini`, or Effects > Bonfire in the menu. It is read at startup, so a change needs a restart.

## Findings

### Which effects make up the bonfire
- The bonfire object is `o0200`. It has no TAE and no MSB SFX events, and the Lua `eventCommon` has no SFX ids.
  The engine spawns every bonfire effect itself.
- The bonfire update code is in DarkSoulsRemastered.exe at about 0x1404cd1a0..0x1404cd960, and its spawn call is
  0x1404faf90. It reads the kindle level through 0x1407a40b0 and picks the state effect from it:
  - **90000**: base / unlit state (flags [0x49]/[0x4b])
  - **90001-90004**: lit at kindle level 1-4
  - **90005**: special case for entity id % 10000 == 1960. The effect is empty in both games, so it is not touched.
  - **90006**: the persistent lit companion. In PTDE it holds the bonfire's only point light.
  - **90007**: one-shot burst on becoming lit
  - **90009**: kindle event. **90010/90011**: first-light events.
  - **90008**: bonfire warp. It is also spawned from the warp code at 0x1401215xx, 0x14048e13a and 0x1403c25xx.
  - **90012**: resting at a bonfire (player TAE c0000 a00 anim 7700, event type 96)
- No other bnd overrides them. Only CommonEffects holds f0090000..f0090012 in DSR (all 29 sfx bnds were scanned,
  Patch included) and in PTDE (all 28 bnds, since PTDE has no Patch bnd). m12_01 holds 90020/90021 in both
  games, which are different ids.
- All of these effects are `f00900NN.ffx` in `sfx/FRPG_SfxBnd_CommonEffects.ffxbnd.dcx` (BND3 in DCX DFLT), in both
  games. The bnd ids are 692..704. Lookup is by name.
- The game reaches the bnd through the virtual path `ffxbnd:/FRPG_SfxBnd_CommonEffects.ffxbnd`. The alias resolves
  to `dvdbnd0:/sfx` and ".dcx" is appended. DSR ships loose files, so the final open is a Win32 open of
  `<game>\sfx\FRPG_SfxBnd_CommonEffects.ffxbnd.dcx`.

### What differs
- **Format.** PTDE uses FXR1 "narrow" (32-bit offsets, Effect_win32). DSR uses "wide": 64-bit varints whose high
  halves are 0 or 0xCDCDCDCD, plus members that only DS1R has:
  - DS1RData on particle ActionData (ColorModR/G/B/A/Mult fields plus Unk6-11)
  - 66.DS1R_Unk5B, 71.DS1R_UnkA1-4, 108.DS1R_Unk8B
- **Point light.** The point light (ActionCallNode type 24) takes 12 params in PTDE and 13 in DSR. 244 of DSR's 245
  uses add an IntNode 0 as the 13th param. No other shared action type changed its arity.
- **Effects.** QLOC rewrote DSR's bonfire effects completely. They use different textures (20016, 20030, 61617,
  15392, 61409, 20003) and add point lights:
  - 90000: two lights of radius 1.25
  - 90007: radius 5
  - 90008 and 90012 (radius 2)
  - 90006: radius 5, where PTDE's flickers at about 4.76-4.9. PTDE's light colour is 1 / .725 / .294.
- **Textures and models.** The PTDE effects reference textures 12, 14, 16, 22, 35, 51, 140, 144, 146, 308, 311, 313,
  403, 423, 424, 915, 916, 1001-1003, 1036, 1037, 1047-1049 and 2000, and models s00100-s00102.
  - Every one exists in DSR's bnd with the same id and size. The textures are the same art re-encoded: mean
    |diff| is at most about 3.6/255, DXT5 became BC7, and the s00022 distortion normal is BC5. The models are
    byte-identical.
  - So the port uses DSR's copies and changes no texture or model. s00022 has to stay BC5.
- **Shared templates.** The sub-effects 2020, 2023, 2101 and 2117 differ in DSR but are shared with many other
  effects, so they are left as DSR's. The 558 PTDE effects that QLOC kept unchanged already run with them.

## What was ported
- The effects 90000-90004 and 90006-90012 (12 in all) are PTDE's, converted to DSR's wide layout by
  `bonfire_port/fxr1tool` (`convert`):
  - The 12-param lights get the 13th IntNode 0.
  - The DS1R-only members are filled with neutral values: ColorMod 1,1,1,1 × mult 1, which is QLOC's convention
    for effects they left unchanged. UnkA1=4, and the rest are 0.
  - DSR's ids and entry names are kept.
- **Lighting matches PTDE.** PTDE's 90006 replaces DSR's, so the light is PTDE's single flickering light of radius
  about 4.8. DSR's extra lights in 90000/90007/90008/90012 go away with those effects.
  `build_variant.py --keep-dsr-light` keeps DSR's 90006 instead.
- No texture, model or other bnd entry was changed.

## Verification (offline)
- **Gate A: fxr1tool round trip.** Byte-identical for DSR CommonEffects (1331/1331), PTDE (1327/1327) and Patch
  (44/44).
- **Gate B: PTDE → wide, using the DSR twin's DS1R members, compared with DSR.**
  - 558 effects are identical except for the CDCD padding words.
  - 114 differ in values only (QLOC's edits).
  - 655 differ in structure.
  - 0 failed.
- **Gate C: all 1331 DSR effects → narrow → wide with their own DS1R members.** All 1331 come back byte-identical
  (8504 DS1R members re-inserted).
- **The variant (`build_variant.py`):**
  - The vanilla BND3 rebuild is byte-identical.
  - 1712 entries; 12 replaced and 1700 byte-identical.
  - The BND3 header, entry table, names and ids are identical apart from each entry's size and offset words. The
    DCX header is identical apart from its size fields.
  - Every ported effect round-trips.
- **DLL redirect (a throwaway scratchpad harness that links bonfire.cpp).** Fake roots were tested in three states:
  - Ini 0: nothing is redirected.
  - Ini 1 with the variant present: CreateFileW (backslash, forward slash, mixed case and relative paths),
    CreateFileA, GetFileAttributes(Ex)W and FindFirstFileW all serve the variant. FindFirstFileW reports the
    vanilla name with the variant's size. A doubled slash also redirects. Other bnds, prefixed names, and
    copies in a folder without the variant are untouched.
  - Ini 1 with the variant missing: the hook stays off and the log says so.

## Built files

| File | md5 | Size |
|---|---|---|
| `dsrr shader mod/bonfire_port/build/FRPG_SfxBnd_CommonEffects_ptdebonfire.ffxbnd.dcx` | c6b4e7bbc0a66110de6ef964fa26fb5a | 67342079 |
| `dlaa-native/.wt_bonfire/bin/Release/dsr_dlaa.dll` (ptde-bonfire e73cceb, from ptde-tone e565f4a; .wt_ptdetone is clean at e565f4a and its DLL is f8c6f97a, the installed one) | 61154f50e6cc3a0591f3999bb3d6d7af | 3273728 |
| vanilla `sfx/FRPG_SfxBnd_CommonEffects.ffxbnd.dcx` (unchanged, for reference) | 44628167aff2f4b2f299f70684080dd0 | 67445412 |

Per-effect md5s (dsr / ptde / ported) are in `bonfire_port/build/build_report.json`.

DLL change: `src/bonfire.cpp` and `include/bonfire.h`, `bonfire::Install` called in `EnsureStreamline` right after
`LoadConfig`, the menu row `bonfire.PTDEBonfire` in the new "Effects" category, and a row in
`docs/menu-settings.md`.
- With `PTDEBonfire=0`, or with the key or ini absent, no hook is installed.
- With `PTDEBonfire=1` and the variant file present, MinHook hooks KernelBase CreateFileW/A, GetFileAttributesW,
  GetFileAttributesExW, FindFirstFileW and FindFirstFileExW. Any path ending in
  `FRPG_SfxBnd_CommonEffects.ffxbnd.dcx` as its file name (any case, either slash, any folder form) is served from
  `FRPG_SfxBnd_CommonEffects_ptdebonfire.ffxbnd.dcx` in the same folder. This only happens when the variant
  exists in that folder; any other copy is left alone.

## Install (lead, after the user's OK)
1. Back up the current `dsr_dlaa.dll` (md5 f8c6f97a290cc426b8e2545ec45500d7), for example to
   `dlaa-native/backup_2026-11-22/dsr_dlaa.dll.f8c6f97a`.
2. Copy the new `dsr_dlaa.dll` (61154f50…) to the game root.
3. Copy `FRPG_SfxBnd_CommonEffects_ptdebonfire.ffxbnd.dcx` (c6b4e7bb…) to `<game>\sfx\`. It is a new file and
   overwrites no vanilla file. The vanilla `FRPG_SfxBnd_CommonEffects.ffxbnd.dcx` stays as it is.
4. Create `<game>\dsr_bonfire.ini`:
   ```
   [Bonfire]
   PTDEBonfire=1
   ```
   Without this file the default is 0, which gives vanilla DSR bonfires.

## Restore
- **PTDE bonfires off:** set `PTDEBonfire=0`, or delete `dsr_bonfire.ini`, then restart. With no hook, the game reads
  its own file.
- **Full removal:** delete `sfx\FRPG_SfxBnd_CommonEffects_ptdebonfire.ffxbnd.dcx` and `dsr_bonfire.ini`, then put
  back the f8c6f97a DLL. No vanilla game file was modified.

## In-game test plan
1. **Startup log.** `dsr_dlaa.log` should show `Bonfire: PTDEBonfire=1, 6/6 file hooks on; serving ...`, then at
   least one `Bonfire: CreateFileW ...FRPG_SfxBnd_CommonEffects.ffxbnd.dcx -> ..._ptdebonfire...` line.
   - If no redirect line appears, the game opened the bnd before the DLL loaded, or through another API. See Risks.
2. **Unlit bonfire** (for example a new one in Undead Burg): the PTDE sword-in-ash look, with embers and smoke.
3. **Light it:** the burst (90007) plays, then the lit flame for kindle level 1 (90001) and the lit firelight
   (90006).
   - Check the flame brightness and colour against DSR's.
   - Check that the firelight radius and flicker look right.
4. **Kindle** (at Firelink, for example): the kindle effect (90009) plays and the flame grows with each level
   (90002-90004).
5. **Rest** (90012), and **warp** away and back (90008).
6. **Toggle:** set Effects > Bonfire to 0 in the menu. The menu should say a restart is needed. Restart: DSR's
   bonfire is back and the log says `PTDEBonfire=0 ... (no file hook)`. Set it to 1 and restart: PTDE's is back.
7. **Look around:** other common effects (spells, hits, item glows) should look unchanged, since they are
   byte-identical entries.

## Risks
- **The redirect is untested in game.**
  - It assumes the game opens the bnd after `dsr_dlaa.dll` loads. The DLL loads on the game's first D3D11 or DXGI
    call, which is very likely before effect loading, but this is unconfirmed.
  - It also assumes the open goes through one of the six hooked APIs. The exe imports CreateFileW, CreateFileA,
    FindFirstFileW and GetFileAttributesW.
  - The log line in test 1 settles both.
  - Simplest fallback if the redirect never fires: the lead swaps the file itself. Back up the vanilla
    `FRPG_SfxBnd_CommonEffects.ffxbnd.dcx` (md5 44628167…) and copy the variant over it under the vanilla name. This
    gives no runtime toggle; restoring the backup is how you turn it off.
- **Brightness.** ColorMod is neutral (×1). DSR's own bonfire uses multipliers of 1 to 5, so PTDE's fire may look
  dimmer under DSR's tone mapping. `build_variant.py --mult M` rebuilds with a different multiplier.
- **Padding.** The converted effects carry 0 instead of 0xCDCDCDCD in the unused high halves. Gate C exercises
  only fxr1tool's own reader, so it is **unverified** whether the game tolerates 0 there. The ids say it should:
  0xCDCDCDCD is the MSVC debug-heap fill pattern, which suggests uninitialised padding that the game ignores.
- **Shared templates.** The shared templates 2020/2023/2101/2117 are DSR's versions. PTDE's bonfire may differ
  slightly where it uses them.
- **The variant is a full copy of the 67 MB bnd.** Any other mod that changes CommonEffects has to be rebuilt into
  the variant (`build_variant.py` reads the installed vanilla file).
- **FindFirstFile and `*` searches.** If the game ever enumerated `sfx\*.ffxbnd.dcx`, it would also see the variant
  file. No such enumeration is known.
- **fxr1tool** is compiled from Smithbox SoulsFormats FXR1 sources (downloaded to `D:\download\ref_fxr1`, audited:
  parsing only, no I/O or network) plus our own code. It is not a downloaded binary.

## Rebuild
```
cd "dsrr shader mod/bonfire_port/fxr1tool" && dotnet build -c Release -o bin   (FxrSrc = D:\download\ref_fxr1)
py -3 -I build_variant.py [--mult M] [--keep-dsr-light]                        (writes build/, never the game sfx/)
```
The other scripts in `bonfire_port/` are the investigation tools: extract, lsbnd, scan_ids, exe_scan, disasm,
callsites, lua50_consts, tae_events, msb_sfx, texcmp, texdiff, light_blocks and action_arity.
