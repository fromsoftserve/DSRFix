// Harness-local HLSL port of PTDE's d3d9_ptde_rc_common.glsl (bin / interval / hash / R11G11B10 functions only).
// Used ONLY by the "selftest" suites to prove the harness plumbing (compile, dispatch, readback, compare) works
// before / independently of the probe-core shaders/rc/rc_common.hlsl. Not shipped, not the contract.
#ifndef RC_COMMON_REF_HLSL
#define RC_COMMON_REF_HLSL

static const uint RefCascades = 4u;
static const uint RefBaseDirections = 4u;
static const float RefC0Length = 1.5957691216;

uint refHash(uint x)
{
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

uint2 refBinGrid(uint n) { uint d = RefBaseDirections << n; return uint2(2u * d, d); }
uint refBinCount(uint n) { uint2 g = refBinGrid(n); return g.x * g.y; }

uint refSpread(uint v)
{
    v &= 0x0000ffffu;
    v = (v | (v << 8)) & 0x00ff00ffu;
    v = (v | (v << 4)) & 0x0f0f0f0fu;
    v = (v | (v << 2)) & 0x33333333u;
    v = (v | (v << 1)) & 0x55555555u;
    return v;
}
uint refCompact(uint v)
{
    v &= 0x55555555u;
    v = (v | (v >> 1)) & 0x33333333u;
    v = (v | (v >> 2)) & 0x0f0f0f0fu;
    v = (v | (v >> 4)) & 0x00ff00ffu;
    v = (v | (v >> 8)) & 0x0000ffffu;
    return v;
}
uint refMorton(uint2 cell) { return refSpread(cell.x) | (refSpread(cell.y) << 1); }
uint2 refDemorton(uint index) { return uint2(refCompact(index), refCompact(index >> 1)); }

float2 refEncodeDirection(float3 d)
{
    return float2(frac(atan2(d.y, d.x) / 6.28318530718), saturate(0.5 * d.z + 0.5));
}
float3 refDecodeDirection(float2 uv)
{
    float phi = 6.28318530718 * uv.x;
    float z = 2.0 * uv.y - 1.0;
    float r = sqrt(max(1.0 - z * z, 0.0));
    return float3(r * cos(phi), r * sin(phi), z);
}
uint refDirectionBin(float3 d, uint n)
{
    uint2 g = refBinGrid(n);
    uint2 cell = min(uint2(refEncodeDirection(d) * float2(g)), g - 1u);
    return refMorton(cell);
}
float3 refBinDirection(uint bin, uint n)
{
    return refDecodeDirection((float2(refDemorton(bin)) + 0.5) / float2(refBinGrid(n)));
}

uint refHitCascade(float t, float c0Cell)
{
    float k = ceil(max(0.5 * log2(t / (RefC0Length * c0Cell)), 0.0));
    return uint(min(k, float(RefCascades - 1u)));
}

uint refPackR11G11B10(float3 v)
{
    v = clamp(v, 0.0, 65000.0);
    uint r = (f32tof16(v.r) >> 4) & 0x7ffu;
    uint g = (f32tof16(v.g) >> 4) & 0x7ffu;
    uint b = (f32tof16(v.b) >> 5) & 0x3ffu;
    return r | (g << 11) | (b << 22);
}
float3 refUnpackR11G11B10(uint p)
{
    return float3(f16tof32((p & 0x7ffu) << 4), f16tof32(((p >> 11) & 0x7ffu) << 4), f16tof32(((p >> 22) & 0x3ffu) << 5));
}

#endif
