# Builds Setup.exe (self-contained, single-file, win-x64, .NET 8.0.19 runtime from the local NuGet cache).
# Output: ..\release\DSRR-Setup\Setup.exe   (only Setup.exe is copied - payload\ is left alone)
param(
    [string]$Configuration = "Release",
    [string]$OutDir = (Join-Path $PSScriptRoot "..\release\DSRR-Setup")
)
$ErrorActionPreference = "Stop"
$proj    = Join-Path $PSScriptRoot "DsrrSetup.csproj"
$staging = Join-Path $PSScriptRoot "bin\publish"

if (Test-Path $staging) { Remove-Item $staging -Recurse -Force }
dotnet publish $proj -c $Configuration -r win-x64 --self-contained true `
    -p:PublishSingleFile=true -p:RuntimeFrameworkVersion=8.0.19 -o $staging --nologo
if ($LASTEXITCODE -ne 0) { throw "dotnet publish failed ($LASTEXITCODE)" }

$exe = Join-Path $staging "Setup.exe"
if (-not (Test-Path $exe)) { throw "Setup.exe not produced" }
New-Item -ItemType Directory -Force $OutDir | Out-Null
Copy-Item $exe (Join-Path $OutDir "Setup.exe") -Force
$out = Get-Item (Join-Path $OutDir "Setup.exe")
"Built {0} ({1:N1} MB)  sha256 {2}" -f $out.FullName, ($out.Length / 1MB), (Get-FileHash $out.FullName -Algorithm SHA256).Hash
