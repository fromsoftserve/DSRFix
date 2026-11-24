#pragma once
// Player light brightness (dsr_rc_trace.ini [RCTrace] PlayerLightStrength, live): pure helpers for
// rc_voxel.cpp OnLightWrite, header-only so tools/player_light_test can check them offline.
//
// lightParamBuffer (PS t18) entry, 48 bytes = 12 floats: [0..2] camera-relative position, [3] attenuation scale w
// (atten = sat(((R - d) * w)^3)), [4..6] RGB colour, [7] radius R, [8] flag p32, [9] used by some variants,
// [10..11] free (RCLV / PLAO tags).
#include <algorithm>
#include <cmath>
#include <cwchar>

namespace playerlight
{
inline constexpr float kMinStrength = 0.0f;
inline constexpr float kMaxStrength = 4.0f;

// Ini text -> strength: empty, unparsable or non-finite = 1 (vanilla); else clamped to 0..4.
inline float ParseStrength(const wchar_t* text)
{
    if (!text || !text[0])
        return 1.0f;
    wchar_t* end = nullptr;
    const float v = std::wcstof(text, &end);
    if (end == text || !std::isfinite(v))
        return 1.0f;
    return std::clamp(v, kMinStrength, kMaxStrength);
}

// Scales the RGB colour (floats 4..6) of one entry by k; nothing else is touched. k == 1 returns before any write
// (byte-identical, even under FTZ/DAZ), and so does a non-finite colour. k == 0 writes +0. True = scaled.
inline bool ScaleColour(float* entry, float k)
{
    if (k == 1.0f || !entry)
        return false;
    if (!std::isfinite(entry[4]) || !std::isfinite(entry[5]) || !std::isfinite(entry[6]))
        return false;
    for (int c = 4; c < 7; ++c)
        entry[c] = k == 0.0f ? 0.0f : entry[c] * k;
    return true;
}

// Hero placement (dsr_rc_trace.ini [RCTrace] PlayerLightPlace / PlayerLightBack / PlayerLightUp / PlayerLightSide,
// live, 2026-11-23): moves the player light by an offset in the camera's horizontal frame, anchored on the game's own
// entry (which sits in the character), so it stays at a fixed spot relative to the player, turns with the camera and
// is the same frame's position (no lag: the entry is camera-relative and written in this Unmap).
//   Back > 0: toward the camera (between camera and player); < 0: past the player (rim / back light).
//   Up: world up (+y). Side: across the view (sign = left/right, check in game).
// Offsets are clamped to kMaxOffset per axis and the total move to kMaxMove: the game builds its cluster light lists
// on the CPU from the original sphere, so a light moved far would be cut at cluster cell edges.
inline constexpr float kMaxOffset = 1.5f;
inline constexpr float kMaxMove = 2.0f;
inline constexpr float kMinHorizontal = 0.3f; // closer than this (camera pushed into the player): keep the last axis

struct Placement
{
    bool enabled = false;
    float back = 0.0f, up = 0.0f, side = 0.0f;
};

// Ini text -> offset in metres: empty / unparsable / non-finite = fallback; else clamped to +-kMaxOffset.
inline float ParseOffset(const wchar_t* text, float fallback)
{
    if (!text || !text[0])
        return fallback;
    wchar_t* end = nullptr;
    const float v = std::wcstof(text, &end);
    if (end == text || !std::isfinite(v))
        return fallback;
    return std::clamp(v, -kMaxOffset, kMaxOffset);
}

// Moves one entry (floats 0..2) by the placement. axis[2] = last horizontal camera->light direction (x, z), updated
// here; {0,0} = none yet. Returns false (no write) when disabled, all offsets 0, or the position is not finite.
inline bool PlaceLight(float* entry, const Placement& p, float axis[2])
{
    if (!entry || !p.enabled || (p.back == 0.0f && p.up == 0.0f && p.side == 0.0f))
        return false;
    if (!std::isfinite(entry[0]) || !std::isfinite(entry[1]) || !std::isfinite(entry[2]))
        return false;
    const float h = std::sqrt(entry[0] * entry[0] + entry[2] * entry[2]);
    if (h >= kMinHorizontal)
    {
        axis[0] = entry[0] / h;
        axis[1] = entry[2] / h;
    }
    else if (axis[0] == 0.0f && axis[1] == 0.0f)
    {
        axis[0] = 0.0f; // nothing known yet: treat +z as the view axis
        axis[1] = 1.0f;
    }
    // forward f = (ax, 0, az); side vector = (az, 0, -ax)
    float d[3] = { -p.back * axis[0] + p.side * axis[1], p.up, -p.back * axis[1] - p.side * axis[0] };
    const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (len > kMaxMove)
        for (float& c : d)
            c *= kMaxMove / len;
    for (int c = 0; c < 3; ++c)
        entry[c] += d[c];
    return true;
}
}
