# Undo the "PTDE for everything" batch (game CLOSED).
#   -Batch only : back to the Silver Knight pilot state (restore ptdeall lane: parts, chr, MTD bnds, shader bundle 4c68ffac)
#   default     : also undo the pilot (ptde_spec_restore.ps1: DLL 00818bf4, shaders 8c511b99, ini, SK albedos)
param([switch]$BatchOnly)
$ErrorActionPreference = 'Stop'
$mod = 'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED\dsrr shader mod'
if (Get-Process DarkSoulsRemastered -ErrorAction SilentlyContinue) { throw 'game is running; close it first' }
Push-Location (Join-Path $mod 'armor_spec_audit'); py -3 install_lanes.py restore ptdeall; Pop-Location
if (-not $BatchOnly) { & (Join-Path $mod 'ptde_spec_restore.ps1') }
'restored'
