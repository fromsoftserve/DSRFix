// Parity test shader: evaluates the shared RC functions on GPU so suite_parity.cpp can compare them with the C++ mirror.
// Output word i (RWByteAddressBuffer u0) is computed from input word i (ByteAddressBuffer t0) and its section:
//   0 BIN    directionBin(binDirection(b, n), n), cascades concatenated (2720)
//   1 CHILD  directionBin(binDirection(c, n + 1), n), n = 0..2, c < 4 * binCount(n) (2688)
//   2 HIT    hitCascade(asfloat(in), hitCell)
//   3 R11    4 words per vector (in: x, y, z, 0): pack, then the bits of unpack(pack).xyz
//   4 MORTON 2 words per bin: demorton(b) as x | y << 16, then morton(demorton(b))
//   5 HASH   hash(in)
//   6 BINDIR 3 words per bin: asuint(binDirection(b, n).xyz)
//   7 KEYS   contract key pack/unpack vectors (see rc_parity_adapter.hlsl, P_HAVE_KEYS)
#include "rc_parity_adapter.hlsl"

cbuffer Parity : register(b0)
{
    uint4 g_starts[2]; // section starts 0..7
    uint4 g_misc;    // x: end (total outputs), y: asuint(hitCell)
};
ByteAddressBuffer g_in : register(t0);
RWByteAddressBuffer g_out : register(u0);

uint sectionStart(uint s) { return g_starts[s >> 2][s & 3u]; }

// Splits a flat bin index over cascades 0..3 (each with `scale` * binCount(n) entries).
void splitCascades(inout uint r, out uint n, uint scale)
{
    n = 0u;
    [loop] while (n < 3u && r >= scale * P_binCount(n)) {
        r -= scale * P_binCount(n);
        n++;
    }
}

[numthreads(64, 1, 1)]
void CS(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    if (i >= g_misc.x)
        return;
    uint s = 0u;
    [unroll] for (uint k = 1u; k < 8u; k++)
        if (i >= sectionStart(k))
            s = k;
    uint r = i - sectionStart(s);
    uint inWord = g_in.Load(4u * i);
    uint v = 0xdeadbeefu;
    uint n;
    if (s == 0u) {
        splitCascades(r, n, 1u);
        v = P_directionBin(P_binDirection(r, n), n);
    } else if (s == 1u) {
        splitCascades(r, n, 4u);
        v = P_directionBin(P_binDirection(r, n + 1u), n);
    } else if (s == 2u) {
        v = P_hitCascade(asfloat(inWord), asfloat(g_misc.y));
    } else if (s == 3u) {
        uint base = i - (r % 4u);
        float3 vec = asfloat(uint3(g_in.Load(4u * base), g_in.Load(4u * base + 4u), g_in.Load(4u * base + 8u)));
        uint packed = P_packR11G11B10(vec);
        uint w = r % 4u;
        v = w == 0u ? packed : asuint(P_unpackR11G11B10(packed)[w - 1u]);
    } else if (s == 4u) {
        uint b = r / 2u;
        splitCascades(b, n, 1u);
        uint2 c = P_demorton(b);
        v = (r % 2u) == 0u ? (c.x | (c.y << 16)) : P_morton(c);
    } else if (s == 5u) {
        v = P_hash(inWord);
    } else if (s == 6u) {
        uint b = r / 3u;
        splitCascades(b, n, 1u);
        v = asuint(P_binDirection(b, n)[r % 3u]);
    } else {
#if P_HAVE_KEYS
        v = P_keyTest(r, g_in, i);
#endif
    }
    g_out.Store(4u * i, v);
}
