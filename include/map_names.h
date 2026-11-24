#pragma once
// The game's maps (map/MapStudio/mAA_BB_CC_DD.msb), as the per-map settings profiles key them: "mAA_BB".
// Variants of one map (m12_00_00_01) share the mAA_BB key. m99 (test/menu maps) is left out on purpose.

#include <cstring>

namespace maps
{
struct MapInfo
{
    const char* key;  // "m10_01"
    const char* name; // shown in the menu
    int area, block;
};

// Menu order: roughly the order a first playthrough reaches them.
inline constexpr MapInfo kMaps[] = {
    { "m18_01", "Northern Undead Asylum", 18, 1 },
    { "m10_02", "Firelink Shrine", 10, 2 },
    { "m10_01", "Undead Burg & Parish", 10, 1 },
    { "m10_00", "The Depths", 10, 0 },
    { "m14_00", "Blighttown & Quelaag's Domain", 14, 0 },
    { "m15_00", "Sen's Fortress", 15, 0 },
    { "m15_01", "Anor Londo", 15, 1 },
    { "m11_00", "Painted World of Ariamis", 11, 0 },
    { "m12_00", "Darkroot Garden & Basin", 12, 0 },
    { "m12_01", "Royal Wood & Oolacile (DLC)", 12, 1 },
    { "m16_00", "New Londo Ruins & Valley of Drakes", 16, 0 },
    { "m13_00", "The Catacombs", 13, 0 },
    { "m13_01", "Tomb of the Giants", 13, 1 },
    { "m13_02", "Great Hollow & Ash Lake", 13, 2 },
    { "m14_01", "Demon Ruins & Lost Izalith", 14, 1 },
    { "m17_00", "Duke's Archives & Crystal Caves", 17, 0 },
    { "m18_00", "Kiln of the First Flame", 18, 0 },
};
inline constexpr int kMapCount = static_cast<int>(sizeof(kMaps) / sizeof(kMaps[0]));

inline const MapInfo* Find(int area, int block)
{
    for (const MapInfo& m : kMaps)
        if (m.area == area && m.block == block)
            return &m;
    return nullptr;
}

inline const MapInfo* Find(const char* key)
{
    if (!key)
        return nullptr;
    for (const MapInfo& m : kMaps)
        if (std::strcmp(m.key, key) == 0)
            return &m;
    return nullptr;
}
} // namespace maps
