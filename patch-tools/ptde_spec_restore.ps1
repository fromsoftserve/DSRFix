# Undo ptde_spec_install.ps1 (game CLOSED): DLL 00818bf4, fpo 8c511b99, dsr_lights.ini from the pre-install copy,
# SK albedos back to the brightened (sk_bright) state via install_lanes.py restore sk.
$ErrorActionPreference = 'Stop'
$game = 'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED'
if (Get-Process DarkSoulsRemastered -ErrorAction SilentlyContinue) { throw 'game is running; close it first' }
$bk = Join-Path $game 'dlaa-native\backup_2026-11-24'
Copy-Item (Join-Path $bk 'dsr_dlaa.pre_ptdespec_00818bf4.dll') (Join-Path $game 'dsr_dlaa.dll')
Copy-Item (Join-Path $bk 'FRPG_FlverPBL_fpo_DX11.shaderbnd.pre_ptdespec_8c511b99.dcx') (Join-Path $game 'shader\FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx')
$ini = Join-Path $game 'dsr_lights.ini'
Copy-Item (Join-Path $bk "dsr_lights.pre_ptdespec.ini") $ini
Push-Location (Join-Path $game 'dsrr shader mod\armor_spec_audit'); py -3 install_lanes.py restore sk; Pop-Location
'restored'
