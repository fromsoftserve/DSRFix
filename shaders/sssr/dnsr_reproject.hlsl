// DSR SSSR (DX11 / cs_5_0) - wrapper around AMD FidelityFX SDK v1.1.4 reflection denoiser (MIT).
// Same bindings as the SDK's DX12 pass except UAV REPROJECTED_RADIANCE 9 -> 4 (D3D11.0 compute has u0..u7).
#define DENOISER_BIND_SRV_INPUT_DEPTH_HIERARCHY    2
#define DENOISER_BIND_SRV_INPUT_MOTION_VECTORS     3
#define DENOISER_BIND_SRV_INPUT_NORMAL             4
#define DENOISER_BIND_SRV_RADIANCE                 7
#define DENOISER_BIND_SRV_RADIANCE_HISTORY         8
#define DENOISER_BIND_SRV_VARIANCE                 9
#define DENOISER_BIND_SRV_SAMPLE_COUNT             10
#define DENOISER_BIND_SRV_EXTRACTED_ROUGHNESS      12
#define DENOISER_BIND_SRV_DEPTH_HISTORY            13
#define DENOISER_BIND_SRV_NORMAL_HISTORY           14
#define DENOISER_BIND_SRV_ROUGHNESS_HISTORY        15

#define DENOISER_BIND_UAV_VARIANCE                 1
#define DENOISER_BIND_UAV_SAMPLE_COUNT             2
#define DENOISER_BIND_UAV_AVERAGE_RADIANCE         3
#define DENOISER_BIND_UAV_REPROJECTED_RADIANCE     4
#define DENOISER_BIND_UAV_DENOISER_TILE_LIST       5

#define DENOISER_BIND_CB_DENOISER   0

#include "denoiser/ffx_denoiser_reflections_callbacks_hlsl.h"
#include "denoiser/ffx_denoiser_reflections_reproject.h"

[numthreads(8, 8, 1)]
void CS(FfxUInt32 LocalThreadIndex : SV_GroupIndex, FfxUInt32 WorkGroupId : SV_GroupID, FfxInt32x2 GroupThreadId : SV_GroupThreadID)
{
    Reproject(LocalThreadIndex, WorkGroupId, GroupThreadId);
}
