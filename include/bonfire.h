#pragma once

#include <filesystem>
#include <string>

// PTDE bonfire fire (dsrr shader mod/bonfire-port.md). The game loads every bonfire effect (f0090000..f0090012)
// from sfx\FRPG_SfxBnd_CommonEffects.ffxbnd.dcx. With the toggle on, this module hooks the file-open / attribute
// / find APIs and serves sfx\FRPG_SfxBnd_CommonEffects_ptdebonfire.ffxbnd.dcx (the same bnd with only the bonfire
// effects replaced by PTDE's, converted to DSR's 64-bit layout) instead. With the toggle off no hook is
// installed, so the game reads its own file untouched. dsr_bonfire.ini, read once at startup:
//   [Bonfire]
//   PTDEBonfire=0   ; 1 = PTDE's bonfire fire, embers, kindle, rest and warp effects (needs the variant file)
namespace bonfire
{
using LogFn = void (*)(const std::string&);

// Reads dsr_bonfire.ini in `root` and, when enabled and the variant file exists, installs the redirect.
// Call once, as early as possible (before the game loads its common effects). Safe to call again (no-op).
void Install(const std::filesystem::path& root, LogFn log);

// When this module hooks CreateFileW (PTDEBonfire=1), every file name the game opens is passed to `observer`
// too (any thread, before the open) and true is returned. false = no hook here: the caller hooks CreateFileW
// itself (MinHook allows one hook per function).
bool SetCreateFileObserver(void (*observer)(const wchar_t* name));
}
