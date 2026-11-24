// vol_harness: direct dispatch of the implementer's fog passes (shaders/vol/vol_fog.hlsl: CSInject, CSIntegrate,
// VSFull + PSComposite) and GATE-0 (vol_gate0.hlsl) with the VolFog cbuffer of vol_cb.hlsl / docs/vol-fog.md §5.
#pragma once

#include "common.h"
#include "gpu.h"

#include <functional>

namespace vh
{
struct FogCB
{
    float invRows[4][4];
    float viewRow[4];
    float eye[4];
    float prevRows[4][4];
    float prevShift[4];
    float absOffset[4];
    float mtx[16][4];
    float clamp[4][4];
    float splits[4];
    float shadowFade[4];
    float sunDir[4];
    float sunColor[4];
    float ambient[4];
    float height[4];
    float noiseP[4];
    float grid[4];
    float range[4];
    float jitter[4];
    float screen[4];
    float mode[4];
    float gateColor[4];
    float gateParam[4];
    float reserved[2][4];
};
static_assert(sizeof(FogCB) == 768, "VolFog is 48 float4");

// Camera + cascades of a fixture; neutral medium (density 1, no height falloff, no noise, no ambient, sun off).
FogCB MakeCB(const Fixture& f, UINT screenW, UINT screenH, UINT gx = 160, UINT gy = 90, UINT gz = 64);
void SetGrid(FogCB& cb, UINT gx, UINT gy, UINT gz);

struct Vol3D
{
    ComPtr<ID3D11Texture3D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    UINT x = 0, y = 0, z = 0;
};
Vol3D MakeVol(UINT x, UINT y, UINT z, const float* rgbaInit = nullptr); // R16G16B16A16_FLOAT
std::vector<float> ReadVol(const Vol3D& v);                             // 4 floats per texel, x fastest
float HalfToFloat(uint16_t h);
uint16_t FloatToHalf(float f);

struct FogPasses
{
    ComPtr<ID3D11ComputeShader> inject, integrate;
    ComPtr<ID3D11VertexShader> vs, gate0Vs;
    ComPtr<ID3D11PixelShader> composite, gate0Ps;
    ComPtr<ID3D11BlendState> blend; // ONE, SRC_ALPHA
    ComPtr<ID3D11SamplerState> linear, cmp;
    ComPtr<ID3D11Buffer> cb;
    std::string source; // "generated" or "source"
    bool ok = false;
};
// Loads the passes (generated headers when present, else compiled from source). Cached per device.
FogPasses& Passes();
bool FogPresent();
void ResetPasses();

void RunInject(const FogCB& cb, const Vol3D& out, ID3D11ShaderResourceView* history, ID3D11ShaderResourceView* atlas,
    ID3D11SamplerState* cmp = nullptr);
void RunIntegrate(const FogCB& cb, const Vol3D& inject, const Vol3D& integrated);
void RunComposite(const FogCB& cb, ID3D11ShaderResourceView* depth, const Vol3D& integrated, ID3D11ShaderResourceView* atlas,
    ID3D11RenderTargetView* rtv, UINT w, UINT h, bool blend = true);
void RunGate0(const FogCB& cb, ID3D11ShaderResourceView* depth, ID3D11ShaderResourceView* atlas, ID3D11RenderTargetView* rtv,
    UINT w, UINT h);

// CPU mirrors of the pass-side helpers (vol_fog.hlsl), for expected sample positions.
float Ign(UINT x, UINT y);
V3 FroxelRayCpu(const FogCB& cb, double cx, double cy);
double SliceToViewZ(double s, const FogCB& cb);
V3 RayPointCpu(const FogCB& cb, V3 dir, double viewZ);
// Receiver-space sample point of froxel (x, y, z) with Jitter=0 (Mode.y = 0): the froxel centre.
V3 FroxelCentreCpu(const FogCB& cb, UINT x, UINT y, UINT z);

// ---- CPU mirror of the v2 sun lookup (docs/vol-fog.md section 4, after the F2/F3 fixes), written from the doc:
// selected cascade c0 = count(Splits < viewZ) - 1; first cascade c >= c0 whose clamp rect shrunk by `inset` (uv)
// on every side covers p (w > 1e-6); when no coarser cascade also covers p (always for cascade 3; R1 for 0-2) the
// value fades toward UncoveredSun (Range.w) over the outer EdgeFade (Mode.z) fraction of the used rect's smaller
// side; outside every cascade vis = UncoveredSun.
struct SunLookup
{
    double viewZ = 0;
    int c0 = -1;     // selected cascade (-1: before the first split -> lit)
    int used = -1;   // cascade actually sampled (-1: none covers -> UncoveredSun)
    double u = 0, v = 0, z = 0;
    double edge = 0;   // VolCoverEdge: distance to the inset rect edge / smaller side, saturated
    double margin = 0; // distance (uv) to the inset rect edge (how robust the cascade choice is to float rounding)
    bool behind = false; // a coarser cascade (> used) also covers the point: no EdgeFade at this edge (R1)
    // weight of the measured term: 1, or edge / EdgeFade near an edge with uncovered air beyond (any cascade, R1)
    double FadeWeight(double edgeFade) const;
};
using CmpFn = std::function<double(double u, double v, double ref)>; // 1 = shadowed
// First cascade from c0 whose rect inset by `inset` (uv) covers p.
SunLookup MirrorCascade(const FogCB& cb, V3 p, double inset);
// The fog's SunVisibility (inset = ShadowFade.w).
double MirrorSunVis(const FogCB& cb, V3 p, const CmpFn& cmp, SunLookup* out = nullptr);
double MirrorFarAmount(double viewZ, double zFar, double farAmount); // VolFarAmount, from the doc

// Per-froxel sun visibility read back from CSInject (sun colour 1, g = 0, no height / noise, `ambient` in r) and
// the mirror's answer at the froxel centre; stable = the mirror does not change within a small neighbourhood.
struct FroxelVis
{
    double gpu = 0, mirror = 0;
    bool stable = false, finite = true;
    SunLookup l;
    V3 p;
};
std::vector<FroxelVis> InjectVis(const FogCB& cb, const std::vector<float>& vol, const CmpFn& cmp, double ambient,
    bool probeStability = true);
}
