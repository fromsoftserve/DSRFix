DARK SOULS REMASTERED - shader and effects mod, drop-in build 2026-11-22
=========================================================================

This archive holds everything needed to run the game with this mod exactly as
configured for this build: the effect DLL and its loader chain, the effect
settings (dsr_*.ini), the modified shaders, and the changed materials, models,
maps and params the effects need.

It ALSO CONTAINS THE FILES OF THE "Dark Souls Re-Remastered" RC4 MOD (about
7 GB of maps, characters, objects and equipment), as installed underneath this
mod, part of them modified further by it. This build is meant to replace a
vanilla Steam install; you do not need to install RC4 separately.


1. BACK UP FIRST
----------------
The archive overwrites game files. Before installing, copy your whole game
folder somewhere safe; restoring that copy is the cleanest way back.

Steam "Verify integrity of game files" (Library > right-click DARK SOULS
REMASTERED > Properties > Installed Files) restores every vanilla file that was
overwritten. It does NOT delete files the mod added. After a verify, delete
these files from the game folder so the mod no longer loads:

    d3d11.dll  dxgi.dll  dsr_dlaa.dll
    sl.common.dll  sl.dlss.dll  sl.interposer.dll  nvngx_dlss.dll
    dsr_*.ini  dsr_dlaa.log  sl.log
    the _DSRR_README_and_Redist folder

Extra map/object/character archives added by RC4 also stay behind after a
verify; restore your backup if you want a byte-for-byte vanilla folder.


2. INSTALL
----------
Close the game. Copy or extract EVERYTHING in this archive straight into the
folder that contains DarkSoulsRemastered.exe (for example
...\steamapps\common\DARK SOULS REMASTERED\). Answer "yes" / "replace" to every
overwrite prompt. Keep the folder structure (map\, obj\, chr\, parts\, ...).
There is no installer.


3. IF THE GAME DOES NOT START
-----------------------------
The DLLs need the Microsoft Visual C++ 2015-2022 x64 runtime (version 14.44 or
newer). Run _DSRR_README_and_Redist\vc_redist.x64.exe, install or repair it,
and start the game again.


4. GPU REQUIREMENTS
-------------------
An NVIDIA RTX graphics card with a current driver is required.

- DLAA (anti-aliasing through NVIDIA DLSS) needs an RTX card.
- The other effects need that same path too: the mod installs its rendering
  hooks only after NVIDIA Streamline and DLSS have initialised. On a GPU or
  driver where that fails (AMD, Intel, GTX, old driver), the game is designed to
  start normally, but DLAA and almost all effects (global illumination,
  reflections, ambient occlusion, volumetric fog, planar-reflection fixes,
  point-light shadows) stay off. That case is untested: the modified shaders
  and the RC4 content still load without the effects, and they may look wrong.
- DLAA is OFF at game start in this configuration (press F9 to toggle it); the
  effects run on top of the game's own anti-aliasing. The RTX/Streamline
  requirement applies either way.


5. IN-GAME MENU
---------------
Press the ` ~ key (the key left of 1 on a US keyboard) to open the settings
menu; press it again or Esc to close. Most changes apply immediately and are
saved to the dsr_*.ini files. The menu key can be changed with Hotkey= in
dsr_menu.ini (a Windows virtual-key code; 192 is ` ~).


6. FEATURES
-----------
- Radiance-cascade global illumination (bounce light) with an off-screen voxel
  tracer; player-light ambient occlusion
- Screen-space reflections (SSSR) with roughness-aware blur
- Ambient occlusion
- Volumetric fog with sun shafts (with a cap on over-saturated sun colours)
- Soft (PCSS) sun shadows, higher-resolution shadow maps and two-sided sun
  shadow casters
- Planar (water/floor) reflections at full resolution with clip-plane and sky
  bleed fixes
- Exposure offset (+2 EV); an optional GT7-style tone curve, off by default
  (Curve=0 in dsr_tonemap.ini, or in the menu)
- Parallax occlusion mapping on most map geometry (patched shaders)
- Material fixes: object materials moved onto the remaster's material system,
  a sun light-leak fix in the Depths
- DLAA anti-aliasing via NVIDIA DLSS (off at start, F9)
- Point-light cube shadows are included but switched off (dsr_pointshadow.ini
  MaxDistance=0)


7. RC4 CONTENT
--------------
This archive includes files of the Dark Souls Re-Remastered RC4 mod by its
respective authors, as installed under this mod (some of them modified by this
mod). All credit for that content goes to them.


Logs: the mod writes dsr_dlaa.log and sl.log into the game folder. They grow
over time and can be deleted while the game is closed.
