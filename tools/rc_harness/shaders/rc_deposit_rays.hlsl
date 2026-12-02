// Harness copy of the ray set-up of CSDeposit (shaders/rc/rc_trace_passes.hlsl, contract §10): per record of the
// frame's phase, the same early-outs, origin, hashed direction and rcTraceRayN call, written out instead of deposited.
// suite_tr_deposit.cpp predicts the accumulators and counters from these rays and compares them with the real
// CSDeposit. Keep in step with CSDeposit (a divergence shows up as a prediction mismatch, not silently).
Texture2D<float> RcDepth : register(t0);
Texture2D<float4> RcGBuffer : register(t1);
Texture2D<float2> RcObjectMotion : register(t2);
Texture2D<float4> RcColor : register(t3);
ByteAddressBuffer RcTableRO : register(t4);
ByteAddressBuffer RcProbesRO : register(t5);
ByteAddressBuffer RcRecordProbesRO : register(t6);
ByteAddressBuffer RcVoxOcc : register(t8);
ByteAddressBuffer RcVoxRad : register(t9);
Texture2D<float> RcHiZ : register(t12);
ByteAddressBuffer RcLights : register(t14);
RWByteAddressBuffer TestOut : register(u0);

#define RC_TABLE RcTableRO
#define RC_PROBES RcProbesRO
#include "rc_table.hlsl"

#define RC_HIZ RcHiZ
#define RC_COLOR RcColor
#define RC_VOX_OCC RcVoxOcc
#define RC_VOX_RAD RcVoxRad
#define RC_LIGHTS RcLights
#include "rc_trace.hlsl"

// 32 words per record: status (1 traced, 2 skipped at the level check), c0, kind, t, k, flags, L xyz, bin n=0..3,
// sky, level, c0Cell, cellWanted, upper c0 (RcNoProbe = whole ray to the lower chain), upper units, upper k,
// ray origin xyz (camera-relative), voxel start level, direction xyz, voxel hit level (~0u: none), voxel march
// origin xyz (origin + n * NormalOffset * start voxel), 0 (the CPU writes the record index there).
// The two-LOD split (RcVoxReserved[2]) is the same expression as CSDeposit.
[numthreads(8, 8, 1)]
void CSDepositRays(uint3 id : SV_DispatchThreadID)
{
    uint phase = RcFrameInfo.x % 4u;
    uint2 q = id.xy * 2u + uint2(phase & 1u, phase >> 1);
    if (any(q >= RcScreen.zw))
        return;
    uint base = 128u * (q.y * RcScreen.z + q.x);
    uint c0 = RcRecordProbesRO.Load((q.y * RcScreen.z + q.x) * 8u);
    if (c0 == RcNoProbe || c0 == RcPending || c0 >= RcTotalCapacity)
        return;
    int4 key = rcLoadKey(c0);
    if (key.w == 0)
        return;
    uint2 p = rcRecordSource(q, RcScreen.xy);
    float d = RcDepth.Load(int3(p, 0));
    if (!(d > 0.0) || !(d < 1.0))
        return;
    float z = rcViewZ(d, RcProj.z, RcProj.w);
    if (!(z > 0.0) || z > RcParams.x)
        return;
    float3 rel = rcWorldFromDepth(p, d);
    float cellWanted = RcParams.y * rcPixelWorld(rcLodDistance(rel), RcParams.z);
    if (any(isnan(rel)) || any(isinf(rel)) || !(cellWanted > 0.0) || isinf(cellWanted))
        return;
    int level = rcLevelForCell(cellWanted);
    if (level != key.w - 1)
    {
        TestOut.Store(base, 2u);
        return;
    }
    float c0Cell = rcCellSize(level);

    float3 n = float3(0.0, 0.0, 0.0);
    if ((RcFrameInfo.z & RcFlagGBuffer) != 0u)
    {
        float4 g = RcGBuffer.Load(int3(p, 0));
        if (g.w <= 1.5 && dot(g.xyz, g.xyz) > 0.25)
            n = normalize(g.xyz);
    }
    if (dot(n, n) < 0.5)
        n = rcDepthNormal(RcDepth, p, rel);

    uint h = rcHash(q.x ^ rcHash(q.y ^ rcHash(RcFrameInfo.x * 0x9e3779b9u)));
    float u = float(h & 0xffffu) / 65536.0, v = float(h >> 16) / 65536.0;
    float zz = 2.0 * u - 1.0, r = sqrt(max(1.0 - zz * zz, 0.0)), phi = RcTwoPi * v;
    float3 dir = float3(r * cos(phi), r * sin(phi), zz);
    if (dot(dir, n) < 0.0)
        dir = -dir;

    float pixelWorld = rcPixelWorld(z, RcParams.z);
    float3 origin = rel + n * (2.0 * pixelWorld + 0.002 * z);
    float t0 = RcC0Length * c0Cell;
    float tMax = min(2.0 * t0 * 64.0, RcParams.x);
    RcTraceResult res = rcTraceRayN(origin, n, dir, tMax);

    float3 L = min(res.radiance + ((res.flags & RC_RADIANCE_DIRECT) != 0u ? res.direct : float3(0.0, 0.0, 0.0)),
        RcMaxRayRadiance);
    bool sky = res.kind == RC_HIT_MISS && any(res.radiance > 0.0);
    uint k = rcHitCascade(res.t, c0Cell);
    TestOut.Store4(base, uint4(1u, c0, res.kind, asuint(res.t)));
    TestOut.Store4(base + 16u, uint4(k, res.flags, asuint(L.x), asuint(L.y)));
    TestOut.Store4(base + 32u, uint4(asuint(L.z), rcDirectionBin(dir, 0u), rcDirectionBin(dir, 1u), rcDirectionBin(dir, 2u)));
    TestOut.Store4(base + 48u, uint4(rcDirectionBin(dir, 3u), sky ? 1u : 0u, uint(level), asuint(c0Cell)));

    uint unitsUpper = 0u, c0Upper = RcNoProbe;
    if (RcVoxReserved[2].x > 0.5)
    {
        float overlap = RcVoxReserved[2].y;
        float f = saturate(log2(max(cellWanted, 1e-12) / RcBaseCell) - float(level));
        float wUpper = overlap > 0.0 ? saturate((f - (1.0 - overlap)) / overlap) : 0.0;
        unitsUpper = uint(wUpper * float(RcCountUnit) + 0.5);
        if (unitsUpper != 0u)
        {
            int4 keyUpper = int4(0, 0, 0, 0);
            c0Upper = RcRecordProbesRO.Load((q.y * RcScreen.z + q.x) * 8u + 4u);
            if (c0Upper != RcNoProbe && c0Upper != RcPending && c0Upper < RcTotalCapacity)
                keyUpper = rcLoadKey(c0Upper);
            if (keyUpper.w - 1 != level + 1)
            {
                unitsUpper = 0u;
                c0Upper = RcNoProbe;
            }
        }
        else
            c0Upper = RcNoProbe;
    }
    TestOut.Store4(base + 64u, uint4(asuint(cellWanted), c0Upper, unitsUpper, rcHitCascade(res.t, rcCellSize(level + 1))));
    TestOut.Store4(base + 80u, uint4(asuint(origin.x), asuint(origin.y), asuint(origin.z), g_rcLastStartLevel));
    TestOut.Store4(base + 96u, uint4(asuint(dir.x), asuint(dir.y), asuint(dir.z), g_rcLastVoxLevel));
    float3 vo = origin + n * (rcTrNormalOffset() * rcVoxSizeOf(g_rcLastStartLevel));
    TestOut.Store3(base + 112u, uint3(asuint(vo.x), asuint(vo.y), asuint(vo.z)));
}
