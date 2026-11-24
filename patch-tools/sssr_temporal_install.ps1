# Installs the SSSR temporal-accumulation DLL (sssr-temporal 19c5805, md5 abe93d74). Game must be closed.
$game = "D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED"
$bk = "$game\dlaa-native\backup_2026-11-24"
if (Get-Process DarkSoulsRemastered -ErrorAction SilentlyContinue) { Write-Error "Close the game first."; exit 1 }
$live = (Get-FileHash "$game\dsr_dlaa.dll" -Algorithm MD5).Hash.ToLower()
if (-not $live.StartsWith("00818bf4")) { Write-Error "Live DLL is $live, expected 00818bf4 (skin-sss 730aa2d). Not touching it."; exit 1 }
Copy-Item "$bk\dsr_dlaa.sssr_temporal_abe93d74.dll" "$game\dsr_dlaa.dll" -Force
"Installed: " + (Get-FileHash "$game\dsr_dlaa.dll" -Algorithm MD5).Hash.ToLower()
