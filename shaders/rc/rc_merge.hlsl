// Split RC merge (docs/rc-contract.md §11, docs/rc-merge.md). Port of PTDE d3d9_ptde_rc_light.comp mode 1 with
// its proven optimisations: one 64-thread group per active probe (indirect args 4 + n), the 8 trilinear parents
// looked up once into groupshared, pre-averaged parents (RcReduced), sparse bins (an empty bin reads only its count
// word), and the ratio-preserving history decay (sums and pass-through counts scaled by the ray ratio actually kept).
// DSR additions:
//   - Sky visibility V per bin = T * V(parent), V(beyond c3) = 1: the fraction of the bin's rays that escaped every
//     interval. The composite lets the game's own ambient through by V, so open sky keeps vanilla ambient while
//     RC supplies the bounce (docs/rc-merge.md "Sky visibility").
//   - Deposit-count weighting of parents (article): trilinear weight x the parent group's ray count.
// One permutation per cascade (RC_MERGE_CASCADE = n) so every loop has a constant trip count and every barrier is
// in uniform flow (FXC X3663 / the probe-core miscompiles).
//
// UAVs: u0 RcAccum[n], u1 RcMerged (c0), u2 RcReduced (read n+1 / write n), u3 RcMergedAux (c0), u4 RcReducedAux,
// u5 RcMergedT0 (c0).
// SRVs: t4 RcTable, t5 RcProbes, t7 RcCounters.  b0 RcFrame, b1 RcPass (y = flags, below).
// Aux words: low 16 = V in unorm16, high 16 = ray count units (saturated). 0 = no data.
#include "rc_frame.hlsl"

#ifndef RC_MERGE_CASCADE
#define RC_MERGE_CASCADE 0
#endif
static const uint N = RC_MERGE_CASCADE;

ByteAddressBuffer RcTableRO : register(t4);
ByteAddressBuffer RcProbesRO : register(t5);
ByteAddressBuffer RcCountersRO : register(t7);
RWByteAddressBuffer RcAccumN : register(u0);
RWByteAddressBuffer RcMerged : register(u1);
RWByteAddressBuffer RcReduced : register(u2);
RWByteAddressBuffer RcMergedAux : register(u3);
RWByteAddressBuffer RcReducedAux : register(u4);
#if RC_MERGE_CASCADE == 0
// c0 only (AO split, docs/rc-ao-design.md section 1): the bin's own interval-0 transmittance T0 (float; 0 = no data),
// so the bake can fold V0 and the gather can split V = V0 * Vfar.
RWByteAddressBuffer RcMergedT0 : register(u5);
#endif

#define RC_TABLE RcTableRO
#define RC_PROBES RcProbesRO
#include "rc_table.hlsl"
#include "rc_merge_common.hlsl"

static const uint RcMergeFlagCountWeight = 1u; // RcPassInfo.y bit 0: weight parents by their ray counts
static const uint RcMergeFlagNoDecay = 2u;     // bit 1: skip the decay (fixture / debug)
// bits 8..10: visibility cascades K (0 = all). Cascades n >= K report V = 1: V then counts occluders only within the
// interval end of cascade K - 1 (an AO-style radius); radiance is merged over every cascade as before.
static const uint RcMergeVisShift = 8u;

groupshared uint gsParent[8];
groupshared float gsParentWeight[8];
groupshared uint gsIndex;
groupshared float4 gsValue[64];   // rgb merged radiance, a = V
groupshared uint gsRays[64];      // ray units of the bin (0 = no data)

[numthreads(64, 1, 1)]
void CSMerge(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    uint entry = group.y * 65535u + group.x;
    if (lane == 0u)
    {
        int active = asint(RcCountersRO.Load(4u * (RcCntActive + N)));
        uint index = RcNoProbe;
        if (entry < min(uint(max(active, 0)), rcCapacity(N)))
        {
            index = RcProbesRO.Load((rcDataBase(N) + entry) * RcProbeStride + RcProbeActive);
            if (index < rcDataBase(N) || index >= rcDataBase(N + 1u) || rcLoadKey(index).w == 0)
                index = RcNoProbe;
        }
        gsIndex = index;
    }
    GroupMemoryBarrierWithGroupSync();
    uint index = gsIndex;
    bool live = index != RcNoProbe;
    int4 key = live ? rcLoadKey(index) : int4(0, 0, 0, 0);
    if (lane < 8u)
    {
        uint p = RcNoProbe;
        float w = 0.0;
        if (live && N + 1u < RcCascades)
        {
            int3 o = int3(int(lane & 1u), int((lane >> 1) & 1u), int(lane >> 2));
            p = rcFind(rcMergeParentBase(key.xyz) + o, key.w - 1, min(N + 1u, RcCascades - 1u));
            w = rcMergeParentWeight(key.xyz, o);
        }
        gsParent[lane] = p;
        gsParentWeight[lane] = w;
    }
    GroupMemoryBarrierWithGroupSync();

    const uint bins = rcBinCount(N);
    const float keep = RcParams.w > 0.0 ? RcParams.w : RcHistoryKeep;
    const bool countWeight = (RcPassInfo.y & RcMergeFlagCountWeight) != 0u;
    const bool decay = (RcPassInfo.y & RcMergeFlagNoDecay) == 0u;
#if RC_MERGE_CASCADE == 0
    [unroll]
#else
    [loop]
#endif
    for (uint first = 0u; first < bins; first += 64u)
    {
        uint bin = first + lane;
        float4 value = float4(0.0, 0.0, 0.0, 0.0);
        float t0Value = 0.0; // c0: the bin's interval transmittance
        uint rayOut = 0u;
        if (live && bin < bins)
        {
            uint address = rcBinSlot(N, index, bin) * 16u;
            uint counts = RcAccumN.Load(address + 12u);
            uint rayUnits = counts & 0xffffu, passUnits = min(counts >> 16, rayUnits);
            if (rayUnits != 0u)
            {
                uint3 sums = RcAccumN.Load3(address);
                RcMergeBin m = rcMergeBin(sums, rayUnits, passUnits);
                float3 parent = float3(0.0, 0.0, 0.0);
                float parentV = 1.0; // beyond the top cascade, or no parent data: everything escapes (vanilla sky)
                if (N + 1u < RcCascades && m.transmittance > 0.0)
                {
                    float3 sum = float3(0.0, 0.0, 0.0);
                    float sumV = 0.0, weights = 0.0;
                    [unroll] for (uint corner = 0u; corner < 8u; corner++)
                    {
                        uint p = gsParent[corner];
                        if (p == RcNoProbe)
                            continue;
                        uint slot = rcReducedSlot(min(N + 1u, RcCascades - 1u), p, bin);
                        uint reduced = RcReduced.Load(slot * 4u);
                        if (reduced == RcNoReduced)
                            continue;
                        uint aux = RcReducedAux.Load(slot * 4u);
                        float w = gsParentWeight[corner] * (countWeight ? rcAuxRays(aux) : 1.0);
                        if (!(w > 0.0))
                            continue;
                        sum += w * rcUnpackR11G11B10(reduced);
                        sumV += w * rcAuxVisibility(aux);
                        weights += w;
                    }
                    if (weights > 0.0)
                    {
                        parent = sum / weights;
                        parentV = sumV / weights;
                    }
                }
                value = float4(m.radiance + m.transmittance * parent, m.transmittance * parentV);
                t0Value = m.transmittance;
                const uint visCascades = (RcPassInfo.y >> RcMergeVisShift) & 7u;
                if (visCascades != 0u && N >= visCascades)
                    value.a = 1.0;
                rayOut = rayUnits;
                if (decay)
                {
                    uint4 kept = rcDecayBin(sums, rayUnits, passUnits, keep);
                    RcAccumN.Store4(address, kept);
                }
            }
        }
        if (N == 0u)
        {
            if (live && bin < bins)
            {
                uint slot = rcBinSlot(0u, index, bin);
                RcMerged.Store(slot * 4u, rayOut ? rcPackR11G11B10(value.rgb) : 0u);
                RcMergedAux.Store(slot * 4u, rayOut ? rcPackAux(value.a, rayOut) : 0u);
#if RC_MERGE_CASCADE == 0
                RcMergedT0.Store(slot * 4u, rayOut ? asuint(t0Value) : 0u);
#endif
            }
        }
        else
        {
            gsValue[lane] = value;
            gsRays[lane] = rayOut;
            GroupMemoryBarrierWithGroupSync();
            if (live && (lane & 3u) == 0u && bin < bins)
            {
                float4 sum = float4(0.0, 0.0, 0.0, 0.0);
                float valid = 0.0;
                uint rays = 0u;
                [unroll] for (uint c = 0u; c < 4u; c++)
                {
                    if (gsRays[lane + c] != 0u)
                    {
                        sum += gsValue[lane + c];
                        valid += 1.0;
                        rays += gsRays[lane + c];
                    }
                }
                uint slot = rcReducedSlot(N, index, bin >> 2);
                RcReduced.Store(slot * 4u, valid > 0.0 ? rcPackR11G11B10(sum.rgb / valid) : RcNoReduced);
                RcReducedAux.Store(slot * 4u, valid > 0.0 ? rcPackAux(sum.a / valid, rays) : 0u);
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }
}
