# Restores the pre-temporal DLL (skin-sss 730aa2d, md5 00818bf4). Game must be closed.
$game = "D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED"
if (Get-Process DarkSoulsRemastered -ErrorAction SilentlyContinue) { Write-Error "Close the game first."; exit 1 }
Copy-Item "$game\dlaa-native\backup_2026-11-24\dsr_dlaa.pre_sssrtemporal_00818bf4.dll" "$game\dsr_dlaa.dll" -Force
"Restored: " + (Get-FileHash "$game\dsr_dlaa.dll" -Algorithm MD5).Hash.ToLower()
