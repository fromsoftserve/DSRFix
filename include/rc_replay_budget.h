#pragma once

#include <algorithm>
#include <cstdint>

// RC voxel caster replay: the stride actually used ([RCTrace] ReplayStride / ReplayMaxPerFrame, rc_voxel.cpp).
//
// OnCaster replays a caster draw when (its index among this context's draws of its cascade + frame) % stride == 0.
// ReplayStride alone makes the number of replays grow with the scene (1 of every 32 draws: 55 per frame in a
// normal view, about 300 in the 9.8k-draw Undead Burg view of 2026-11-22). ReplayMaxPerFrame bounds it: the stride
// grows so that about that many draws are picked per frame; every draw is still replayed once per stride frames
// (occupancy persists between replays, so the only effect is how fast newly scrolled-in bricks fill).
//   budget 0  -> always iniStride (the behaviour before the key existed).
//   needed    =  ceil(seenLastFrame / budget), never below iniStride.
//   hysteresis:  the stride only moves when it must grow, or when the needed stride fell below 3/4 of it, and it
//                lands on a multiple of 8, so a draw count that wobbles by a few draws does not restart the
//                rotation every frame.
namespace rcv
{
inline constexpr uint32_t kReplayStrideMax = 4096;

inline uint32_t ReplayStrideFor(uint32_t iniStride, uint32_t budget, uint32_t seenLastFrame, uint32_t current)
{
    iniStride = std::clamp<uint32_t>(iniStride, 1u, kReplayStrideMax);
    if (budget == 0)
        return iniStride;
    const uint32_t needed = std::clamp<uint32_t>((seenLastFrame + budget - 1) / budget, iniStride, kReplayStrideMax);
    if (needed == iniStride && current <= iniStride)
        return iniStride;
    const auto up8 = [&](uint32_t v) { return std::clamp<uint32_t>((v + 7u) & ~7u, iniStride, kReplayStrideMax); };
    if (current < needed)
        return up8(needed);                 // over budget: grow now
    if (uint64_t(needed) * 4u < uint64_t(current) * 3u)
        return up8(needed);                 // well under budget: come back down
    return std::clamp<uint32_t>(current, iniStride, kReplayStrideMax);
}
}
