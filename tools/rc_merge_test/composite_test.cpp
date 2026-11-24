// composite_test: runtime check of the lit-shader RC composites (rc_composite.py, patch_shaders.py --rc-composite /
// --rc-lit-shadow). For every program pair <name>.base / <name>.rc (the bundle without / with the RC flags, written by
// a small extractor listed in docs/rc-merge.md), draws both with identical inputs into 4x4 float targets:
//   unbound   RC slots (cb12, t20, t25, t26) unbound                      -> outputs must be bit-identical
//   blend0    cb12 bound with the magic but blend 0, t25/t26/t20 bound      -> bit-identical
//   nomagic   cb12 bound with blend 1 but c0.w != 16384                     -> bit-identical
//   untagged  lit-shadow mask bound, t18 light without the RCLV tag             -> bit-identical
//   opensky   blend 1, matching depth, E = 0, V = 1 (E + V*hem = hem, env * 1)  -> bit-identical
//   depth0    blend 1, history depth 0 (CSPack wrote nothing: sky, character, gather found nothing) -> bit-identical
//   lit       lit-shadow mask bound, light tagged RCLV channel 2 (mask 0.75)    -> counted
//   blend1    blend 1, a matching depth, E = (0.3, 0.2, 0.1), V = 0.5       -> counted (diffuse-composite programs should
//             differ; a program whose ambient is multiplied by zero inputs may not)
// Inputs: a vertex shader generated from the pixel shader's input signature (every varying a fixed non-zero value),
// cb0..cb11 filled with 0.25, every declared texture a matching 0.5 texture, samplers per declared mode.
//
//   composite_test.exe <dir with list.txt + blobs> [--warp] [--fill] [--split | --aob | --playerao]
// --playerao: .base = the bundle without --player-ao, .rc = with it (playerao_patch.py); see RunPlayerAo.
// --split: .base = rc4 (no --rc-ao-split), .rc = rc5 (with it); see RunSplit.
// --aob: .base = rc5 (no --rc-ao-b), .rc = rc6 (with it), family B AO at t28; see RunAob.
// --fill (bundle built with --rc-fill): per composite program, nine history-fill cases (incl. NeutralDynamic) (fill-depth0 / fill-match ==
// blend1; fill-behind / fill-range / fill-off / fill-nodata == vanilla), plus a count of programs the fill changes.
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace
{
ComPtr<ID3D11Device> g_dev;
ComPtr<ID3D11DeviceContext> g_ctx;
bool g_fillMode = false; // --fill
bool g_listB = false;    // --playerao: the clustered count also lists the light in list B (the PntS programs' loop)
bool g_sigma0 = false;   // --sigma0: both bundles built with RC_SHADE_TEST_SIGMA0=1 (the term check gates)
constexpr UINT kSize = 4;

std::vector<char> ReadFile(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    return std::vector<char>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

struct Inputs
{
    ComPtr<ID3D11VertexShader> vs;
    std::map<UINT, ComPtr<ID3D11ShaderResourceView>> srvs;
    std::map<UINT, ComPtr<ID3D11SamplerState>> samplers;
    std::vector<UINT> targets;
    bool hasFill = false; // declares t27 (--rc-fill)
};

ComPtr<ID3D11ShaderResourceView> MakeTexture(D3D_SRV_DIMENSION dim, float value, DXGI_FORMAT fmt = DXGI_FORMAT_R32G32B32A32_FLOAT,
    const float* rgba = nullptr)
{
    float px[4] = { value, value, value, value };
    if (rgba)
        std::memcpy(px, rgba, sizeof(px));
    std::vector<float> data(kSize * kSize * kSize * 4);
    for (size_t i = 0; i < data.size(); ++i)
        data[i] = px[i % 4];
    std::vector<uint16_t> half;
    UINT bpp = 16;
    const void* init = data.data();
    if (fmt == DXGI_FORMAT_R16_FLOAT)
    {
        // value in .x only, as half
        auto toHalf = [](float f) {
            uint32_t x;
            std::memcpy(&x, &f, 4);
            uint32_t s = (x >> 16) & 0x8000u, e = ((x >> 23) & 0xff), m = x & 0x7fffffu;
            if (e == 0)
                return uint16_t(s);
            int ne = int(e) - 127 + 15;
            return uint16_t(s | (uint32_t(ne) << 10) | (m >> 13));
        };
        half.assign(kSize * kSize * kSize, toHalf(px[0]));
        init = half.data();
        bpp = 2;
    }
    ComPtr<ID3D11ShaderResourceView> srv;
    if (dim == D3D_SRV_DIMENSION_TEXTURE3D)
    {
        D3D11_TEXTURE3D_DESC d{ kSize, kSize, kSize, 1, fmt, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
        D3D11_SUBRESOURCE_DATA s{ init, kSize * bpp, kSize * kSize * bpp };
        ComPtr<ID3D11Texture3D> t;
        g_dev->CreateTexture3D(&d, &s, &t);
        g_dev->CreateShaderResourceView(t.Get(), nullptr, &srv);
        return srv;
    }
    const bool cube = dim == D3D_SRV_DIMENSION_TEXTURECUBE;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = d.Height = kSize;
    d.MipLevels = 1;
    d.ArraySize = cube ? 6 : 1;
    d.Format = fmt;
    d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    d.MiscFlags = cube ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0;
    std::vector<D3D11_SUBRESOURCE_DATA> s(d.ArraySize, D3D11_SUBRESOURCE_DATA{ init, kSize * bpp, 0 });
    ComPtr<ID3D11Texture2D> t;
    g_dev->CreateTexture2D(&d, s.data(), &t);
    g_dev->CreateShaderResourceView(t.Get(), nullptr, &srv);
    return srv;
}

ComPtr<ID3D11ShaderResourceView> MakeStructured(UINT stride, UINT count, const void* element);

// Vertex shader whose outputs match the pixel shader's inputs; SV_Position = full-screen triangle.
bool BuildInputs(const std::vector<char>& ps, Inputs& in)
{
    ComPtr<ID3D11ShaderReflection> refl;
    if (FAILED(D3DReflect(ps.data(), ps.size(), IID_PPV_ARGS(&refl))))
        return false;
    D3D11_SHADER_DESC sd{};
    refl->GetDesc(&sd);
    std::ostringstream hl;
    hl << "struct O {\n";
    std::ostringstream body;
    for (UINT i = 0; i < sd.InputParameters; ++i)
    {
        D3D11_SIGNATURE_PARAMETER_DESC p{};
        refl->GetInputParameterDesc(i, &p);
        if (p.SystemValueType == D3D_NAME_IS_FRONT_FACE || p.SystemValueType == D3D_NAME_SAMPLE_INDEX ||
            p.SystemValueType == D3D_NAME_PRIMITIVE_ID)
            continue;
        const char* type = p.ComponentType == D3D_REGISTER_COMPONENT_UINT32 ? "uint4"
            : p.ComponentType == D3D_REGISTER_COMPONENT_SINT32               ? "int4"
                                                                             : "float4";
        hl << "  " << type << " v" << i << " : " << p.SemanticName << p.SemanticIndex << ";\n";
        if (p.SystemValueType == D3D_NAME_POSITION)
            body << "  o.v" << i << " = float4(float2((id << 1) & 2, id & 2) * float2(2, -2) + float2(-1, 1), 0.5, 1);\n";
        else
            body << "  o.v" << i << " = " << type << "(" << 0.31 + 0.07 * i << ", " << 0.53 - 0.05 * i << ", " << -0.27 + 0.03 * i
                 << ", " << 0.9 << ");\n";
    }
    hl << "};\nO main(uint id : SV_VertexID) { O o;\n" << body.str() << "  return o; }\n";
    std::string src = hl.str();
    ComPtr<ID3DBlob> code, err;
    if (FAILED(D3DCompile(src.data(), src.size(), "vs", nullptr, nullptr, "main", "vs_5_0", 0, 0, &code, &err)))
    {
        std::printf("VS compile failed: %s\n%s\n", err ? static_cast<const char*>(err->GetBufferPointer()) : "", src.c_str());
        return false;
    }
    g_dev->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &in.vs);
    for (UINT i = 0; i < sd.BoundResources; ++i)
    {
        D3D11_SHADER_INPUT_BIND_DESC b{};
        refl->GetResourceBindingDesc(i, &b);
        if (b.Type == D3D_SIT_TEXTURE && b.BindPoint == 27)
            in.hasFill = true;
        if (b.Type == D3D_SIT_TEXTURE && (b.BindPoint == 20 || b.BindPoint == 25 || b.BindPoint == 26 || b.BindPoint == 27))
            continue; // RC slots: bound per case
        if (b.Type == D3D_SIT_TEXTURE)
            in.srvs[b.BindPoint] = MakeTexture(b.Dimension, 0.5f);
        else if (b.Type == D3D_SIT_STRUCTURED && (b.BindPoint == 16 || b.BindPoint == 17))
        {
            const uint32_t v = b.BindPoint == 16 ? (g_listB ? 1u | (1u << 6) : 1u) : 0u;
            in.srvs[b.BindPoint] = MakeStructured(4, 4096, &v);
        }
        else if (b.Type == D3D_SIT_SAMPLER)
        {
            D3D11_SAMPLER_DESC s{};
            const bool cmp = (b.uFlags & D3D_SIF_COMPARISON_SAMPLER) != 0;
            s.Filter = cmp ? D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            s.ComparisonFunc = cmp ? D3D11_COMPARISON_LESS_EQUAL : D3D11_COMPARISON_NEVER;
            s.MaxLOD = D3D11_FLOAT32_MAX;
            g_dev->CreateSamplerState(&s, &in.samplers[b.BindPoint]);
        }
    }
    for (UINT i = 0; i < sd.OutputParameters; ++i)
    {
        D3D11_SIGNATURE_PARAMETER_DESC p{};
        refl->GetOutputParameterDesc(i, &p);
        if (p.SystemValueType == D3D_NAME_TARGET)
            in.targets.push_back(p.SemanticIndex);
    }
    return true;
}

struct Case
{
    bool bindRc;
    float blend, magic, litBound;
    bool tagged;
    bool noLights = false;
    bool openSky = false; // E = 0, V = 1: the composite must reproduce vanilla exactly
    bool depthZero = false; // history depth 0 (pack wrote nothing: sky, character, no gather) -> vanilla exactly
    float ablateHem = 0, ablateEnv = 0; // cb12[6].y / .z: debug view 9 term ablation
    // history fill (--rc-fill): t27 bound, cb12[6].w = range, cb12[7] = (weight, 1/8, 3, 3)
    bool fill = false;
    float range = 0, fillWeight = 0;
    int fillTex = 0; // 0 = same E/V as the history (0.3, 0.2, 0.1 | 0.5), 1 = different values, 2 = a = -1 (no data)
    int hist = 0;    // 0 = default history, 1 = depth 0, 2 = history surface behind the pixel (depth 2), 3 = dynamic sentinel,
                     // 4 = NeutralDynamic history in front (E = 0, depth 0.5, V = 1), 5 = NeutralDynamic at the pixel's depth
    // --split (P2 stage 2): t8 = (R, G, B, 1) and t26 = (V, Vfar, wl, marker) overrides (null = the defaults)
    ID3D11ShaderResourceView* t8 = nullptr;
    ID3D11ShaderResourceView* t26 = nullptr;
    // --aob (P3): the DLL AO for family B at t28 (null = unbound)
    ID3D11ShaderResourceView* t28 = nullptr;
    // --playerao: the light buffer at t18 (null = the default untagged / RCLV light)
    ID3D11ShaderResourceView* t18 = nullptr;
};

// Clustered lights: every cluster holds one light (t16 = count 1 | offset 0 << 12, t17 = index 0); light 0 sits near
// the surface with a large radius, tagged 'RCLV' channel 2 (mask channel 2 = 0.75) or untagged.
ComPtr<ID3D11ShaderResourceView> MakeStructured(UINT stride, UINT count, const void* element)
{
    std::vector<uint8_t> data(size_t(stride) * count);
    for (UINT i = 0; i < count; ++i)
        std::memcpy(&data[size_t(i) * stride], element, stride);
    D3D11_BUFFER_DESC d{ UINT(data.size()), D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0,
        D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, stride };
    D3D11_SUBRESOURCE_DATA s{ data.data(), 0, 0 };
    ComPtr<ID3D11Buffer> b;
    g_dev->CreateBuffer(&d, &s, &b);
    ComPtr<ID3D11ShaderResourceView> srv;
    g_dev->CreateShaderResourceView(b.Get(), nullptr, &srv);
    return srv;
}
ComPtr<ID3D11ShaderResourceView> LightBuffer(bool tagged)
{
    uint32_t light[12] = {};
    const float pos[4] = { 1.0f, 1.2f, 0.6f, 1.0f }, col[4] = { 2.0f, 1.5f, 1.0f, 1000.0f };
    std::memcpy(light, pos, 16);
    std::memcpy(light + 4, col, 16);
    light[10] = tagged ? 2u : 0u;
    light[11] = tagged ? 0x564c4352u : 0u;
    return MakeStructured(48, 512, light);
}

std::vector<float> Draw(const std::vector<char>& blob, const Inputs& in, const Case& c, ID3D11Buffer* cbGame, bool& ok)
{
    ok = false;
    ComPtr<ID3D11PixelShader> ps;
    if (FAILED(g_dev->CreatePixelShader(blob.data(), blob.size(), nullptr, &ps)))
        return {};
    std::vector<ComPtr<ID3D11Texture2D>> rts;
    std::vector<ComPtr<ID3D11RenderTargetView>> rtvs(8);
    for (UINT t : in.targets)
    {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = d.Height = kSize;
        d.MipLevels = d.ArraySize = 1;
        d.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        d.SampleDesc.Count = 1;
        d.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> tex;
        g_dev->CreateTexture2D(&d, nullptr, &tex);
        g_dev->CreateRenderTargetView(tex.Get(), nullptr, &rtvs[t]);
        const float clear[4] = { -7, -7, -7, -7 };
        g_ctx->ClearRenderTargetView(rtvs[t].Get(), clear);
        rts.push_back(tex);
    }
    ID3D11RenderTargetView* raw[8];
    for (int i = 0; i < 8; ++i)
        raw[i] = rtvs[i].Get();
    g_ctx->OMSetRenderTargets(8, raw, nullptr);
    D3D11_VIEWPORT vp{ 0, 0, float(kSize), float(kSize), 0, 1 };
    g_ctx->RSSetViewports(1, &vp);
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_ctx->IASetInputLayout(nullptr);
    g_ctx->VSSetShader(in.vs.Get(), nullptr, 0);
    g_ctx->PSSetShader(ps.Get(), nullptr, 0);
    ID3D11ShaderResourceView* nullSrv[32] = {};
    g_ctx->PSSetShaderResources(0, 32, nullSrv);
    for (auto& [slot, srv] : in.srvs)
        g_ctx->PSSetShaderResources(slot, 1, srv.GetAddressOf());
    if (c.t8 && in.srvs.count(8))
        g_ctx->PSSetShaderResources(8, 1, &c.t8);
    if (c.t28)
        g_ctx->PSSetShaderResources(28, 1, &c.t28);
    for (auto& [slot, s] : in.samplers)
        g_ctx->PSSetSamplers(slot, 1, s.GetAddressOf());
    ID3D11Buffer* cbs[14] = {};
    for (int i = 0; i < 12; ++i)
        cbs[i] = cbGame;
    static ComPtr<ID3D11Buffer> cb12;
    static ComPtr<ID3D11ShaderResourceView> e, v, e0, v1, eNoDepth, lit, lightsTagged, lightsPlain, eBehind, fillSame,
        fillOther, fillNone, eSentinel, eNeutralFront, eNeutralSelf;
    if (!cb12)
    {
        D3D11_BUFFER_DESC d{ 128, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
        g_dev->CreateBuffer(&d, nullptr, &cb12);
        // the fixed varyings make clip w = M3.w = 1 with M0..M2 = 0; pixel = c5.zw = (1, 1)
        const float rgbaE[4] = { 0.3f, 0.2f, 0.1f, 1.0f };
        e = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, rgbaE);
        v = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0.5f, DXGI_FORMAT_R16_FLOAT);
        const float rgbaL[4] = { 0.5f, 0.25f, 0.75f, 0.0f };
        lit = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, rgbaL);
        lightsTagged = LightBuffer(true);
        lightsPlain = LightBuffer(false);
        const float rgba0[4] = { 0, 0, 0, 1 };
        e0 = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, rgba0);
        v1 = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 1.0f, DXGI_FORMAT_R16_FLOAT);
        const float rgbaZ[4] = { 0.3f, 0.2f, 0.1f, 0.0f };
        eNoDepth = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, rgbaZ);
        const float rgbaB[4] = { 0.3f, 0.2f, 0.1f, 2.0f };
        eBehind = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, rgbaB);
        const float rgbaS[4] = { 0.0f, 0.0f, 0.0f, 65024.0f }; // CSPack's dynamic sentinel (RcHistDepthDynamic)
        eSentinel = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, rgbaS);
        const float rgbaNF[4] = { 0.0f, 0.0f, 0.0f, 0.5f }, rgbaNS[4] = { 0.0f, 0.0f, 0.0f, 1.0f }; // CSPack NeutralDynamic
        eNeutralFront = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, rgbaNF);
        eNeutralSelf = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, rgbaNS);
        const float fs[4] = { 0.3f, 0.2f, 0.1f, 0.5f }, fo[4] = { 0.9f, 0.7f, 0.8f, 0.1f }, fn[4] = { 0.9f, 0.7f, 0.8f, -1.0f };
        fillSame = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, fs);
        fillOther = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, fo);
        fillNone = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, fn);
    }
    if (!c.noLights)
        g_ctx->PSSetShaderResources(18, 1, c.tagged ? lightsTagged.GetAddressOf() : lightsPlain.GetAddressOf());
    if (c.t18)
        g_ctx->PSSetShaderResources(18, 1, &c.t18);
    if (c.bindRc)
    {
        const float data[32] = { 0.03f, c.blend, c.litBound, c.magic, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1,
            0, 0, 1, 1, 0.5f, c.ablateHem, c.ablateEnv, c.range, c.fillWeight, 0.125f, 3, 3 };
        g_ctx->UpdateSubresource(cb12.Get(), 0, nullptr, data, 0, 0);
        cbs[12] = cb12.Get();
        ID3D11ShaderResourceView* histA = c.openSky ? e0.Get() : (c.depthZero || c.hist == 1) ? eNoDepth.Get()
            : c.hist == 2                                                    ? eBehind.Get()
            : c.hist == 3                                                    ? eSentinel.Get()
            : c.hist == 4                                                    ? eNeutralFront.Get()
            : c.hist == 5                                                    ? eNeutralSelf.Get()
                                                                             : e.Get();
        if (c.fill)
        {
            ID3D11ShaderResourceView* f = c.fillTex == 0 ? fillSame.Get() : c.fillTex == 1 ? fillOther.Get() : fillNone.Get();
            g_ctx->PSSetShaderResources(27, 1, &f);
        }
        ID3D11ShaderResourceView* histB = c.t26 ? c.t26 : c.openSky || c.hist >= 4 ? v1.Get() : v.Get();
        g_ctx->PSSetShaderResources(25, 1, &histA);
        g_ctx->PSSetShaderResources(26, 1, &histB);
        g_ctx->PSSetShaderResources(20, 1, lit.GetAddressOf());
    }
    g_ctx->PSSetConstantBuffers(0, 14, cbs);
    g_ctx->Draw(3, 0);
    std::vector<float> out;
    for (auto& tex : rts)
    {
        D3D11_TEXTURE2D_DESC d{};
        tex->GetDesc(&d);
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> st;
        g_dev->CreateTexture2D(&d, nullptr, &st);
        g_ctx->CopyResource(st.Get(), tex.Get());
        D3D11_MAPPED_SUBRESOURCE m{};
        g_ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m);
        for (UINT y = 0; y < kSize; ++y)
        {
            const float* row = reinterpret_cast<const float*>(static_cast<const uint8_t*>(m.pData) + y * m.RowPitch);
            out.insert(out.end(), row, row + kSize * 4);
        }
        g_ctx->Unmap(st.Get(), 0);
    }
    ID3D11RenderTargetView* none[8] = {};
    g_ctx->OMSetRenderTargets(8, none, nullptr);
    ok = true;
    return out;
}
// --split: <name>.base = the rc4 program (no --rc-ao-split), <name>.rc = the rc5 program (with it). Every case that must
// not split (an R16F t26 as older DLLs bind, t26.y = -1, marker t26.w != 0, blend 0, history depth 0, the history fill,
// the game's AO off) is bit-identical; G = B = R with Vfar = V is bit-identical; with a split rc5 at (V 0.5, Vfar 0.8,
// wl 0.5, R 0.8, G 0.9, B 0.7: near = 0.8 = R) equals rc4 at V = 0.8, R = 0.8 within float rounding (V := Vfar, near =
// lerp(G, B, wl) and S * a1 + K * (a2 - a1) == S * 0.8 when a1 = a2); with R 0.4 the output changes and is not darker.
struct SplitStats
{
    int programs = 0, exactFails = 0, formulaFails = 0, changed = 0, darker = 0, errors = 0, hemAblFails = 0, envAblMatch = 0;
    double formulaMaxRel = 0, hemAblMaxRel = 0;
};

void RunSplit(const std::string& name, const std::vector<char>& base, const std::vector<char>& rc, const Inputs& in,
    ID3D11Buffer* cbGame, ID3D11Buffer* cbAoOff, SplitStats& st)
{
    static ComPtr<ID3D11ShaderResourceView> sNeutral, sNoMarker, sNoVfar, sOn, sRef, aoNeutral, aoOn, aoOnEq, aoNearIsR;
    if (!sOn)
    {
        const float n[4] = { 0.5f, 0.5f, 0.3f, 0.0f }, nm[4] = { 0.5f, 0.8f, 0.5f, 1.0f }, nv[4] = { 0.5f, -1.0f, 0.5f, 0.0f },
                    on[4] = { 0.5f, 0.8f, 0.5f, 0.0f }, ref[4] = { 0.8f, 0.8f, 0.5f, 0.0f };
        sNeutral = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, n);
        sNoMarker = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, nm);
        sNoVfar = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, nv);
        sOn = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, on);
        sRef = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, ref);
        const float a0[4] = { 0.5f, 0.5f, 0.5f, 1.0f }, a1[4] = { 0.4f, 0.9f, 0.7f, 1.0f }, a2[4] = { 0.8f, 0.9f, 0.7f, 1.0f };
        aoNeutral = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, a0);
        aoOn = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, a1);
        aoOnEq = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, a2);
        const float a3[4] = { 0.4f, 0.4f, 0.4f, 1.0f };
        aoNearIsR = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, a3);
    }
    ++st.programs;
    auto draw2 = [&](const Case& c, ID3D11Buffer* cb, std::vector<float>& a, std::vector<float>& b) {
        bool okA, okB;
        a = Draw(base, in, c, cb, okA);
        b = Draw(rc, in, c, cb, okB);
        if (!okA || !okB || a.size() != b.size() || a.empty())
        {
            ++st.errors;
            return false;
        }
        return true;
    };
    auto exact = [&](const char* what, Case c, ID3D11Buffer* cb) {
        std::vector<float> a, b;
        if (draw2(c, cb, a, b) && std::memcmp(a.data(), b.data(), a.size() * 4) != 0 && ++st.exactFails <= 20)
        {
            double worst = 0;
            for (size_t i = 0; i < a.size(); ++i)
                worst = std::max(worst, std::abs(double(a[i]) - b[i]));
            std::printf("  NOT BIT-EXACT %s (%s), max abs diff %.3g\n", name.c_str(), what, worst);
        }
    };
    // the standard cases (R16F t26 = no split)
    Case std10[10] = { { false, 0, 0, 0, true }, { true, 0, 16384, 0, true }, { true, 1, 1, 0, true },
        { true, 0, 16384, 1, false }, { true, 1, 16384, 0, true, false, true }, { true, 1, 16384, 0, true },
        { true, 0, 16384, 1, true }, { true, 1, 16384, 0, true, false, false, true }, { true, 0, 16384, 0, true },
        { true, 0, 16384, 0, true } };
    std10[8].ablateHem = 1;
    std10[9].ablateEnv = 1;
    for (auto& c : std10)
    {
        c.t8 = aoOn.Get();
        exact("standard case, R16F t26", c, cbGame);
    }
    Case on = std10[5];
    on.t8 = aoOn.Get();
    Case c = on;
    c.t8 = aoNeutral.Get();
    c.t26 = sNeutral.Get();
    exact("G = B = R, Vfar = V", c, cbGame);
    c = on;
    c.t26 = sNoMarker.Get();
    exact("t26.w = 1 (no marker)", c, cbGame);
    c = on;
    c.t26 = sNoVfar.Get();
    exact("Vfar = -1", c, cbGame);
    c = on;
    c.t26 = sOn.Get();
    c.blend = 0;
    exact("split values, blend 0", c, cbGame);
    c = on;
    c.t26 = sOn.Get();
    c.hist = 1;
    exact("split values, history depth 0", c, cbGame);
    c = on;
    c.t26 = sOn.Get();
    exact("split values, the game's AO off (cb0[90].w = 0)", c, cbAoOff);
    if (in.hasFill || g_fillMode)
    {
        c = on;
        c.t26 = sOn.Get();
        c.fill = true;
        c.hist = 1;
        c.fillTex = 1;
        c.range = 100;
        c.fillWeight = 1;
        exact("split values, the history fill in use", c, cbGame);
    }
    // formula: rc5 split with near = R == rc4 at V = Vfar
    {
        Case s = on, r = on;
        s.t8 = aoOnEq.Get();
        s.t26 = sOn.Get();
        r.t8 = aoOnEq.Get();
        r.t26 = sRef.Get();
        bool okA, okB;
        auto want = Draw(base, in, r, cbGame, okA), got = Draw(rc, in, s, cbGame, okB);
        if (!okA || !okB || want.size() != got.size() || want.empty())
            ++st.errors;
        else
        {
            double worst = 0;
            for (size_t i = 0; i < want.size(); ++i)
                worst = std::max(worst, std::abs(double(got[i]) - want[i]) / std::max(1e-3, std::abs(double(want[i]))));
            st.formulaMaxRel = std::max(st.formulaMaxRel, worst);
            if (worst > 1e-4 && ++st.formulaFails <= 20)
                std::printf("  FORMULA %s: rel diff %.2e vs rc4 at V = Vfar\n", name.c_str(), worst);
        }
    }
    // Which term gets which factor (R 0.4, near 0.8). Hemisphere ablated: only the env part is left, which keeps R
    // where sigma = 0 (bundles built with RC_SHADE_TEST_SIGMA0=1, or programs without the shade capture): rc5 == rc4.
    auto relDiff = [](const std::vector<float>& a, const std::vector<float>& b) {
        double worst = 0;
        for (size_t i = 0; i < a.size(); ++i)
            worst = std::max(worst, std::abs(double(a[i]) - b[i]) / std::max(1e-3, std::abs(double(a[i]))));
        return worst;
    };
    {
        Case h = on;
        h.t26 = sOn.Get();
        h.ablateHem = 1;
        std::vector<float> a, b;
        if (draw2(h, cbGame, a, b))
        {
            const double d = relDiff(a, b);
            st.hemAblMaxRel = std::max(st.hemAblMaxRel, d);
            if (d > 1e-5 && ++st.hemAblFails <= 20 && g_sigma0)
                std::printf("  TERM %s: hemisphere ablated, rc5 != rc4 (rel %.2e): the env part did not keep R\n", name.c_str(), d);
        }
        // near reaches the hemisphere: rc5 with near 0.8 vs near = R (G = B = 0.4), R 0.4 both, must differ (with the
        // check above at sigma 0 the env part does not see near, so the difference is the hemisphere's factor)
        Case s = on, r = on;
        s.t26 = sOn.Get();
        r.t26 = sOn.Get();
        r.t8 = aoNearIsR.Get();
        bool okA, okB;
        auto n1 = Draw(rc, in, s, cbGame, okA), n0 = Draw(rc, in, r, cbGame, okB);
        if (okA && okB && n1.size() == n0.size() && !n1.empty())
            st.envAblMatch += std::memcmp(n1.data(), n0.data(), n1.size() * 4) != 0;
    }
    // split on: changes, not darker (Vfar > V, near > R)
    {
        Case s = on;
        s.t26 = sOn.Get();
        std::vector<float> a, b;
        if (draw2(s, cbGame, a, b))
        {
            st.changed += std::memcmp(a.data(), b.data(), a.size() * 4) != 0;
            bool dark = false;
            for (size_t i = 0; i < a.size(); ++i)
                dark = dark || (i % 4 != 3 && b[i] < a[i] - 1e-6f);
            st.darker += dark;
        }
    }
}
// --aob (P3): <name>.base = rc5 (no --rc-ao-b), <name>.rc = rc6 (with it), family B only. Bit-exact: the 10 standard
// cases with t28 unbound, with AO = 1 and with the marker off (A = 0). AO 0.4 with the hemisphere ablated is bit-exact
// too (the AO reaches nothing but H). AO 0.4 with RC unbound and at blend 1 must change the output and never brighten it.
struct AobStats
{
    int programs = 0, exactFails = 0, errors = 0, changedNoRc = 0, changedBlend1 = 0, brighter = 0;
    double worstBrighter = 0;
};

void RunAob(const std::string& name, const std::vector<char>& base, const std::vector<char>& rc, const Inputs& in,
    ID3D11Buffer* cbGame, AobStats& st)
{
    static ComPtr<ID3D11ShaderResourceView> aoOne, aoNoMarker, aoHalf;
    if (!aoHalf)
    {
        const float one[4] = { 1, 1, 1, 1 }, nm[4] = { 0.4f, 0.4f, 0.4f, 0.0f }, h[4] = { 0.4f, 0.4f, 0.4f, 1.0f };
        aoOne = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, one);
        aoNoMarker = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, nm);
        aoHalf = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, h);
    }
    ++st.programs;
    auto draw2 = [&](const Case& c, std::vector<float>& a, std::vector<float>& b) {
        bool okA, okB;
        Case cb = c;
        cb.t28 = nullptr; // the base program does not declare t28
        a = Draw(base, in, cb, cbGame, okA);
        b = Draw(rc, in, c, cbGame, okB);
        if (!okA || !okB || a.size() != b.size() || a.empty())
        {
            if (++st.errors <= 10)
                std::printf("  ERROR %s\n", name.c_str());
            return false;
        }
        return true;
    };
    auto exact = [&](const char* what, const Case& c) {
        std::vector<float> a, b;
        if (draw2(c, a, b) && std::memcmp(a.data(), b.data(), a.size() * 4) != 0 && ++st.exactFails <= 20)
        {
            double worst = 0;
            for (size_t i = 0; i < a.size(); ++i)
                worst = std::max(worst, std::abs(double(a[i]) - b[i]));
            std::printf("  NOT BIT-EXACT %s (%s), max abs diff %.3g\n", name.c_str(), what, worst);
        }
    };
    Case std10[10] = { { false, 0, 0, 0, true }, { true, 0, 16384, 0, true }, { true, 1, 1, 0, true },
        { true, 0, 16384, 1, false }, { true, 1, 16384, 0, true, false, true }, { true, 1, 16384, 0, true },
        { true, 0, 16384, 1, true }, { true, 1, 16384, 0, true, false, false, true }, { true, 0, 16384, 0, true },
        { true, 0, 16384, 0, true } };
    std10[8].ablateHem = 1;
    std10[9].ablateEnv = 1;
    for (Case c : std10)
    {
        exact("t28 unbound", c);
        c.t28 = aoOne.Get();
        exact("AO = 1", c);
        c.t28 = aoNoMarker.Get();
        exact("AO 0.4, marker off", c);
    }
    Case abl = std10[8];
    abl.t28 = aoHalf.Get();
    exact("AO 0.4, hemisphere ablated", abl);
    abl.blend = 1;
    // blend 1 with H ablated: rc6 with AO against rc6 without (both zero H)
    {
        bool okA, okB;
        Case n = abl;
        n.t28 = nullptr;
        auto x = Draw(rc, in, n, cbGame, okA), y = Draw(rc, in, abl, cbGame, okB);
        if (okA && okB && x.size() == y.size() && std::memcmp(x.data(), y.data(), x.size() * 4) != 0 && ++st.exactFails <= 20)
            std::printf("  NOT BIT-EXACT %s (AO 0.4, blend 1, hemisphere ablated)\n", name.c_str());
    }
    for (int k = 0; k < 2; ++k)
    {
        Case c = k == 0 ? std10[0] : std10[5];
        c.t28 = aoHalf.Get();
        std::vector<float> a, b;
        if (!draw2(c, a, b))
            continue;
        if (std::memcmp(a.data(), b.data(), a.size() * 4) != 0)
            ++(k == 0 ? st.changedNoRc : st.changedBlend1);
        bool br = false;
        for (size_t i = 0; i < a.size(); ++i)
        {
            const double d = double(b[i]) - a[i];
            if (d > 1e-6 * std::max(1.0, std::abs(double(a[i]))))
            {
                br = true;
                st.worstBrighter = std::max(st.worstBrighter, d);
            }
        }
        if (br && ++st.brighter <= 10)
            std::printf("  BRIGHTER with AO 0.4: %s (%s)\n", name.c_str(), k == 0 ? "RC unbound" : "blend 1");
    }
}
// --playerao: <name>.base = the bundle without --player-ao, <name>.rc = with it. One clustered light (slot 0, p32 = 1).
// Bit-exact (each with RC unbound and at blend 1): untagged light, RCLV-tagged light, 'PLAO' with AO = 1, 'PLAO' with the
// game's AO off (cb0[90].w = 0), 'PLAO' with strengths 0 / 0. Formula: 'PLAO' sD = sS = s with AO a must equal the base
// program with the light colour x (1 + s (a - 1)) (rel 1e-5). Split: sD 1, sS 0.5, AO 0.4 (kD 0.4, kS 0.7) must lie
// between the base at colour x 0.4 and x 0.7, element by element.
struct PlayerAoStats
{
    int programs = 0, errors = 0, exactFails = 0, formulaFails = 0, visible = 0, invisible = 0, splitOutside = 0,
        splitDiffers = 0;
    double formulaMaxRel = 0;
};

ComPtr<ID3D11ShaderResourceView> PlayerLightBuffer(uint32_t magic, float sD, float sS, float colScale)
{
    uint32_t light[12] = {};
    const float pos[4] = { 1.0f, 1.2f, 0.6f, 1.0f }, col[4] = { 2.0f * colScale, 1.5f * colScale, 1.0f * colScale, 1000.0f };
    std::memcpy(light, pos, 16);
    std::memcpy(light + 4, col, 16);
    const float p32 = 1.0f;
    std::memcpy(light + 8, &p32, 4);
    const auto unorm = [](float v) { return uint32_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 65535.0f)); };
    light[10] = magic == 0x4f414c50u ? (unorm(sD) | (unorm(sS) << 16)) : magic ? 2u : 0u;
    light[11] = magic;
    return MakeStructured(48, 512, light);
}

void RunPlayerAo(const std::string& name, const std::vector<char>& base, const std::vector<char>& rc, const Inputs& in,
    ID3D11Buffer* cbGame, ID3D11Buffer* cbAoOff, PlayerAoStats& st)
{
    constexpr uint32_t kPlao = 0x4f414c50u, kRclv = 0x564c4352u;
    static ComPtr<ID3D11ShaderResourceView> aoOne, aoLow, plain, rclv, tag, tag00, tag11, tagHalf, dark, c04, c07;
    if (!aoOne)
    {
        const float one[4] = { 1, 1, 1, 1 }, low[4] = { 0.4f, 0.4f, 0.4f, 1.0f };
        aoOne = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, one);
        aoLow = MakeTexture(D3D_SRV_DIMENSION_TEXTURE2D, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, low);
        plain = PlayerLightBuffer(0, 0, 0, 1);
        rclv = PlayerLightBuffer(kRclv, 0, 0, 1);
        tag = PlayerLightBuffer(kPlao, 1.0f, 0.5f, 1);
        tag00 = PlayerLightBuffer(kPlao, 0, 0, 1);
        tag11 = PlayerLightBuffer(kPlao, 1, 1, 1);
        tagHalf = PlayerLightBuffer(kPlao, 0.5f, 0.5f, 1);
        dark = PlayerLightBuffer(0, 0, 0, 0);
        c04 = PlayerLightBuffer(0, 0, 0, 0.4f);
        c07 = PlayerLightBuffer(0, 0, 0, 0.7f);
    }
    ++st.programs;
    Case rcCases[2] = { { false, 0, 0, 0, false }, { true, 1, 16384, 0, false } };
    auto draw = [&](const std::vector<char>& prog, Case c, ID3D11ShaderResourceView* lights, ID3D11ShaderResourceView* ao,
                    ID3D11Buffer* cb, std::vector<float>& out) {
        c.t18 = lights;
        c.t8 = ao;
        bool ok;
        out = Draw(prog, in, c, cb, ok);
        if (!ok || out.empty())
        {
            if (++st.errors <= 10)
                std::printf("  ERROR %s\n", name.c_str());
            return false;
        }
        return true;
    };
    for (int r = 0; r < 2; ++r)
    {
        const Case& rcCase = rcCases[r];
        struct Ex
        {
            const char* what;
            ID3D11ShaderResourceView* lights;
            ID3D11ShaderResourceView* ao;
            ID3D11Buffer* cb;
        } ex[5] = { { "untagged", plain.Get(), aoLow.Get(), cbGame }, { "RCLV", rclv.Get(), aoLow.Get(), cbGame },
            { "PLAO, AO 1", tag.Get(), aoOne.Get(), cbGame }, { "PLAO, game AO off", tag.Get(), aoLow.Get(), cbAoOff },
            { "PLAO 0/0", tag00.Get(), aoLow.Get(), cbGame } };
        for (const Ex& e : ex)
        {
            std::vector<float> a, b;
            if (draw(base, rcCase, e.lights, e.ao, e.cb, a) && draw(rc, rcCase, e.lights, e.ao, e.cb, b) &&
                (a.size() != b.size() || std::memcmp(a.data(), b.data(), a.size() * 4) != 0) && ++st.exactFails <= 20)
                std::printf("  NOT BIT-EXACT %s (%s, %s)\n", name.c_str(), e.what, r ? "blend 1" : "RC unbound");
        }
        // formula: sD = sS = s
        struct Fm
        {
            ID3D11ShaderResourceView* tagged;
            ID3D11ShaderResourceView* ref;
        } fm[2] = { { tag11.Get(), c04.Get() }, { tagHalf.Get(), c07.Get() } };
        for (const Fm& f : fm)
        {
            std::vector<float> a, b;
            if (!draw(base, rcCase, f.ref, aoLow.Get(), cbGame, a) || !draw(rc, rcCase, f.tagged, aoLow.Get(), cbGame, b) ||
                a.size() != b.size())
                continue;
            double worst = 0;
            for (size_t i = 0; i < a.size(); ++i)
                worst = std::max(worst, std::abs(double(a[i]) - b[i]) / std::max(1.0, std::abs(double(a[i]))));
            st.formulaMaxRel = std::max(st.formulaMaxRel, worst);
            if (worst > 1e-5 && ++st.formulaFails <= 20)
                std::printf("  FORMULA %s (%s): max rel diff %.3g\n", name.c_str(), r ? "blend 1" : "RC unbound", worst);
        }
        // split: kD 0.4, kS 0.7 between colour x 0.4 and x 0.7
        std::vector<float> lo, hi, mid, full, none;
        if (draw(base, rcCase, c04.Get(), aoLow.Get(), cbGame, lo) && draw(base, rcCase, c07.Get(), aoLow.Get(), cbGame, hi) &&
            draw(rc, rcCase, tag.Get(), aoLow.Get(), cbGame, mid) && draw(base, rcCase, plain.Get(), aoLow.Get(), cbGame, full) &&
            draw(base, rcCase, dark.Get(), aoLow.Get(), cbGame, none) && lo.size() == mid.size() && hi.size() == mid.size())
        {
            if (r == 0)
            {
                const bool vis = std::memcmp(full.data(), none.data(), full.size() * 4) != 0;
                st.visible += vis;
                if (!vis && ++st.invisible <= 10)
                    std::printf("  light does not reach the output: %s\n", name.c_str());
            }
            bool outside = false;
            for (size_t i = 0; i < mid.size(); ++i)
            {
                const double l = std::min(lo[i], hi[i]), h = std::max(lo[i], hi[i]),
                             tol = 1e-5 * std::max(1.0, std::abs(double(mid[i])));
                outside = outside || mid[i] < l - tol || mid[i] > h + tol;
            }
            if (outside && ++st.splitOutside <= 10)
                std::printf("  SPLIT outside [x0.4, x0.7]: %s (%s)\n", name.c_str(), r ? "blend 1" : "RC unbound");
            if (r == 0 && std::memcmp(mid.data(), lo.data(), mid.size() * 4) != 0 &&
                std::memcmp(mid.data(), hi.data(), mid.size() * 4) != 0)
                ++st.splitDiffers;
        }
    }
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::printf("usage: composite_test <dir> [--warp]\n");
        return 2;
    }
    const std::string dir = argv[1];
    bool warp = false, fillMode = false, splitMode = false, aobMode = false, playerAoMode = false; // --fill: built with --rc-fill (t27 is not in RDEF)
    for (int i = 2; i < argc; ++i)
    {
        warp = warp || !std::strcmp(argv[i], "--warp");
        fillMode = fillMode || !std::strcmp(argv[i], "--fill");
        splitMode = splitMode || !std::strcmp(argv[i], "--split");
        aobMode = aobMode || !std::strcmp(argv[i], "--aob");
        playerAoMode = playerAoMode || !std::strcmp(argv[i], "--playerao");
    }
    g_fillMode = fillMode;
    g_listB = playerAoMode;
    for (int i = 2; i < argc; ++i)
        g_sigma0 = g_sigma0 || !std::strcmp(argv[i], "--sigma0");
    const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    if (FAILED(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &fl, 1,
            D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx)))
        return 2;
    std::vector<float> game(4096 * 4, 0.25f);
    D3D11_BUFFER_DESC bd{ UINT(game.size() * 4), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
    D3D11_SUBRESOURCE_DATA sd{ game.data(), 0, 0 };
    ComPtr<ID3D11Buffer> cbGame, cbAoOff;
    g_dev->CreateBuffer(&bd, &sd, &cbGame);
    game[90 * 4 + 3] = 0.0f; // cb0[90].w = 0: the game's AO off
    g_dev->CreateBuffer(&bd, &sd, &cbAoOff);
    game[90 * 4 + 3] = 0.25f;
    SplitStats split;
    AobStats aob;
    PlayerAoStats pao;

    std::ifstream list(dir + "/list.txt");
    std::string name;
    int comp, litFlag, programs = 0, exactFails = 0, errors = 0, changedComp = 0, totalComp = 0, changedLit = 0, totalLit = 0, litMattersUnchanged = 0;
    // 0..4 and 7 must be bit-exact (4 = composite on, open sky; 7 = composite on, history depth 0);
    // 5 = composite on (lit shadow off); 6 = lit shadow on
    Case cases[10] = { { false, 0, 0, 0, true }, { true, 0, 16384, 0, true }, { true, 1, 1, 0, true },
        { true, 0, 16384, 1, false }, { true, 1, 16384, 0, true, false, true }, { true, 1, 16384, 0, true },
        { true, 0, 16384, 1, true }, { true, 1, 16384, 0, true, false, false, true }, { true, 0, 16384, 0, true },
        { true, 0, 16384, 0, true } };
    cases[8].ablateHem = 1; // 8/9 = blend 0 with the hemisphere / env-diffuse (family-B D) term zeroed
    cases[9].ablateEnv = 1;
    const char* caseName[10] = { "unbound", "blend0", "nomagic", "untagged", "opensky", "blend1", "lit", "depth0", "ablate-hem",
        "ablate-env" };
    int changedAbl[2] = {}, hemOnlyFails = 0, hemOnlyTotal = 0, fillTotal = 0, fillFails = 0, fillActs = 0;
    std::vector<std::string> unchanged;
    while (list >> name >> comp >> litFlag)
    {
        std::vector<float> blend1Rc;
        auto base = ReadFile(dir + "/" + name + ".base"), rc = ReadFile(dir + "/" + name + ".rc");
        Inputs in;
        if (!BuildInputs(rc, in))
        {
            ++errors;
            continue;
        }
        ++programs;
        if (splitMode)
        {
            if (comp)
                RunSplit(name, base, rc, in, cbGame.Get(), cbAoOff.Get(), split);
            continue;
        }
        if (aobMode)
        {
            RunAob(name, base, rc, in, cbGame.Get(), aob);
            continue;
        }
        if (playerAoMode)
        {
            RunPlayerAo(name, base, rc, in, cbGame.Get(), cbAoOff.Get(), pao);
            continue;
        }
        for (int k = 0; k < 10; ++k)
        {
            bool okA, okB;
            auto a = Draw(base, in, cases[k], cbGame.Get(), okA), b = Draw(rc, in, cases[k], cbGame.Get(), okB);
            if (!okA || !okB || a.size() != b.size())
            {
                ++errors;
                std::printf("  ERROR %s %s\n", name.c_str(), caseName[k]);
                break;
            }
            const bool same = std::memcmp(a.data(), b.data(), a.size() * 4) == 0;
            if ((k < 5 || k == 7) && !same)
            {
                if (++exactFails <= 20)
                    std::printf("  NOT BIT-EXACT %s (%s)\n", name.c_str(), caseName[k]);
            }
            if (k == 6 && litFlag)
            {
                ++totalLit;
                changedLit += !same;
                if (same)
                {
                    // does the light reach the output at all with these inputs?
                    Case dark = cases[k];
                    dark.noLights = true;
                    bool okC;
                    auto d = Draw(base, in, dark, cbGame.Get(), okC);
                    if (okC && d.size() == a.size() && std::memcmp(d.data(), a.data(), a.size() * 4) != 0)
                    {
                        if (++litMattersUnchanged <= 10)
                            std::printf("  lit unchanged although the light reaches the output: %s\n", name.c_str());
                    }
                }
            }
            if (k >= 8 && comp && !same)
            {
                ++changedAbl[k - 8];
            }
            if (k == 8 && comp)
            {
                // hemisphere-only rule: with H ablated, blend 1 must equal blend 0 bit for bit, i.e. V and E reach
                // nothing but H (sun, specular, env diffuse, family-B D and the lights stay vanilla)
                Case on = cases[8];
                on.blend = 1;
                bool okH;
                auto h = Draw(rc, in, on, cbGame.Get(), okH);
                ++hemOnlyTotal;
                if (!okH || h.size() != b.size() || std::memcmp(h.data(), b.data(), b.size() * 4) != 0)
                {
                    if (++hemOnlyFails <= 10)
                        std::printf("  V/E reach a term other than the hemisphere: %s\n", name.c_str());
                }
            }
            if (k == 5 && comp)
            {
                ++totalComp;
                if (!same)
                    ++changedComp;
                else
                    unchanged.push_back(name);
            }
            if (k == 5)
                blend1Rc = b;
        }
        if (comp && (in.hasFill || fillMode) && !blend1Rc.empty())
        {
            // History fill (--rc-fill). Reference outputs: vanilla = the base program (unbound); "blend1" = the RC
            // program with a matching history E = (0.3, 0.2, 0.1), V = 0.5.
            bool okV;
            auto vanilla = Draw(base, in, cases[0], cbGame.Get(), okV);
            struct FillCase
            {
                const char* name;
                int hist, fillTex;
                float range, weight;
                bool wantBlend1; // else want vanilla
            } fc[9] = {
                { "fill-dynamic (pack's dynamic sentinel depth: character interior) == vanilla", 3, 1, 100, 1, false },
                { "fill-depth0 (fill = history values) == blend1", 1, 0, 100, 1, true },
                { "fill-match (history matches, fill differs) == blend1", 0, 1, 100, 1, true },
                { "fill-behind (history surface behind: character) == vanilla", 2, 1, 100, 1, false },
                { "fill-range (beyond RC range) == vanilla", 1, 1, 0.5f, 1, false },
                { "fill-off (weight 0) == vanilla", 1, 1, 100, 0, false },
                { "fill-nodata (fill a = -1) == vanilla", 1, 2, 100, 1, false },
                { "fill-uncovered (NeutralDynamic history in front: background behind a character) == blend1", 4, 0, 100, 1, true },
                { "fill-neutral-self (NeutralDynamic at the pixel's own depth: the character) == vanilla", 5, 1, 100, 1, false },
            };
            ++fillTotal;
            for (int f = 0; f < 9; ++f)
            {
                Case c = cases[5];
                c.fill = true;
                c.hist = fc[f].hist;
                c.fillTex = fc[f].fillTex;
                c.range = fc[f].range;
                c.fillWeight = fc[f].weight;
                bool okF;
                auto o = Draw(rc, in, c, cbGame.Get(), okF);
                const auto& want = fc[f].wantBlend1 ? blend1Rc : vanilla;
                if (!okF || !okV || o.size() != want.size() || std::memcmp(o.data(), want.data(), o.size() * 4) != 0)
                {
                    if (++fillFails <= 20)
                        std::printf("  FILL FAIL %s: %s\n", name.c_str(), fc[f].name);
                }
            }
            // the fill must act: depth 0 with different fill values changes the output vs vanilla
            Case c = cases[5];
            c.fill = true;
            c.hist = 1;
            c.fillTex = 1;
            c.range = 100;
            c.fillWeight = 1;
            bool okF;
            auto o = Draw(rc, in, c, cbGame.Get(), okF);
            if (okF && okV && o.size() == vanilla.size() && std::memcmp(o.data(), vanilla.data(), o.size() * 4) != 0)
                ++fillActs;
        }
    }
    if (playerAoMode)
    {
        std::printf("%s playerao: %d programs, %d errors; not bit-exact %d (untagged / RCLV / PLAO with AO 1 / game AO off / "
                    "strengths 0); formula failures %d (max rel %.2e); light visible in %d; split (kD 0.4, kS 0.7) outside "
                    "[x0.4, x0.7] %d, strictly between in %d\n",
            warp ? "WARP" : "hardware", pao.programs, errors + pao.errors, pao.exactFails, pao.formulaFails, pao.formulaMaxRel,
            pao.visible, pao.splitOutside, pao.splitDiffers);
        return (pao.exactFails || pao.errors || errors || pao.formulaFails || pao.splitOutside ||
                   pao.visible != pao.programs || pao.splitDiffers != pao.programs) ? 1 : 0;
    }
    if (aobMode)
    {
        std::printf("%s aob: %d programs, %d errors; not bit-exact %d (t28 unbound / AO 1 / marker off / H ablated); AO 0.4 "
                    "changed %d (RC unbound) and %d (blend 1); brighter %d (worst %.3g)\n",
            warp ? "WARP" : "hardware", aob.programs, errors + aob.errors, aob.exactFails, aob.changedNoRc, aob.changedBlend1,
            aob.brighter, aob.worstBrighter);
        return (aob.exactFails || aob.errors || errors || aob.brighter || aob.changedNoRc != aob.programs ||
                   aob.changedBlend1 != aob.programs) ? 1 : 0;
    }
    if (splitMode)
    {
        std::printf("%s split: %d programs (%d with the composite), %d errors; must-not-split cases not bit-exact: %d; formula "
                    "(near = R, rc5 == rc4 at V = Vfar) failures %d, max rel diff %.2e; split changed %d, darker %d\n"
                    "  hemisphere ablated (env keeps R%s): %d differ, max rel %.2e; near reaches the hemisphere: %d of %d\n",
            warp ? "WARP" : "hardware", programs, split.programs, errors + split.errors, split.exactFails, split.formulaFails,
            split.formulaMaxRel, split.changed, split.darker, g_sigma0 ? ", sigma 0: gates" : "; info without --sigma0",
            split.hemAblFails, split.hemAblMaxRel, split.envAblMatch, split.programs);
        return (split.exactFails || split.formulaFails || errors || split.errors ||
                   (g_sigma0 && (split.hemAblFails || split.envAblMatch != split.programs))) ? 1 : 0;
    }
    std::printf("%s: %d programs, %d errors; fallback cases (unbound, blend0, nomagic, untagged, opensky, depth0) not bit-exact: %d\n",
        warp ? "WARP" : "hardware", programs, errors, exactFails);
    std::printf("ablation (blend 0): hemisphere off changed %d, env/D off changed %d of %d composite programs\n", changedAbl[0],
        changedAbl[1], totalComp);
    std::printf("hemisphere only (blend 1 == blend 0 with the hemisphere ablated): %d of %d composite programs differ\n",
        hemOnlyFails, hemOnlyTotal);
    std::printf("blend1: %d of %d diffuse-composite programs changed their output\n", changedComp, totalComp);
    std::printf("lit: %d of %d lit-shadow programs changed their output; unchanged although the light is visible: %d\n", changedLit,
        totalLit, litMattersUnchanged);
    for (size_t i = 0; i < unchanged.size() && i < 10; ++i)
        std::printf("  unchanged at blend1: %s\n", unchanged[i].c_str());
    std::printf("fill: %d composite programs with t27; %d case failures; fill changed the depth-0 output in %d\n", fillTotal,
        fillFails, fillActs);
    return (exactFails || errors || hemOnlyFails || fillFails) ? 1 : 0;
}
