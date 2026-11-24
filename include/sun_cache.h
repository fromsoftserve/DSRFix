#pragma once

#include <d3d11.h>
#include <filesystem>
#include <string>

// Far-cascade cache for the sun shadow atlas (2026-11-22, write-up: "dsrr shader mod/far-cascade-cache.md").
//
// The sun shadow pass draws four cascades into the quadrants of one atlas, every frame. With the 600 m shadow reach
// the far quadrants hold thousands of caster draws in open views. This module redraws a cached cascade only every
// FarCascadeInterval frames. On the frames in between it
//   - skips the game's caster draws of that quadrant (and the two-sided back-face replays that ride on them), and
//   - draws the cascade's depth, kept in a texture of its own since the last update, back into the quadrant with one
//     full-screen depth-writing pass, REPROJECTED from the matrix it was rendered with to this frame's matrix.
// Receivers are not touched: they sample the atlas with the game's live matrices as always (cascaded and
// single-matrix lit shaders, PCSS, fog, RC all unchanged). The reprojection is exact per light ray because the
// game's cascade matrices keep uv constant along the light direction (include/sun_cache_math.h); what it adds is one
// resampling step of the cached depth (at most about one cached texel).
//
// The transform between the cached and the live frame needs the shift of the game's caster-space origin. It is
// measured, not assumed: static casters (same vertex + index buffer, unchanged rotation) vote with the change of
// their local-to-world translation (VS cb0 gVC_LocalWorldMtxArray[0]). No clear majority = no reuse that frame.
//
// A cached cascade is redrawn early (never reused wrongly) when: the live cascade reaches more than FarCascadeSlack
// texels past the cached one (camera turned or moved), the texel density changed by more than FarCascadeMaxScale,
// the light direction changed (map change), the atlas changed, the origin vote failed, or nothing was drawn for
// 30 frames (loading). Everything in a cached cascade lags by up to FarCascadeInterval - 1 frames, moving
// characters and objects included.
//
// dsr_shadow.ini [Shadow], all re-read about every 2 s:
//   FarCascadeCache=0       ; 1 = cache the cascades in FarCascadeMask. 0 = off: the shadow pass is exactly as before
//   FarCascadeMask=8        ; bit per atlas quadrant (1 = nearest cascade, 2, 4, 8 = farthest)
//   FarCascadeInterval=4    ; frames from one redraw of a cached cascade to the next (two cached cascades alternate)
//   FarCascadeSlack=16      ; cached texels the live cascade may reach past the cached edge before a forced redraw
//   FarCascadeMaxScale=1.5  ; largest change of texel density (either way) before a forced redraw
//   FarCascadeBias=0        ; depth bias added to restored texels, in units of 1e-6 depth (0 = none)
//   FarCascadeStats=0       ; 1 = log the "[suncache]" line (draws per cascade, origin votes, cascade motion) with
//                           ; the cache off too
// Log: one "[suncache]" line every 600 presents while the cache or the stats are on.
namespace suncache
{
using LogFn = void (*)(const std::string&);
using ConstantsFn = bool (*)(ID3D11Buffer* buffer, void* out, size_t bytes); // core.cpp ConstantSnapshot
using SkinnedFn = bool (*)(ID3D11DeviceContext* context);                    // true = the bound caster is skinned

void Configure(const std::filesystem::path& root, LogFn log, ConstantsFn constants);
// Before every draw (from pshadow::OnDraw, on the recording thread). true = do not issue the game's draw nor the
// back-face replay: the cascade it targets is being restored from the cache this frame.
bool OnDraw(ID3D11DeviceContext* context, SkinnedFn skinned);
// Before the render targets of a context change or its state is cleared (shadow_scale.cpp), and before
// FinishCommandList (core.cpp): closes the cascade being recorded (captures it on redraw frames).
void OnTargetsChanging(ID3D11DeviceContext* context);
void OnFinish(ID3D11DeviceContext* context);
void OnPresent(ID3D11DeviceContext* immediate);

// While one exists on a thread, the calls above do nothing on it: for replays that bind their own targets
// (point-light cubes, RC voxel) and for this module's own passes.
bool Guarded(); // a Guard exists on this thread
class Guard
{
public:
    Guard();
    ~Guard();
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;
};
}
