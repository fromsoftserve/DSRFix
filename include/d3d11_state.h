#pragma once

#include <d3d11.h>
#include <wrl/client.h>

class D3D11State
{
public:
    void Capture(ID3D11DeviceContext* context);
    void Restore(ID3D11DeviceContext* context);

private:
    using ShaderInterfaces = Microsoft::WRL::ComPtr<ID3D11ClassInstance>[256];

    template<typename T>
    struct ShaderState
    {
        Microsoft::WRL::ComPtr<T> shader;
        ShaderInterfaces instances;
        UINT instanceCount = 0;
        Microsoft::WRL::ComPtr<ID3D11Buffer> constants[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT];
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> resources[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT];
        Microsoft::WRL::ComPtr<ID3D11SamplerState> samplers[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT];

        void Capture(ID3D11DeviceContext* context);
        void Restore(ID3D11DeviceContext* context);
    };

    Microsoft::WRL::ComPtr<ID3D11InputLayout> inputLayout;
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    Microsoft::WRL::ComPtr<ID3D11Buffer> vertexBuffers[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT];
    UINT vertexStrides[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT]{};
    UINT vertexOffsets[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT]{};
    Microsoft::WRL::ComPtr<ID3D11Buffer> indexBuffer;
    DXGI_FORMAT indexFormat = DXGI_FORMAT_UNKNOWN;
    UINT indexOffset = 0;

    ShaderState<ID3D11VertexShader> vs;
    ShaderState<ID3D11PixelShader> ps;
    ShaderState<ID3D11GeometryShader> gs;
    ShaderState<ID3D11HullShader> hs;
    ShaderState<ID3D11DomainShader> ds;
    ShaderState<ID3D11ComputeShader> cs;

    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> renderTargets[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depthStencil;
    Microsoft::WRL::ComPtr<ID3D11BlendState> blend;
    FLOAT blendFactor[4]{};
    UINT sampleMask = 0;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depthState;
    UINT stencilRef = 0;

    Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer;
    D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    D3D11_RECT scissors[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    UINT viewportCount = 0;
    UINT scissorCount = 0;

    Microsoft::WRL::ComPtr<ID3D11Buffer> soTargets[D3D11_SO_BUFFER_SLOT_COUNT];
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> computeUavs[D3D11_1_UAV_SLOT_COUNT];
    Microsoft::WRL::ComPtr<ID3D11Predicate> predicate;
    BOOL predicateValue = FALSE;
};
