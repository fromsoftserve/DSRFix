// Far-cascade cache passes (include/sun_cache_passes.h): capture an atlas quadrant, restore it reprojected.
#include "sun_cache_passes.h"
#include "sun_cache_shaders.h"

#include <d3dcompiler.h>

#include <cstring>

namespace suncache
{
using Microsoft::WRL::ComPtr;

struct Passes::Saved
{
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11GeometryShader> gs;
    ComPtr<ID3D11HullShader> hs;
    ComPtr<ID3D11DomainShader> ds;
    ComPtr<ID3D11InputLayout> layout;
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11DepthStencilState> dss;
    UINT stencilRef = 0;
    ComPtr<ID3D11RasterizerState> rs;
    ComPtr<ID3D11BlendState> blend;
    FLOAT factor[4]{};
    UINT mask = 0;
};

bool Passes::Create(ID3D11Device* device, std::string* error)
{
    if (m_ready)
        return true;
    const auto compile = [&](const char* entry, const char* target, ComPtr<ID3DBlob>& blob) {
        ComPtr<ID3DBlob> messages;
        const HRESULT hr = D3DCompile(kShaderSource, sizeof(kShaderSource) - 1, "dsr_sun_cache", nullptr, nullptr, entry,
            target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &messages);
        if (FAILED(hr) && error)
            *error = std::string(entry) + ": " +
                (messages ? std::string(static_cast<const char*>(messages->GetBufferPointer()), messages->GetBufferSize())
                          : "compile failed");
        return SUCCEEDED(hr);
    };
    ComPtr<ID3DBlob> vs, capture, restore;
    if (!compile("VS", "vs_5_0", vs) || !compile("PSCapture", "ps_5_0", capture) ||
        !compile("PSRestore", "ps_5_0", restore))
        return false;
    D3D11_DEPTH_STENCIL_DESC dd{};
    dd.DepthEnable = TRUE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    D3D11_DEPTH_STENCIL_DESC off{};
    off.DepthFunc = D3D11_COMPARISON_ALWAYS;
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    D3D11_BLEND_DESC none{};
    none.RenderTarget[0].RenderTargetWriteMask = 0;
    D3D11_BLEND_DESC opaque{};
    opaque.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(ShaderConstants);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &m_vs)) ||
        FAILED(device->CreatePixelShader(capture->GetBufferPointer(), capture->GetBufferSize(), nullptr, &m_psCapture)) ||
        FAILED(device->CreatePixelShader(restore->GetBufferPointer(), restore->GetBufferSize(), nullptr, &m_psRestore)) ||
        FAILED(device->CreateDepthStencilState(&dd, &m_depthWrite)) ||
        FAILED(device->CreateDepthStencilState(&off, &m_depthOff)) ||
        FAILED(device->CreateRasterizerState(&rd, &m_rs)) || FAILED(device->CreateBlendState(&none, &m_noColor)) ||
        FAILED(device->CreateBlendState(&opaque, &m_opaque)) || FAILED(device->CreateBuffer(&bd, nullptr, &m_cb)))
    {
        if (error)
            *error = "state / shader object creation failed";
        Release();
        return false;
    }
    m_ready = true;
    return true;
}

void Passes::Release()
{
    m_ready = false;
    m_vs.Reset();
    m_psCapture.Reset();
    m_psRestore.Reset();
    m_depthWrite.Reset();
    m_depthOff.Reset();
    m_rs.Reset();
    m_noColor.Reset();
    m_opaque.Reset();
    m_cb.Reset();
    for (unsigned c = 0; c < 4; ++c)
        DropCache(c);
}

void Passes::DropCache(unsigned cascade)
{
    m_cache[cascade & 3] = Cache{};
}

bool Passes::EnsureCache(ID3D11Device* device, unsigned cascade, UINT size)
{
    Cache& c = m_cache[cascade & 3];
    if (c.tex && c.size == size)
        return true;
    c = Cache{};
    if (!size)
        return false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = size;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R32_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device->CreateTexture2D(&td, nullptr, &c.tex)) ||
        FAILED(device->CreateRenderTargetView(c.tex.Get(), nullptr, &c.rtv)) ||
        FAILED(device->CreateShaderResourceView(c.tex.Get(), nullptr, &c.srv)))
    {
        c = Cache{};
        return false;
    }
    c.size = size;
    return true;
}

void Passes::Save(ID3D11DeviceContext* context, Saved& s)
{
    context->VSGetShader(&s.vs, nullptr, nullptr);
    context->PSGetShader(&s.ps, nullptr, nullptr);
    context->GSGetShader(&s.gs, nullptr, nullptr);
    context->HSGetShader(&s.hs, nullptr, nullptr);
    context->DSGetShader(&s.ds, nullptr, nullptr);
    context->IAGetInputLayout(&s.layout);
    context->IAGetPrimitiveTopology(&s.topology);
    context->PSGetConstantBuffers(0, 1, &s.cb);
    context->PSGetShaderResources(0, 1, &s.srv);
    context->OMGetDepthStencilState(&s.dss, &s.stencilRef);
    context->RSGetState(&s.rs);
    context->OMGetBlendState(&s.blend, s.factor, &s.mask);
}

void Passes::Put(ID3D11DeviceContext* context, Saved& s)
{
    context->VSSetShader(s.vs.Get(), nullptr, 0);
    context->PSSetShader(s.ps.Get(), nullptr, 0);
    context->GSSetShader(s.gs.Get(), nullptr, 0);
    context->HSSetShader(s.hs.Get(), nullptr, 0);
    context->DSSetShader(s.ds.Get(), nullptr, 0);
    context->IASetInputLayout(s.layout.Get());
    context->IASetPrimitiveTopology(s.topology);
    context->PSSetConstantBuffers(0, 1, s.cb.GetAddressOf());
    context->PSSetShaderResources(0, 1, s.srv.GetAddressOf());
    context->OMSetDepthStencilState(s.dss.Get(), s.stencilRef);
    context->RSSetState(s.rs.Get());
    context->OMSetBlendState(s.blend.Get(), s.factor, s.mask);
}

bool Passes::Upload(ID3D11DeviceContext* context, const void* constants)
{
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(context->Map(m_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        return false;
    std::memcpy(m.pData, constants, sizeof(ShaderConstants));
    context->Unmap(m_cb.Get(), 0);
    return true;
}

bool Passes::Capture(ID3D11DeviceContext* context, ID3D11ShaderResourceView* atlas, unsigned cascade, UINT x, UINT y)
{
    const Cache& c = m_cache[cascade & 3];
    if (!m_ready || !c.rtv || !atlas)
        return false;
    ShaderConstants k{};
    k.rect[0] = static_cast<float>(x);
    k.rect[1] = static_cast<float>(y);
    k.rect[2] = k.rect[3] = static_cast<float>(c.size);
    if (!Upload(context, &k))
        return false;

    Saved s;
    Save(context, s);
    ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    ID3D11DepthStencilView* dsv = nullptr;
    context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
    D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    UINT viewportCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    context->RSGetViewports(&viewportCount, viewports);

    // Targets first (the atlas stops being the depth target), then the atlas as a texture, then the viewport.
    ID3D11RenderTargetView* target = c.rtv.Get();
    context->OMSetRenderTargets(1, &target, nullptr);
    const D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(c.size), static_cast<float>(c.size), 0.0f, 1.0f };
    context->RSSetViewports(1, &vp);
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(m_vs.Get(), nullptr, 0);
    context->GSSetShader(nullptr, nullptr, 0);
    context->HSSetShader(nullptr, nullptr, 0);
    context->DSSetShader(nullptr, nullptr, 0);
    context->PSSetShader(m_psCapture.Get(), nullptr, 0);
    context->PSSetConstantBuffers(0, 1, m_cb.GetAddressOf());
    context->PSSetShaderResources(0, 1, &atlas);
    context->OMSetDepthStencilState(m_depthOff.Get(), 0);
    context->RSSetState(m_rs.Get());
    const FLOAT factor[4]{};
    context->OMSetBlendState(m_opaque.Get(), factor, 0xFFFFFFFFu);
    context->Draw(3, 0);

    Put(context, s); // unbinds the atlas texture (PS t0) before it becomes the depth target again
    context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
    if (viewportCount)
        context->RSSetViewports(viewportCount, viewports);
    for (auto* v : rtvs)
        if (v)
            v->Release();
    if (dsv)
        dsv->Release();
    return true;
}

bool Passes::Restore(ID3D11DeviceContext* context, unsigned cascade, const math::Reproj& reproj, const float rect[4],
    float slackTexels, float bias, float continuity)
{
    const Cache& c = m_cache[cascade & 3];
    if (!m_ready || !c.srv)
        return false;
    ShaderConstants k{};
    for (int i = 0; i < 16; ++i)
    {
        k.r[i] = static_cast<float>(reproj.r[i]);
        k.rinv[i] = static_cast<float>(reproj.rinv[i]);
    }
    std::memcpy(k.rect, rect, sizeof(k.rect));
    k.param[0] = static_cast<float>(c.size);
    k.param[1] = slackTexels;
    k.param[2] = bias;
    k.param[3] = continuity;
    if (!Upload(context, &k))
        return false;

    Saved s;
    Save(context, s);
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(m_vs.Get(), nullptr, 0);
    context->GSSetShader(nullptr, nullptr, 0);
    context->HSSetShader(nullptr, nullptr, 0);
    context->DSSetShader(nullptr, nullptr, 0);
    context->PSSetShader(m_psRestore.Get(), nullptr, 0);
    context->PSSetConstantBuffers(0, 1, m_cb.GetAddressOf());
    ID3D11ShaderResourceView* srv = c.srv.Get();
    context->PSSetShaderResources(0, 1, &srv);
    context->OMSetDepthStencilState(m_depthWrite.Get(), 0);
    context->RSSetState(m_rs.Get());
    const FLOAT factor[4]{};
    context->OMSetBlendState(m_noColor.Get(), factor, 0xFFFFFFFFu);
    context->Draw(3, 0);
    Put(context, s);
    return true;
}
}
