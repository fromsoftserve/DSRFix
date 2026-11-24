// DSR SSSR (DX11 / cs_5_0) - wrapper around AMD FidelityFX SDK v1.1.4 reflection denoiser (MIT). Same slots as DX12.
#define DENOISER_BIND_SRV_RADIANCE                 7
#define DENOISER_BIND_SRV_RADIANCE_HISTORY         8
#define DENOISER_BIND_SRV_VARIANCE                 9
#define DENOISER_BIND_SRV_SAMPLE_COUNT             10
#define DENOISER_BIND_SRV_AVERAGE_RADIANCE         11
#define DENOISER_BIND_SRV_EXTRACTED_ROUGHNESS      12
#define DENOISER_BIND_SRV_REPROJECTED_RADIANCE     16

#define DENOISER_BIND_UAV_RADIANCE            0
#define DENOISER_BIND_UAV_VARIANCE            1
#define DENOISER_BIND_UAV_DENOISER_TILE_LIST  5

#define DENOISER_BIND_CB_DENOISER   0

#include "denoiser/ffx_denoiser_reflections_callbacks_hlsl.h"
#include "denoiser/ffx_denoiser_reflections_resolve_temporal.h"

[numthreads(8, 8, 1)]
void CS(FfxUInt32 LocalThreadIndex : SV_GroupIndex, FfxUInt32 WorkGroupId : SV_GroupID, FfxInt32x2 GroupThreadId : SV_GroupThreadID)
{
    ResolveTemporal(LocalThreadIndex, WorkGroupId, GroupThreadId);
}
