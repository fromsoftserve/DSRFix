// Split RC read-only probe lookups (docs/rc-contract.md §3). Define RC_TABLE and RC_PROBES as the names of the bound
// RcTable / RcProbes buffers ([RW]ByteAddressBuffer) before including.
#ifndef RC_TABLE_HLSL
#define RC_TABLE_HLSL

#include "rc_common.hlsl"

int4 rcLoadKey(uint index) { return asint(RC_PROBES.Load4(index * RcProbeStride + RcProbeKey)); }

bool rcSameKey(uint index, int3 c, int level)
{
    return all(rcLoadKey(index) == int4(c, level + 1));
}

// Data index of probe (c, level) in cascade n, or RcNoProbe.
uint rcFind(int3 c, int level, uint n)
{
    uint2 key = rcKey(c, level, n);
    uint slots = rcTableSlots(n), base = rcTableBase(n);
    [loop] for (uint i = 0u; i < RcTableProbes; i++)
    {
        uint slot = base + (key.x + i) % slots;
        uint2 entry = RC_TABLE.Load2(slot * 8u);
        if (entry.x == 0u)
            return RcNoProbe;
        if (entry.x != key.y)
            continue;
        if (entry.y != 0u && entry.y != RcNoProbe && rcSameKey(entry.y - 1u, c, level))
            return entry.y - 1u;
    }
    return RcNoProbe;
}

#endif
