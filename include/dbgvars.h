#pragma once
// QLOC renderer debug variables (2026-11-23; "dsrr shader mod/debug-reflection-settings.md",
// "dsrr shader mod/metal_roughness_patch/dsr_dbgvars.py").
//
// The retail exe still holds the m_dbg* table behind the stripped debug menu. This module writes chosen values into
// it from dsr_lights.ini [DebugVars], re-read live and re-asserted every 30 presents (so it also holds from launch on).
// Before touching memory it checks the exe's own m_dbg name table (RVA 0x1A2A160, stride 0x70, name wchar[] at +0,
// pointer at +0x68): the variable must be listed there under its name with a pointer equal to base + our RVA,
// otherwise nothing is written (other exe build).
//
// dsr_lights.ini [DebugVars]:
//   GIEnvLightMode=0   ; -1 = leave the game's value (1), 1 = GI probes for characters, 0 = characters use the legacy
//                      ; per-area env cubes (fed 3x; menu label "EnableChr_GIEnvLight")
// Log: "[dbgvars] ..." when a value is applied or the table check fails.
#include <filesystem>
#include <string>

namespace dbgvars
{
using LogFn = void (*)(const std::string&);
void Configure(const std::filesystem::path& root, LogFn log);
void OnPresent(); // present thread
} // namespace dbgvars
