// vol_harness: a captured camera + synthetic atlas + ground-plane depth buffer, shared by the shadow, fog and bench suites.
#pragma once

#include "gpu.h"
#include "mirror.h"

namespace vh
{
struct ShadowRig
{
    const Fixture* f = nullptr;
    Scene scene;
    Atlas atlas;
    Tex2D atlasTex;          // 4096^2 R24G8_TYPELESS, SRV R24_UNORM_X8 (the game's format)
    std::vector<float> depth; // clip z/w per pixel, 1 = sky
    Tex2D depthTex;           // R32_FLOAT
    UINT width = 0, height = 0;
    double maxViewZ = 600.0;
    ~ShadowRig();
    bool Build(const Fixture& f, UINT w, UINT h);
    V3 Receiver(UINT x, UINT y) const;
};
std::vector<float> RunGate0(const ShadowRig& rig);
}
