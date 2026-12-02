#pragma once
// Split RC merge / bake / gather / composite (src/rc_merge.cpp, docs/rc-merge.md). The GPU passes run from the merge
// hook (rc::RegisterMerge, static initialiser). The lit-shader side of the composite (rc_composite.py,
// patch_shaders.py --rc-composite / --rc-lit-shadow) reads what OnSceneTargets binds:
//   PS t25  RGBA16F  rgb = RC cosine-weighted mean radiance in shading space, a = view depth (0 = no data)
//   PS t26  RGBA16F  x = sky visibility V in shading space, y = Vfar (visibility beyond the c0 interval, same
//                    encoding; -1 = no AO split here), z = effective upper-LOD weight of the gather (AO split, docs/rc-ao-design.md)
//   PS t20  RGBA8    tracer lit-shadow mask (rctrace::LitShadowView), half resolution, one frame old
//   PS b12  128 B    c0 (depth tolerance, blend, lit-shadow bound, magic 16384), c1..c4 reprojection rows,
//                    c5 NDC -> pixel, c6.x lit-shadow mask scale (0.5)
// Settings: dsr_rc.ini [RCMerge] (docs/rc-merge.md). Log lines: "[rc] [rcmerge] ...".
#include <d3d11.h>

namespace rc
{
// Call from the OMSetRenderTargets hook path (sssr::FilterTargets) once the main scene pass is known: binds the RC
// composite inputs for the lit pixel shaders when mainPass and a fresh history exists, unbinds them otherwise.
// Thread-safe (deferred contexts). Cheap: two or three PS binds per main-pass target change.
void OnSceneTargets(ID3D11DeviceContext* context, bool mainPass);

// Exact next-frame eye ([RCMerge] ExactEye, docs/rc-merge.md): the composite cb is written at frame N's TAA point
// with a predicted eye step. Command lists that recorded main-pass composite binds are tagged when finished; right
// before the first tagged list after frame N's TAA point executes on the immediate context, the cb is rewritten with
// the true step to frame N+1's eye (from frame N+1's TAA capture, recorded earlier). nextEye = null: not available.
void OnFinishCommandList(ID3D11DeviceContext* context, ID3D11CommandList* list);
void BeforeExecuteList(ID3D11DeviceContext* immediate, ID3D11CommandList* list, const float* nextEye);

// AO split (docs/rc-ao-design.md section 1): what the near AO must match from the last RC frame: CSGather's wanted c0
// cell per metre of view depth, RcParams.y (C0CellPixels, AdaptC0) * RcParams.z (2 / (m00 width)), and optionally
// LodOverlap ([RCMerge] LodOverlap). The lower LOD level is rcLevelForCell(wantedCellPerZ * z). False when RC
// compositing is not active (has not run for about half a second, Blend == 0, or debug views 8/9).
bool AoSplitConstants(float& wantedCellPerZ, float* lodOverlap = nullptr);
}

// [menu] Same as pressing the reload key (End): re-read [RCMerge] Blend / OcclusionStrength / BounceGain next frame.
namespace rcmerge
{
void RequestReload();
}
