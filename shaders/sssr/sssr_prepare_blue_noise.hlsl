// DSR SSSR (DX11 / cs_5_0) - wrapper around AMD FidelityFX SDK v1.1.4 SSSR (MIT). Slots must match src/sssr.cpp.
#define SSSR_BIND_SRV_SOBOL_BUFFER             0
#define SSSR_BIND_SRV_SCRAMBLING_TILE_BUFFER   1
#define SSSR_BIND_UAV_BLUE_NOISE_TEXTURE       0
#define SSSR_BIND_CB_SSSR   0
#include "ffx_sssr_callbacks_dx11.h"
#include "ffx_sssr_prepare_blue_noise_texture.h"

[numthreads(8, 8, 1)]
void CS(FfxInt32x2 DispatchThreadId : SV_DispatchThreadID)
{
    PrepareBlueNoiseTexture(DispatchThreadId);
}
