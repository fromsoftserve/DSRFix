// Parity section 7 (KEYS): contract functions of shaders/rc/rc_common.hlsl that have no PTDE GLSL equivalent or a
// DSR-specific layout (keys, cells, LOD, parents, slots). 16 input words -> 16 output words per vector; input word 0
// is the vector kind. Mirrored word for word by contract::keyParityExpected (src/rc_contract.h).
#ifndef RC_PARITY_KEYS_HLSL
#define RC_PARITY_KEYS_HLSL

#define RCK_STRIDE 16u
#define RCK_CELL   1u  // in: kind, c.xyz, level, n          out: key.xy, parent xyz, merge base xyz, 8 merge weights
#define RCK_ABS    2u  // in: kind, rel xyz (f), camCell xyz, camFrac xyz (f), level, offset (f)
                       // out: baseCell xyz, absCell xyz, cellCoord base xyz, cellCoord frac xyz (f), 3 x 0
#define RCK_SCALAR 3u  // in: kind, wanted (f), level, n, index, bin, depth (f), m22 (f), m32 (f), qx, qy, w, h
                       // out: levelForCell, cellSize (f), intervalEnd(n, cellSize) (f), binSlot, reducedSlot,
                       //      cascadeOf, dataBase, tableBase, tableSlots, viewZ (f), recordSource xy, recordsExtent xy,
                       //      capacity, binCount

uint rcKeyTestWord(uint r, ByteAddressBuffer src, uint i)
{
    uint w = r % RCK_STRIDE;
    uint base = 4u * (i - w);
    uint in_[RCK_STRIDE];
    [unroll] for (uint k = 0u; k < RCK_STRIDE; k++)
        in_[k] = src.Load(base + 4u * k);
    uint out_[RCK_STRIDE];
    [unroll] for (uint m = 0u; m < RCK_STRIDE; m++)
        out_[m] = 0u;

    if (in_[0] == RCK_CELL) {
        int3 c = int3(asint(in_[1]), asint(in_[2]), asint(in_[3]));
        int level = asint(in_[4]);
        uint n = in_[5];
        uint2 key = rcKey(c, level, n);
        int3 p = rcParentCell(c);
        int3 mb = rcMergeParentBase(c);
        out_[0] = key.x; out_[1] = key.y;
        out_[2] = asuint(p.x); out_[3] = asuint(p.y); out_[4] = asuint(p.z);
        out_[5] = asuint(mb.x); out_[6] = asuint(mb.y); out_[7] = asuint(mb.z);
        [unroll] for (uint o = 0u; o < 8u; o++)
            out_[8u + o] = asuint(rcMergeParentWeight(c, int3(o & 1u, (o >> 1) & 1u, o >> 2)));
    } else if (in_[0] == RCK_ABS) {
        float3 rel = asfloat(uint3(in_[1], in_[2], in_[3]));
        int3 camCell = int3(asint(in_[4]), asint(in_[5]), asint(in_[6]));
        float3 camFrac = asfloat(uint3(in_[7], in_[8], in_[9]));
        int level = asint(in_[10]);
        float offset = asfloat(in_[11]);
        int3 b = rcBaseCell(rel, camCell, camFrac);
        int3 a = rcAbsCell(rel, camCell, camFrac, level);
        int3 cb;
        float3 f = rcCellCoord(rel, camCell, camFrac, level, offset, cb);
        out_[0] = asuint(b.x); out_[1] = asuint(b.y); out_[2] = asuint(b.z);
        out_[3] = asuint(a.x); out_[4] = asuint(a.y); out_[5] = asuint(a.z);
        out_[6] = asuint(cb.x); out_[7] = asuint(cb.y); out_[8] = asuint(cb.z);
        out_[9] = asuint(f.x); out_[10] = asuint(f.y); out_[11] = asuint(f.z);
    } else if (in_[0] == RCK_SCALAR) {
        float wanted = asfloat(in_[1]);
        int level = asint(in_[2]);
        uint n = in_[3];
        uint index = in_[4];
        uint bin = in_[5];
        out_[0] = asuint(rcLevelForCell(wanted));
        float cell = rcCellSize(level);
        out_[1] = asuint(cell);
        out_[2] = asuint(rcIntervalEnd(n, cell));
        out_[3] = rcBinSlot(n, index, bin);
        out_[4] = n >= 1u ? rcReducedSlot(n, index, bin / 4u) : 0u;
        out_[5] = rcCascadeOf(index);
        out_[6] = rcDataBase(n);
        out_[7] = rcTableBase(n);
        out_[8] = rcTableSlots(n);
        out_[9] = asuint(rcViewZ(asfloat(in_[6]), asfloat(in_[7]), asfloat(in_[8])));
        uint2 size = uint2(in_[11], in_[12]);
        uint2 src = rcRecordSource(uint2(in_[9], in_[10]), size);
        uint2 ext = rcRecordsExtent(size);
        out_[10] = src.x; out_[11] = src.y;
        out_[12] = ext.x; out_[13] = ext.y;
        out_[14] = rcCapacity(n);
        out_[15] = rcBinCount(n);
    }
    uint v = 0u;
    [unroll] for (uint q = 0u; q < RCK_STRIDE; q++)
        if (q == w)
            v = out_[q];
    return v;
}

#endif
