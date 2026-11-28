#pragma once

#include <d3d11.h>
#include <array>
#include <cstdint>
#include <string>

// Runtime probe for the game's ambient occlusion (docs/game-ao.md, docs/rc-ao-design.md section 0). Read-only
// except for timestamp queries. For 8 frames before frame 600 and then every 1800 frames (20 reports, about
// 10 minutes at 60 fps) it records
//  - the game's AO producers (SAO / MiniEngine-style SSAO compute shaders, SAO pixel shaders, matched by bytecode
//    hash): binds, dispatches / draws, output size and format, and the blend state of the pixel-shader passes;
//  - the inputs and cb0 of SSAO_PrepareDepthBuffers1 (V2);
//  - every texture bound at PS t8 by a draw: size, format, which producer wrote it, the lit cb0[90];
//  - the render targets / depth target at the first t8 draw (V3);
//  - event order per context (AO dispatches, first t8 draw, first MRT draw) and the command-list execution order
//    (V1);
//  - GPU timestamps before each AO dispatch and after the last (V5), logged once resolved;
// then logs one "[ao]" report. Otherwise only the compute-shader bind hook runs (a hash lookup).
namespace aoprobe
{
using LogFn = void (*)(const std::string&);
using ConstantsFn = bool (*)(ID3D11Buffer* buffer, void* out, size_t bytes);

void Configure(LogFn log, ConstantsFn constants, bool reports); // reports: dsr_rc.ini [AO] ProbeReports (default 0)
bool HookDevice(ID3D11Device* device, ID3D11DeviceContext* immediate); // CreateComputeShader
bool HookContext(ID3D11DeviceContext* context);  // CSSetShader, Dispatch, DispatchIndirect

// Called from the existing hooks in core.cpp.
void OnPSSetShader(ID3D11DeviceContext* context, const std::array<uint8_t, 16>* hash); // nullptr: unknown shader
void OnDraw(ID3D11DeviceContext* context);
void OnFinishCommandList(ID3D11DeviceContext* context, ID3D11CommandList* list);
void OnExecuteCommandList(ID3D11DeviceContext* context, ID3D11CommandList* list); // before the original
void OnPresent(); // before the original Present (immediate-context thread)
// Our AO's own passes (ao.cpp), so the timing report splits them: a timestamp before pass `pass` (0 = depth
// pyramid, 1 = main, 2 = blur), on the recording context. No-op outside a timing window.
void StampOwnPass(ID3D11DeviceContext* context, int pass);
}
