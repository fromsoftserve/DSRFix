#pragma once
// Embedded HLSL source for CORTAO v1.0.3 (generated verbatim from shaders/rc/cortao.hlsl).
// Split into <= 8 KB chunks to stay well below MSVC's 16,380-byte string literal limit (C2026).

#include <string>

namespace cortao
{
inline std::string ShaderSource()
{
    static constexpr const char* kChunks[] = {
        R"CORTAO_HLSL(// CORTAO (Circular Occluder Ray-Traced Ambient Occlusion) v1.0.3 for DSRFix (DirectX 11, cs_5_0).
//
// Core CORTAO algorithm: MIT License, Copyright (c) 2026 Daniel Isheden (https://github.com/theagentd/CORTAO).
// Adapted for DSRFix's D3D11 Shader Model 5.0 pipeline:
//   - SM 6.7 workarounds: R32_FLOAT packed depth+normal pyramid (asfloat/asuint), R16_UNORM 24x24x16 16-ray occluder LUT.
//   - Right-handed view-space normals reconstructed from DSR's hardware prepass depth buffer (normals are written after AO).
//   - Explicit skybox writeout (1, 1, 1, 1) so DSR's persistent t8 AO texture never retains stale occlusion on sky pixels.
//   - DSRFix Power / Strength / FadeDistance shaping applied at final output write (post-filter when filtering is enabled).
//
// Entry points:
//   CSCortaoPrepass  (CORTAO_PASS_PREPASS=1)
//   CSCortaoMain     (CORTAO_PASS_MAIN=1, CORTAO_SAMPLE_COUNT=4..32, CORTAO_DIRECT_OUTPUT=0|1)
//   CSCortaoFilter   (CORTAO_PASS_FILTER=1, CORTAO_LARGE_FILTER=0|1, CORTAO_FILTER_SYMMETRY=0|1)

#ifndef CORTAO_PACKED_NORMAL_BITS
#define CORTAO_PACKED_NORMAL_BITS 10
#endif

#ifndef CORTAO_RAY_COUNT
#define CORTAO_RAY_COUNT 16
#endif

#ifndef CORTAO_SAMPLE_COUNT
#define CORTAO_SAMPLE_COUNT 12
#endif

#ifndef CORTAO_OCCLUDER_LOOKUP_TABLE
#define CORTAO_OCCLUDER_LOOKUP_TABLE 1
#endif

#ifndef CORTAO_DIRECT_OUTPUT
#define CORTAO_DIRECT_OUTPUT 0
#endif

#ifndef CORTAO_LARGE_FILTER
#define CORTAO_LARGE_FILTER 0
#endif

#ifndef CORTAO_FILTER_SYMMETRY
#define CORTAO_FILTER_SYMMETRY 1
#endif

static const float CORTAO_PI = 3.1415926535897932384626433832795;
static const float CORTAO_PI2 = 6.283185307179586476925286766559;
static const float CORTAO_GOLDEN_ANGLE = 2.3999632297286533222315555066336;

uint cortao_seed(uint2 coords)
{
    uint2 q = coords * uint2(1719413u * 929u, 140473u * 2467u * 11u);
    return q.x ^ q.y;
}

uint cortao_hash(uint n)
{
    return n * (n ^ (n >> 15u));
}

uint2 cortao_hash2(uint2 n)
{
    return n * (n ^ (n >> 15u));
}

uint2 cortao_unpack16(uint x)
{
    return uint2(x & 0xFFFFu, x >> 16u);
}

uint2 cortao_getResolution(uint packedResolution)
{
    return cortao_unpack16(packedResolution);
}

float cortao_unpackDepth(uint packedData)
{
    return asfloat(packedData);
}

float4 cortao_unpackDepth4(uint4 packedData)
{
    return asfloat(packedData);
}

uint cortao_encodeNormal(float3 normal, float2 dither)
{
    uint bitsPerComponent = uint(CORTAO_PACKED_NORMAL_BITS / 2);
    uint componentMask = (1u << bitsPerComponent) - 1u;
    uint componentMax = componentMask >> 1u;

    float denom = max(normal.z * 2.0 + 2.0, 1e-4);
    float2 encodedNormal = normal.xy * rsqrt(denom);
    int2 values = clamp(int2(floor(encodedNormal * float2(componentMax, componentMax) + dither)),
                        -int(componentMax), int(componentMax));
    return (uint(values.x) & componentMask) | ((uint(values.y) & componentMask) << bitsPerComponent);
}

float3 cortao_decodeNormal(uint packedData)
{
    uint bitsPerComponent = uint(CORTAO_PACKED_NORMAL_BITS / 2);
    uint componentMask = (1u << bitsPerComponent) - 1u;
    uint componentMax = componentMask >> 1u;

    int2 leftShift = int2(32u - bitsPerComponent, 32u - bitsPerComponent * 2u);
    int2 rightShift = int2(32u - bitsPerComponent, 32u - bitsPerComponent);
    int2 values = (int2(int(packedData), int(packedData)) << leftShift) >> rightShift;

    float2 e = float2(values) * (1.0 / float(componentMax));
    float z = max(-e.x * e.x + (-e.y * e.y + 1.0), 0.0);
    return float3(e * (2.0 * sqrt(z)), z * 2.0 - 1.0);
}

float CortaoApplyShaping(float rawOcc, float linearDepth, float4 shapeParams)
{
    float ao = lerp(1.0, pow(saturate(rawOcc), shapeParams.x), saturate(shapeParams.y));
    if (shapeParams.z > 0.0 && linearDepth > 0.0)
        ao = lerp(ao, 1.0, saturate((linearDepth - 0.75 * shapeParams.z) / (0.25 * shapeParams.z)));
    return ao;
}

#if defined(CORTAO_PASS_PREPASS) || defined(CORTAO_PASS_MAIN)
float CortaoHwToLinearDepth(float d, float depthScale, float depthOffset)
{
    float skyBoxDepth = float(depthScale < 0.0);
    if (d == skyBoxDepth || (depthScale < 0.0 && d >= 1.0) || (depthScale > 0.0 && d <= 0.0))
        return 0.0;
    return 1.0 / (d * depthScale + depthOffset);
}

float3 CortaoViewPosRH(int2 p, float linearDepth, float4 unprojectParams, float2 invRes)
{
    float2 uv = (float2(p) + 0.5) * invRes;
    float2 dir = uv * unprojectParams.xy + unprojectParams.zw;
    return float3(dir.x * linearDepth, dir.y * linearDepth, -linearDepth);
}

// Reconstruct a right-handed view-space normal (+X right, +Y up, +Z toward camera) from hardware depth
// using the shorter one-sided difference per axis (matches DSRFix's depth-normal convention).
float3 CortaoReconstructNormalRH(Texture2D<float> depthTex, int2 p, uint2 res, float2 invRes,
    float4 unprojectParams, float depthScale, float depthOffset)
{
    int2 last = int2(res) - 1;
    float zc = CortaoHwToLinearDepth(depthTex.Load(int3(p, 0)), depthScale, depthOffset);
    float3 P = CortaoViewPosRH(p, max(zc, 1e-4), unprojectParams, invRes);
    float3 V = normalize(-P);

    int2 plCoord = int2(max(p.x - 1, 0), p.y);
    int2 prCoord = int2(min(p.x + 1, last.x), p.y);
    int2 puCoord = int2(p.x, max(p.y - 1, 0));
    int2 pdCoord = int2(p.x, min(p.y + 1, last.y));

    float zl = CortaoHwToLinearDepth(depthTex.Load(int3(plCoord, 0)), depthScale, depthOffset);
    float zr = CortaoHwToLinearDepth(depthTex.Load(int3(prCoord, 0)), depthScale, depthOffset);
    float zu = CortaoHwToLinearDepth(depthTex.Load(int3(puCoord, 0)), depthScale, depthOffset);
    float zd = CortaoHwToLinearDepth(depthTex.Load(int3(pdCoord, 0)), depthScale, depthOffset);

    bool vl = (p.x > 0) && (zl > 0.0);
    bool vr = (p.x < last.x) && (zr > 0.0);
    bool vu = (p.y > 0) && (zu > 0.0);
    bool vd = (p.y < last.y) && (zd > 0.0);

    if ((!vl && !vr) || (!vu && !vd))
        return V;

    bool useRight = vr && (!vl || abs(zr - zc) < abs(zc - zl));
    bool useDown = vd && (!vu || abs(zd - zc) < abs(zc - zu));

    float3 dx = useRight ? (CortaoViewPosRH(prCoord, zr, unprojectParams, invRes) - P)
                         : (P - CortaoViewPosRH(plCoord, zl, unprojectParams, invRes));
    float3 dy = useDown ? (CortaoViewPosRH(pdCoord, zd, unprojectParams, invRes) - P)
                        : (P - CortaoViewPosRH(puCoord, zu, unprojectParams, invRes));

    // dx is +X (right), dy is -Y (down) -> cross(dy, dx) faces +Z (toward eye in RH view space).
    float3 N = cross(dy, dx);
    float lenSq = dot(N, N);
    if (!(lenSq > 1e-18))
        return V;
    N *= rsqrt(lenSq);
    if (dot(N, V) < 0.0)
        N = -N;
    return N;
}
#endif

// ============================================================================================================
// Pass 1: CORTAO Prepass (linearized depth + 10-bit spheremap normal packed into R32_FLOAT mip pyramid u0..u7)
// ============================================================================================================
#if defined(CORTAO_PASS_PREPASS)
cbuffer CortaoPrepassCB : register(b0)
{
    uint packedResolution;
    float depthScale;
    float depthOffset;
    uint randomSeed;

    uint mipCount;
    uint _prePad0;
    uint _prePad1;
    uint _prePad2;

    float4 unprojectParams;
    float4 screenInv; // 1/w, 1/h, w, h
};

Texture2D<float> g_depthBuffer : register(t0);

RWTexture2D<float> g_packedMip0 : register(u0);
RWTexture2D<float> g_packedMip1 : register(u1);
RWTexture2D<float> g_packedMip2 : register(u2);
RWTexture2D<float> g_packedMip3 : register(u3);
RWTexture2D<float> g_packedMip4 : register(u4);
RWTexture2D<float> g_packedMip5 : register(u5);
RWTexture2D<float> g_packedMip6 : register(u6);
RWTexture2D<float> g_packedMip7 : register(u7);

)CORTAO_HLSL",
        R"CORTAO_HLSL(void CortaoWritePackedMip(uint2 pixelCoords, uint mipLevel, uint data)
{
    float f = asfloat(data);
    if (mipLevel == 0u)      g_packedMip0[pixelCoords] = f;
    else if (mipLevel == 1u) g_packedMip1[pixelCoords] = f;
    else if (mipLevel == 2u) g_packedMip2[pixelCoords] = f;
    else if (mipLevel == 3u) g_packedMip3[pixelCoords] = f;
    else if (mipLevel == 4u) g_packedMip4[pixelCoords] = f;
    else if (mipLevel == 5u) g_packedMip5[pixelCoords] = f;
    else if (mipLevel == 6u) g_packedMip6[pixelCoords] = f;
    else if (mipLevel == 7u) g_packedMip7[pixelCoords] = f;
}

[numthreads(8, 8, 1)]
void CSCortaoPrepass(uint2 pixelCoords : SV_DispatchThreadID)
{
    uint2 resolution = cortao_getResolution(packedResolution);
    if (pixelCoords.x >= resolution.x || pixelCoords.y >= resolution.y)
        return;

    float depth = g_depthBuffer.Load(int3(pixelCoords, 0));
    uint packedData = 0u;
    float linearDepth = CortaoHwToLinearDepth(depth, depthScale, depthOffset);
    if (linearDepth > 0.0)
    {
        float3 normal = CortaoReconstructNormalRH(
            g_depthBuffer, int2(pixelCoords), resolution, screenInv.xy, unprojectParams, depthScale, depthOffset);

        uint seed = cortao_hash(cortao_seed(pixelCoords) + randomSeed);
        float2 dither = float2(cortao_unpack16(seed)) * (1.0 / float(0xFFFFu));
        uint mask = (1u << CORTAO_PACKED_NORMAL_BITS) - 1u;
        uint packedNormal = cortao_encodeNormal(normal, dither);

        packedData = (asuint(linearDepth) & ~mask) | (packedNormal & mask);
    }

    CortaoWritePackedMip(pixelCoords, 0u, packedData);

    [unroll]
    for (uint mipLevel = 1u; mipLevel < 8u; mipLevel++)
    {
        uint2 nextCoords = pixelCoords >> 1u;
        uint2 dither = uint2(randomSeed, randomSeed) >> uint2(mipLevel * 2u, mipLevel * 2u + 1u);
        bool wrongPixel = (((pixelCoords.x ^ nextCoords.y ^ dither.x) | (pixelCoords.y ^ nextCoords.x ^ dither.y)) & 0x1u) != 0u;

        pixelCoords = nextCoords;
        resolution = max(resolution >> 1u, 1u);

        if (mipLevel >= mipCount || wrongPixel || pixelCoords.x >= resolution.x || pixelCoords.y >= resolution.y)
            return;

        CortaoWritePackedMip(pixelCoords, mipLevel, packedData);
    }
}
#endif

// ============================================================================================================
// Pass 2: CORTAO Main Pass (circular occluder screen-space raytracing with 3D R16_UNORM lookup table)
// ============================================================================================================
#if defined(CORTAO_PASS_MAIN)
cbuffer CortaoMainCB : register(b0)
{
    uint packedResolution;
    uint randomSeed;
    float normalBias;
    float radius;

    float4 unprojectParams;
    float4 projectionParams;

    float maxApparentCircleRadiusCoefficient;
    float mipBias;
    float inverseMaxSlopeCompensation;
    float backfaceThreshold;

    float backfaceBoost;
    uint _mainPad0;
    uint _mainPad1;
    uint _mainPad2;

    float4 depthParams; // depthScale, depthOffset, 1/w, 1/h
    float4 shapeParams; // power, strength, fadeDistance, 0
};

Texture2D<float> g_packedData : register(t0);
Texture2D<float> g_depthBuffer : register(t1);
Texture3D<float> g_occluderLut : register(t2);

SamplerState g_nearestBorder : register(s0);
SamplerState g_nearestClamp : register(s1);

#if CORTAO_DIRECT_OUTPUT
RWTexture2D<unorm float4> g_finalAoOut : register(u0);
#else
RWTexture2D<unorm float> g_rawAoOut : register(u0);
#endif

uint CortaoSamplePackedData(float2 texCoords, float mipmap)
{
    return asuint(g_packedData.SampleLevel(g_nearestBorder, texCoords, mipmap));
}

uint CortaoSampleOccluderLut(float3 texCoords)
{
    return uint(g_occluderLut.SampleLevel(g_nearestClamp, texCoords, 0.0) * 65535.0 + 0.5);
}

float3 CortaoRayDirection(uint rayIndex)
{
    float angle = float(rayIndex) * CORTAO_GOLDEN_ANGLE;
    float r = sqrt((float(rayIndex) + 0.5) / float(CORTAO_RAY_COUNT));
    return float3(cos(angle) * r, sin(angle) * r, sqrt(max(1.0 - r * r, 0.0)));
}

float3 CortaoUnprojectWithOffset(float4 up, float2 texCoords, float linearDepth, float3 offset)
{
    float2 direction = texCoords * up.xy + up.zw;
    return float3(direction, -1.0) * linearDepth + offset;
}

float3 CortaoUnproject(float4 up, float2 texCoords, float linearDepth)
{
    return CortaoUnprojectWithOffset(up, texCoords, linearDepth, float3(0.0, 0.0, 0.0));
}

void CortaoConstructBasis(float3 normal, out float3 tangent, out float3 bitangent)
{
    // Frisvad's arbitrary orthonormal tangent basis construction.
    float a = 1.0 / max(1.0 + normal.z, 1e-4);
    float b = normal.x * normal.y * a;
    tangent = float3(normal.x * normal.x * a - 1.0, b, normal.x);
    bitangent = float3(b, normal.y * normal.y * a - 1.0, normal.y);
}

uint CortaoComputeRayOcclusion(
    float offsetDither,
    float3x3 offsetTransform,
    float3x3 tangentSpaceTransform,
    float baseMipBias,
    float3 viewPosition,
    float3 normal,
    float3 viewDirection,
    float maxRadius)
{
    uint rayBits = 0u;

#if CORTAO_OCCLUDER_LOOKUP_TABLE && CORTAO_SAMPLE_COUNT > 4
    rayBits = CortaoSampleOccluderLut(float3(0.0, 0.0, 0.0));
#endif

#if CORTAO_SAMPLE_COUNT <= 64
    [unroll]
#endif
    for (uint i = 0u; i < uint(CORTAO_SAMPLE_COUNT); i++)
    {
        float a = float(i) * CORTAO_GOLDEN_ANGLE;
        float2 spiral = float2(cos(a), sin(a));
        float inverseSampleCount = 1.0 / float(CORTAO_SAMPLE_COUNT);

        float skew = 3.5;
        float innerRadius = pow(float(i) * inverseSampleCount, skew * 0.5);
        float outerRadius = pow((float(i) + 1.0) * inverseSampleCount, skew * 0.5);

        float2 innerSpiral = spiral * innerRadius;
        float2 outerSpiral = spiral * outerRadius;

        float sampleArea = outerRadius * outerRadius - innerRadius * innerRadius;
        float sampleWeight = sqrt(sampleArea);
        float sampleMipmap = log2(outerRadius);

        float2 sampleOffset = (outerSpiral - innerSpiral) * offsetDither + innerSpiral;
        float3 projectedCoords = mul(float3(sampleOffset, 1.0), offsetTransform);
        float2 sampleCoords = projectedCoords.xy / projectedCoords.z;

        float mipmap = baseMipBias + sampleMipmap;
        uint packedData = CortaoSamplePackedData(sampleCoords, mipmap);
        float sampleDepth = cortao_unpackDepth(packedData);

        float3 dPos = CortaoUnprojectWithOffset(unprojectParams, sampleCoords, sampleDepth, -viewPosition);
        float lengthSqrd = dot(dPos, dPos);

        if (sampleDepth > 0.0 && lengthSqrd < maxRadius * maxRadius && dot(dPos, normal) > 0.0)
        {
            float inverseLength = rsqrt(max(lengthSqrd, 1e-12));
            float3 direction = dPos * inverseLength;
            float3 sampleNormal = cortao_decodeNormal(packedData);

            float slopeCompensation = rsqrt(max(dot(sampleNormal, viewDirection), inverseMaxSlopeCompensation));
            float occluderRadius = (maxRadius * sampleWeight) * (slopeCompensation * inverseLength);

            float sampleDot = dot(sampleNormal, direction);
            if (sampleDot < backfaceThreshold)
            {
                float adjustedOffset = -occluderRadius / max(1.0 - occluderRadius * occluderRadius * 0.5, 1e-6);
                direction = normalize(sampleNormal * adjustedOffset + direction);
            }
            else
            {
                occluderRadius *= lerp(1.0, slopeCompensation, backfaceBoost);
            }

            // Transform occluder direction into raytracing tangent space: cortao_mul(direction, tangentSpaceTransform) = mul(T, d)
            float3 hemisphereDirection = mul(tangentSpaceTransform, direction);

            uint occluderRayBits;
#if CORTAO_OCCLUDER_LOOKUP_TABLE
)CORTAO_HLSL",
        R"CORTAO_HLSL(            float sphereMul = rsqrt(max(hemisphereDirection.z * 8.0 + 8.0, 1e-4));
            float2 sphereMapCoords = hemisphereDirection.xy * sphereMul + 0.5;
            float3 lookupCoords = float3(sphereMapCoords, occluderRadius * 0.7071067811865475);
            occluderRayBits = CortaoSampleOccluderLut(lookupCoords) & (hemisphereDirection.z > -0.99 ? 0xFFFFFFFFu : 0u);
#else
            float occluderCosAngle = max(0.0, 1.0 - occluderRadius * occluderRadius * 0.5);
            occluderRayBits = 0u;
            [unroll]
            for (uint j = 0u; j < uint(CORTAO_RAY_COUNT); j++)
            {
                if (dot(CortaoRayDirection(j), hemisphereDirection) > occluderCosAngle)
                    occluderRayBits |= (1u << j);
            }
#endif
            rayBits |= occluderRayBits;
        }
    }

    return rayBits;
}

uint2 CortaoDeinterleave(uint index)
{
    uint2 p = uint2(index, index) >> uint2(0u, 1u);
    p &= 0x5555u;
    p = (p ^ (p >> 1u)) & 0x3333u;
    p = (p ^ (p >> 2u)) & 0x0f0fu;
    p = (p ^ (p >> 4u)) & 0x00ffu;
    return p;
}

[numthreads(16, 16, 1)]
void CSCortaoMain(uint2 workgroupID : SV_GroupID, uint localIndex : SV_GroupIndex)
{
    uint2 pixelCoords = workgroupID * uint2(16u, 16u) + CortaoDeinterleave(localIndex);
    uint2 resolution = cortao_getResolution(packedResolution);
    if (pixelCoords.x >= resolution.x || pixelCoords.y >= resolution.y)
        return;

    float2 texCoords = (float2(pixelCoords) + 0.5) / float2(resolution);
    float linearDepth = cortao_unpackDepth(CortaoSamplePackedData(texCoords, 0.0));
    if (linearDepth == 0.0)
    {
#if CORTAO_DIRECT_OUTPUT
        g_finalAoOut[pixelCoords] = float4(1.0, 1.0, 1.0, 1.0);
#else
        g_rawAoOut[pixelCoords] = 1.0;
#endif
        return;
    }

    float3 normal = CortaoReconstructNormalRH(
        g_depthBuffer, int2(pixelCoords), resolution, depthParams.zw, unprojectParams, depthParams.x, depthParams.y);
    float3 viewPosition = CortaoUnproject(unprojectParams, texCoords, linearDepth);

    uint2 random = cortao_hash2(cortao_seed(pixelCoords) + cortao_unpack16(randomSeed));
    float randomSampleRotation = float(random.x) * (CORTAO_PI2 / float(0xFFFFFFFFu));
    float offsetDither = float(random.y) * (1.0 / float(0xFFFFFFFFu));
    float randomTangentRotation = float(random.x ^ random.y ^ randomSeed) * (CORTAO_PI2 / float(0xFFFFFFFFu));
    float2 sampleRotation = float2(sin(randomSampleRotation), cos(randomSampleRotation));

    float clampedRadius = min(radius, linearDepth * maxApparentCircleRadiusCoefficient);
    float inverseCircleDistance = rsqrt(max(linearDepth * linearDepth - clampedRadius * clampedRadius, 1e-12));
    float apparentCircleRadius = clampedRadius * inverseCircleDistance;
    float circleRadius = apparentCircleRadius * linearDepth;

    float3 viewDirection = -normalize(viewPosition);
    float stretchMultiplier = rsqrt(max(viewDirection.z, 1e-4));
    float baseMipBias = log2(max(apparentCircleRadius * stretchMultiplier, 1e-6)) + mipBias;

    float pixelSize = normalBias * linearDepth;
    viewPosition = normal * pixelSize + viewPosition;

    float2 scaledRotation = sampleRotation * circleRadius;
    float3x3 rotationScaleMatrix = float3x3(
        scaledRotation.x, -scaledRotation.y, 0.0,
        scaledRotation.y,  scaledRotation.x, 0.0,
        0.0, 0.0, 1.0);

    float3 right, up;
    CortaoConstructBasis(viewDirection, right, up);
    if ((random.x & 1u) == 0u)
        right = -right;

    float3x3 circleMatrix = float3x3(right, up, viewPosition);
    float3x3 projMat = float3x3(
        projectionParams.x, 0.0, 0.0,
        0.0, projectionParams.y, 0.0,
        projectionParams.zw, -1.0);

    // cortao_mul(A, B) = mul(B, A)
    float3x3 offsetTransform = mul(mul(rotationScaleMatrix, circleMatrix), projMat);

    float3 t, bt;
    CortaoConstructBasis(normal, t, bt);
    float sRot = sin(randomTangentRotation);
    float cRot = cos(randomTangentRotation);
    float3 tangent = cRot * t + sRot * bt;
    float3 bitangent = cRot * bt - sRot * t;
    float3x3 tangentSpaceTransform = float3x3(tangent, bitangent, normal);

    uint rayBits = CortaoComputeRayOcclusion(
        offsetDither, offsetTransform, tangentSpaceTransform, baseMipBias,
        viewPosition, normal, viewDirection, clampedRadius);

    uint numBits = countbits(rayBits);
    float occlusion = 1.0 - float(numBits) / float(CORTAO_RAY_COUNT);

#if CORTAO_DIRECT_OUTPUT
    float ao = CortaoApplyShaping(occlusion, linearDepth, shapeParams);
    g_finalAoOut[pixelCoords] = float4(ao, ao, 1.0, 1.0);
#else
    g_rawAoOut[pixelCoords] = occlusion;
#endif
}
#endif

// ============================================================================================================
// Pass 3: CORTAO Filter Pass (sparse depth-slope & normal-aware 5-tap or 13-tap 2x2 Gather prefilter)
// ============================================================================================================
#if defined(CORTAO_PASS_FILTER)
cbuffer CortaoFilterCB : register(b0)
{
    uint packedResolution;
    float depthSensitivity;
    float normalSensitivity;
    uint _fltPad0;

    float4 shapeParams; // power, strength, fadeDistance, 0
    float4 invRes;      // 1/w, 1/h, 0, 0
};

Texture2D<float> g_packedData : register(t0);
Texture2D<float> g_rawAo : register(t1);
SamplerState g_nearestBorder : register(s0);
RWTexture2D<unorm float4> g_finalAoOut : register(u0);

struct CortaoWeightParams
{
    float4 depthMul;
    float depthOffset;
    float4 deltaX;
    float4 deltaY;
    int4 centerNormalX;
    int4 centerNormalY;
    float normalErrorMul;
};

int4 CortaoUnpackNormalX(uint4 packedData)
{
    int normalBits = CORTAO_PACKED_NORMAL_BITS / 2;
    return (int4(packedData) << (32 - normalBits)) >> (32 - normalBits);
}

int4 CortaoUnpackNormalY(uint4 packedData)
{
    int normalBits = CORTAO_PACKED_NORMAL_BITS / 2;
    return (int4(packedData) << (32 - normalBits * 2)) >> (32 - normalBits);
}

uint4 CortaoGatherPacked(float2 texCoords, int2 offset)
{
    return asuint(g_packedData.Gather(g_nearestBorder, texCoords + float2(offset) * invRes.xy));
}

float4 CortaoGatherAo(float2 texCoords, int2 offset)
{
    return g_rawAo.Gather(g_nearestBorder, texCoords + float2(offset) * invRes.xy);
}

float4 CortaoCalculateWeight(CortaoWeightParams wp, uint4 packedData, int2 offset)
{
    float4 sampleDepth = cortao_unpackDepth4(packedData) * wp.depthMul + wp.depthOffset.xxxx;
    float4 error = abs(wp.deltaX * float(offset.x) + wp.deltaY * float(offset.y) + sampleDepth);

    int4 normalX = CortaoUnpackNormalX(packedData) - wp.centerNormalX;
    int4 normalY = CortaoUnpackNormalY(packedData) - wp.centerNormalY;
    float4 normalError = float4(normalX * normalX + normalY * normalY);
    error = normalError * wp.normalErrorMul.xxxx + error;

    // Reject skybox and out-of-bounds border samples (packedData == 0) unconditionally,
    // even when depthSensitivity == 0 or a steep silhouette slope cancels depthOffset.
    float4 validMask = float4(packedData != 0u);
    return exp2(-error) * validMask;
}

[numthreads(8, 8, 1)]
void CSCortaoFilter(uint2 threadCoords : SV_DispatchThreadID)
{
    uint2 resolution = cortao_getResolution(packedResolution);
    uint2 pixelCoords = (threadCoords << uint2(1u, 1u)) | uint2(1u, 1u);

    // '>' is correct here because this thread also writes to pixelCoords - 1.
    if (pixelCoords.x > resolution.x || pixelCoords.y > resolution.y)
        return;

    uint4 coords = uint4(pixelCoords - 1u, pixelCoords);
    uint2 outputCoordArray[4];
    outputCoordArray[0] = coords.xw;
    outputCoordArray[1] = coords.zw;
    outputCoordArray[2] = coords.zy;
    outputCoordArray[3] = coords.xy;

    float2 texCoords = float2(pixelCoords) * invRes.xy;
)CORTAO_HLSL",
        R"CORTAO_HLSL(    uint4 centerPackedData = CortaoGatherPacked(texCoords, int2(0, 0));

    // All-skybox 2x2 quad: write unoccluded 1.0 to clear DSR's persistent t8 texture.
    if (centerPackedData.x == 0u && centerPackedData.y == 0u && centerPackedData.z == 0u && centerPackedData.w == 0u)
    {
        [unroll]
        for (uint k = 0u; k < 4u; k++)
        {
            uint2 oc = outputCoordArray[k];
            if (oc.x < resolution.x && oc.y < resolution.y)
                g_finalAoOut[oc] = float4(1.0, 1.0, 1.0, 1.0);
        }
        return;
    }

    float4 centerDepth = cortao_unpackDepth4(centerPackedData);
    float4 inverseCenterDepth = 1.0 / max(centerDepth, 1e-6);

    float4 deltaX = (centerDepth.xxww - centerDepth.yyzz) * inverseCenterDepth;
    float4 deltaY = (centerDepth.wzzw - centerDepth.xyyx) * inverseCenterDepth;

    CortaoWeightParams wp;
    wp.depthMul = depthSensitivity * inverseCenterDepth;
    wp.depthOffset = -depthSensitivity;
    wp.deltaX = deltaX * depthSensitivity;
    wp.deltaY = deltaY * depthSensitivity;
    wp.centerNormalX = CortaoUnpackNormalX(centerPackedData);
    wp.centerNormalY = CortaoUnpackNormalY(centerPackedData);
    uint normalBits = uint(CORTAO_PACKED_NORMAL_BITS / 2);
    wp.normalErrorMul = normalSensitivity * (1.0 / float(1u << normalBits));

    float4 ssaoSum = CortaoGatherAo(texCoords, int2(0, 0));
    float4 weightSum = float4(1.0, 1.0, 1.0, 1.0);

#if CORTAO_LARGE_FILTER
    static const uint kSampleCount = 6u;
    int2 offsets[6];
    offsets[0] = int2(3, 0);
    offsets[1] = int2(6, 0);
    offsets[2] = int2(3, 3);
    offsets[3] = int2(0, 3);
    offsets[4] = int2(0, 6);
    offsets[5] = int2(3, -3);
#else
    static const uint kSampleCount = 2u;
    int2 offsets[2];
    offsets[0] = int2(3, 0);
    offsets[1] = int2(0, 3);
#endif

    [unroll]
    for (uint i = 0u; i < kSampleCount; i++)
    {
        int2 offset = offsets[i];
        float4 weightA = CortaoCalculateWeight(wp, CortaoGatherPacked(texCoords, -offset), -offset);
        float4 weightB = CortaoCalculateWeight(wp, CortaoGatherPacked(texCoords, +offset), +offset);

#if CORTAO_FILTER_SYMMETRY
        float4 minWeight = min(weightA, weightB);
        weightA = minWeight;
        weightB = minWeight;
        weightSum += minWeight * 2.0;
#else
        weightSum += weightA + weightB;
#endif
        ssaoSum += CortaoGatherAo(texCoords, -offset) * weightA;
        ssaoSum += CortaoGatherAo(texCoords, +offset) * weightB;
    }

    ssaoSum /= weightSum;

    [unroll]
    for (uint j = 0u; j < 4u; j++)
    {
        uint2 oc = outputCoordArray[j];
        if (oc.x < resolution.x && oc.y < resolution.y)
        {
            if (centerPackedData[j] != 0u)
            {
                float ao = CortaoApplyShaping(ssaoSum[j], centerDepth[j], shapeParams);
                g_finalAoOut[oc] = float4(ao, ao, 1.0, 1.0);
            }
            else
            {
                g_finalAoOut[oc] = float4(1.0, 1.0, 1.0, 1.0);
            }
        }
    }
}
#endif
)CORTAO_HLSL",
    };
    std::string out;
    out.reserve(26348);
    for (const char* chunk : kChunks)
        out.append(chunk);
    return out;
}
} // namespace cortao
