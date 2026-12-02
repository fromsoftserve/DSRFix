// Split Radiance Cascades for DSR, probe core: sparse world-space probe allocation. Port of PTDE
// d3d9_ptde_rc_probes.comp (modes 0/1/4/2) with the D3D11 changes listed in docs/rc-contract.md §12.
// Probes live in a per-cascade hash table that is rebuilt every frame from a persistent data list (RcProbes). Each
// data index keeps its exact cell key and a lifetime; free indices sit on a per-cascade stack. Per frame:
//   CSLifetime   (one thread per data index): free expired / duplicate / unreachable probes (pushed to the free stack
//                and the freed list), decrement the rest and re-insert them under their own index, append to active.
//   CSArgs       (one thread): indirect dispatch args from the counters (docs §6).
//   CSClearFreed (one group per freed probe): zero its bins, so a reused index does not inherit old light.
//   CSSeed       (one thread per record): depth -> camera-relative position -> exact absolute cells at two LOD levels;
//                find or insert both into cascade 0, reset lifetime, store the two c0 indices per record.
//   CSResolve    (per record): records that saw RcPending look the key up again.
//   CSFill       (cascade n = RcPassInfo.x, one thread per active entry of n-1): find or insert the parent (cell >> 1,
//                same level); its lifetime becomes at least the child's, so all cascades expire together.
// Overflow (PTDE round 1/4 fixes): a cascade with no free index fails new keys before claiming a table slot; when a
// cascade failed allocations in the previous frame, probes not seen for RcPressureFrames frames are freed. With
// RcFlagEarlyEvict (EarlyEvict=1, review fix B) a cascade above RcEvictOccupancy of its capacity at seed time also sets
// the pressure flag, so the next frame frees stale probes before new keys fail (the one-frame "no probe" holes while
// turning came from evicting only after a frame of failures).
#include "rc_frame.hlsl"

#if defined(RC_PASS_ARGS)
ByteAddressBuffer RcCountersRO : register(t7);
RWByteAddressBuffer RcArgs : register(u0);

[numthreads(1, 1, 1)]
void CSArgs()
{
    uint active[4], freed = 0u;
    [unroll] for (uint n = 0u; n < 4u; n++)
    {
        active[n] = min(uint(max(asint(RcCountersRO.Load(4u * (RcCntActive + n))), 0)), rcCapacity(n));
        freed += uint(max(asint(RcCountersRO.Load(4u * (RcCntFreed + n))), 0));
    }
    RcArgs.Store3(12u * RcArgsClearFreed, uint3(min(freed, RcClearFreedGroupsX),
        max((freed + RcClearFreedGroupsX - 1u) / RcClearFreedGroupsX, 1u), 1u)); // 65535 groups per axis
    [unroll] for (uint f = 1u; f < 4u; f++)
        RcArgs.Store3(12u * (RcArgsFill + f), uint3((active[f - 1u] + 63u) / 64u, 1u, 1u));
    [unroll] for (uint c = 0u; c < 4u; c++)
    {
        RcArgs.Store3(12u * (RcArgsPerProbeGroup + c), uint3(active[c], 1u, 1u));
        RcArgs.Store3(12u * (RcArgsPerProbeThread + c), uint3((active[c] + 63u) / 64u, 1u, 1u));
    }
    [unroll] for (uint r = 12u; r < RcArgsCount; r++)
        RcArgs.Store3(12u * r, uint3(0u, 1u, 1u));
}

#elif defined(RC_PASS_CLEAR_FREED)
ByteAddressBuffer RcProbesRO : register(t5);
ByteAddressBuffer RcCountersRO : register(t7);
RWByteAddressBuffer RcAccum0 : register(u0);
RWByteAddressBuffer RcAccum1 : register(u1);
RWByteAddressBuffer RcAccum2 : register(u2);
RWByteAddressBuffer RcAccum3 : register(u3);

[numthreads(64, 1, 1)]
void CSClearFreed(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    uint g = group.y * RcClearFreedGroupsX + group.x, n = 0u;
    [loop] for (; n < RcCascades; n++)
    {
        uint count = min(uint(max(asint(RcCountersRO.Load(4u * (RcCntFreed + n))), 0)), rcCapacity(n));
        if (g < count)
            break;
        g -= count;
    }
    if (n >= RcCascades)
        return;
    uint index = RcProbesRO.Load((rcDataBase(n) + g) * RcProbeStride + RcProbeFreed);
    if (index < rcDataBase(n) || index >= rcDataBase(n + 1u))
        return;
    uint bins = rcBinCount(n);
    [loop] for (uint bin = lane; bin < bins; bin += 64u)
    {
        uint address = rcBinSlot(n, index, bin) * 16u;
        if (n == 0u)
            RcAccum0.Store4(address, uint4(0u, 0u, 0u, 0u));
        else if (n == 1u)
            RcAccum1.Store4(address, uint4(0u, 0u, 0u, 0u));
        else if (n == 2u)
            RcAccum2.Store4(address, uint4(0u, 0u, 0u, 0u));
        else
            RcAccum3.Store4(address, uint4(0u, 0u, 0u, 0u));
    }
}

#else
Texture2D<float> RcDepth : register(t0);
Texture2D<float2> RcObjectMotion : register(t2);
globallycoherent RWByteAddressBuffer RcTable : register(u0);
globallycoherent RWByteAddressBuffer RcProbes : register(u1);
RWByteAddressBuffer RcCounters : register(u2);
RWByteAddressBuffer RcRecordProbes : register(u3);

#define RC_TABLE RcTable
#define RC_PROBES RcProbes
#include "rc_table.hlsl"

int counterLoad(uint i) { return asint(RcCounters.Load(4u * i)); }
int counterAdd(uint i, int value)
{
    uint original;
    RcCounters.InterlockedAdd(4u * i, uint(value), original);
    return asint(original);
}
uint probeAddress(uint row, uint field) { return row * RcProbeStride + field; }

void appendActive(uint n, uint index)
{
    int a = counterAdd(RcCntActive + n, 1);
    if (uint(a) < rcCapacity(n))
        RcProbes.Store(probeAddress(rcDataBase(n) + uint(a), RcProbeActive), index);
}

uint allocate(uint n)
{
    uint result = RcNoProbe;
    int top = counterAdd(RcCntFreeTop + n, -1);
    if (top > 0)
    {
        result = RcProbes.Load(probeAddress(rcDataBase(n) + uint(top - 1), RcProbeFree));
    }
    else
    {
        // Only pops happen in the allocating passes, so restoring the counter loses no entry.
        counterAdd(RcCntFreeTop + n, 1);
        int high = counterAdd(RcCntHigh + n, 1);
        if (uint(high) < rcCapacity(n))
            result = rcDataBase(n) + uint(high);
        else
            counterAdd(RcCntHigh + n, -1);
    }
    return result;
}

uint pressureSlot(uint n, uint frame) { return RcCntPressure + 4u * (frame & 1u) + n; }
static const uint RcEvictOccupancyNum = 4u, RcEvictOccupancyDen = 5u; // 80 %

void allocationFailed(uint n)
{
    counterAdd(RcCntAllocFail + n, 1);
    counterAdd(pressureSlot(n, RcFrameInfo.x), 1);
}

// No free index left (racy read; allocate() still decides).
bool cascadeFull(uint n)
{
    return counterLoad(RcCntFreeTop + n) <= 0 && counterLoad(RcCntHigh + n) >= int(rcCapacity(n));
}

// Finds or inserts probe (c, level) in cascade n and raises its lifetime to at least `life`. Returns its data index,
// RcPending when another thread claimed the key in this pass and has not yet published its index, or RcNoProbe.
uint touch(int3 c, int level, uint n, uint life)
{
    // FXC 10.0.26100 /O3 drops stores/atomics placed just before a return inside this [loop] (seen in the DXBC:
    // the publish store, the pending counter and allocationFailed after a won claim; caught by rc_harness). So the
    // loop only DECIDES the outcome and breaks; every side effect happens once, after the loop.
    static const uint kChainFull = 0u, kCascadeFull = 1u, kClaimed = 2u, kFailedPublish = 3u, kPending = 4u, kFound = 5u;
    uint2 key = rcKey(c, level, n);
    uint slots = rcTableSlots(n), base = rcTableBase(n);
    uint outcome = kChainFull, slot = 0u, found = RcNoProbe, steps = RcTableProbes;
    [loop] for (uint i = 0u; i < RcTableProbes; i++)
    {
        steps = i;
        uint s = base + (key.x + i) % slots;
        uint stored = RcTable.Load(s * 8u);
        if (stored == 0u)
        {
            if (cascadeFull(n))
            {
                outcome = kCascadeFull;
                break;
            }
            RcTable.InterlockedCompareExchange(s * 8u, 0u, key.y, stored);
            if (stored == 0u)
            {
                outcome = kClaimed;
                slot = s;
                break;
            }
        }
        if (stored != key.y)
            continue;
        uint published = RcTable.Load(s * 8u + 4u);
        if (published == RcNoProbe)
        {
            outcome = kFailedPublish;
            break;
        }
        if (published == 0u)
        {
            outcome = kPending;
            break;
        }
        if (!rcSameKey(published - 1u, c, level))
            continue; // check-word collision with another cell
        outcome = kFound;
        found = published - 1u;
        break;
    }

    uint result = RcNoProbe;
    if (outcome != kChainFull && steps >= RcLongChain)
        counterAdd(RcCntLongTouch, 1); // rare at the table's <= 0.5 load (chain full has its own counter)
    if (outcome == kChainFull)
    {
        counterAdd(RcCntTableFull + n, 1);
    }
    else if (outcome == kCascadeFull)
    {
        allocationFailed(n);
    }
    else if (outcome == kPending)
    {
        counterAdd(RcCntPending, 1);
        result = RcPending;
    }
    else if (outcome == kFound)
    {
        uint previous;
        RcProbes.InterlockedMax(probeAddress(found, RcProbeLife), life, previous);
        result = found;
    }
    else if (outcome == kClaimed)
    {
        uint index = allocate(n);
        if (index != RcNoProbe)
        {
            RcProbes.Store4(probeAddress(index, RcProbeKey), asuint(int4(c, level + 1)));
            RcProbes.Store(probeAddress(index, RcProbeLife), life);
            DeviceMemoryBarrier();
            RcTable.Store(slot * 8u + 4u, index + 1u);
            appendActive(n, index);
            result = index;
        }
        else
        {
            allocationFailed(n);
            RcTable.Store(slot * 8u + 4u, RcNoProbe);
        }
    }
    // kFailedPublish: another thread's claim failed allocation; nothing to count here (it counted itself).
    return result;
}

// Releases data index `index` of cascade n (key cleared, pushed to the freed list and the free stack). The caller
// writes the lifetime (CSLifetime keeps a single life store site, see there).
void freeProbe(uint n, uint index)
{
    RcProbes.Store4(probeAddress(index, RcProbeKey), uint4(0u, 0u, 0u, 0u));
    int f = counterAdd(RcCntFreed + n, 1);
    if (uint(f) < rcCapacity(n))
        RcProbes.Store(probeAddress(rcDataBase(n) + uint(f), RcProbeFreed), index); // bins zeroed by CSClearFreed
    int top = counterAdd(RcCntFreeTop + n, 1);
    RcProbes.Store(probeAddress(rcDataBase(n) + uint(top), RcProbeFree), index);
}

[numthreads(64, 1, 1)]
void CSLifetime(uint3 id : SV_DispatchThreadID)
{
    // Same shape as touch() (FXC 10.0.26100 /O3 drops stores/atomics before in-loop returns, and stores when another
    // branch writes the same address): the loop only decides the outcome; every side effect happens once after it,
    // with one store site per address (life: decremented or 0; publish word: only on insert).
    static const uint kChainFull = 0u, kExpire = 1u, kInserted = 2u, kDuplicate = 3u;
    uint index = id.x;
    if (index >= RcTotalCapacity)
        return;
    int4 k = rcLoadKey(index);
    if (k.w == 0)
        return; // free index: no side effects
    uint n = rcCascadeOf(index);
    uint life = RcProbes.Load(probeAddress(index, RcProbeLife));
    // Last frame's pressure slot (the seed pass clears it after this pass has read it).
    bool pressure = counterLoad(pressureSlot(n, RcFrameInfo.x + 1u)) > 0;
    uint outcome = kChainFull, slot = 0u, steps = 0u;
    if (life == 0u || (pressure && life + RcPressureFrames < RcFrameInfo.y))
    {
        outcome = kExpire;
    }
    else
    {
        int level = k.w - 1;
        uint2 key = rcKey(k.xyz, level, n);
        uint slots = rcTableSlots(n), base = rcTableBase(n);
        [loop] for (uint i = 0u; i < RcTableProbes; i++)
        {
            steps = i;
            uint s = base + (key.x + i) % slots;
            uint stored;
            RcTable.InterlockedCompareExchange(s * 8u, 0u, key.y, stored);
            if (stored == 0u)
            {
                outcome = kInserted;
                slot = s;
                break;
            }
            if (stored != key.y)
                continue;
            uint published = RcTable.Load(s * 8u + 4u);
            // Matching check word, not yet published: another CSLifetime thread claimed this key in this pass (it
            // publishes after its loop, so this is the normal state inside one thread group). Lifetime claims never
            // fail allocation, so the claimer survives: treat it as a duplicate and keep the claimer's index. A
            // different cell with the same 32-bit check word in the same chain would be freed too (~2^-32; reseeded).
            if (published == 0u ||
                (published != RcNoProbe && published - 1u != index && rcSameKey(published - 1u, k.xyz, level)))
            {
                outcome = kDuplicate; // same key under another index (an earlier race): keep the claimed/published one
                break;
            }
        }
    }

    if (outcome == kInserted)
    {
        RcTable.Store(slot * 8u + 4u, index + 1u);
        appendActive(n, index);
        if (steps >= RcLongChain)
            counterAdd(RcCntLongLifetime, 1);
    }
    else
    {
        if (outcome == kChainFull)
            counterAdd(RcCntTableFull + n, 1); // drop rather than keep an unreachable probe
        freeProbe(n, index);
    }
    RcProbes.Store(probeAddress(index, RcProbeLife), outcome == kInserted ? life - 1u : 0u);
}

// Exact absolute cells and LOD levels of record q (docs §1, §4). False for sky, invalid or too distant depth, and
// for dynamic objects unless RcFlagSeedCharacters.
bool recordCells(uint2 q, out int3 c[2], out int level[2])
{
    c[0] = c[1] = int3(0, 0, 0);
    level[0] = level[1] = 0;
    uint2 size = RcScreen.xy;
    uint2 p = rcRecordSource(q, size);
    float d = RcDepth.Load(int3(p, 0));
    if (!(d > 0.0) || !(d < 1.0) || abs(d - RcProj.z) < 1e-7)
        return false;
    if ((RcFrameInfo.z & (RcFlagObjectMotion | RcFlagSeedCharacters)) == RcFlagObjectMotion &&
        RcObjectMotion.Load(int3(p, 0)).x < 1.0)
        return false;
    float z = rcViewZ(d, RcProj.z, RcProj.w);
    if (!(z > 0.0) || z > RcParams.x)
        return false;
    float3 rel = rcWorldFromDepth(p, d);
    float cell = RcParams.y * rcPixelWorld(rcLodDistance(rel), RcParams.z);
    if (any(isnan(rel)) || any(isinf(rel)) || !(cell > 0.0) || isinf(cell))
        return false;
    int lower = rcLevelForCell(cell);
    int3 base = rcBaseCell(rel, RcCamCell.xyz, RcCamFrac.xyz);
    [unroll] for (int i = 0; i < 2; i++)
    {
        level[i] = lower + i;
        c[i] = base >> level[i];
    }
    return true;
}

uint recordAddress(uint2 q) { return (q.y * RcScreen.z + q.x) * 8u; }

[numthreads(8, 8, 1)]
void CSSeed(uint3 id : SV_DispatchThreadID)
{
    uint2 q = id.xy;
    // The lifetime pass has read last frame's pressure; clear it so it can collect the frame after this one.
    if (all(q == 0u))
    {
        [unroll] for (uint n = 0u; n < RcCascades; n++)
        {
            RcCounters.Store(4u * pressureSlot(n, RcFrameInfo.x + 1u), 0u);
            // Early eviction: occupancy after this frame's lifetime pass (racy against this dispatch's allocations,
            // which only raise it). This frame's slot is read by the next lifetime pass, like a failure would be.
            int live = counterLoad(RcCntHigh + n) - counterLoad(RcCntFreeTop + n);
            if ((RcFrameInfo.z & RcFlagEarlyEvict) != 0u &&
                uint(max(live, 0)) * RcEvictOccupancyDen > rcCapacity(n) * RcEvictOccupancyNum)
                counterAdd(pressureSlot(n, RcFrameInfo.x), 1);
        }
    }
    if (any(q >= RcScreen.zw))
        return;
    RcRecordProbes.Store2(recordAddress(q), uint2(RcNoProbe, RcNoProbe));
    int3 c[2];
    int level[2];
    if (!recordCells(q, c, level))
        return;
    counterAdd(RcCntSeeded, 1);
    uint2 indices;
    indices.x = touch(c[0], level[0], 0u, RcFrameInfo.y);
    indices.y = touch(c[1], level[1], 0u, RcFrameInfo.y);
    RcRecordProbes.Store2(recordAddress(q), indices);
}

[numthreads(8, 8, 1)]
void CSResolve(uint3 id : SV_DispatchThreadID)
{
    uint2 q = id.xy;
    if (any(q >= RcScreen.zw))
        return;
    uint2 indices = RcRecordProbes.Load2(recordAddress(q));
    if (indices.x != RcPending && indices.y != RcPending)
        return;
    int3 c[2];
    int level[2];
    recordCells(q, c, level);
    if (indices.x == RcPending)
        indices.x = rcFind(c[0], level[0], 0u);
    if (indices.y == RcPending)
        indices.y = rcFind(c[1], level[1], 0u);
    RcRecordProbes.Store2(recordAddress(q), indices);
}

[numthreads(64, 1, 1)]
void CSFill(uint3 id : SV_DispatchThreadID)
{
    uint n = RcPassInfo.x;
    if (n == 0u || n >= RcCascades)
        return;
    uint entry = id.x;
    int activeCount = counterLoad(RcCntActive + n - 1u);
    if (entry >= min(uint(max(activeCount, 0)), rcCapacity(n - 1u)))
        return;
    uint child = RcProbes.Load(probeAddress(rcDataBase(n - 1u) + entry, RcProbeActive));
    int4 k = rcLoadKey(child);
    if (k.w == 0)
        return;
    touch(rcParentCell(k.xyz), k.w - 1, n, RcProbes.Load(probeAddress(child, RcProbeLife)));
}
#endif
