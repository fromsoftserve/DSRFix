// DSR SSSR (DX11 / cs_5_0) - wrapper around AMD FidelityFX SDK v1.1.4 reflection denoiser (MIT). Same slots as DX12.
#define DENOISER_BIND_SRV_INPUT_DEPTH_HIERARCHY    2
#define DENOISER_BIND_SRV_INPUT_NORMAL             4
#define DENOISER_BIND_SRV_RADIANCE                 7
#define DENOISER_BIND_SRV_VARIANCE                 9
#define DENOISER_BIND_SRV_AVERAGE_RADIANCE         11
#define DENOISER_BIND_SRV_EXTRACTED_ROUGHNESS      12

#define DENOISER_BIND_UAV_RADIANCE            0
#define DENOISER_BIND_UAV_VARIANCE            1
#define DENOISER_BIND_UAV_DENOISER_TILE_LIST  5

#define DENOISER_BIND_CB_DENOISER   0

#include "denoiser/ffx_denoiser_reflections_callbacks_hlsl.h"
#include "denoiser/ffx_denoiser_reflections_prefilter.h"

[numthreads(8, 8, 1)]
void CS(FfxUInt32 LocalThreadIndex : SV_GroupIndex, FfxUInt32 WorkGroupId : SV_GroupID, FfxInt32x2 GroupThreadId : SV_GroupThreadID)
{
    Prefilter(LocalThreadIndex, WorkGroupId, GroupThreadId);
}
