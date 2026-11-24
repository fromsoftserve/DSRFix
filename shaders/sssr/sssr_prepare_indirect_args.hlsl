// DSR SSSR (DX11 / cs_5_0) - wrapper around AMD FidelityFX SDK v1.1.4 SSSR (MIT). Slots must match src/sssr.cpp.
#define SSSR_BIND_UAV_RAY_COUNTER                     0
#define SSSR_BIND_UAV_INTERSECTION_PASS_INDIRECT_ARGS 1
#define SSSR_BIND_CB_SSSR   0
#include "ffx_sssr_callbacks_dx11.h"
#include "ffx_sssr_prepare_indirect_args.h"

[numthreads(1, 1, 1)]
void CS()
{
    PrepareIndirectArgs();
}
