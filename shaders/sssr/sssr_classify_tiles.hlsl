// DSR SSSR (DX11 / cs_5_0) - wrapper around AMD FidelityFX SDK v1.1.4 SSSR (MIT). Slots must match src/sssr.cpp.
// Port of sdk/include/FidelityFX/gpu/sssr/ffx_sssr_classify_tiles.h: identical decisions, but the wave
// intrinsics (quad reads, prefix count, first-lane atomics) are replaced by groupshared memory (SM5 has none).
#define SSSR_BIND_SRV_INPUT_NORMAL                  0
#define SSSR_BIND_SRV_INPUT_MATERIAL_PARAMETERS     1
#define SSSR_BIND_SRV_INPUT_ENVIRONMENT_MAP         2
#define SSSR_BIND_SRV_DEPTH_HIERARCHY               3
#define SSSR_BIND_SRV_VARIANCE                      4

#define SSSR_BIND_UAV_RADIANCE                      0
#define SSSR_BIND_UAV_RAY_LIST                      1
#define SSSR_BIND_UAV_DENOISER_TILE_LIST            2
#define SSSR_BIND_UAV_RAY_COUNTER                   3
#define SSSR_BIND_UAV_EXTRACTED_ROUGHNESS           4

#define SSSR_BIND_CB_SSSR   0

#include "ffx_sssr_callbacks_dx11.h"
#include "ffx_sssr_common.h"

FfxBoolean IsBaseRay(FfxUInt32x2 dispatch_thread_id, FfxUInt32 samples_per_quad) {
    switch (samples_per_quad) {
    case 1:
        return ((dispatch_thread_id.x & 1) | (dispatch_thread_id.y & 1)) == 0; // Deactivates 3 out of 4 rays
    case 2:
        return (dispatch_thread_id.x & 1) == (dispatch_thread_id.y & 1); // Deactivates 2 out of 4 rays. Keeps diagonal.
    default: // case 4:
        return true;
    }
}

groupshared FfxUInt32 g_TileCount;
groupshared FfxUInt32 g_RayCount;
groupshared FfxUInt32 g_RayBase;
groupshared FfxUInt32 g_RequireCopy[64];

// lane = SV_GroupIndex. ffxRemapForWaveReduction puts lane bit0 on x and bit1 on y, so lane^1 / ^2 / ^3 are the
// horizontal / vertical / diagonal quad neighbours: the pixels QuadReadAcross* addresses in the original.
void ClassifyTiles(FfxUInt32 lane, FfxUInt32x2 dispatch_thread_id, FfxUInt32x2 group_thread_id, FfxFloat32 roughness)
{
    if (lane == 0) {
        g_TileCount = 0;
        g_RayCount = 0;
    }

    FfxBoolean needs_ray = !(dispatch_thread_id.x >= RenderSize().x || dispatch_thread_id.y >= RenderSize().y);

    FfxBoolean is_reflective_surface = IsReflectiveSurface(dispatch_thread_id, roughness);
    FfxBoolean is_glossy_reflection = IsGlossyReflection(roughness);
    needs_ray = needs_ray && is_glossy_reflection && is_reflective_surface;

    FfxBoolean needs_denoiser = needs_ray && !IsMirrorReflection(roughness);

    FfxBoolean is_base_ray = IsBaseRay(dispatch_thread_id, SamplesPerQuad());
    needs_ray = needs_ray && (!needs_denoiser || is_base_ray);

    if (TemporalVarianceGuidedTracingEnabled() && needs_denoiser && !needs_ray) {
        FfxBoolean has_temporal_variance = FFX_SSSR_LoadVarianceHistory(FfxInt32x3(dispatch_thread_id, 0)) > VarianceThreshold();
        needs_ray = needs_ray || has_temporal_variance;
    }

    FfxBoolean require_copy = !needs_ray && needs_denoiser;
    g_RequireCopy[lane] = require_copy ? 1u : 0u;

    GroupMemoryBarrierWithGroupSync(); // counters cleared, copy flags visible

    if (is_glossy_reflection && is_reflective_surface) {
        InterlockedAdd(g_TileCount, 1u);
    }

    FfxBoolean copy_horizontal = g_RequireCopy[lane ^ 1] != 0 && (SamplesPerQuad() != 4) && is_base_ray;
    FfxBoolean copy_vertical   = g_RequireCopy[lane ^ 2] != 0 && (SamplesPerQuad() == 1) && is_base_ray;
    FfxBoolean copy_diagonal   = g_RequireCopy[lane ^ 3] != 0 && (SamplesPerQuad() == 1) && is_base_ray;

    // Compact the rays of the whole group and append them with one global atomic.
    FfxUInt32 local_ray_index = 0;
    if (needs_ray) {
        InterlockedAdd(g_RayCount, 1u, local_ray_index);
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane == 0) {
        FfxUInt32 base_ray_index = 0;
        if (g_RayCount > 0) {
            IncrementRayCounter(g_RayCount, base_ray_index);
        }
        g_RayBase = base_ray_index;
    }
    GroupMemoryBarrierWithGroupSync();
    if (needs_ray) {
        StoreRay(FfxInt32(g_RayBase + local_ray_index), dispatch_thread_id, copy_horizontal, copy_vertical, copy_diagonal);
    }

    FfxFloat32x4 intersection_output = FfxFloat32x4(0.0f, 0.0f, 0.0f, 0.0f);
    if (!is_reflective_surface || !is_glossy_reflection) {
        // Fall back to the environment (here: the game's own probe radiance for this pixel) without a ray.
        // DSR: also for "background" pixels, which include characters masked out of the depth hierarchy; real sky
        // has no probe written (0), as before.
        intersection_output.xyz = FFX_SSSR_LoadEnvironmentRadiance(FfxInt32x2(dispatch_thread_id));
    }
    FFX_SSSR_StoreRadiance(dispatch_thread_id, intersection_output);

    if (lane == 0 && g_TileCount > 0) {
        FfxUInt32 tile_offset;
        IncrementDenoiserTileCounter(tile_offset);
        StoreDenoiserTile(FfxInt32(tile_offset), FfxInt32x2(dispatch_thread_id.xy));
    }
}

[numthreads(64, 1, 1)]
void CS(FfxUInt32 LocalThreadIndex : SV_GroupIndex, FfxUInt32x3 WorkGroupId : SV_GroupID)
{
    FfxUInt32x2 group_thread_id = ffxRemapForWaveReduction(LocalThreadIndex);
    FfxUInt32x2 dispatch_thread_id = WorkGroupId.xy * 8 + group_thread_id;
    FfxFloat32 roughness = LoadRoughnessFromMaterialParametersInput(FfxInt32x3(dispatch_thread_id, 0));

    ClassifyTiles(LocalThreadIndex, dispatch_thread_id, group_thread_id, roughness);

    StoreExtractedRoughness(dispatch_thread_id, roughness);
}
