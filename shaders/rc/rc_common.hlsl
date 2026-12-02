// Split Radiance Cascades (Freeman, Sannikov, Pitt-Francis 2026, arXiv 2607.20384) shared definitions for DSR.
// Ported from the PTDE reference (ptde-split-rc: d3d9_ptde_rc_common.glsl). See docs/rc-contract.md.
// PURE: no resources, no cbuffers, so the test harness can compile and unit-test every function here.
// Must match the Rc* mirrors in src/rc_internal.h.
#ifndef RC_COMMON_HLSL
#define RC_COMMON_HLSL

static const uint RcCascades = 4u;
static const uint RcCapacities[4] = { 49152u, 16384u, 5120u, 1536u };
static const uint RcDataBases[5] = { 0u, 49152u, 65536u, 70656u, 72192u };
static const uint RcTotalCapacity = 72192u;
static const uint RcTableProbes = 32u;      // linear probing limit
static const float RcBaseCell = 1.0 / 64.0; // level-0 cell (metres); level L is RcBaseCell * 2^L
static const int RcMaxLevel = 20;
static const uint RcNoProbe = 0xffffffffu;
static const uint RcPending = 0xfffffffeu;  // key claimed this pass, data index not yet published
static const uint RcNoReduced = 0xffffffffu;

static const uint RcBaseDirections = 4u;      // cascade 0: (8, 4) grid, 32 bins
static const float RcC0Length = 1.5957691216; // interval 0 length in c0 cells, sqrt(32 / 4pi)

static const float RcRadianceScale = 1024.0;  // accumulator fixed point per unit radiance
static const float RcMaxRayRadiance = 64.0;   // per-channel clamp of one deposited ray
static const uint RcCountUnit = 16u;          // one ray in count units
static const float RcHistoryKeep = 0.9;
static const uint RcRecordStride = 2u;        // seed grid: one record per 2x2 pixels
static const uint RcPressureFrames = 4u;
static const float RcTwoPi = 6.28318530718;

// Counter indices (RcCounters, int32). [0, 32) per frame, [32, 64) persistent.
static const uint RcCntActive = 0u;       // + n
static const uint RcCntAllocFail = 4u;    // + n
static const uint RcCntTableFull = 8u;    // + n
static const uint RcCntSeeded = 12u;
static const uint RcCntPending = 13u;
static const uint RcCntFreed = 14u;       // + n
static const uint RcCntRays = 18u;
static const uint RcCntHits = 19u;
static const uint RcCntExits = 20u;
static const uint RcCntMisses = 21u;
static const uint RcCntVoxelHits = 22u;
static const uint RcCntDirectHits = 23u;
static const uint RcCntHigh = 32u;        // + n
static const uint RcCntFreeTop = 36u;     // + n
static const uint RcCntPressure = 40u;    // + 4 * (frame & 1) + n
static const uint RcCntLongLifetime = 48u; // per frame (own clear): lifetime re-inserts that probed >= RcLongChain slots
static const uint RcCntLongTouch = 49u;    // per frame (own clear): seed/fill touches that probed >= RcLongChain slots
static const uint RcLongChain = 8u;
static const uint RcCounterCount = 64u;

// Indirect args entries (12 bytes each).
static const uint RcArgsClearFreed = 0u;
static const uint RcArgsFill = 0u;        // + n, n = 1..3
static const uint RcArgsPerProbeGroup = 4u;   // + n: one group per active probe
static const uint RcArgsPerProbeThread = 8u;  // + n: ceil(active / 64) groups
static const uint RcArgsCount = 16u;
static const uint RcClearFreedGroupsX = 32768u; // clear-freed args: (min(freed, X), ceil(freed / X), 1)

// RcProbes row layout (32 bytes per data index).
static const uint RcProbeStride = 32u;
static const uint RcProbeKey = 0u;        // int4: cell xyz, level + 1 (0 = free)
static const uint RcProbeLife = 16u;
static const uint RcProbeFree = 20u;      // free-stack entry (position = row)
static const uint RcProbeActive = 24u;    // active-list entry (position = row)
static const uint RcProbeFreed = 28u;     // freed-this-frame list entry (position = row)

uint rcCapacity(uint n) { return RcCapacities[n]; }
uint rcDataBase(uint n) { return RcDataBases[n]; }
uint rcTableSlots(uint n) { return 2u * rcCapacity(n); }
uint rcTableBase(uint n) { return 2u * rcDataBase(n); }
uint rcCascadeOf(uint index)
{
    return index >= RcDataBases[3] ? 3u : (index >= RcDataBases[2] ? 2u : (index >= RcDataBases[1] ? 1u : 0u));
}

uint rcHash(uint x)
{
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

// Start slot hash (x) and non-zero check word (y) of probe cell c at LOD level `level` in cascade n.
uint2 rcKey(int3 c, int level, uint n)
{
    uint h = rcHash(uint(c.x) ^ rcHash(uint(c.y) ^ rcHash(uint(c.z) ^ rcHash(uint(level) * 4u + n))));
    return uint2(h, max(rcHash(h ^ 0x9e3779b9u), 1u));
}

// --- Direction bins: equal-area cylindrical (phi, z) grid with Morton-ordered indices. ---
// Cascade n has a (2N, N) grid, N = RcBaseDirections << n, i.e. 2N^2 bins (32, 128, 512, 2048). x (phi) sits in
// even Morton bits, so the four cascade n+1 children of bin i are 4i .. 4i + 3.
uint2 rcBinGrid(uint n) { uint d = RcBaseDirections << n; return uint2(2u * d, d); }
uint rcBinCount(uint n) { uint2 g = rcBinGrid(n); return g.x * g.y; }

uint rcSpread(uint v)
{
    v &= 0x0000ffffu;
    v = (v | (v << 8)) & 0x00ff00ffu;
    v = (v | (v << 4)) & 0x0f0f0f0fu;
    v = (v | (v << 2)) & 0x33333333u;
    v = (v | (v << 1)) & 0x55555555u;
    return v;
}
uint rcCompact(uint v)
{
    v &= 0x55555555u;
    v = (v | (v >> 1)) & 0x33333333u;
    v = (v | (v >> 2)) & 0x0f0f0f0fu;
    v = (v | (v >> 4)) & 0x00ff00ffu;
    v = (v | (v >> 8)) & 0x0000ffffu;
    return v;
}
uint rcMorton(uint2 cell) { return rcSpread(cell.x) | (rcSpread(cell.y) << 1); }
uint2 rcDemorton(uint index) { return uint2(rcCompact(index), rcCompact(index >> 1)); }

float2 rcEncodeDirection(float3 d)
{
    return float2(frac(atan2(d.y, d.x) / RcTwoPi), clamp(0.5 * d.z + 0.5, 0.0, 1.0));
}
float3 rcDecodeDirection(float2 uv)
{
    float phi = RcTwoPi * uv.x;
    float z = 2.0 * uv.y - 1.0;
    float r = sqrt(max(1.0 - z * z, 0.0));
    return float3(r * cos(phi), r * sin(phi), z);
}
uint rcDirectionBin(float3 d, uint n)
{
    uint2 g = rcBinGrid(n);
    uint2 cell = min(uint2(rcEncodeDirection(d) * float2(g)), g - 1u);
    return rcMorton(cell);
}
float3 rcBinDirection(uint bin, uint n)
{
    return rcDecodeDirection((float2(rcDemorton(bin)) + 0.5) / float2(rcBinGrid(n)));
}

// Bin storage: one accumulator buffer per cascade (RcAccum[n]); slots are local to the cascade.
uint rcBinSlot(uint n, uint index, uint bin) { return (index - rcDataBase(n)) * rcBinCount(n) + bin; }
// Informational: global offset of cascade n if all cascades were concatenated (PTDE layout).
uint rcBinBase(uint n)
{
    static const uint bases[5] = { 0u, 1572864u, 3670016u, 6291456u, 9437184u };
    return bases[n];
}
// Pre-averaged parents (n >= 1): j is the cascade n-1 bin, the value is the average of cascade-n bins 4j .. 4j+3.
uint rcReducedBase(uint n)
{
    static const uint bases[4] = { 0u, 0u, 524288u, 1179648u }; // n = 1..3: 0, 16384*32, + 5120*128
    return bases[n];
}
uint rcReducedSlot(uint n, uint index, uint j) { return rcReducedBase(n) + (index - rcDataBase(n)) * rcBinCount(n - 1u) + j; }
static const uint RcReducedTotal = 1966080u;   // 16384*32 + 5120*128 + 1536*512

// Unsigned R11G11B10 float packing (merged radiance), via half precision (truncating, as PTDE).
uint rcPackR11G11B10(float3 v)
{
    v = clamp(v, 0.0, 65000.0); // NaN -> 0 on FXC's clamp (max then min), matching the PTDE mirror
    uint r = (f32tof16(v.r) >> 4) & 0x7ffu;
    uint g = (f32tof16(v.g) >> 4) & 0x7ffu;
    uint b = (f32tof16(v.b) >> 5) & 0x3ffu;
    return r | (g << 11) | (b << 22);
}
float3 rcUnpackR11G11B10(uint p)
{
    return float3(f16tof32((p & 0x7ffu) << 4), f16tof32(((p >> 11) & 0x7ffu) << 4), f16tof32(((p >> 22) & 0x3ffu) << 5));
}

// --- Intervals ---
// Interval (cascade) a hit at distance t falls in: interval n ends at RcC0Length * c0Cell * 4^n.
uint rcHitCascade(float t, float c0Cell)
{
    float k = ceil(max(0.5 * log2(t / (RcC0Length * c0Cell)), 0.0));
    return uint(min(k, float(RcCascades - 1u)));
}
float rcIntervalEnd(uint n, float c0Cell) { return RcC0Length * c0Cell * exp2(2.0 * float(n)); }

// --- Cells and LOD ---
float rcCellSize(int level) { return RcBaseCell * exp2(float(level)); }
// Lower LOD level for a wanted c0 cell size (metres): floor, clamped (PTDE D8). The upper level is lower + 1.
int rcLevelForCell(float wanted)
{
    return clamp(int(floor(log2(wanted / RcBaseCell))), 0, RcMaxLevel - 1);
}
// Exact absolute base-level cell of a camera-relative position (docs/rc-contract.md §1).
int3 rcBaseCell(float3 rel, int3 camCell, float3 camFrac)
{
    return camCell + int3(floor((rel + camFrac) / RcBaseCell));
}
int3 rcAbsCell(float3 rel, int3 camCell, float3 camFrac, int level)
{
    return rcBaseCell(rel, camCell, camFrac) >> level;
}
// Position in level-`level` cell units minus `offset` (0.5 = relative to probe centres, for trilinear gathers),
// split into an integer cell `base` and fraction in [0, 1). Exact in the integer part.
float3 rcCellCoord(float3 rel, int3 camCell, float3 camFrac, int level, float offset, out int3 base)
{
    float scale = exp2(float(level));
    float3 u = (rel + camFrac) / RcBaseCell - offset * scale;
    float3 fu = floor(u);
    int3 s = camCell + int3(fu);
    base = s >> level;
    int3 r = s - (base << level); // in [0, 2^level)
    return min((float3(r) + (u - fu)) / scale, 0.99999994);
}

// --- Parents ---
int3 rcParentCell(int3 c) { return c >> 1; }                 // fill / deposit: same level, cascade n+1
int3 rcMergeParentBase(int3 c) { return (c - 1) >> 1; }      // merge: 8 trilinear parents base + o, o in {0,1}^3
float rcMergeParentWeight(int3 c, int3 o)
{
    float3 w = (o == (~c & 1)) ? 0.75 : 0.25;
    return w.x * w.y * w.z;
}

// --- Screen helpers ---
// World size of one pixel at view depth z: pixelWorldScale = 2 / (m00 * width).
float rcPixelWorld(float z, float pixelWorldScale) { return pixelWorldScale * z; }
// LOD distance (2026-11-20 review fix E): eye distance, not view depth, so a pure camera rotation keeps a world
// point's level and keys. Every wanted-cell computation (seed, deposit, gather, pack split, ao.hlsl) must use it.
float rcLodDistance(float3 rel) { return length(rel); }
float rcViewZ(float depth, float m22, float m32) { return m32 / (depth - m22); }
// Records grid extent for a screen.
uint2 rcRecordsExtent(uint2 size) { return (size + RcRecordStride - 1u) / RcRecordStride; }
uint2 rcRecordSource(uint2 q, uint2 size) { return min(q * RcRecordStride, size - 1u); }

#endif
