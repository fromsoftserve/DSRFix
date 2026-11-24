#include "d3d11_state.h"

namespace
{
template<typename T>
void CaptureShader(ID3D11DeviceContext* context, T** shader, UINT& instanceCount,
    ID3D11ClassInstance** instances, ID3D11Buffer** constants,
    ID3D11ShaderResourceView** resources, ID3D11SamplerState** samplers);

template<>
void CaptureShader<ID3D11VertexShader>(ID3D11DeviceContext* context, ID3D11VertexShader** shader,
    UINT& instanceCount, ID3D11ClassInstance** instances, ID3D11Buffer** constants,
    ID3D11ShaderResourceView** resources, ID3D11SamplerState** samplers)
{
    context->VSGetShader(shader, instances, &instanceCount);
    context->VSGetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, constants);
    context->VSGetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, resources);
    context->VSGetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers);
}

template<>
void CaptureShader<ID3D11PixelShader>(ID3D11DeviceContext* context, ID3D11PixelShader** shader,
    UINT& instanceCount, ID3D11ClassInstance** instances, ID3D11Buffer** constants,
    ID3D11ShaderResourceView** resources, ID3D11SamplerState** samplers)
{
    context->PSGetShader(shader, instances, &instanceCount);
    context->PSGetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, constants);
    context->PSGetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, resources);
    context->PSGetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers);
}

template<>
void CaptureShader<ID3D11GeometryShader>(ID3D11DeviceContext* context, ID3D11GeometryShader** shader,
    UINT& instanceCount, ID3D11ClassInstance** instances, ID3D11Buffer** constants,
    ID3D11ShaderResourceView** resources, ID3D11SamplerState** samplers)
{
    context->GSGetShader(shader, instances, &instanceCount);
    context->GSGetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, constants);
    context->GSGetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, resources);
    context->GSGetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers);
}

template<>
void CaptureShader<ID3D11HullShader>(ID3D11DeviceContext* context, ID3D11HullShader** shader,
    UINT& instanceCount, ID3D11ClassInstance** instances, ID3D11Buffer** constants,
    ID3D11ShaderResourceView** resources, ID3D11SamplerState** samplers)
{
    context->HSGetShader(shader, instances, &instanceCount);
    context->HSGetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, constants);
    context->HSGetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, resources);
    context->HSGetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers);
}

template<>
void CaptureShader<ID3D11DomainShader>(ID3D11DeviceContext* context, ID3D11DomainShader** shader,
    UINT& instanceCount, ID3D11ClassInstance** instances, ID3D11Buffer** constants,
    ID3D11ShaderResourceView** resources, ID3D11SamplerState** samplers)
{
    context->DSGetShader(shader, instances, &instanceCount);
    context->DSGetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, constants);
    context->DSGetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, resources);
    context->DSGetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers);
}

template<>
void CaptureShader<ID3D11ComputeShader>(ID3D11DeviceContext* context, ID3D11ComputeShader** shader,
    UINT& instanceCount, ID3D11ClassInstance** instances, ID3D11Buffer** constants,
    ID3D11ShaderResourceView** resources, ID3D11SamplerState** samplers)
{
    context->CSGetShader(shader, instances, &instanceCount);
    context->CSGetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, constants);
    context->CSGetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, resources);
    context->CSGetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers);
}

template<typename T>
void RestoreShader(ID3D11DeviceContext* context, T* shader, UINT instanceCount,
    ID3D11ClassInstance** instances, ID3D11Buffer** constants,
    ID3D11ShaderResourceView** resources, ID3D11SamplerState** samplers);

template<>
void RestoreShader<ID3D11VertexShader>(ID3D11DeviceContext* context, ID3D11VertexShader* shader,
    UINT instanceCount, ID3D11ClassInstance** instances, ID3D11Buffer** constants,
    ID3D11ShaderResourceView** resources, ID3D11SamplerState** samplers)
{
    context->VSSetShader(shader, instances, instanceCount);
    context->VSSetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, constants);
    context->VSSetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, resources);
    context->VSSetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers);
}

template<>
void RestoreShader<ID3D11PixelShader>(ID3D11DeviceContext* context, ID3D11PixelShader* shader,
    UINT instanceCount, ID3D11ClassInstance** instances, ID3D11Buffer** constants,
    ID3D11ShaderResourceView** resources, ID3D11SamplerState** samplers)
{
    context->PSSetShader(shader, instances, instanceCount);
    context->PSSetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, constants);
    context->PSSetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, resources);
    context->PSSetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers);
}

template<>
void RestoreShader<ID3D11GeometryShader>(ID3D11DeviceContext* context, ID3D11GeometryShader* shader,
    UINT instanceCount, ID3D11ClassInstance** instances, ID3D11Buffer** constants,
    ID3D11ShaderResourceView** resources, ID3D11SamplerState** samplers)
{
    context->GSSetShader(shader, instances, instanceCount);
    context->GSSetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, constants);
    context->GSSetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, resources);
    context->GSSetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers);
}

template<>
void RestoreShader<ID3D11HullShader>(ID3D11DeviceContext* context, ID3D11HullShader* shader,
    UINT instanceCount, ID3D11ClassInstance** instances, ID3D11Buffer** constants,
    ID3D11ShaderResourceView** resources, ID3D11SamplerState** samplers)
{
    context->HSSetShader(shader, instances, instanceCount);
    context->HSSetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, constants);
    context->HSSetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, resources);
    context->HSSetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers);
}

template<>
void RestoreShader<ID3D11DomainShader>(ID3D11DeviceContext* context, ID3D11DomainShader* shader,
    UINT instanceCount, ID3D11ClassInstance** instances, ID3D11Buffer** constants,
    ID3D11ShaderResourceView** resources, ID3D11SamplerState** samplers)
{
    context->DSSetShader(shader, instances, instanceCount);
    context->DSSetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, constants);
    context->DSSetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, resources);
    context->DSSetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers);
}

template<>
void RestoreShader<ID3D11ComputeShader>(ID3D11DeviceContext* context, ID3D11ComputeShader* shader,
    UINT instanceCount, ID3D11ClassInstance** instances, ID3D11Buffer** constants,
    ID3D11ShaderResourceView** resources, ID3D11SamplerState** samplers)
{
    context->CSSetShader(shader, instances, instanceCount);
    context->CSSetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, constants);
    context->CSSetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, resources);
    context->CSSetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers);
}

template<typename T>
ID3D11ClassInstance** RawInstances(Microsoft::WRL::ComPtr<ID3D11ClassInstance> (&instances)[256])
{
    return reinterpret_cast<ID3D11ClassInstance**>(instances);
}

template<typename T, size_t N>
T** Raw(Microsoft::WRL::ComPtr<T> (&values)[N])
{
    return reinterpret_cast<T**>(values);
}
}

template<typename T>
void D3D11State::ShaderState<T>::Capture(ID3D11DeviceContext* context)
{
    instanceCount = 256;
    CaptureShader<T>(context, shader.ReleaseAndGetAddressOf(), instanceCount, RawInstances<T>(instances),
        Raw(constants), Raw(resources), Raw(samplers));
}

template<typename T>
void D3D11State::ShaderState<T>::Restore(ID3D11DeviceContext* context)
{
    RestoreShader<T>(context, shader.Get(), instanceCount, RawInstances<T>(instances),
        Raw(constants), Raw(resources), Raw(samplers));
}

void D3D11State::Capture(ID3D11DeviceContext* context)
{
    context->IAGetInputLayout(inputLayout.ReleaseAndGetAddressOf());
    context->IAGetPrimitiveTopology(&topology);
    context->IAGetVertexBuffers(0, D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT,
        Raw(vertexBuffers), vertexStrides, vertexOffsets);
    context->IAGetIndexBuffer(indexBuffer.ReleaseAndGetAddressOf(), &indexFormat, &indexOffset);

    vs.Capture(context);
    ps.Capture(context);
    gs.Capture(context);
    hs.Capture(context);
    ds.Capture(context);
    cs.Capture(context);

    context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,
        Raw(renderTargets), depthStencil.ReleaseAndGetAddressOf());
    context->OMGetBlendState(blend.ReleaseAndGetAddressOf(), blendFactor, &sampleMask);
    context->OMGetDepthStencilState(depthState.ReleaseAndGetAddressOf(), &stencilRef);

    viewportCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    context->RSGetViewports(&viewportCount, viewports);
    scissorCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    context->RSGetScissorRects(&scissorCount, scissors);
    context->RSGetState(rasterizer.ReleaseAndGetAddressOf());

    context->SOGetTargets(D3D11_SO_BUFFER_SLOT_COUNT, Raw(soTargets));
    context->CSGetUnorderedAccessViews(0, D3D11_1_UAV_SLOT_COUNT, Raw(computeUavs));
    context->GetPredication(predicate.ReleaseAndGetAddressOf(), &predicateValue);
}

void D3D11State::Restore(ID3D11DeviceContext* context)
{
    context->IASetInputLayout(inputLayout.Get());
    context->IASetPrimitiveTopology(topology);
    context->IASetVertexBuffers(0, D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT,
        Raw(vertexBuffers), vertexStrides, vertexOffsets);
    context->IASetIndexBuffer(indexBuffer.Get(), indexFormat, indexOffset);

    vs.Restore(context);
    ps.Restore(context);
    gs.Restore(context);
    hs.Restore(context);
    ds.Restore(context);
    cs.Restore(context);

    context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,
        Raw(renderTargets), depthStencil.Get());
    context->OMSetBlendState(blend.Get(), blendFactor, sampleMask);
    context->OMSetDepthStencilState(depthState.Get(), stencilRef);

    context->RSSetViewports(viewportCount, viewports);
    context->RSSetScissorRects(scissorCount, scissors);
    context->RSSetState(rasterizer.Get());

    context->SOSetTargets(D3D11_SO_BUFFER_SLOT_COUNT, Raw(soTargets), nullptr);
    context->CSSetUnorderedAccessViews(0, D3D11_1_UAV_SLOT_COUNT, Raw(computeUavs), nullptr);
    context->SetPredication(predicate.Get(), predicateValue);
}
