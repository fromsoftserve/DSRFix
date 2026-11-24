# Undo foliage_mode_install.ps1: puts back DLL 19da37fb and the vanilla VS bundle. Close the game first.
$ErrorActionPreference = 'Stop'
$game = Split-Path -Parent $PSScriptRoot
if (Get-Process DarkSoulsRemastered -ErrorAction SilentlyContinue) { throw 'Close Dark Souls Remastered first.' }
Copy-Item (Join-Path $game 'dlaa-native\backup_2026-11-23\dsr_dlaa.19da37fb.dll') (Join-Path $game 'dsr_dlaa.dll') -Force
Copy-Item (Join-Path $PSScriptRoot 'metal_roughness_patch\original\FRPG_FlverPBL_vpo_DX11.shaderbnd.dcx') `
    (Join-Path $game 'shader\FRPG_FlverPBL_vpo_DX11.shaderbnd.dcx') -Force
Write-Host ("Restored DLL {0}, VS bundle {1}" -f (Get-FileHash (Join-Path $game 'dsr_dlaa.dll') -Algorithm MD5).Hash,
    (Get-FileHash (Join-Path $game 'shader\FRPG_FlverPBL_vpo_DX11.shaderbnd.dcx') -Algorithm MD5).Hash)
