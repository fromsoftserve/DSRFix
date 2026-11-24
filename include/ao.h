#pragma once

#include <d3d11.h>
#include <filesystem>
#include <string>

// Stand-alone AO replacing the game's MiniEngine-style SSAO chain (docs/rc-ao-design.md, phase P1).
// dsr_rc.ini:
//   [AO]
//   Enabled=0          ; 1 = our AO into the game's t8 texture (the game's Render1 / BlendOut / BlurUpsample skipped);
//                      ; 0 = the game's chain. Re-read every 120 frames, so it can be switched while playing.
//   Radius=1.5         ; metres (3D distance of an occluder)
//   MaxRadius=0.35     ; screen radius cap, fraction of the screen height (binds near the camera: the radius in
//                      ; metres shrinks there)
//   Slices=2           ; directions per pixel (the cost of the main pass is about slices x steps)
//   Steps=4            ; per side of each slice. 2 x 4 vs 1 x 8: same cost, less noise (rc_merge_test)
//   ThicknessMin=0.15  ; occluder thickness = ThicknessMin + ThicknessScale * depth (the RC tracer's model)
//   ThicknessScale=0.03
//   Power=1            ; AO^Power
//   Strength=1         ; lerp(1, AO, Strength)
//   BlurTolerance=0.05 ; depth-aware blur: relative depth difference with zero weight
//   FadeDistance=200   ; AO fades to none over the last quarter of this distance (m; 0 = no fade; 24-bit depth
//                      ; makes far flat ground read slightly occluded, 0.94 at 120 m in rc_merge_test)
//   MipOffset=3.3      ; a sample o px away reads depth mip floor(log2(o) - MipOffset), 0..4 (XeGTAO's 3.3: mip 0
//                      ; below ~20 px, mip 4 from ~160 px). 32 = always full-res depth (the first P1 build, slower)
//   NearSplit=1        ; P2, while RC runs: t8.G / B = AO within RC's c0 interval t0 / 2 t0 (its two LOD levels; RC
//                      ; gives the rest as Vfar = V / V0 in t26.y, for the patched lit shaders: lerp(G, B, w) x Vfar).
//                      ; R is unchanged by it. 0 (or RC off) = the P1 output (G = R, B = 1), Vfar off (t26.y = -1)
//   NearSteps=3        ; samples per side on one extra near slice, one per octave inward from 2 t0. rc_merge_test
//                      ; corner, vs 32: 3 within 0.025, 2 within 0.1 (too bright)
//   FamilyB=1          ; P3: also give the patched family B programs (no AO in vanilla) our AO at PS t28, on their
//                      ; hemisphere ambient. 0 = family B vanilla (live A/B). Needs a bundle with --rc-ao-b
//   PlayerLight=1      ; player-attached light (patch_shaders.py --player-ao, family A clustered loop): its diffuse x
//   PlayerLightSpec=0.5; lerp(1, AO, PlayerLight), its specular x lerp(1, AO, PlayerLightSpec), AO = the lit shader's
//                      ; t8.R (ours or the game's SSAO, off with the game's AO setting). 0 / 0 = no tag = vanilla.
//                      ; Live (same re-read as Enabled), independent of Enabled. Tag: rc_voxel.cpp OnLightWrite
// Cost at 2560x1440 (rc_merge_test --bench-ao; near scene / far scene, 45% sky): 2 x 4 about 1.47 / 0.84 ms, 2 x 8
// about 2.2 / 1.28 ms, 1 x 8 about 1.35 / 0.78 ms (P1: about 3.1 / 1.56). Each sample is a fixed cost (fetch + maths).
// The near split adds about 0.8 / 0.45 ms at NearSteps 3 (main +0.55 / +0.3, split blur +0.2 / +0.15).
// The game's SSAO_PrepareDepthBuffers1 still runs (its input is the scene depth we read).
namespace ao
{
using LogFn = void (*)(const std::string&);
// Camera projection of the last DLAA-evaluated frame: m00, m11, m22, m32. False if none yet.
using ProjectionFn = bool (*)(float out[4]);

enum class GamePass { Prepare, Render, BlendOut, BlurUpsample, Other };

void Configure(const std::filesystem::path& root, LogFn log, ProjectionFn projection);
// From the compute-shader Dispatch hook, before the game's dispatch of one of its SSAO passes, on the recording
// context. True: skip the game's dispatch (ours replaced it).
bool BeforeGamePass(ID3D11DeviceContext* context, GamePass pass);
// For RC (any thread): our AO ran with the near split within the last 500 ms (RC then writes Vfar).
bool SplitActive();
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
