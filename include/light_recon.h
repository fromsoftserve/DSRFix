#pragma once

#include <d3d11.h>
#include <filesystem>
#include <string>

// Read-only point-light / shadow-pass recon. Reads dsr_lights.ini next to the DLL:
//   [Lights]
//   Recon=1          ; 0 = module fully off (default)
//   BurstFrames=60   ; frames captured per F5 press
//   SummaryEvery=600 ; frames between pass summaries in dsr_dlaa.log (0 = off)
//   LogLimit=48      ; max buffer-creation log lines
// F5 captures the clustered light buffers (PS t16 numLightsBuffer, t17 lightIDBuffer, t18 lightParamBuffer)
// for BurstFrames frames into dsr_lights_dump.csv. Summaries count, per frame, the draws issued while the sun
// shadow map is bound (per cascade quadrant) and the draws with the light buffers bound.
namespace lights
{
using LogFn = void (*)(const std::string&);
using CameraFn = bool (*)(float out[3]);

void Configure(const std::filesystem::path& root, LogFn log, CameraFn camera);
bool Enabled();
bool HookDevice(ID3D11Device* device, ID3D11DeviceContext* immediate);

// Called from the existing hooks in core.cpp.
void OnDraw(ID3D11DeviceContext* context);
void OnWrite(ID3D11DeviceContext* context, ID3D11Resource* resource, int kind); // 0 Map discard, 1 Map no-overwrite, 2 Map other, 3 UpdateSubresource
void OnPresent();
// From the PSSetShaderResources hook in point_shadow.cpp (after the original call).
void OnPSShaderResources(ID3D11DeviceContext* context, UINT start, UINT count, ID3D11ShaderResourceView* const* views);
}
