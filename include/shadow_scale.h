#pragma once

#include <d3d11.h>
#include <filesystem>
#include <string>

// Sun shadow-map upscaler. Reads dsr_shadow.ini next to the DLL:
//   [Shadow]
//   Scale=2        ; 1 = log only (no change), 2 = double, 4 = quadruple (clamped to 16384)
//   MinSize=512    ; smallest power-of-two depth texture treated as a shadow map
//   LogLimit=64    ; max per-category log lines
// Shadow maps are depth+SRV textures with power-of-two width and height. They are created
// Scale x larger, and every viewport/scissor set while one is the bound DSV is scaled to match.
// DSR's shadow shaders sample in UV space with immediate-offset PCF, so they need no change.
namespace shadow
{
using LogFn = void (*)(const std::string&);

void Configure(const std::filesystem::path& root, LogFn log);
bool HookDevice(ID3D11Device* device);
bool HookContext(ID3D11DeviceContext* context);
// True while a shadow map is the bound DSV on this context; *viewport gets the game's (unscaled) viewport 0.
// *scale gets the resolution scale of the bound map (hardware texels per game texel).
// The original (unhooked) calls, for a per-draw replay that binds its own targets and viewport around one draw and
// then puts back exactly what the hardware had (viewports read with RawGetViewports, targets with OMGetRenderTargets).
// The hooks' bookkeeping (this module's scale state, the SSSR / RC / PCSS target filters, the far-cascade cache, the
// profiler) never sees the excursion, which is what it is: the game's targets are bound before and after.
void RawSetTargets(ID3D11DeviceContext* context, UINT count, ID3D11RenderTargetView* const* rtvs,
    ID3D11DepthStencilView* dsv);
void RawSetUavTargets(ID3D11DeviceContext* context, UINT uavCount, ID3D11UnorderedAccessView* const* uavs);
void RawSetViewports(ID3D11DeviceContext* context, UINT count, const D3D11_VIEWPORT* viewports);
void RawGetViewports(ID3D11DeviceContext* context, UINT* count, D3D11_VIEWPORT* viewports);

bool ShadowBound(ID3D11DeviceContext* context, D3D11_VIEWPORT* viewport, UINT* scale = nullptr);
// A non-shadow depth texture rendered at scale x the game's size (reflect_scale.cpp): the game's viewports and
// scissors are scaled while it is the bound DSV. scale 0 unregisters.
void SetDepthScale(ID3D11Resource* depth, UINT scale);
}
