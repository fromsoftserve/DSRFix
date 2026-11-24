// DSR SSSR (DX11 / cs_5_0) - wrapper around AMD FidelityFX SDK v1.1.4 SSSR (MIT). Slots must match src/sssr.cpp.
#define SSSR_BIND_SRV_INPUT_COLOR              0
#define SSSR_BIND_SRV_INPUT_NORMAL             1
#define SSSR_BIND_SRV_INPUT_ENVIRONMENT_MAP    2
#define SSSR_BIND_SRV_DEPTH_HIERARCHY          3
#define SSSR_BIND_SRV_EXTRACTED_ROUGHNESS      4
#define SSSR_BIND_SRV_BLUE_NOISE_TEXTURE       5

#define SSSR_BIND_UAV_RADIANCE    0
#define SSSR_BIND_UAV_RAY_LIST    1
#define SSSR_BIND_UAV_RAY_COUNTER 2

#define SSSR_BIND_CB_SSSR   0

#include "ffx_sssr_callbacks_dx11.h"
#include "ffx_sssr_intersect_dx11.h"

[numthreads(8, 8, 1)]
void CS(FfxUInt32 LocalThreadIndex : SV_GroupIndex, FfxUInt32 WorkGroupId : SV_GroupID)
{
    Intersect(LocalThreadIndex, WorkGroupId);
}
