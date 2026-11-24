// D3D11 device, runtime HLSL compilation and resource helpers.
#include "harness.h"

#include <d3dcompiler.h>

#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>

namespace rch {

namespace {

std::string narrow(const wchar_t* w)
{
    std::string s;
    for (; *w; ++w)
        s.push_back(*w < 128 ? char(*w) : '?');
    return s;
}

bool readFile(const fs::path& path, std::string& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

// #include handler: "local" includes are resolved next to the including file first, then in the search dirs.
class Includer : public ID3DInclude {
public:
    Includer(fs::path rootDir, std::vector<fs::path> dirs) : m_root(std::move(rootDir)), m_dirs(std::move(dirs)) {}
    HRESULT __stdcall Open(D3D_INCLUDE_TYPE type, LPCSTR name, LPCVOID parent, LPCVOID* data, UINT* bytes) override
    {
        std::vector<fs::path> candidates;
        if (type == D3D_INCLUDE_LOCAL) {
            auto it = m_parents.find(parent);
            candidates.push_back((it != m_parents.end() ? it->second : m_root) / name);
        }
        for (const auto& d : m_dirs)
            candidates.push_back(d / name);
        for (const auto& c : candidates) {
            std::string text;
            if (!readFile(c, text))
                continue;
            auto* buffer = new char[text.size() + 1];
            std::memcpy(buffer, text.data(), text.size() + 1);
            m_parents[buffer] = c.parent_path();
            *data = buffer;
            *bytes = UINT(text.size());
            return S_OK;
        }
        return E_FAIL;
    }
    HRESULT __stdcall Close(LPCVOID data) override
    {
        m_parents.erase(data);
        delete[] static_cast<const char*>(data);
        return S_OK;
    }

private:
    fs::path m_root;
    std::vector<fs::path> m_dirs;
    std::map<LPCVOID, fs::path> m_parents;
};

} // namespace

bool Gpu::init(const Options& options)
{
    const D3D_FEATURE_LEVEL all[] = { D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0 };
    UINT first = 0;
    while (first < 3 && all[first] > options.maxFeatureLevel)
        ++first;
    const D3D_FEATURE_LEVEL* levels = all + first;
    const UINT levelCount = 4u - first;
    const UINT flags = D3D11_CREATE_DEVICE_SINGLETHREADED;

    if (!options.forceWarp) {
        // Prefer the hardware adapter with the most dedicated memory (the RTX 4060 Ti on the dev machine).
        ComPtr<IDXGIFactory1> factory;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
            ComPtr<IDXGIAdapter1> best;
            SIZE_T bestMemory = 0;
            ComPtr<IDXGIAdapter1> adapter;
            for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
                DXGI_ADAPTER_DESC1 desc{};
                adapter->GetDesc1(&desc);
                if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
                    continue;
                if (!best || desc.DedicatedVideoMemory > bestMemory) {
                    best = adapter;
                    bestMemory = desc.DedicatedVideoMemory;
                }
            }
            if (best && SUCCEEDED(D3D11CreateDevice(best.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels,
                            levelCount, D3D11_SDK_VERSION, &m_device, &m_level, &m_context))) {
                DXGI_ADAPTER_DESC1 desc{};
                best->GetDesc1(&desc);
                m_adapter = narrow(desc.Description);
                return true;
            }
        }
        std::cout << "note: no hardware D3D11 device; falling back to WARP\n";
    }
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels, levelCount, D3D11_SDK_VERSION,
            &m_device, &m_level, &m_context)))
        return false;
    m_adapter = "Microsoft WARP (software)";
    m_warp = true;
    return true;
}

ComPtr<ID3DBlob> Gpu::compile(const fs::path& file, const char* entry, const char* target,
    const std::vector<Define>& defines, const std::vector<fs::path>& includeDirs, std::string& error) const
{
    fs::path found;
    for (const auto& d : includeDirs) {
        if (fs::exists(d / file)) {
            found = d / file;
            break;
        }
    }
    if (found.empty() && fs::exists(file))
        found = file;
    std::string source;
    if (found.empty() || !readFile(found, source)) {
        error = "shader not found: " + file.string();
        return nullptr;
    }
    std::vector<D3D_SHADER_MACRO> macros;
    for (const auto& d : defines)
        macros.push_back({ d.name.c_str(), d.value.c_str() });
    macros.push_back({ nullptr, nullptr });
    Includer includer(found.parent_path(), includeDirs);
    ComPtr<ID3DBlob> code, errors;
    const std::string sourceName = found.string();
    const HRESULT hr = D3DCompile(source.data(), source.size(), sourceName.c_str(), macros.data(), &includer, entry,
        target, D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_WARNINGS_ARE_ERRORS, 0, &code, &errors);
    if (errors && errors->GetBufferSize())
        error.assign(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
    if (FAILED(hr))
        return nullptr;
    return code;
}

ComPtr<ID3D11ComputeShader> Gpu::compileCs(const fs::path& file, const char* entry, const std::vector<Define>& defines,
    const std::vector<fs::path>& includeDirs, std::string& error, ComPtr<ID3DBlob>* bytecode) const
{
    ComPtr<ID3DBlob> code = compile(file, entry, "cs_5_0", defines, includeDirs, error);
    if (!code)
        return nullptr;
    ComPtr<ID3D11ComputeShader> shader;
    if (FAILED(m_device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader))) {
        error += "\nCreateComputeShader failed";
        return nullptr;
    }
    if (bytecode)
        *bytecode = code;
    return shader;
}

std::string featureLevelName(D3D_FEATURE_LEVEL level)
{
    switch (level) {
    case D3D_FEATURE_LEVEL_12_1: return "12_1";
    case D3D_FEATURE_LEVEL_12_0: return "12_0";
    case D3D_FEATURE_LEVEL_11_1: return "11_1";
    case D3D_FEATURE_LEVEL_11_0: return "11_0";
    default: return hex(uint32_t(level));
    }
}

static ComPtr<ID3D11Buffer> makeBuffer(ID3D11Device* device, const D3D11_BUFFER_DESC& desc, const void* init)
{
    D3D11_SUBRESOURCE_DATA data{ init, 0, 0 };
    ComPtr<ID3D11Buffer> buffer;
    device->CreateBuffer(&desc, init ? &data : nullptr, &buffer);
    return buffer;
}

ComPtr<ID3D11Buffer> Gpu::rawBuffer(uint32_t bytes, const void* init, bool uav, UINT extraMisc) const
{
    D3D11_BUFFER_DESC d{};
    d.ByteWidth = (bytes + 3) & ~3u;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0);
    d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS | extraMisc;
    return makeBuffer(m_device.Get(), d, init);
}

ComPtr<ID3D11Buffer> Gpu::structuredBuffer(uint32_t stride, uint32_t count, const void* init, bool uav) const
{
    D3D11_BUFFER_DESC d{};
    d.ByteWidth = stride * count;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0);
    d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    d.StructureByteStride = stride;
    return makeBuffer(m_device.Get(), d, init);
}

ComPtr<ID3D11Buffer> Gpu::typedBuffer(DXGI_FORMAT, uint32_t elementBytes, uint32_t count, const void* init, bool uav) const
{
    D3D11_BUFFER_DESC d{};
    d.ByteWidth = elementBytes * count;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0);
    return makeBuffer(m_device.Get(), d, init);
}

ComPtr<ID3D11Buffer> Gpu::constantBuffer(uint32_t bytes, const void* init) const
{
    D3D11_BUFFER_DESC d{};
    d.ByteWidth = (bytes + 15) & ~15u;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    std::vector<uint8_t> padded(d.ByteWidth, 0);
    if (init)
        std::memcpy(padded.data(), init, bytes);
    return makeBuffer(m_device.Get(), d, padded.data());
}

void Gpu::updateConstants(ID3D11Buffer* buffer, const void* data, uint32_t bytes) const
{
    D3D11_BUFFER_DESC d{};
    buffer->GetDesc(&d);
    std::vector<uint8_t> padded(d.ByteWidth, 0);
    std::memcpy(padded.data(), data, std::min(bytes, d.ByteWidth));
    m_context->UpdateSubresource(buffer, 0, nullptr, padded.data(), 0, 0);
}

ComPtr<ID3D11UnorderedAccessView> Gpu::rawUav(ID3D11Buffer* buffer, uint32_t firstWord, uint32_t words) const
{
    D3D11_BUFFER_DESC b{};
    buffer->GetDesc(&b);
    D3D11_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_R32_TYPELESS;
    d.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    d.Buffer.FirstElement = firstWord;
    d.Buffer.NumElements = words ? words : b.ByteWidth / 4 - firstWord;
    d.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    ComPtr<ID3D11UnorderedAccessView> v;
    m_device->CreateUnorderedAccessView(buffer, &d, &v);
    return v;
}

ComPtr<ID3D11ShaderResourceView> Gpu::rawSrv(ID3D11Buffer* buffer) const
{
    D3D11_BUFFER_DESC b{};
    buffer->GetDesc(&b);
    D3D11_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_R32_TYPELESS;
    d.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
    d.BufferEx.NumElements = b.ByteWidth / 4;
    d.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    ComPtr<ID3D11ShaderResourceView> v;
    m_device->CreateShaderResourceView(buffer, &d, &v);
    return v;
}

ComPtr<ID3D11UnorderedAccessView> Gpu::structuredUav(ID3D11Buffer* buffer) const
{
    ComPtr<ID3D11UnorderedAccessView> v;
    m_device->CreateUnorderedAccessView(buffer, nullptr, &v);
    return v;
}

ComPtr<ID3D11ShaderResourceView> Gpu::structuredSrv(ID3D11Buffer* buffer) const
{
    ComPtr<ID3D11ShaderResourceView> v;
    m_device->CreateShaderResourceView(buffer, nullptr, &v);
    return v;
}

ComPtr<ID3D11UnorderedAccessView> Gpu::typedUav(ID3D11Buffer* buffer, DXGI_FORMAT format, uint32_t count) const
{
    D3D11_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = format;
    d.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    d.Buffer.NumElements = count;
    ComPtr<ID3D11UnorderedAccessView> v;
    m_device->CreateUnorderedAccessView(buffer, &d, &v);
    return v;
}

ComPtr<ID3D11ShaderResourceView> Gpu::typedSrv(ID3D11Buffer* buffer, DXGI_FORMAT format, uint32_t count) const
{
    D3D11_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = format;
    d.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    d.Buffer.NumElements = count;
    ComPtr<ID3D11ShaderResourceView> v;
    m_device->CreateShaderResourceView(buffer, &d, &v);
    return v;
}

Gpu::Texture Gpu::texture2d(DXGI_FORMAT format, uint32_t width, uint32_t height, uint32_t rowBytes, const void* init,
    bool uav) const
{
    Texture t;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = width;
    d.Height = height;
    d.MipLevels = d.ArraySize = 1;
    d.Format = format;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0);
    D3D11_SUBRESOURCE_DATA data{ init, rowBytes, 0 };
    if (FAILED(m_device->CreateTexture2D(&d, init ? &data : nullptr, &t.texture)))
        return t;
    m_device->CreateShaderResourceView(t.texture.Get(), nullptr, &t.srv);
    if (uav)
        m_device->CreateUnorderedAccessView(t.texture.Get(), nullptr, &t.uav);
    return t;
}

Gpu::Texture Gpu::depthTexture(uint32_t width, uint32_t height, const float* init) const
{
    Texture t;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = width;
    d.Height = height;
    d.MipLevels = d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R32_TYPELESS;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_DEPTH_STENCIL;
    // Depth-stencil resources cannot take UpdateSubresource; upload through a plain R32_TYPELESS copy source.
    if (FAILED(m_device->CreateTexture2D(&d, nullptr, &t.texture)))
        return t;
    D3D11_TEXTURE2D_DESC s = d;
    s.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{ init, width * 4, 0 };
    ComPtr<ID3D11Texture2D> source;
    if (FAILED(m_device->CreateTexture2D(&s, &data, &source))) {
        t.texture.Reset();
        return t;
    }
    m_context->CopyResource(t.texture.Get(), source.Get());
    D3D11_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = DXGI_FORMAT_R32_FLOAT;
    v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    v.Texture2D.MipLevels = 1;
    m_device->CreateShaderResourceView(t.texture.Get(), &v, &t.srv);
    return t;
}

Gpu::Texture Gpu::depthTexture24(uint32_t width, uint32_t height, const uint32_t* init) const
{
    Texture t;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = width;
    d.Height = height;
    d.MipLevels = d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R24G8_TYPELESS;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_DEPTH_STENCIL;
    if (FAILED(m_device->CreateTexture2D(&d, nullptr, &t.texture)))
        return t;
    D3D11_TEXTURE2D_DESC s = d;
    s.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{ init, width * 4, 0 };
    ComPtr<ID3D11Texture2D> source;
    if (FAILED(m_device->CreateTexture2D(&s, &data, &source))) {
        // Fallback: write through a depth-stencil view clear is not per-pixel; give up visibly.
        t.texture.Reset();
        return t;
    }
    m_context->CopyResource(t.texture.Get(), source.Get());
    D3D11_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    v.Texture2D.MipLevels = 1;
    m_device->CreateShaderResourceView(t.texture.Get(), &v, &t.srv);
    return t;
}

void Gpu::dispatchIndirect(ID3D11ComputeShader* shader, const std::vector<ID3D11Buffer*>& cbs,
    const std::vector<ID3D11ShaderResourceView*>& srvs, const std::vector<ID3D11UnorderedAccessView*>& uavs,
    ID3D11Buffer* args, uint32_t offset) const
{
    auto* c = m_context.Get();
    c->CSSetShader(shader, nullptr, 0);
    if (!cbs.empty())
        c->CSSetConstantBuffers(0, UINT(cbs.size()), cbs.data());
    if (!srvs.empty())
        c->CSSetShaderResources(0, UINT(srvs.size()), srvs.data());
    if (!uavs.empty())
        c->CSSetUnorderedAccessViews(0, UINT(uavs.size()), uavs.data(), nullptr);
    c->DispatchIndirect(args, offset);
    std::vector<ID3D11Buffer*> nullCb(cbs.size(), nullptr);
    std::vector<ID3D11ShaderResourceView*> nullSrv(srvs.size(), nullptr);
    std::vector<ID3D11UnorderedAccessView*> nullUav(uavs.size(), nullptr);
    if (!cbs.empty())
        c->CSSetConstantBuffers(0, UINT(cbs.size()), nullCb.data());
    if (!srvs.empty())
        c->CSSetShaderResources(0, UINT(srvs.size()), nullSrv.data());
    if (!uavs.empty())
        c->CSSetUnorderedAccessViews(0, UINT(uavs.size()), nullUav.data(), nullptr);
    c->CSSetShader(nullptr, nullptr, 0);
}

std::vector<uint8_t> Gpu::readBuffer(ID3D11Buffer* buffer) const
{
    D3D11_BUFFER_DESC d{};
    buffer->GetDesc(&d);
    D3D11_BUFFER_DESC s{};
    s.ByteWidth = d.ByteWidth;
    s.Usage = D3D11_USAGE_STAGING;
    s.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Buffer> staging;
    std::vector<uint8_t> out;
    if (FAILED(m_device->CreateBuffer(&s, nullptr, &staging)))
        return out;
    m_context->CopyResource(staging.Get(), buffer);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(m_context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
        return out;
    out.resize(d.ByteWidth);
    std::memcpy(out.data(), m.pData, d.ByteWidth);
    m_context->Unmap(staging.Get(), 0);
    return out;
}

std::vector<uint8_t> Gpu::readTexture(ID3D11Texture2D* texture, uint32_t pixelBytes) const
{
    D3D11_TEXTURE2D_DESC d{};
    texture->GetDesc(&d);
    D3D11_TEXTURE2D_DESC s = d;
    s.Usage = D3D11_USAGE_STAGING;
    s.BindFlags = 0;
    s.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    s.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    std::vector<uint8_t> out;
    if (FAILED(m_device->CreateTexture2D(&s, nullptr, &staging)))
        return out;
    m_context->CopyResource(staging.Get(), texture);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(m_context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
        return out;
    const uint32_t row = d.Width * pixelBytes;
    out.resize(size_t(row) * d.Height);
    for (uint32_t y = 0; y < d.Height; ++y)
        std::memcpy(out.data() + size_t(y) * row, static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, row);
    m_context->Unmap(staging.Get(), 0);
    return out;
}

void Gpu::dispatch(ID3D11ComputeShader* shader, const std::vector<ID3D11Buffer*>& cbs,
    const std::vector<ID3D11ShaderResourceView*>& srvs, const std::vector<ID3D11UnorderedAccessView*>& uavs, uint32_t x,
    uint32_t y, uint32_t z) const
{
    auto* c = m_context.Get();
    c->CSSetShader(shader, nullptr, 0);
    if (!cbs.empty())
        c->CSSetConstantBuffers(0, UINT(cbs.size()), cbs.data());
    if (!srvs.empty())
        c->CSSetShaderResources(0, UINT(srvs.size()), srvs.data());
    if (!uavs.empty())
        c->CSSetUnorderedAccessViews(0, UINT(uavs.size()), uavs.data(), nullptr);
    c->Dispatch(x, y, z);
    std::vector<ID3D11Buffer*> nullCb(cbs.size(), nullptr);
    std::vector<ID3D11ShaderResourceView*> nullSrv(srvs.size(), nullptr);
    std::vector<ID3D11UnorderedAccessView*> nullUav(uavs.size(), nullptr);
    if (!cbs.empty())
        c->CSSetConstantBuffers(0, UINT(cbs.size()), nullCb.data());
    if (!srvs.empty())
        c->CSSetShaderResources(0, UINT(srvs.size()), nullSrv.data());
    if (!uavs.empty())
        c->CSSetUnorderedAccessViews(0, UINT(uavs.size()), nullUav.data(), nullptr);
    c->CSSetShader(nullptr, nullptr, 0);
}

void Gpu::clearUav(ID3D11UnorderedAccessView* uav, uint32_t value) const
{
    const UINT v[4] = { value, value, value, value };
    m_context->ClearUnorderedAccessViewUint(uav, v);
}

void Gpu::finish() const
{
    D3D11_QUERY_DESC d{ D3D11_QUERY_EVENT, 0 };
    ComPtr<ID3D11Query> q;
    if (FAILED(m_device->CreateQuery(&d, &q)))
        return;
    m_context->End(q.Get());
    BOOL done = FALSE;
    while (m_context->GetData(q.Get(), &done, sizeof(done), 0) == S_FALSE) {
    }
}

} // namespace rch
