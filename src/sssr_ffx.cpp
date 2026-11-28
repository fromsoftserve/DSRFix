// FidelityFX SSSR 1.5 host side for D3D11: the resource set and pass order of the SDK's ffx_sssr.cpp
// (FidelityFX SDK v1.1.4, MIT), driven directly instead of through the FFX backend interface.
#include "sssr_ffx.h"

#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstddef>
#include <initializer_list>
#include <cstdint>
#include <cstring>
#include <vector>

#include "generated/g_sssrClassifyTiles.h"
#include "generated/g_sssrDepthCopy.h"
#include "generated/g_sssrDepthCopyMask.h"
#include "generated/g_sssrDepthReduce.h"
#include "generated/g_sssrIntersect.h"
#include "generated/g_sssrPrepareBlueNoise.h"
#include "generated/g_sssrPrepareIndirectArgs.h"
#include "generated/g_dnsrPrefilter.h"
#include "generated/g_dnsrReproject.h"
#include "generated/g_dnsrResolveTemporal.h"

namespace sssr::ffx
{
namespace
{
namespace noise
{
// sobol_256spp_256d[256*256] and scramblingTile[128*128*8] (AMD, MIT).
#include "samplerBlueNoiseErrorDistribution_128x128_OptimizedFor_2d2d2d2d_1spp.cpp"
}

using Microsoft::WRL::ComPtr;
using namespace DirectX;

constexpr UINT kMips = 7;  // the SDK keeps mip 0 (copy) + 6 reduced mips (FFX_SSSR_DEPTH_HIERARCHY_MAX_MIP = 6)

// cbSSSR, 115 dwords, packed exactly as the HLSL cbuffer (no member straddles a 16-byte register).
struct Constants
{
    XMFLOAT4X4 invViewProjection;
    XMFLOAT4X4 projection;
    XMFLOAT4X4 invProjection;
    XMFLOAT4X4 viewMatrix;
    XMFLOAT4X4 invView;
    XMFLOAT4X4 prevViewProjection;
    uint32_t renderSize[2];
    float inverseRenderSize[2];
    float normalsUnpackMul;
    float normalsUnpackAdd;
    uint32_t roughnessChannel;
    uint32_t isRoughnessPerceptual;
    float iblFactor;
    float temporalStabilityFactor;
    float depthBufferThickness;
    float roughnessThreshold;
    float varianceThreshold;
    uint32_t frameIndex;
    uint32_t maxTraversalIntersections;
    uint32_t minTraversalOccupancy;
    uint32_t mostDetailedMip;
    uint32_t samplesPerQuad;
    uint32_t temporalVarianceGuidedTracingEnabled;
    uint32_t dsrFlags;
};
static_assert(sizeof(Constants) == 116 * 4, "cbSSSR layout");  // 115 dwords (the SDK comment says 110; fxc reflection: last field at byte 456)
static_assert(offsetof(Constants, renderSize) == 96 * 4, "cbSSSR layout");
static_assert(offsetof(Constants, temporalVarianceGuidedTracingEnabled) == 456, "cbSSSR layout");

// cbDenoiserReflections (fxc reflection: 236 bytes used; the SDK comment says 54 dwords).
struct DenoiserConstants
{
    XMFLOAT4X4 invProjection;
    XMFLOAT4X4 invView;
    XMFLOAT4X4 prevViewProjection;
    uint32_t renderSize[2];
    float inverseRenderSize[2];
    float motionVectorScale[2];
    float normalsUnpackMul;
    float normalsUnpackAdd;
    uint32_t isRoughnessPerceptual;
    float temporalStabilityFactor;
    float roughnessThreshold;
    uint32_t pad;
};
static_assert(sizeof(DenoiserConstants) == 240, "cbDenoiserReflections layout");
static_assert(offsetof(DenoiserConstants, motionVectorScale) == 208, "cbDenoiserReflections layout");
static_assert(offsetof(DenoiserConstants, roughnessThreshold) == 232, "cbDenoiserReflections layout");

constexpr UINT kSrvSlots = 17;  // the denoiser uses t0..t16
constexpr UINT kUavSlots = 8;

struct Tex
{
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
};

struct State
{
    bool failed = false;
    UINT width = 0, height = 0;
    uint32_t frameIndex = 0;

    ComPtr<ID3D11ComputeShader> depthCopy, depthCopyMask, depthReduce, classify, blueNoise, indirectArgs, intersect;
    ComPtr<ID3D11ComputeShader> reproject, prefilter, resolveTemporal;
    ComPtr<ID3D11Buffer> constants, dnsrConstants;
    ComPtr<ID3D11SamplerState> linearClamp;

    // size independent
    Tex sobol, scrambling, blueNoiseTex;
    ComPtr<ID3D11Buffer> rayCounter, indirectArgsBuf;
    ComPtr<ID3D11UnorderedAccessView> rayCounterUav, indirectArgsUav;
    ComPtr<ID3D11Buffer> counterStaging; // diagnostic readback of the ray counter on a few frames
    bool counterPending = false;

    // size dependent
    ComPtr<ID3D11Texture2D> hierarchy;
    ComPtr<ID3D11ShaderResourceView> hierarchySrv;              // all mips
    std::array<ComPtr<ID3D11ShaderResourceView>, kMips> mipSrv; // one mip each (reduce source)
    std::array<ComPtr<ID3D11UnorderedAccessView>, kMips> mipUav;
    UINT mips = 0;
    Tex roughness;
    Tex radiance[2], variance[2];           // SSSR ping-pong (FFX_SSSR_RESOURCE_IDENTIFIER_RADIANCE/VARIANCE_0/1)
    Tex sampleCount[2], averageRadiance[2]; // denoiser ping-pong (average radiance is 1/8 res)
    Tex reprojected, depthHistory, normalHistory, roughnessHistory, raw;
    ComPtr<ID3D11Buffer> rayList, tileList;
    ComPtr<ID3D11UnorderedAccessView> rayListUav, tileListUav;
    bool clearHistory = true;
    ID3D11ShaderResourceView* final = nullptr;
    ID3D11ShaderResourceView* rawOut = nullptr;
    ID3D11ShaderResourceView* sampleCountOut = nullptr;

    // motion vector SRV cache (the texture is owned by core)
    ID3D11Texture2D* motionTex = nullptr;
    ComPtr<ID3D11ShaderResourceView> motionSrv;
    bool motionLogged = false;
};

State g;

#define SSSR_CHECK(expr) do { if (FAILED(expr)) { if (log) log(std::string("[sssr] FFX setup failed: ") + #expr); return false; } } while (0)

bool MakeTex(ID3D11Device* dev, UINT w, UINT h, DXGI_FORMAT fmt, UINT mips, bool uav, const void* data, UINT pitch,
    Tex& out)
{
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w; d.Height = h; d.MipLevels = mips; d.ArraySize = 1; d.Format = fmt; d.SampleDesc.Count = 1;
    d.Usage = uav || !data ? D3D11_USAGE_DEFAULT : D3D11_USAGE_IMMUTABLE;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0);
    D3D11_SUBRESOURCE_DATA init{ data, pitch, 0 };
    out = Tex{};
    if (FAILED(dev->CreateTexture2D(&d, data ? &init : nullptr, &out.tex)) ||
        FAILED(dev->CreateShaderResourceView(out.tex.Get(), nullptr, &out.srv)))
        return false;
    if (uav && FAILED(dev->CreateUnorderedAccessView(out.tex.Get(), nullptr, &out.uav)))
        return false;
    return true;
}

bool MakeStructured(ID3D11Device* dev, UINT count, const void* init, ComPtr<ID3D11Buffer>& buf,
    ComPtr<ID3D11UnorderedAccessView>& uav)
{
    D3D11_BUFFER_DESC d{};
    d.ByteWidth = count * 4;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    d.StructureByteStride = 4;
    D3D11_SUBRESOURCE_DATA data{ init, 0, 0 };
    if (FAILED(dev->CreateBuffer(&d, init ? &data : nullptr, &buf)))
        return false;
    D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
    u.Format = DXGI_FORMAT_UNKNOWN;
    u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    u.Buffer.NumElements = count;
    return SUCCEEDED(dev->CreateUnorderedAccessView(buf.Get(), &u, &uav));
}

bool EnsureStatic(ID3D11Device* dev, LogFn log)
{
    if (g.constants)
        return true;
    SSSR_CHECK(dev->CreateComputeShader(g_sssrDepthCopy, sizeof(g_sssrDepthCopy), nullptr, &g.depthCopy));
    SSSR_CHECK(dev->CreateComputeShader(g_sssrDepthCopyMask, sizeof(g_sssrDepthCopyMask), nullptr, &g.depthCopyMask));
    SSSR_CHECK(dev->CreateComputeShader(g_sssrDepthReduce, sizeof(g_sssrDepthReduce), nullptr, &g.depthReduce));
    SSSR_CHECK(dev->CreateComputeShader(g_sssrClassifyTiles, sizeof(g_sssrClassifyTiles), nullptr, &g.classify));
    SSSR_CHECK(dev->CreateComputeShader(g_sssrPrepareBlueNoise, sizeof(g_sssrPrepareBlueNoise), nullptr, &g.blueNoise));
    SSSR_CHECK(dev->CreateComputeShader(g_sssrPrepareIndirectArgs, sizeof(g_sssrPrepareIndirectArgs), nullptr,
        &g.indirectArgs));
    SSSR_CHECK(dev->CreateComputeShader(g_sssrIntersect, sizeof(g_sssrIntersect), nullptr, &g.intersect));
    SSSR_CHECK(dev->CreateComputeShader(g_dnsrReproject, sizeof(g_dnsrReproject), nullptr, &g.reproject));
    SSSR_CHECK(dev->CreateComputeShader(g_dnsrPrefilter, sizeof(g_dnsrPrefilter), nullptr, &g.prefilter));
    SSSR_CHECK(dev->CreateComputeShader(g_dnsrResolveTemporal, sizeof(g_dnsrResolveTemporal), nullptr,
        &g.resolveTemporal));
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    SSSR_CHECK(dev->CreateSamplerState(&sd, &g.linearClamp));

    if (!MakeTex(dev, 256, 256, DXGI_FORMAT_R32_UINT, 1, false, noise::sobol_256spp_256d, 256 * 4, g.sobol) ||
        !MakeTex(dev, 128 * 4, 128 * 2, DXGI_FORMAT_R32_UINT, 1, false, noise::scramblingTile, 128 * 4 * 4,
            g.scrambling) ||
        !MakeTex(dev, 128, 128, DXGI_FORMAT_R8G8_UNORM, 1, true, nullptr, 0, g.blueNoiseTex))
    {
        if (log) log("[sssr] FFX setup failed: noise textures");
        return false;
    }
    const uint32_t zero[4] = {};
    if (!MakeStructured(dev, 4, zero, g.rayCounter, g.rayCounterUav))
    {
        if (log) log("[sssr] FFX setup failed: ray counter");
        return false;
    }
    D3D11_BUFFER_DESC a{};
    a.ByteWidth = 6 * 4;
    a.Usage = D3D11_USAGE_DEFAULT;
    a.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    a.MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
    const uint32_t args[6] = { 0, 1, 1, 0, 1, 1 };
    D3D11_SUBRESOURCE_DATA ai{ args, 0, 0 };
    SSSR_CHECK(dev->CreateBuffer(&a, &ai, &g.indirectArgsBuf));
    D3D11_UNORDERED_ACCESS_VIEW_DESC au{};
    au.Format = DXGI_FORMAT_R32_UINT;
    au.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    au.Buffer.NumElements = 6;
    SSSR_CHECK(dev->CreateUnorderedAccessView(g.indirectArgsBuf.Get(), &au, &g.indirectArgsUav));

    D3D11_BUFFER_DESC c{};
    c.ByteWidth = sizeof(Constants);
    c.Usage = D3D11_USAGE_DYNAMIC;
    c.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    c.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    SSSR_CHECK(dev->CreateBuffer(&c, nullptr, &g.constants));
    c.ByteWidth = sizeof(DenoiserConstants);
    SSSR_CHECK(dev->CreateBuffer(&c, nullptr, &g.dnsrConstants));
    return true;
}

bool EnsureSized(ID3D11Device* dev, UINT w, UINT h, LogFn log)
{
    if (g.hierarchy && g.width == w && g.height == h)
        return true;
    g.hierarchy.Reset();
    g.hierarchySrv.Reset();
    for (auto& v : g.mipSrv) v.Reset();
    for (auto& v : g.mipUav) v.Reset();

    UINT mips = 1;
    while (mips < kMips && ((w >> mips) || (h >> mips)))
        ++mips;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w; d.Height = h; d.MipLevels = mips; d.ArraySize = 1; d.Format = DXGI_FORMAT_R32_FLOAT;
    d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    SSSR_CHECK(dev->CreateTexture2D(&d, nullptr, &g.hierarchy));
    SSSR_CHECK(dev->CreateShaderResourceView(g.hierarchy.Get(), nullptr, &g.hierarchySrv));
    for (UINT m = 0; m < mips; ++m)
    {
        D3D11_SHADER_RESOURCE_VIEW_DESC s{};
        s.Format = DXGI_FORMAT_R32_FLOAT;
        s.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        s.Texture2D.MostDetailedMip = m;
        s.Texture2D.MipLevels = 1;
        SSSR_CHECK(dev->CreateShaderResourceView(g.hierarchy.Get(), &s, &g.mipSrv[m]));
        D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = DXGI_FORMAT_R32_FLOAT;
        u.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        u.Texture2D.MipSlice = m;
        SSSR_CHECK(dev->CreateUnorderedAccessView(g.hierarchy.Get(), &u, &g.mipUav[m]));
    }
    g.mips = mips;
    const UINT w8 = (w + 7) / 8, h8 = (h + 7) / 8;
    bool ok = MakeTex(dev, w, h, DXGI_FORMAT_R8_UNORM, 1, true, nullptr, 0, g.roughness);
    for (int i = 0; i < 2 && ok; ++i)
        ok = MakeTex(dev, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true, nullptr, 0, g.radiance[i]) &&
             MakeTex(dev, w, h, DXGI_FORMAT_R16_FLOAT, 1, true, nullptr, 0, g.variance[i]) &&
             MakeTex(dev, w, h, DXGI_FORMAT_R16_FLOAT, 1, true, nullptr, 0, g.sampleCount[i]) &&
             MakeTex(dev, w8, h8, DXGI_FORMAT_R11G11B10_FLOAT, 1, true, nullptr, 0, g.averageRadiance[i]);
    ok = ok && MakeTex(dev, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true, nullptr, 0, g.reprojected) &&
         MakeTex(dev, w, h, DXGI_FORMAT_R32_FLOAT, 1, true, nullptr, 0, g.depthHistory) &&
         MakeTex(dev, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true, nullptr, 0, g.normalHistory) &&
         MakeTex(dev, w, h, DXGI_FORMAT_R8_UNORM, 1, true, nullptr, 0, g.roughnessHistory) &&
         MakeTex(dev, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, false, nullptr, 0, g.raw);
    if (!ok ||
        !MakeStructured(dev, w * h, nullptr, g.rayList, g.rayListUav) ||
        !MakeStructured(dev, w * h, nullptr, g.tileList, g.tileListUav))
    {
        if (log) log("[sssr] FFX setup failed: sized resources");
        g.hierarchy.Reset();
        return false;
    }
    g.width = w;
    g.height = h;
    g.clearHistory = true;
    if (log)
        log("[sssr] FFX resources " + std::to_string(w) + "x" + std::to_string(h) + ", depth hierarchy mips " +
            std::to_string(mips));
    return true;
}

void Unbind(ID3D11DeviceContext* ctx)
{
    ID3D11ShaderResourceView* srvs[kSrvSlots] = {};
    ID3D11UnorderedAccessView* uavs[kUavSlots] = {};
    ctx->CSSetShaderResources(0, kSrvSlots, srvs);
    ctx->CSSetUnorderedAccessViews(0, kUavSlots, uavs, nullptr);
}

// Slot-addressed binding for the denoiser passes (sparse t/u registers). Everything is unbound first and UAVs are
// set before SRVs, so a resource that moves between UAV and SRV across passes is never bound both ways at once
// (D3D11 would silently null the SRV).
struct Slots
{
    ID3D11ShaderResourceView* t[kSrvSlots] = {};
    ID3D11UnorderedAccessView* u[kUavSlots] = {};
};
void BindSlots(ID3D11DeviceContext* ctx, ID3D11ComputeShader* cs, const Slots& s)
{
    Unbind(ctx);
    ctx->CSSetShader(cs, nullptr, 0);
    ctx->CSSetUnorderedAccessViews(0, kUavSlots, s.u, nullptr);
    ctx->CSSetShaderResources(0, kSrvSlots, s.t);
}

void Bind(ID3D11DeviceContext* ctx, ID3D11ComputeShader* cs, std::initializer_list<ID3D11ShaderResourceView*> srvs,
    std::initializer_list<ID3D11UnorderedAccessView*> uavs)
{
    Unbind(ctx);
    ctx->CSSetShader(cs, nullptr, 0);
    std::vector<ID3D11UnorderedAccessView*> u(uavs);
    std::vector<ID3D11ShaderResourceView*> s(srvs);
    if (!u.empty())
        ctx->CSSetUnorderedAccessViews(0, static_cast<UINT>(u.size()), u.data(), nullptr);
    if (!s.empty())
        ctx->CSSetShaderResources(0, static_cast<UINT>(s.size()), s.data());
}

UINT Groups(UINT n, UINT size)
{
    return (n + size - 1) / size;
}
}

bool Trace(ID3D11DeviceContext* ctx, const Inputs& in, const Settings& st, LogFn log)
{
    if (g.failed || !in.color || !in.depth || !in.gbuffer || !in.width || !in.height)
        return false;
    ComPtr<ID3D11Device> dev;
    ctx->GetDevice(&dev);
    if (!EnsureStatic(dev.Get(), log) || !EnsureSized(dev.Get(), in.width, in.height, log))
    {
        g.failed = true;
        return false;
    }

    // Matrices. DirectXMath is row-vector (v * M); FFX evaluates mul(M, v) on column_major cbuffer matrices, so the
    // row-major storage of the DirectXMath matrix is exactly the column-major storage FFX expects: no transpose.
    //
    // The view space is rebuilt rigidly from the game's own clip->world matrix instead of the near/far-synthesised
    // projection: eye = clip (0,0,1,0) dehomogenised (the point every eye ray passes through), right/up = clip x/y
    // axes, forward = right x up (D3D left-handed) pointing toward the far plane. Projection is then the exact
    // view->clip of the game, so depth un-projection and view-space normals agree with the depth buffer.
    const XMMATRIX clipToWorld = XMLoadFloat4x4(&in.camera.clipToWorld);
    const XMMATRIX worldToClip = XMMatrixInverse(nullptr, clipToWorld);
    XMFLOAT4X4 cw;
    XMStoreFloat4x4(&cw, clipToWorld);
    const XMVECTOR eyeH = XMVectorSet(cw.m[2][0], cw.m[2][1], cw.m[2][2], cw.m[2][3]);
    const float eyeW = cw.m[2][3];
    const XMVECTOR farH = XMVector4Transform(XMVectorSet(0, 0, 1, 1), clipToWorld);
    const XMVECTOR farP = XMVectorScale(farH, 1.0f / XMVectorGetW(farH));
    XMVECTOR eye = std::fabs(eyeW) > 1e-12f ? XMVectorScale(eyeH, 1.0f / eyeW) : XMVectorZero();
    if (std::fabs(eyeW) <= 1e-12f) // orthographic / degenerate: fall back to the near-plane centre
    {
        const XMVECTOR nearH = XMVector4Transform(XMVectorSet(0, 0, 0, 1), clipToWorld);
        eye = XMVectorScale(nearH, 1.0f / XMVectorGetW(nearH));
    }
    eye = XMVectorSetW(eye, 1.0f);
    const XMVECTOR right = XMVector3Normalize(XMVectorSet(cw.m[0][0], cw.m[0][1], cw.m[0][2], 0));
    XMVECTOR forward = XMVector3Normalize(XMVector3Cross(right, XMVector3Normalize(
        XMVectorSet(cw.m[1][0], cw.m[1][1], cw.m[1][2], 0))));
    if (XMVectorGetX(XMVector3Dot(forward, XMVectorSubtract(farP, eye))) < 0.0f)
        forward = XMVectorNegate(forward);
    const XMVECTOR up = XMVector3Normalize(XMVector3Cross(forward, right));
    XMMATRIX viewToWorld;
    viewToWorld.r[0] = XMVectorSetW(right, 0);
    viewToWorld.r[1] = XMVectorSetW(up, 0);
    viewToWorld.r[2] = XMVectorSetW(forward, 0);
    viewToWorld.r[3] = eye;
    const XMMATRIX worldToView = XMMatrixInverse(nullptr, viewToWorld);
    const XMMATRIX proj = viewToWorld * worldToClip;          // exact view -> clip
    const XMMATRIX invProj = clipToWorld * worldToView;       // exact clip -> view
    const XMMATRIX prevViewProj = worldToClip * XMLoadFloat4x4(&in.camera.clipToPrevClip);
    if (log && (g.frameIndex == 0 || g.frameIndex == 600 || g.frameIndex % 3600 == 1800))
    {
        XMFLOAT4X4 p, s;
        XMStoreFloat4x4(&p, proj);
        XMStoreFloat4x4(&s, XMLoadFloat4x4(&in.camera.projection));
        char text[512];
        std::snprintf(text, sizeof(text),
            "[sssr] camera: eye (%.3f %.3f %.3f) w %.3g | exact P [%.4f %.4f %.4f %.4f / %.4f %.4f %.4f %.4f / "
            "%.4f %.4f %.4f %.4f / %.4f %.4f %.4f %.4f] | synthesised m00 %.4f m11 %.4f m22 %.4f m32 %.4f | "
            "right (%.3f %.3f %.3f) up (%.3f %.3f %.3f)",
            XMVectorGetX(eye), XMVectorGetY(eye), XMVectorGetZ(eye), eyeW,
            p.m[0][0], p.m[0][1], p.m[0][2], p.m[0][3], p.m[1][0], p.m[1][1], p.m[1][2], p.m[1][3],
            p.m[2][0], p.m[2][1], p.m[2][2], p.m[2][3], p.m[3][0], p.m[3][1], p.m[3][2], p.m[3][3],
            s.m[0][0], s.m[1][1], s.m[2][2], s.m[3][2], XMVectorGetX(right), XMVectorGetY(right), XMVectorGetZ(right),
            XMVectorGetX(up), XMVectorGetY(up), XMVectorGetZ(up));
        log(text);
    }

    Constants c{};
    XMStoreFloat4x4(&c.invViewProjection, clipToWorld);
    XMStoreFloat4x4(&c.projection, proj);
    XMStoreFloat4x4(&c.invProjection, invProj);
    XMStoreFloat4x4(&c.viewMatrix, worldToView);
    XMStoreFloat4x4(&c.invView, viewToWorld);
    XMStoreFloat4x4(&c.prevViewProjection, prevViewProj);
    c.renderSize[0] = in.width;
    c.renderSize[1] = in.height;
    c.inverseRenderSize[0] = 1.0f / in.width;
    c.inverseRenderSize[1] = 1.0f / in.height;
    c.normalsUnpackMul = 1.0f;
    c.normalsUnpackAdd = 0.0f;
    c.roughnessChannel = 3;
    c.isRoughnessPerceptual = 1;
    c.iblFactor = 1.0f;
    c.temporalStabilityFactor = 0.7f;
    c.depthBufferThickness = st.depthBufferThickness;
    c.roughnessThreshold = st.roughnessThreshold;
    c.varianceThreshold = 0.0f;
    c.frameIndex = g.frameIndex++;
    c.maxTraversalIntersections = st.maxTraversalIntersections;
    c.minTraversalOccupancy = st.minTraversalOccupancy;
    c.mostDetailedMip = st.mostDetailedMip;
    c.samplesPerQuad = st.samplesPerQuad;
    c.temporalVarianceGuidedTracingEnabled = 0;
    c.dsrFlags = st.dsrFlags;

    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(g.constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        return false;
    std::memcpy(m.pData, &c, sizeof(c));
    ctx->Unmap(g.constants.Get(), 0);
    ID3D11Buffer* cb = g.constants.Get();
    ctx->CSSetConstantBuffers(0, 1, &cb);

    // Diagnostic: the counter copied last time (after prepare-args: [1] rays, [3] denoiser tiles).
    if (g.counterPending && g.counterStaging)
    {
        D3D11_MAPPED_SUBRESOURCE r{};
        if (SUCCEEDED(ctx->Map(g.counterStaging.Get(), 0, D3D11_MAP_READ, 0, &r)))
        {
            const uint32_t* v = static_cast<const uint32_t*>(r.pData);
            if (log)
                log("[sssr] frame " + std::to_string(c.frameIndex) + ": rays " + std::to_string(v[1]) + ", tiles " +
                    std::to_string(v[3]) + " (" + std::to_string(in.width) + "x" + std::to_string(in.height) + ")");
            ctx->Unmap(g.counterStaging.Get(), 0);
        }
        g.counterPending = false;
    }
    const bool sampleCounter = c.frameIndex == 60 || c.frameIndex == 600 || c.frameIndex % 3600 == 1800;
    if (sampleCounter && !g.counterStaging)
    {
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = 16;
        d.Usage = D3D11_USAGE_STAGING;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        d.StructureByteStride = 4;
        dev->CreateBuffer(&d, nullptr, &g.counterStaging);
    }

    // 1. Depth hierarchy: copy, then a min-reduce per mip.
    if (in.objectMotion)
        Bind(ctx, g.depthCopyMask.Get(), { in.depth, in.objectMotion }, { g.mipUav[0].Get() });
    else
        Bind(ctx, g.depthCopy.Get(), { in.depth }, { g.mipUav[0].Get() });
    ctx->Dispatch(Groups(in.width, 8), Groups(in.height, 8), 1);
    for (UINT mip = 1; mip < g.mips; ++mip)
    {
        Bind(ctx, g.depthReduce.Get(), { g.mipSrv[mip - 1].Get() }, { g.mipUav[mip].Get() });
        ctx->Dispatch(Groups(std::max(in.width >> mip, 1u), 8), Groups(std::max(in.height >> mip, 1u), 8), 1);
    }

    // Ping-pong exactly as ffx_sssr.cpp / ffx_denoiser.cpp: A = this frame, B = history.
    const bool odd = (c.frameIndex & 1) != 0;
    Tex& radA = g.radiance[odd ? 0 : 1];
    Tex& radB = g.radiance[odd ? 1 : 0];
    Tex& varA = g.variance[odd ? 0 : 1];
    Tex& varB = g.variance[odd ? 1 : 0];
    Tex& scSrv = g.sampleCount[odd ? 1 : 0];
    Tex& scUav = g.sampleCount[odd ? 0 : 1];
    Tex& avgSrv = g.averageRadiance[odd ? 1 : 0];
    Tex& avgUav = g.averageRadiance[odd ? 0 : 1];
    if (g.clearHistory)
    {
        const float zero[4] = {};
        for (int i = 0; i < 2; ++i)
        {
            ctx->ClearUnorderedAccessViewFloat(g.radiance[i].uav.Get(), zero);
            ctx->ClearUnorderedAccessViewFloat(g.variance[i].uav.Get(), zero);
            ctx->ClearUnorderedAccessViewFloat(g.sampleCount[i].uav.Get(), zero);
            ctx->ClearUnorderedAccessViewFloat(g.averageRadiance[i].uav.Get(), zero);
        }
        ctx->ClearUnorderedAccessViewFloat(g.reprojected.uav.Get(), zero);
        ctx->ClearUnorderedAccessViewFloat(g.depthHistory.uav.Get(), zero);
        ctx->ClearUnorderedAccessViewFloat(g.normalHistory.uav.Get(), zero);
        ctx->ClearUnorderedAccessViewFloat(g.roughnessHistory.uav.Get(), zero);
        g.clearHistory = false;
    }

    // 2. Classify tiles: t0 normal, t1 material, t2 environment, t3 hierarchy, t4 variance history.
    //    u0 radiance, u1 ray list, u2 denoiser tile list, u3 ray counter, u4 extracted roughness.
    Bind(ctx, g.classify.Get(), { in.gbuffer, in.gbuffer, in.environment, g.hierarchySrv.Get(), varB.srv.Get() },
        { radA.uav.Get(), g.rayListUav.Get(), g.tileListUav.Get(), g.rayCounterUav.Get(), g.roughness.uav.Get() });
    ctx->Dispatch(Groups(in.width, 8), Groups(in.height, 8), 1);

    // 3. Blue noise for this frame.
    Bind(ctx, g.blueNoise.Get(), { g.sobol.srv.Get(), g.scrambling.srv.Get() }, { g.blueNoiseTex.uav.Get() });
    ctx->Dispatch(128 / 8, 128 / 8, 1);

    // 4. Indirect args from the ray counter (also resets the counter for next frame).
    Bind(ctx, g.indirectArgs.Get(), {}, { g.rayCounterUav.Get(), g.indirectArgsUav.Get() });
    ctx->Dispatch(1, 1, 1);
    if (sampleCounter && g.counterStaging)
    {
        ctx->CopyResource(g.counterStaging.Get(), g.rayCounter.Get());
        g.counterPending = true;
    }

    // 5. Intersect: t0 colour, t1 normal, t2 environment, t3 hierarchy, t4 extracted roughness, t5 blue noise.
    Bind(ctx, g.intersect.Get(),
        { in.color, in.gbuffer, in.environment, g.hierarchySrv.Get(), g.roughness.srv.Get(), g.blueNoiseTex.srv.Get() },
        { radA.uav.Get(), g.rayListUav.Get(), g.rayCounterUav.Get() });
    ctx->DispatchIndirect(g.indirectArgsBuf.Get(), 0);
    Unbind(ctx);

    g.rawOut = nullptr;
    if (in.keepRaw)
    {
        ctx->CopyResource(g.raw.tex.Get(), radA.tex.Get());
        g.rawOut = g.raw.srv.Get();
    }
    g.final = radA.srv.Get();
    g.sampleCountOut = nullptr;

    if (in.denoise)
    {
        // Motion vectors: the full-motion texture (core.cpp) is in UV units with prev = uv + mv, FFX's convention (scale 1).
        if (in.motion != g.motionTex)
        {
            g.motionSrv.Reset();
            g.motionTex = nullptr;
            if (in.motion && SUCCEEDED(dev->CreateShaderResourceView(in.motion, nullptr, &g.motionSrv)))
                g.motionTex = in.motion;
        }
        if (!g.motionSrv && !g.motionLogged && log)
        {
            log("[sssr] no full motion vectors (FullMotionVectors=0?); the denoiser reprojects with zero motion");
            g.motionLogged = true;
        }

        DenoiserConstants dc{};
        dc.invProjection = c.invProjection;
        dc.invView = c.invView;
        dc.prevViewProjection = c.prevViewProjection;
        dc.renderSize[0] = in.width;
        dc.renderSize[1] = in.height;
        dc.inverseRenderSize[0] = c.inverseRenderSize[0];
        dc.inverseRenderSize[1] = c.inverseRenderSize[1];
        dc.motionVectorScale[0] = 1.0f;
        dc.motionVectorScale[1] = 1.0f;
        dc.normalsUnpackMul = c.normalsUnpackMul;
        dc.normalsUnpackAdd = c.normalsUnpackAdd;
        dc.isRoughnessPerceptual = c.isRoughnessPerceptual;
        dc.temporalStabilityFactor = c.temporalStabilityFactor;
        dc.roughnessThreshold = c.roughnessThreshold;
        if (FAILED(ctx->Map(g.dnsrConstants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
            return false;
        std::memcpy(m.pData, &dc, sizeof(dc));
        ctx->Unmap(g.dnsrConstants.Get(), 0);
        ID3D11Buffer* dcb = g.dnsrConstants.Get();
        ctx->CSSetConstantBuffers(0, 1, &dcb);
        ComPtr<ID3D11SamplerState> savedSampler;
        ctx->CSGetSamplers(0, 1, &savedSampler);
        ID3D11SamplerState* smp = g.linearClamp.Get();
        ctx->CSSetSamplers(0, 1, &smp);

        // Reproject: history radiance/variance/sample count + this frame's radiance -> reprojected, average.
        Slots r;
        r.t[2] = g.hierarchySrv.Get();
        r.t[3] = g.motionSrv.Get();
        r.t[4] = in.gbuffer;
        r.t[7] = radA.srv.Get();
        r.t[8] = radB.srv.Get();
        r.t[9] = varB.srv.Get();
        r.t[10] = scSrv.srv.Get();
        r.t[12] = g.roughness.srv.Get();
        r.t[13] = g.depthHistory.srv.Get();
        r.t[14] = g.normalHistory.srv.Get();
        r.t[15] = g.roughnessHistory.srv.Get();
        r.u[1] = varA.uav.Get();
        r.u[2] = scUav.uav.Get();
        r.u[3] = avgUav.uav.Get();
        r.u[4] = g.reprojected.uav.Get();
        r.u[5] = g.tileListUav.Get();
        BindSlots(ctx, g.reproject.Get(), r);
        ctx->DispatchIndirect(g.indirectArgsBuf.Get(), 12);

        // Prefilter: spatial filter of this frame's radiance into the history slot (B); variance A -> B.
        Slots p;
        p.t[2] = g.hierarchySrv.Get();
        p.t[4] = in.gbuffer;
        p.t[7] = radA.srv.Get();
        p.t[9] = varA.srv.Get();
        p.t[11] = avgSrv.srv.Get();
        p.t[12] = g.roughness.srv.Get();
        p.u[0] = radB.uav.Get();
        p.u[1] = varB.uav.Get();
        p.u[5] = g.tileListUav.Get();
        BindSlots(ctx, g.prefilter.Get(), p);
        ctx->DispatchIndirect(g.indirectArgsBuf.Get(), 12);

        // Resolve temporal: prefiltered (B) + reprojected history -> final in A (next frame's history).
        Slots t;
        t.t[7] = radB.srv.Get();
        t.t[9] = varB.srv.Get();
        t.t[10] = scSrv.srv.Get();
        t.t[11] = avgSrv.srv.Get();
        t.t[12] = g.roughness.srv.Get();
        t.t[16] = g.reprojected.srv.Get();
        t.u[0] = radA.uav.Get();
        t.u[1] = varA.uav.Get();
        t.u[5] = g.tileListUav.Get();
        BindSlots(ctx, g.resolveTemporal.Get(), t);
        ctx->DispatchIndirect(g.indirectArgsBuf.Get(), 12);
        Unbind(ctx);
        g.sampleCountOut = scUav.srv.Get();

        // Histories for next frame's reprojection (as the SDK's copy jobs).
        ComPtr<ID3D11Resource> gbuf;
        in.gbuffer->GetResource(&gbuf);
        ctx->CopyResource(g.normalHistory.tex.Get(), gbuf.Get());
        ctx->CopyResource(g.roughnessHistory.tex.Get(), g.roughness.tex.Get());
        ctx->CopySubresourceRegion(g.depthHistory.tex.Get(), 0, 0, 0, 0, g.hierarchy.Get(), 0, nullptr);

        ID3D11SamplerState* restore = savedSampler.Get();
        ctx->CSSetSamplers(0, 1, &restore);
    }

    ctx->CSSetShader(nullptr, nullptr, 0);
    return true;
}

ID3D11ShaderResourceView* Radiance()
{
    return g.final;
}

ID3D11ShaderResourceView* RawRadiance()
{
    return g.rawOut;
}

ID3D11ShaderResourceView* SampleCount()
{
    return g.sampleCountOut;
}
}
