#pragma once

#include <d3d11.h>
#include <cstdint>
#include <filesystem>
#include <string>

// Shadow-casting point lights: up to 4 depth cubes (one TextureCubeArray). Reads dsr_pointshadow.ini next to the DLL:
//   [PointShadow]
//   Enabled=1          ; 0 = off (default)
//   Size=512           ; cube face resolution
//   CascadeMask=15     ; sun cascades (atlas quadrants: bit0 0,0  bit1 x>0  bit2 y>0  bit3 both) whose caster draws are replayed
//   MaxDistance=30     ; tagged lights farther from the camera stay unshadowed
//   LogEvery=600       ; frames between status lines
//   SunTwoSided=1      ; back faces of the sun shadow casters also cast (needs Enabled=1), Shift+F4
//   SunTwoSidedCascades=15 ; live: cascades that get them
//   SunTwoSidedAlpha=1 ; live: alpha-tested casters (foliage, game PS bound) also get a CULL_FRONT replay with
//                      ; the game's PS (no distance cut)
//   SunTwoSidedFused=0 ; live: 1 = ONE draw per two-sided caster (the game's rasterizer state + a GS that emits
//                      ; each triangle within the cut a second time with two vertices swapped) instead of the
//                      ; game's draw plus a CULL_FRONT replay. Same rasterized triangles (burg40_test compares the
//                      ; depth maps), half the draw calls and no rasterizer-state changes.
//                      ; 2 = the same, and the GS stays bound from one caster to the next (no state change per
//                      ; caster); OnDraw takes it off before any draw that is not a fused caster
// F4 toggles the effect, F3 clears the cubes to (almost) 0: every tagged light must go dark.
//
// Pipeline (see pointshadow_patch.py for the shader side):
//  1. light buffer Unmap (immediate): the RC tracer's tagger (rc_voxel.cpp OnLightWrite; runs when pshadow is enabled
//     even with [RCTrace] LitShadows=0) picks up to 4 lights and writes byte 40 = channel, byte 44 = 'RCLV'. Then the
//     camera-relative position/radius of each tagged light goes to the GS constants (cube c = channel c).
//  2. every caster draw of the sun shadow pass is replayed once with our GS (4 instances, one per cube), which
//     recovers world positions through the inverse of the game's VP, projects each triangle to the six faces of
//     its cube (SV_RenderTargetArrayIndex = 6c + face) and drops triangles outside the light radius.
//  3. the cube array is bound at PS t19 wherever lightParamBuffer (t18) is bound; the patched clustered loop samples it.
//  4. double-buffered; at the swap the back array is reset to a copy of the static cache (map geometry per cube,
//     captured when a light gets a channel and every StaticRefresh frames, default 1800), and during the frame only
//     skinned casters are replayed into it.
namespace pshadow
{
using LogFn = void (*)(const std::string&);
using CameraFn = bool (*)(float out[3]);
using DrawThunk = void (*)(void* user);
// Copies the first `bytes` of the CPU-side contents last written to a constant buffer; false if unknown.
using ConstantsFn = bool (*)(ID3D11Buffer* buffer, void* out, size_t bytes);

void Configure(const std::filesystem::path& root, LogFn log, CameraFn camera, ConstantsFn constants);
bool Enabled();
bool HookDevice(ID3D11Device* device, ID3D11DeviceContext* immediate);
bool HookContext(ID3D11DeviceContext* context);

// Called from the existing hooks in core.cpp.
void OnMap(ID3D11DeviceContext* context, ID3D11Resource* resource, D3D11_MAP type, const D3D11_MAPPED_SUBRESOURCE* mapped);
void OnUnmap(ID3D11DeviceContext* context, ID3D11Resource* resource); // before the original Unmap
// Before the original draw. true = do not issue it: the far-cascade cache restores the cascade from its cache, or
// SunTwoSidedFused has already issued it through `draw` with the fused GS.
bool OnDraw(ID3D11DeviceContext* context, DrawThunk draw, void* user);
void OnPresent();

// --- Extension hooks for other modules (Split RC tracer, rc_voxel.cpp). They work whether or not point shadows
// are enabled. Callbacks run on the recording thread of `context` (deferred contexts record concurrently), before
// the original draw/Unmap, and must restore any state they change. nullptr clears.
struct CasterDraw
{
    ID3D11DeviceContext* context = nullptr;
    DrawThunk draw = nullptr; // replays the game's draw with whatever state is bound
    void* user = nullptr;
    UINT cascade = 0;         // atlas quadrant: bit0 x > 0, bit1 y > 0 (same as CascadeMask)
    D3D11_VIEWPORT viewport{}; // the game's (unscaled) viewport 0
};
using CasterFn = void (*)(const CasterDraw& draw);              // every draw while a sun shadow map is the DSV
using SceneDrawFn = void (*)(ID3D11DeviceContext* context);     // every other draw
using LightWriteFn = void (*)(uint8_t* data, UINT bytes);       // lightParamBuffer (t18) contents, before Unmap
void SetCasterCallback(CasterFn fn);
void SetSceneDrawCallback(SceneDrawFn fn);
void SetLightWriteCallback(LightWriteFn fn);
// true = a caster that can move (skinned character): replayed into the cubes every frame. Others go only into the
// static cache. Without a callback every caster counts as dynamic.
using DynamicCasterFn = bool (*)(ID3D11DeviceContext* context);
void SetDynamicCasterCallback(DynamicCasterFn fn);
// Called once from HookDevice (device creation, before the game creates resources), whether or not point shadows
// are enabled. The RC tracer installs its CreateInputLayout hook here (skinned-caster detection).
using DeviceFn = void (*)(ID3D11Device* device);
void SetDeviceCallback(DeviceFn fn);
// core.cpp's ConstantSnapshot (CPU copy of a constant buffer's last write); false before Configure or if unknown.
bool SnapshotConstants(ID3D11Buffer* buffer, void* out, size_t bytes);
// The game folder given to Configure (empty before it), for extension callbacks that read their own ini keys.
std::filesystem::path Root();
}
