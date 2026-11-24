#pragma once
// Split RC tracer: per-frame passes (src/rc_trace.cpp), registered with rc::RegisterTrace from a static initialiser.
// Order inside the hook: RcVoxel constants -> voxel clear (scroll) -> inject -> update (carve, normals, sun cache) ->
// Hi-Z -> light list -> deposit (contract v2 sec. 10) -> lit-shadow mask (optional) -> debug view (optional).
// Settings: dsr_rc_trace.ini [RCTrace] (docs/rc-tracer.md sec. 10). Timings: "[rc] [rctrace]" log lines.

#include <d3d11.h>

#include <cstdint>

namespace rctrace
{
// Half-resolution RGBA8 visibility of the (up to) four tagged lights, written this frame by CSLitShadow. Channel c
// belongs to the t18 light whose bytes 44..47 hold 'RCLV' and byte 40 holds c (docs/rc-tracer-integration.md).
// nullptr when LitShadows=0, when point shadows are enabled, or before the first frame. Valid until the next
// Evaluate; the composite side samples it in the *next* frame's lit pass (one frame of lag).
ID3D11ShaderResourceView* LitShadowView();
uint64_t LitShadowFrame();

// Debug view names (index = rcv::DebugView()).
const char* DebugViewName(int view);
}
