#pragma once

#include <d3d11.h>
#include <filesystem>
#include <string>

// Volumetrics (fog, sun shafts): recon probe + GATE-0 view (src/vol_probe.cpp) and the froxel fog lit by the
// map's own sun (src/vol_fog.cpp). Design and every fog key: docs/vol-fog.md. Game facts: docs/vol-contract.md.
// Shared-file hook lines: docs/vol-integration.md.
//
// dsr_vol.ini next to the DLL (re-read live ~1 s after it changes). Probe keys below; fog keys in docs/vol-fog.md 8:
//   [Vol]
//   Enabled=1          ; 0 = every vol hook returns immediately
//   Debug=0            ; 0 off, 1..3 GATE-0 (red shadow, visibility, cascades), 4 fog only, 5 transmittance,
//                      ; 6 sun visibility in the volume. Needs effects on: it draws at the TAA point.
//   DebugKey=46        ; virtual key that cycles Debug (46 = Delete). Also starts a log burst.
//   BurstFrames=6      ; frames of full per-draw inspection per burst
//   PeriodFrames=1800  ; a burst every N presented frames (0 = only on scene change / hotkey)
//   JumpMeters=40      ; camera jump that counts as a scene change
//   LoadGapFrames=20   ; frames without lit draws that count as a loading screen
namespace vol
{
using LogFn = void (*)(const std::string&);
// CPU copy of a constant buffer's last written bytes (core's Map/Unmap/UpdateSubresource shadow).
using ConstantsFn = bool (*)(ID3D11Buffer* buffer, void* out, size_t bytes);

void Configure(const std::filesystem::path& root, LogFn log, ConstantsFn constants);
// CreatePixelShader hook, after the original succeeded: reflects the bytecode once (families, offsets).
void OnCreatePixelShader(ID3D11PixelShader* shader, const void* bytecode, SIZE_T length);
// Every draw (any context), before the original draw.
void OnDraw(ID3D11DeviceContext* context);
// FinishCommandList hook, after the original (list may be null on failure).
void OnFinishCommandList(ID3D11DeviceContext* context, ID3D11CommandList* list);
// ExecuteCommandList hook, on entry, before anything is executed.
void OnExecuteCommandList(ID3D11DeviceContext* context, ID3D11CommandList* list);
// TAA point (effects evaluate path; the caller saves and restores state). clipToWorld: the TAA's unjittered
// clip -> world matrix (DirectXMath row-vector layout, 16 floats); cameraPosition: absolute eye.
void Evaluate(ID3D11DeviceContext* context, ID3D11Texture2D* color, const D3D11_TEXTURE2D_DESC& colorDesc,
    ID3D11ShaderResourceView* depth, const float* clipToWorld, const float* cameraPosition);
// Every real Present.
void OnPresent();
}
