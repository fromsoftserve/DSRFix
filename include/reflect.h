#pragma once

#include <d3d11.h>
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

// Planar water reflection recon (dsrr shader mod/planar-reflection-findings.md). READ-ONLY: nothing is changed.
//
// Offline facts it builds on (FRPG_FlverPBL_vpo_DX11 / fpo_DX11):
//  - Lit vertex shaders (Inst/Phn/Ivy/Wind/Gst/NtoA ..._Non / _Sdw) declare cbuffer ClipPlaneBuffer at VS b2:
//    int ClipPlaneEnabled @0, float4 ClipPlane @16; SV_ClipDistance0 = (Enabled == 1) ? dot(ClipPlane, clipPos) : 0,
//    clipPos = gVC_WorldViewClipMtx (VS cb0 rows 0-3) * world. Dep/Vel/Water/Snow/Dbg vertex shaders have no clip.
//  - FRPG_Water_Reflect_* pixel shaders sample the reflection at PS t0 with screen UV (y flipped).
//
// For CaptureFrames presents (at FirstCapture, every Every presents, and on Shift+CaptureKey) it records every draw:
// render target 0 / depth target, whether the VS has SV_ClipDistance, the VS b2 buffer and its last CPU-written
// contents, VS cb0 (view-projection + camera position), cull mode, pixel/vertex shader DXBC hashes, and which
// pixel shaders read a render target of the capture at PS t0. Water pixel shaders (baked DXBC hashes,
// reflect_water_hashes.inc) log their t0-t3 sources. Then one "[reflect]" report: per render target, the clip plane
// decoded to world space (plane height), the eye, the draws that cannot be clipped, and for clip-enabled targets
// and targets the water reads, one line per draw (shaders, clip state, depth state, world translation).
//
// dsr_reflect.ini:
//   [Reflect]
//   Recon=1
//   CaptureFrames=2
//   FirstCapture=600
//   Every=3600        ; 0 = only the first capture and the hotkey
//   CaptureKey=123    ; virtual key, pressed with Shift (123 = F12)
//   Scale=4           ; reflection resolution: 1 vanilla quarter, 2 half, 4 full (default; reflect_scale.cpp)
//   ClipOffset=1      ; per-plane clip offsets (reflect_clip.cpp); DefaultOffset, StepCm, KeyLower/Raise/Reset
//   [Offsets]         ; <plane height, 0.1 m>=<metres to lower the cut>, written by the hotkeys
namespace reflect
{
using LogFn = void (*)(const std::string&);
using ConstantsFn = bool (*)(ID3D11Buffer* buffer, void* out, size_t bytes);
using CameraFn = bool (*)(float out[3]);

void Configure(const std::filesystem::path& root, LogFn log, ConstantsFn constants, CameraFn camera);
bool HookDevice(ID3D11Device* device); // CreateVertexShader (SV_ClipDistance flag + DXBC hash)

// Called from the existing hooks in core.cpp.
void OnPSSetShader(ID3D11DeviceContext* context, const std::array<uint8_t, 16>* hash);
void OnMap(ID3D11DeviceContext* context, ID3D11Resource* resource, D3D11_MAP type, const D3D11_MAPPED_SUBRESOURCE* mapped);
void OnUnmap(ID3D11DeviceContext* context, ID3D11Resource* resource); // before the original Unmap
void OnUpdateSubresource(ID3D11DeviceContext* context, ID3D11Resource* resource, const D3D11_BOX* box, const void* data);
void OnDraw(ID3D11DeviceContext* context);
void OnPresent();

// Clip-plane offset (reflect_clip.cpp): around every draw (core.cpp DrawCommon). In the reflection pass, a
// clip-enabled draw gets VS b2 = a copy of ClipPlaneBuffer with the plane lowered by the current plane's offset.
class DrawScope
{
public:
    explicit DrawScope(ID3D11DeviceContext* context);
    ~DrawScope();
    DrawScope(const DrawScope&) = delete;
    DrawScope& operator=(const DrawScope&) = delete;

private:
    ID3D11DeviceContext* m_context = nullptr;
    ID3D11Buffer* m_restore = nullptr;
};

// Reflection resolution (reflect_scale.cpp): [Reflect] Scale=1/2/4 in dsr_reflect.ini.
void ConfigureScale(const std::filesystem::path& root, LogFn log);
void ReloadScale();                                   // from OnPresent, every 120 presents
bool HookContext(ID3D11DeviceContext* context);       // ClearRenderTargetView / ClearDepthStencilView
// OMSetRenderTargets(AndUAVs) (shadow_scale.cpp): true = bind out[0..count) / *outDsv instead (the substitute pair).
bool FilterTargets(ID3D11DeviceContext* context, UINT count, ID3D11RenderTargetView* const* rtvs,
    ID3D11DepthStencilView* dsv, ID3D11RenderTargetView** out, ID3D11DepthStencilView** outDsv);
// PSSetShaderResources (point_shadow.cpp): returns views, or scratch (>= count entries) with views of the game's
// reflection textures swapped for ours.
ID3D11ShaderResourceView* const* FilterShaderResources(UINT count, ID3D11ShaderResourceView* const* views,
    ID3D11ShaderResourceView** scratch);
}
