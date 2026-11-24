# Foliage mode test install (2026-11-23). Close the game first.
#   - dsr_dlaa.dll  <- dlaa-native\.wt_foliage\bin\Release (branch foliage-mode = map-profiles 93d5961 + Foliage mode)
#   - shader\FRPG_FlverPBL_vpo_DX11.shaderbnd.dcx <- metal_roughness_patch\build (wind_patch.py: 192 wind VS get b5)
# Backups: dlaa-native\backup_2026-11-23\dsr_dlaa.19da37fb.dll; the vanilla VS bundle is metal_roughness_patch\original.
# Undo: foliage_mode_restore.ps1
$ErrorActionPreference = 'Stop'
$game = Split-Path -Parent $PSScriptRoot
if (Get-Process DarkSoulsRemastered -ErrorAction SilentlyContinue) { throw 'Close Dark Souls Remastered first.' }

$dll = Join-Path $game 'dlaa-native\.wt_foliage\bin\Release\dsr_dlaa.dll'
$vpo = Join-Path $PSScriptRoot 'metal_roughness_patch\build\FRPG_FlverPBL_vpo_DX11.shaderbnd.dcx'
$liveDll = Join-Path $game 'dsr_dlaa.dll'
$liveVpo = Join-Path $game 'shader\FRPG_FlverPBL_vpo_DX11.shaderbnd.dcx'
$backup = Join-Path $game 'dlaa-native\backup_2026-11-23'

$cur = (Get-FileHash $liveDll -Algorithm MD5).Hash
New-Item -ItemType Directory -Force $backup | Out-Null
$bak = Join-Path $backup ("dsr_dlaa.{0}.dll" -f $cur.Substring(0, 8).ToLower())
if (-not (Test-Path $bak)) { Copy-Item $liveDll $bak }
Write-Host "Live DLL $cur backed up -> $bak"

$vanillaVpo = Join-Path $PSScriptRoot 'metal_roughness_patch\original\FRPG_FlverPBL_vpo_DX11.shaderbnd.dcx'
if ((Get-FileHash $vanillaVpo -Algorithm MD5).Hash -ne '3F13B5BC5F7E40E84025D4892C56321F') { throw 'original vpo is not vanilla' }

Copy-Item $dll $liveDll -Force
Copy-Item $vpo $liveVpo -Force
Write-Host ("Installed DLL {0}" -f (Get-FileHash $liveDll -Algorithm MD5).Hash)
Write-Host ("Installed VS bundle {0}" -f (Get-FileHash $liveVpo -Algorithm MD5).Hash)
