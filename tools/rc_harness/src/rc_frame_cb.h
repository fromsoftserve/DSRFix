// RcFrame (b0) constant buffer as the probe core fills it (docs/rc-contract.md §7, shaders/rc/rc_frame.hlsl), built from
// the analytic scene camera. Shared by the probe fixture and the tracer suites.
#pragma once

#include "rc_contract.h"
#include "scene.h"

#include <array>
#include <cmath>
#include <cstdint>

namespace rch {

struct FrameConstants {
    float clipToWorld[16];
    float worldToClip[16];
    int32_t camCell[4];
    float camFrac[4];
    float proj[4];
    uint32_t screen[4];
    uint32_t frameInfo[4];
    float params[4];
    float camPos[4];
    float reserved[4];
};
static_assert(sizeof(FrameConstants) == 256, "RcFrame is 256 B (contract §7)");

// camera: camera-relative scene camera (position at the origin); camAbs: its absolute position.
inline FrameConstants makeFrameConstants(const scene::Camera& camera, const std::array<double, 3>& camAbs,
    float maxDistance, float c0Pixels, uint32_t lifetime, float historyKeep = 0.9f)
{
    FrameConstants k{};
    const auto vp = camera.viewProjection();         // clip = vp * (rel, 1)
    const auto inv = camera.inverseViewProjection(); // (rel, 1) ~ inv * clip
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) {
            k.clipToWorld[r * 4 + c] = inv[c * 4 + r]; // row_major, mul(v, M): M = transpose
            k.worldToClip[r * 4 + c] = vp[c * 4 + r];
        }
    for (int i = 0; i < 3; ++i) {
        const double cell = std::floor(camAbs[i] / double(contract::BaseCell));
        k.camCell[i] = int32_t(cell);
        k.camFrac[i] = float(camAbs[i] - cell * double(contract::BaseCell));
        k.camPos[i] = float(camAbs[i]);
    }
    const float sy = 1.0f / camera.tanHalfY(), sx = sy / camera.aspect();
    k.proj[0] = sx;
    k.proj[1] = sy;
    k.proj[2] = camera.farZ / (camera.farZ - camera.nearZ);
    k.proj[3] = -camera.farZ * camera.nearZ / (camera.farZ - camera.nearZ);
    const auto records = contract::recordsExtent(camera.width, camera.height);
    k.screen[0] = camera.width;
    k.screen[1] = camera.height;
    k.screen[2] = records[0];
    k.screen[3] = records[1];
    k.frameInfo[1] = lifetime;
    k.params[0] = maxDistance;
    k.params[1] = c0Pixels;
    k.params[2] = 2.0f / (sx * float(camera.width));
    k.params[3] = historyKeep;
    k.camPos[3] = camera.nearZ;
    return k;
}

} // namespace rch
