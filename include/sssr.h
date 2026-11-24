#pragma once

#include <dxgi.h>

#include <d3d11.h>

#include "sssr_ffx.h"
#include <filesystem>
#include <string>

// AMD FidelityFX SSSR 1.5 port (stage 1: G-buffer only). Reads dsr_sssr.ini next to the DLL:
//   [SSSR]
//   Enabled=1     ; inject the RT1 G-buffer target into the main opaque pass
//   Debug=0       ; 0 off, 1 world normals, 2 roughness, 3 coverage, 4 raw SSSR radiance  (cycle with DebugKey)
//   Trace=1       ; run the FFX classify/trace passes (stage 2)
//   RoughnessThreshold=0.2  DepthThickness=0.05  MaxIntersections=128  SamplesPerQuad=1
//   DebugKey=113  ; virtual key that cycles Debug (113 = F2)
//   LogLimit=48   ; max recon lines
// The patched FRPG_FlverPBL shaders write SV_Target4 = (world normal xyz, perceptual roughness). RT1 is
// R16G16B16A16_FLOAT at slot 4 (SV_Target4), bound by the DLL while a full-res R11G11B10 colour target and a matching depth buffer are
// bound and RT0 blending is off. It is visualised (debug) and cleared at the DLAA evaluate point, so it needs F9 on.
namespace sssr
{
using LogFn = void (*)(const std::string&);

void Configure(const std::filesystem::path& root, LogFn log);

// From the OMSetRenderTargets hooks, before the original runs: writes the target list to bind into out[8].
UINT FilterTargets(ID3D11DeviceContext* context, UINT count, ID3D11RenderTargetView* const* rtvs,
    ID3D11DepthStencilView* dsv, ID3D11RenderTargetView** out);
// From the OMSetBlendState hook, after the original runs. True when the bound targets must change: the list to
// bind is in out[8] / *count / *dsv.
bool OnBlendState(ID3D11DeviceContext* context, ID3D11BlendState* state, UINT* count,
    ID3D11RenderTargetView** out, ID3D11DepthStencilView** dsv);
// From the OMSetBlendState hook, before the original runs: the state to bind instead (makes the G-buffer slot
// unblended and fully writable in opaque states; other targets keep the game's settings).
ID3D11BlendState* MapBlendState(ID3D11BlendState* state);
void OnClearState(ID3D11DeviceContext* context);

// At the DLAA evaluate point (state is saved/restored by the caller): debug view into the TAA input colour,
// then RT1 is cleared for the next frame.
void Evaluate(ID3D11DeviceContext* context, ID3D11Texture2D* color, const D3D11_TEXTURE2D_DESC& colorDesc,
    ID3D11ShaderResourceView* colorSrv, ID3D11Texture2D* depth, ID3D11ShaderResourceView* depthSrv,
    const ffx::Camera& camera, ID3D11Texture2D* motion, ID3D11ShaderResourceView* objectMotion);
// The injected RT4 G-buffer (world normal xyz, perceptual roughness w; w > 1.5 = not written) when it matches
// width x height, else null. Valid at the evaluate point until sssr::Evaluate clears it (Split RC reads it first).
ID3D11ShaderResourceView* GBuffer(UINT width, UINT height);
// True when this frame's trace will run the FFX denoiser, the only consumer of the full motion vectors besides
// DLAA. With DLAA off, core.cpp skips the motion-vector pass when this is false.
bool WantsFullMotion();
// After DLAA wrote its output (UAV texture): debug mode 4 overwrites it with the raw SSSR radiance, so the trace is
// seen without DLAA's temporal accumulation.
void DrawPost(ID3D11DeviceContext* context, ID3D11Texture2D* output);
// Before each real Present: the top-right status overlay (debug mode, toggles), per the Overlay ini key.
void OnPresent(IDXGISwapChain* swapChain);
}
