# PTDE spec mode + Silver Knight PTDE albedo pilot (2026-11-24). Run with the game CLOSED.
#   DLL     dlaa-native/.wt_ptdespec (ptde-spec c9c3375, on skin-sss 730aa2d)  md5 e1b6bf3c
#   shaders metal_roughness_patch/build/variants/fpo_ptdespec.dcx (live 8c511b99 + ptde_specmode_patch.py)  md5 4c68ffac
#   ini     dsr_lights.ini [Gloss] MetalGloss=2 MetalDiffuse=1 PtdeSpec=2.5 PtdeGamma=2.2  (PtdeSpec 0 = previous look)
#   SK      armor_spec_audit/install_lanes.py install sk   (11 archives, PTDE-level albedos)
# Undo: ptde_spec_restore.ps1
$ErrorActionPreference = 'Stop'
$game = 'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED'
$mod = Join-Path $game 'dsrr shader mod'
$lanes = Join-Path $mod 'armor_spec_audit'
if (Get-Process DarkSoulsRemastered -ErrorAction SilentlyContinue) { throw 'game is running; close it first' }
$dll = Join-Path $game 'dsr_dlaa.dll'
$fpo = Join-Path $game 'shader\FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx'
$ini = Join-Path $game 'dsr_lights.ini'
$h = { param($p) (Get-FileHash $p -Algorithm MD5).Hash.ToLower() }
# every check before anything is copied
if ((& $h $dll) -ne '00818bf413a5c636e3cd5b825780018b') { throw 'live DLL is not 00818bf4; rebuild on the live branch' }
if ((& $h $fpo) -ne '8c511b99225a1f1c8a89a416a1e113c2') { throw 'live fpo bundle is not 8c511b99; re-run ptde_specmode_patch.py on it' }
Push-Location $lanes
$chk = py -3 install_lanes.py check sk
Pop-Location
if ($chk -notmatch 'changed since build: \[\]') { throw "SK lane check failed: $chk" }
if (-not (Select-String -Path $ini -Pattern '^\[Gloss\]' -Quiet)) { throw 'no [Gloss] section in dsr_lights.ini' }

$bk = Join-Path $game 'dlaa-native\backup_2026-11-24'
New-Item -ItemType Directory -Force $bk | Out-Null
Copy-Item $dll (Join-Path $bk 'dsr_dlaa.pre_ptdespec_00818bf4.dll')
Copy-Item $fpo (Join-Path $bk 'FRPG_FlverPBL_fpo_DX11.shaderbnd.pre_ptdespec_8c511b99.dcx')
Copy-Item $ini (Join-Path $bk 'dsr_lights.pre_ptdespec.ini')
Copy-Item (Join-Path $game 'dlaa-native\.wt_ptdespec\bin\Release\dsr_dlaa.dll') $dll
Copy-Item (Join-Path $mod 'metal_roughness_patch\build\variants\fpo_ptdespec.dcx') $fpo
if ((& $h $dll) -ne 'e1b6bf3c4c619919ee906fe650350b88') { throw 'DLL copy mismatch' }
if ((& $h $fpo) -ne '4c68ffac117426d111a5b932a8a42727') { throw 'fpo copy mismatch' }

# [Gloss] keys: drop old copies, write the test values right after the section header
$want = [ordered]@{ MetalGloss = '2'; MetalDiffuse = '1'; PtdeSpec = '2.5'; PtdeGamma = '2.2' }
$out = New-Object System.Collections.Generic.List[string]
$sec = ''
foreach ($line in Get-Content $ini) {
    if ($line -match '^\[(.+)\]') { $sec = $Matches[1] }
    if ($sec -eq 'Gloss' -and $line -match '^(\w+)=' -and $want.Contains($Matches[1])) { continue }
    $out.Add($line)
    if ($line -eq '[Gloss]') { foreach ($k in $want.Keys) { $out.Add("$k=$($want[$k])") } }
}
Set-Content $ini $out
foreach ($k in $want.Keys) { if (-not (Select-String -Path $ini -Pattern "^$k=$([regex]::Escape($want[$k]))$" -Quiet)) { throw "ini key $k not written" } }

Push-Location $lanes; py -3 install_lanes.py install sk; Pop-Location
'installed: DLL e1b6bf3c, fpo 4c68ffac, [Gloss] MetalGloss=2 MetalDiffuse=1 PtdeSpec=2.5 PtdeGamma=2.2, SK albedo lane'
