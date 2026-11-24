# Restores the vanilla FLVER pixel-shader archive and MTD archive from .\original.
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$files = @(
    @{ name = 'FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx'; dir = 'shader'; vanilla = '7CAE8639EAC1AD3E78A7F6189CE1570F' },
    @{ name = 'Mtd.mtdbnd.dcx';                       dir = 'mtd';    vanilla = '4D35E6F2377EECA3A246692B969E98C7' }
)
foreach ($f in $files) {
    $orig = Join-Path $here "original\$($f.name)"
    if (-not (Test-Path $orig)) { Write-Host "No original for $($f.name); skipping"; continue }
    $game = Join-Path $here "..\..\$($f.dir)\$($f.name)" | Resolve-Path
    if ((Get-FileHash $orig -Algorithm MD5).Hash -ne $f.vanilla) { throw "original\$($f.name) is not the vanilla file; refusing." }
    Copy-Item $orig $game -Force
    if ((Get-FileHash $game -Algorithm MD5).Hash -ne $f.vanilla) { throw "restore of $($f.name) failed hash check" }
    Write-Host "Restored vanilla $($f.name) -> $game"
}
$manifest = Join-Path $here 'original\parts_manifest.json'
if (Test-Path $manifest) {
    $m = Get-Content $manifest -Raw | ConvertFrom-Json
    $n = 0
    foreach ($p in $m.PSObject.Properties) {
        $orig = Join-Path $here "original\parts\$($p.Name)"
        $game = Join-Path $here "..\..\parts\$($p.Name)"
        if ((Get-FileHash $orig -Algorithm MD5).Hash -ne $p.Value.vanilla.ToUpper()) { throw "original\parts\$($p.Name) failed hash check; refusing." }
        if ((Get-FileHash $game -Algorithm MD5).Hash -eq $p.Value.vanilla.ToUpper()) { continue }
        Copy-Item $orig $game -Force
        $n++
    }
    Write-Host "Restored $n vanilla parts archives"
}
