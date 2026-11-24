// Shared by shaders/taa/taa_resolve.hlsl and the harness vanilla port (tools/taa_harness/vanilla_port.hlsl): the game's cb0 layout and bindings of FRPG_Fil_ResolveTAA
// (reflection offsets from the shipped FRPG_Filter_DX11/FRPG_Fil_ResolveTAA.fpo), and the vanilla velocity /
// o1 block written so fxc emits the same operation sequence as the shipped program (the o1 output must stay
// bit-compatible with vanilla in every candidate; tools/taa_test checks it byte for byte).
#ifndef TAA_GAME_HLSL
#define TAA_GAME_HLSL

cbuffer Globals : register(b0)
{
    float4 G_pad0[8];
    float4 DL_FREG_008;      // 128: depth linearisation, lin = w / (z * z' + y)
    float4 G_pad1[3];
    float4 DL_FREG_012;      // 192: (width, height, 1/width, 1/height)
    float4 G_pad2[43];
    float4 DL_FREG_056;      // 896: x = velocity weight of the luma-contrast feedback
    float4 DL_FREG_057;      // 912: o1.x motion-blur scale (xy) and length clamp (z)
    float4 DL_FREG_058[4];   // 928: current clip -> camera-relative position (rows)
    float4 G_pad3[12];
    float4 DL_FREG_074[4];   // 1184: previous view-projection (rows; .z row unused)
    float4 DL_FREG_078;      // 1248: camera delta added before the previous projection
};

SamplerState gSMP_1Sampler : register(s1); // history (bilinear)
SamplerState gSMP_2Sampler : register(s2); // depth gather
SamplerState gSMP_3Sampler : register(s3); // motion
SamplerState gSMP_4Sampler : register(s4); // mask
Texture2D<float4> gSMP_0 : register(t0);   // current colour
Texture2D<float4> gSMP_1 : register(t1);   // history colour
Texture2D<float4> gSMP_2 : register(t2);   // depth
Texture2D<float4> gSMP_3 : register(t3);   // object motion (x >= 1: none, reproject from depth)
Texture2D<float4> gSMP_4 : register(t4);   // previous o1 (.y < 0: that pixel had object motion; |.y| = its linear depth)

struct VanillaVel
{
    float2 closestUv;   // uv of the dilated (closest-depth) diagonal neighbour
    float closestZ;     // its raw depth
    float linZ;         // linearised depth (o1.y magnitude)
    float2 vel;         // uv(current) - uv(previous)
    float velFactor;    // 1 + cb56.x * min(|vel| px, 1)
    bool object;        // the dilated texel has an object vector (t3.x < 1)
};

// 2x2 gather of t2 at uv; the smallest depth picks a diagonal +-1 texel offset (vanilla quirk: the offsets
// are whole texels although the gather footprint is the 2x2 around uv).
VanillaVel VanillaVelocity(float2 uv)
{
    VanillaVel o;
    float4 g = gSMP_2.Gather(gSMP_2Sampler, uv);
    float3 best = g.y < g.x ? float3(1.0, 1.0, g.y) : float3(-1.0, 1.0, g.x);
    best = g.z < best.z ? float3(1.0, -1.0, g.z) : best;
    best = g.w < best.z ? float3(-1.0, -1.0, g.w) : best;
    o.closestZ = best.z;
    o.closestUv = best.xy * DL_FREG_012.zw + uv;
    o.linZ = DL_FREG_008.w / (best.z * DL_FREG_008.z + DL_FREG_008.y);
    float4 clip = float4((o.closestUv * 2.0 - 1.0) * float2(1.0, -1.0), best.z, 1.0);
    float4 p;
    p.x = dot(clip, DL_FREG_058[0]);
    p.y = dot(clip, DL_FREG_058[1]);
    p.z = dot(clip, DL_FREG_058[2]);
    p.w = dot(clip, DL_FREG_058[3]);
    float3 rel = p.xyz / p.w + DL_FREG_078.xyz;
    float4 rel4 = float4(rel, 1.0);
    float2 prev = float2(dot(rel4, DL_FREG_074[0]), dot(rel4, DL_FREG_074[1])) / dot(rel4, DL_FREG_074[3]);
    float2 prevUv = prev * float2(0.5, -0.5) + 0.5;
    float2 camVel = o.closestUv - prevUv;
    float2 m = gSMP_3.SampleLevel(gSMP_3Sampler, o.closestUv, 0.0).xy;
    o.object = m.x < 1.0;
    o.vel = o.object ? m * float2(1.0, -1.0) : camVel;
    o.velFactor = DL_FREG_056.x * min(length(o.vel * DL_FREG_012.xy), 1.0) + 1.0;
    return o;
}

// o1 = (inverse motion-blur length, signed linear depth); the sign marks a centre pixel with object motion.
float2 VanillaO1(VanillaVel v, bool centreObject)
{
    float2 o1;
    o1.y = centreObject ? -v.linZ : v.linZ;
    float2 b = v.vel * saturate(rsqrt(dot(v.vel, v.vel)) * DL_FREG_057.z);
    b *= DL_FREG_057.xy;
    o1.x = 1.0 / length(b);
    return o1;
}

#endif
