#pragma once
// Live sun direction offset: rewrites lightDegRotX / lightDegRotY of every ShadowBank row in the DrawParam tables
// the game holds in memory (raw PARAM blobs, type string "SHADOW_BANK" at +0xC, 44-byte rows: s16 X @0, s16 Y @2).
// The offset is added to each row's own value, so the current area's sun turns by it; 0/0 writes the originals back.
//
// dsr_shadow.ini [SunDir]: PitchOffset (deg, added to lightDegRotX, result clamped to -89..89),
// YawOffset (deg, added to lightDegRotY, wrapped to -180..179). Live: re-read about every 0.5 s; known tables are
// re-applied then, a full memory scan for tables runs on an offset change and every 10 s while an offset is non-zero.
// Every scan logs the active rows as "row id: X/Y -> X'/Y'" so a matching angle can be baked into the DrawParam.

#include <filesystem>
#include <string>

namespace sundir
{
using LogFn = void (*)(const std::string&);
void Configure(const std::filesystem::path& root, LogFn log); // starts the worker thread
}
