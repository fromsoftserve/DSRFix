// Split RC gather surface reconstruction (record source pixel -> camera-relative position, view depth, world normal).
// Needs rc_frame.hlsl and rcDynamicMotion (rc_gather.hlsl). Normal: G-buffer when written (w <= 1.5), else a depth normal (shorter one-sided difference
// per axis, so silhouettes do not smear), facing the eye.
#ifndef RC_GATHER_COMMON_HLSL
#define RC_GATHER_COMMON_HLSL

struct RcSurface
{
    float3 rel;
    float viewZ;
    float3 normal;
};

// Shorter of two one-sided differences; a zero one never wins. At the screen edge the caller says which side is
// off screen (hasA / hasB): the clamped neighbour is the pixel itself, but its recomputed position can differ from
// s.rel by an ulp, and that near-zero difference would win and give a degenerate normal.
float3 rcShorterDifference(float3 a, float3 b, bool hasA, bool hasB)
{
    if (!hasB)
        return a;
    if (!hasA)
        return b;
    float la = dot(a, a), lb = dot(b, b);
    return (la < lb && la > 0.0) || !(lb > 0.0) ? a : b;
}

float3 rcDepthPosition(Texture2D<float> depth, int2 p)
{
    p = clamp(p, int2(0, 0), int2(RcScreen.xy) - 1);
    return rcWorldFromDepth(uint2(p), depth.Load(int3(p, 0)));
}

// Why a record has no gather result (CSGather writes it to rgb.r where a = -1; [rcmerge] stats, debug views 6/7).
static const uint RcGatherNoSurface = 1u;   // sky / no depth
static const uint RcGatherBeyond = 2u;      // view depth beyond RcParams.x
static const uint RcGatherCharacter = 3u;   // dynamic object skipped (CompositeCharacters = 0)
static const uint RcGatherNoNormal = 4u;    // degenerate depth normal
static const uint RcGatherNoProbe = 5u;     // no c0 probe allocated at any of the 16 corners (both LOD levels)
static const uint RcGatherNoRays = 6u;      // probes found, none holding rays towards the normal

bool rcGatherSurfaceReason(uint2 q, Texture2D<float> depth, Texture2D<float4> gbuffer, Texture2D<float2> motion,
    bool skipDynamic, out RcSurface s, out uint reason)
{
    reason = 0u;
    s.rel = 0.0;
    s.viewZ = 0.0;
    s.normal = float3(0.0, 1.0, 0.0);
    uint2 src = rcRecordSource(q, RcScreen.xy);
    float d = depth.Load(int3(src, 0));
    reason = RcGatherNoSurface;
    if (!(d < 1.0))
        return false;
    float z = rcViewZ(d, RcProj.z, RcProj.w);
    if (!(z > 0.0))
        return false;
    reason = RcGatherBeyond;
    if (z > RcParams.x)
        return false;
    reason = RcGatherCharacter;
    if (skipDynamic && (RcFrameInfo.z & RcFlagObjectMotion) != 0u && rcDynamicMotion(src, d, motion.Load(int3(src, 0))))
        return false;
    s.rel = rcWorldFromDepth(src, d);
    s.viewZ = z;
    float4 g = (RcFrameInfo.z & RcFlagGBuffer) != 0u ? gbuffer.Load(int3(src, 0)) : float4(0, 0, 0, 2);
    float3 n;
    if (g.w <= 1.5 && dot(g.xyz, g.xyz) > 0.01)
    {
        n = normalize(g.xyz);
    }
    else
    {
        int2 c = int2(src);
        float3 px = rcDepthPosition(depth, c + int2(1, 0)), nx = rcDepthPosition(depth, c - int2(1, 0));
        float3 py = rcDepthPosition(depth, c + int2(0, 1)), ny = rcDepthPosition(depth, c - int2(0, 1));
        int2 last = int2(RcScreen.xy) - 1;
        float3 dx = rcShorterDifference(px - s.rel, s.rel - nx, c.x < last.x, c.x > 0);
        float3 dy = rcShorterDifference(py - s.rel, s.rel - ny, c.y < last.y, c.y > 0);
        n = cross(dy, dx);
        reason = RcGatherNoNormal;
        if (!(dot(n, n) > 1e-20))
            return false;
        n = normalize(n);
    }
    if (dot(n, s.rel) > 0.0)
        n = -n; // face the eye (rel is the eye -> surface vector)
    s.normal = n;
    reason = 0u;
    return true;
}

bool rcGatherSurface(uint2 q, Texture2D<float> depth, Texture2D<float4> gbuffer, Texture2D<float2> motion,
    bool skipDynamic, out RcSurface s)
{
    uint reason;
    return rcGatherSurfaceReason(q, depth, gbuffer, motion, skipDynamic, s, reason);
}

#endif
