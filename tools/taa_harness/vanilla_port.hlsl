// HLSL port of the shipped FRPG_Fil_ResolveTAA pixel shader (analysis/ResolveTAA.dxbc.txt), written from the
// disassembly. tools/taa_test checks o0 and o1 byte for byte against the shipped .fpo on hardware and WARP.
//
// What the shipped program does (read from the asm):
//   * velocity: closest of a 2x2 depth gather -> diagonal +-1 texel; object motion t3 or depth reprojection
//   * neighbourhood: 3x3 loads in Reinhard space c / (1 + luma); "rounded" box = average of the plus-shaped
//     (5 tap) and the full 3x3 min/max
//   * rectification: a per-channel clamp of the bilinear history into that box
//   * feedback: current weight = k*d / (k*d + contrast), k = 0.125 * (1 + cb56.x * min(|v| px, 1)),
//     d = distance of the clamped history luma to the nearer box bound, contrast = box luma range
//   * forced current: history uv off screen, or (t4.y < 0 at the history uv, centre without object motion and
//     all 9 taps agree on having / not having object motion)
//   * output: inverse Reinhard, alpha 1; o1 = (1 / motion-blur length, +-linear depth)
#include "../../shaders/taa/taa_game.hlsli"

static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);

float3 Reinhard(float3 c) { return c / (dot(c, kLuma) + 1.0); }

struct PSOut
{
    float4 colour : SV_Target0;
    float2 o1 : SV_Target1;
};

PSOut main(float4 pos : SV_Position, float2 uv : TEXCOORD0)
{
    VanillaVel v = VanillaVelocity(uv);

    int2 p = int2(uv * DL_FREG_012.xy);
    float3 cN = Reinhard(gSMP_0.Load(int3(p + int2(0, -1), 0)).xyz);
    float3 cC = Reinhard(gSMP_0.Load(int3(p, 0)).xyz);
    float3 cS = Reinhard(gSMP_0.Load(int3(p + int2(0, 1), 0)).xyz);
    float3 cW = Reinhard(gSMP_0.Load(int3(p + int2(-1, 0), 0)).xyz);
    float3 cE = Reinhard(gSMP_0.Load(int3(p + int2(1, 0), 0)).xyz);
    float3 cNW = Reinhard(gSMP_0.Load(int3(p + int2(-1, -1), 0)).xyz);
    float3 cNE = Reinhard(gSMP_0.Load(int3(p + int2(1, -1), 0)).xyz);
    float3 cSW = Reinhard(gSMP_0.Load(int3(p + int2(-1, 1), 0)).xyz);
    float3 cSE = Reinhard(gSMP_0.Load(int3(p + int2(1, 1), 0)).xyz);

    bool fC = gSMP_3.Load(int3(p, 0)).x < 1.0;
    bool fN = gSMP_3.Load(int3(p + int2(0, -1), 0)).x < 1.0;
    bool fS = gSMP_3.Load(int3(p + int2(0, 1), 0)).x < 1.0;
    bool fW = gSMP_3.Load(int3(p + int2(-1, 0), 0)).x < 1.0;
    bool fE = gSMP_3.Load(int3(p + int2(1, 0), 0)).x < 1.0;
    bool fNW = gSMP_3.Load(int3(p + int2(-1, -1), 0)).x < 1.0;
    bool fNE = gSMP_3.Load(int3(p + int2(1, -1), 0)).x < 1.0;
    bool fSW = gSMP_3.Load(int3(p + int2(-1, 1), 0)).x < 1.0;
    bool fSE = gSMP_3.Load(int3(p + int2(1, 1), 0)).x < 1.0;
    bool uniformFlags = !(any(bool4(fN, fS, fW, fE) != fC) || any(bool4(fNW, fNE, fSW, fSE) != fC));

    float3 crossMin = min(min(min(min(cN, cC), cS), cW), cE);
    float3 crossMax = max(max(max(max(cN, cC), cS), cW), cE);
    float3 diagMin = min(min(min(cNW, cNE), cSW), cSE);
    float3 diagMax = max(max(max(cNW, cNE), cSW), cSE);
    float3 sumMax = crossMax + max(crossMax, diagMax);
    float3 sumMin = crossMin + min(crossMin, diagMin);
    float3 boxMin = sumMin * 0.5;
    float3 extent = sumMax * 0.5 - boxMin;
    float lumaMin = dot(boxMin, kLuma);

    float2 histUv = uv - v.vel;
    float3 h = Reinhard(gSMP_1.SampleLevel(gSMP_1Sampler, histUv, 0.0).xyz);
    float3 boxMax = sumMax * 0.5;
    float3 t = saturate((sumMax * 0.5 - h) / extent);
    float3 clamped = t * (sumMin * 0.5 - boxMax) + boxMax;

    float lumaMax = dot(boxMax, kLuma);
    float lumaH = dot(clamped, kLuma);
    float d = min(abs(lumaH - lumaMin), abs(lumaH - lumaMax));
    float kd = v.velFactor * d;
    float contrast = lumaMax - lumaMin;
    float blend = (kd * 0.125) / (kd * 0.125 + contrast);

    bool maskReset = gSMP_4.SampleLevel(gSMP_4Sampler, histUv, 0.0).y < 0.0;
    float forced = (!fC && maskReset && uniformFlags) ? 1.0 : 0.0;
    float offscreen = (histUv.x < 0.0 || histUv.y < 0.0 || histUv.x > 1.0 || histUv.y > 1.0) ? 1.0 : 0.0;
    float w = saturate(blend + (forced + offscreen));

    float3 r = w * (cC - clamped) + clamped;
    float l = min(dot(r, kLuma), 0.9999);
    PSOut o;
    o.colour = float4(max(r / (1.0 - l), 0.0), 1.0);
    o.o1 = VanillaO1(v, fC);
    return o;
}
