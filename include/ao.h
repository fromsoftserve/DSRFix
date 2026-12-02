#pragma once

#include <cstdint>
#include <d3d11.h>
#include <filesystem>
#include <string>

// Stand-alone AO replacing the game's MiniEngine-style SSAO chain (docs/rc-ao-design.md, docs/cortao-integration.md).
// dsr_rc.ini:
//   [AO]
//   Enabled=0          ; 0 = the game's built-in SSAO chain;
//                      ; 1 = GTAO (mod visibility-bitmask AO into the game's t8 texture);
//                      ; 2 = CORTAO (Circular Occluder Ray-Traced AO, https://github.com/theagentd/CORTAO);
//                      ; 3 = LVF-AO (layered visibility field: screen-space near field x far field in the RC tracer's
//                      ;     voxel clipmap, docs/lvf-ao-port.md).
//                      ; Re-read immediately on menu write, and every 120 frames from disk.
//   Radius=1.5         ; metres (3D distance of an occluder; shared by GTAO and CORTAO)
//   Power=1            ; AO^Power (shared by GTAO and CORTAO)
//   Strength=1         ; lerp(1, AO, Strength) (shared by GTAO and CORTAO)
//   FadeDistance=200   ; AO fades to none over the last quarter of this distance (m; 0 = no fade; shared)
//   FamilyB=1          ; P3: also give the patched family B programs (no AO in vanilla) our AO at PS t28 (shared)
//   PlayerLight=1      ; player-attached light (patch_shaders.py --player-ao): diffuse AO strength (shared)
//   PlayerLightSpec=0.5; player-attached light specular AO strength (shared)
//
//   --- GTAO (Enabled=1) ---
//   MaxRadius=0.35     ; screen radius cap, fraction of the screen height
//   Slices=2           ; directions per pixel (cost is about slices x steps)
//   Steps=4            ; per side of each slice
//   ThicknessMin=0.15  ; occluder thickness = ThicknessMin + ThicknessScale * depth
//   ThicknessScale=0.03
//   BlurTolerance=0.05 ; depth-aware blur: relative depth difference with zero weight
//   MipOffset=3.3      ; depth mip floor(log2(o) - MipOffset), 0..4
//   NearSplit=1        ; P2, while RC runs: t8.G / B = AO within RC's c0 interval t0 / 2 t0
//   NearSteps=3        ; samples per side on one extra near slice, one per octave inward from 2 t0
//
//   --- LVF-AO (Enabled=3; also reads MaxRadius, ThicknessMin / Scale, BlurTolerance, MipOffset) ---
//   ; No RC split (2026-12-02; the split's one-frame-late composite ghosted while panning): t8 and Family B t28 carry
//   ; V_near x V_far of this frame, like GTAO / CORTAO carry full-range AO; RC keeps its own V. NearSplit is ignored.
//   LvfNearRadius=1.0  ; m: screen-space near field [0, t0) (the near split G / B cover it too; the shared Radius is not used)
//   LvfFarRadius=8     ; m: far field [t0, R_far] in the RC voxel clipmap (0 = near field only; needs [RCTrace] voxels)
//   LvfFarRays=2       ; rays per half-resolution pixel (1..4), cosine-distributed inside the near field's visible cone
//   LvfConeRatio=0.08  ; far field voxel level: voxel size <= max(0.25 m, t * ConeRatio)
//   LvfFarTemporal=0.1 ; far field history blend (lower = smoother, laggier)
//   LvfSlices=2        ; near field directions per pixel
//   LvfSteps=6         ; near field samples per side of each slice
//   LvfFeedsRC=1       ; far field on (needs the RC tracer's voxels): V_far folded into t8 / t28; 0 = near-only V_near
//
//   --- CORTAO (Enabled=2) ---
//   CortaoSamples=12           ; samples per pixel (4, 6, 8, 12, 16, 24, 32; unrolled shader permutation)
//   CortaoMaxScreenRadius=0.20 ; max screen-space radius as a fraction of screen height (0.01..0.5)
//   CortaoMipBias=-4.0         ; packed-pyramid mip level bias (-8..0; lower = sharper/slower, higher = faster)
//   CortaoSlopeCompensation=4.0; max occluder enlargement at grazing angles (1..16)
//   CortaoBackfaceThreshold=0.5; front/backface heuristic threshold (0..1)
//   CortaoBackfaceBoost=0.0    ; extra slope compensation on backfaces to reduce thin-wall light leak (0..1)
//   CortaoFilter=1             ; 0 = off, 1 = fast 5-tap prefilter (recommended with TAA), 2 = large 13-tap filter
//   CortaoFilterSymmetry=1     ; 1 = symmetrical kernel weights (sharper contact shadows), 0 = asymmetric (smoother)
//   CortaoFilterDepthSens=512  ; filter depth-slope sensitivity (0..2048; 0 disables depth test)
//   CortaoFilterNormalSens=128 ; filter normal sensitivity (0..512; 0 disables normal test)
//   CortaoTemporal=1           ; 1 = per-frame random seed (for TAA), 0 = static seed (no temporal flicker)
//
// The game's SSAO_PrepareDepthBuffers1 still runs (its input is the scene depth we read).
namespace ao
{
using LogFn = void (*)(const std::string&);
// Camera projection of the last effects-evaluated frame (TAA point): m00, m11, m22, m32. False if none yet.
using ProjectionFn = bool (*)(float out[4]);

enum class Mode : uint32_t { Vanilla = 0, Gtao = 1, Cortao = 2, Lvf = 3 };
enum class GamePass { Prepare, Render, BlendOut, BlurUpsample, Other };

void Configure(const std::filesystem::path& root, LogFn log, ProjectionFn projection);
// Request an immediate settings re-read on the next Prepare pass (called when the in-game menu writes [AO]).
void RequestReload();
// From the compute-shader Dispatch hook, before the game's dispatch of one of its SSAO passes, on the recording
// context. True: skip the game's dispatch (ours replaced it).
bool BeforeGamePass(ID3D11DeviceContext* context, GamePass pass);
// LVF-AO camera (immediate-context thread, from core.cpp's ExecuteCommandList hook, at every place rc::BeforeExecuteList
// is called): the next TAA capture's clipToWorld (the 64 bytes at its constant offset 928, stored transposed) and eye
// (offset 1248), `seq` its recording order. While [AO] Enabled=3 and the capture is new, shifts current -> previous
// and UpdateSubresource()s the DEFAULT LvfCamera cbuffer together with the RC voxel clipmap state, so the AO dispatches
// recorded on deferred contexts read this frame's camera when the list executes. clipToWorld / eye null: no capture
// (the last camera stays, counted in the "LVF camera" log line). Cheap no-op in the other modes.
void BeforeExecuteList(ID3D11DeviceContext* immediate, ID3D11CommandList* list, const float clipToWorld[16],
    const float eye[3], uint64_t seq);
// Mirror of rc::OnFinishCommandList: tracks deferred command lists that recorded LVF-AO passes for camera telemetry
// when ExecuteCommandList runs.
void OnFinishCommandList(ID3D11DeviceContext* deferred, ID3D11CommandList* list);
// LVF sync diagnostics (immediate-context thread, core.cpp ApplyDeferredTaa, before the TAA draw executes): checks that
// the AO lists executed since the last TAA point ran with this TAA capture's camera as current and the previous TAA
// point's camera as previous. Counted in the "LVF sync" log line. No-op unless [AO] Enabled=3.
void OnTaaPoint(uint64_t seq);
// For RC (any thread): our AO ran with the near split within the last 500 ms (RC then writes Vfar). GTAO NearSplit only;
// LVF-AO never splits.
bool SplitActive();
// For RC (any thread): LVF's full-res filtered far-field visibility (R16F, 1 = open) with its size. Always false since
// LVF-AO stopped splitting (its V_far is folded into t8 instead); kept for the RC t27 path (docs/lvf-ao-port.md).
bool LvfFarForRc(ID3D11ShaderResourceView*& srv, uint32_t& w, uint32_t& h);
// [AO] FadeDistance (m): CSPack fades Vfar back to V over the same range as our AO fades out.
float FadeDistance();
// [AO] Radius (m): CSGather gives levels whose t0 is not inside it V0 = 1 (our AO writes R there, no near AO).
float Radius();
// [AO] PlayerLight / PlayerLightSpec (0..1), for the player light tag (any thread).
void PlayerLightStrength(float& diffuse, float& specular);
// Family B AO (P3, patch_shaders.py --rc-ao-b; vanilla family B has no AO): from the OMSetRenderTargets hook. During
// the main scene pass, while our AO replaced the game's SSAO within the last 250 ms, binds our AO output (the game's
// SSAO texture, RGBA8: R = AO, A = 1) at PS t28; otherwise unbinds what it bound. Unbound t28 = vanilla family B.
void OnSceneTargets(ID3D11DeviceContext* context, bool mainPass);
}
