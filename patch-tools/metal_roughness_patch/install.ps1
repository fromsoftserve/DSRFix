# Copies the built patched files into the game:
#   build\FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx -> shader\   (patch_shaders.py)
#   build\Mtd.mtdbnd.dcx                       -> mtd\      (patch_mtd.py, only if built)
# Vanilla copies are kept in .\original and checked by hash first.
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$files = @(
    @{ name = 'FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx'; dir = 'shader'; vanilla = '7CAE8639EAC1AD3E78A7F6189CE1570F'; required = $true },
    @{ name = 'Mtd.mtdbnd.dcx';                       dir = 'mtd';    vanilla = '4D35E6F2377EECA3A246692B969E98C7'; required = $false }
)
foreach ($f in $files) {
    $built = Join-Path $here "build\$($f.name)"
    $orig  = Join-Path $here "original\$($f.name)"
    $game  = Join-Path $here "..\..\$($f.dir)\$($f.name)" | Resolve-Path
    if (-not (Test-Path $built)) {
        if ($f.required) { throw "No build found for $($f.name). Run patch_shaders.py first." }
        Write-Host "Skipping $($f.name) (not built)"; continue
    }
    if ((Get-FileHash $orig -Algorithm MD5).Hash -ne $f.vanilla) { throw "original\$($f.name) is not the vanilla file; refusing." }
    Copy-Item $built $game -Force
    if ((Get-FileHash $game -Algorithm MD5).Hash -ne (Get-FileHash $built -Algorithm MD5).Hash) { throw "copy of $($f.name) failed hash check" }
    Write-Host "Installed $($f.name) -> $game"
}
# PTDE spec-mask parts archives (ptde_spec.py pack), tracked by original\parts_manifest.json
$manifest = Join-Path $here 'original\parts_manifest.json'
if ((Test-Path $manifest) -and (Test-Path (Join-Path $here 'build\parts'))) {
    $m = Get-Content $manifest -Raw | ConvertFrom-Json
    $n = 0
    foreach ($p in $m.PSObject.Properties) {
        $built = Join-Path $here "build\parts\$($p.Name)"
        $game  = Join-Path $here "..\..\parts\$($p.Name)"
        if (-not (Test-Path $built)) { continue }
        $cur = (Get-FileHash $game -Algorithm MD5).Hash
        $ok = @($p.Value.vanilla, $p.Value.built) + @($p.Value.prior | Where-Object { $_ }) | ForEach-Object { $_.ToUpper() }
        if ($ok -notcontains $cur) {
            throw "parts\$($p.Name) is neither vanilla nor our build (modified elsewhere?); refusing."
        }
        Copy-Item $built $game -Force
        if ((Get-FileHash $game -Algorithm MD5).Hash -ne $p.Value.built.ToUpper()) { throw "copy of $($p.Name) failed hash check" }
        $n++
    }
    Write-Host "Installed $n PTDE spec-mask parts archives"
}
Write-Host "Revert with uninstall.ps1"
