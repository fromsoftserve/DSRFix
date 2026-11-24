// vol_harness: end-to-end tests through the implementer's src/vol_fog.cpp (vol::fog::Evaluate).
#pragma once

#include "shadow_fixture.h"

namespace vh
{
struct ModuleFrame
{
    const Fixture* f;
    UINT w, h;
    ShadowRig rig;
    Tex2D depth;  // R24G8 / R24_UNORM_X8 (the game's depth view)
    Tex2D colour; // R11G11B10 (the TAA input colour)
    ComPtr<ID3D11SamplerState> cmp;
    float clipToWorld[16]{};
    float eyeAbs[3]{};
    // Frame-wide ShadowColor stats the probe passes (vol::fog::Light::frame*); 0 draws = not available.
    uint32_t frameCascaded = 0;
    float frameRgbMax = 0.0f, frameWFrac = 0.0f;
    float extraX = 0.0f; // extra camera offset (m) on top of Run's jump counter
    ModuleFrame(const Fixture& f, UINT w, UINT h);
    void ResetColour(const std::vector<uint32_t>& r11g11b10);
    std::vector<uint32_t> Run(bool lightValid, const float* dir = nullptr, const float* shadowColor = nullptr, int mode = 0,
        bool bindAtlas = true, bool jump = true);
};
bool ModulePresent();
void ModuleInit();
void ModuleCompositeSuite();
void ModuleRobustSuite();
}
