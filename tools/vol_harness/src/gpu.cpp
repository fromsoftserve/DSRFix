#include "gpu.h"
#include "common.h"

#include <dxgi1_2.h>

#include <cstring>
#include <fstream>
#include <sstream>

namespace vh
{
namespace
{
ComPtr<ID3D11Device> g_dev;
ComPtr<ID3D11DeviceContext> g_ctx;
D3D_FEATURE_LEVEL g_fl{};
std::string g_adapter;

class Includer : public ID3DInclude
{
public:
    explicit Includer(std::string dir) : m_dir(std::move(dir)) {}
    HRESULT __stdcall Open(D3D_INCLUDE_TYPE, LPCSTR name, LPCVOID, LPCVOID* data, UINT* bytes) override
    {
        std::string text;
        if (!ReadText(m_dir + "/" + name, text) && !ReadText(g_repo + "/shaders/vol/" + name, text))
            return E_FAIL;
        char* buf = new char[text.size() + 1];
        std::memcpy(buf, text.data(), text.size() + 1);
        *data = buf;
        *bytes = static_cast<UINT>(text.size());
        return S_OK;
    }
    HRESULT __stdcall Close(LPCVOID data) override
    {
        delete[] static_cast<const char*>(data);
        return S_OK;
    }

private:
    std::string m_dir;
};
}

bool InitDevice(bool warp, D3D_FEATURE_LEVEL maxLevel)
{
    ShutdownDevice();
    const D3D_FEATURE_LEVEL all[] = { D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0 };
    int first = 0;
    while (first < 3 && all[first] != maxLevel)
        ++first;
    HRESULT hr = D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        all + first, 4 - first, D3D11_SDK_VERSION, &g_dev, &g_fl, &g_ctx);
    if (FAILED(hr))
        return false;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> ad;
    if (SUCCEEDED(g_dev.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&ad)))
    {
        DXGI_ADAPTER_DESC d{};
        ad->GetDesc(&d);
        char n[256]{};
        WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, n, 255, nullptr, nullptr);
        g_adapter = n;
    }
    return true;
}

void ShutdownDevice()
{
    if (g_ctx)
    {
        g_ctx->ClearState();
        g_ctx->Flush();
    }
    g_ctx.Reset();
    g_dev.Reset();
}

ID3D11Device* Dev() { return g_dev.Get(); }
ID3D11DeviceContext* Ctx() { return g_ctx.Get(); }
D3D_FEATURE_LEVEL FeatureLevel() { return g_fl; }
std::string AdapterName() { return g_adapter; }

bool ReadText(const std::string& path, std::string& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return false;
    std::stringstream s;
    s << f.rdbuf();
    out = s.str();
    return true;
}

bool FileExists(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    return static_cast<bool>(f);
}

std::string Gate0Source()
{
    std::string text;
    if (!ReadText(g_repo + "/src/vol_probe.cpp", text))
        return {};
    const std::string open = "const char kGate0[] = R\"(";
    const size_t a = text.find(open);
    if (a == std::string::npos)
        return {};
    const size_t b = text.find(")\";", a + open.size());
    if (b == std::string::npos)
        return {};
    return text.substr(a + open.size(), b - a - open.size());
}

ComPtr<ID3DBlob> Compile(const std::string& src, const std::string& name, const char* entry, const char* target,
    const std::vector<std::pair<std::string, std::string>>& defines, const std::string& includeDir, std::string* errors,
    UINT extraFlags)
{
    std::vector<D3D_SHADER_MACRO> m;
    for (const auto& d : defines)
        m.push_back({ d.first.c_str(), d.second.c_str() });
    m.push_back({ nullptr, nullptr });
    Includer inc(includeDir.empty() ? g_repo + "/shaders/vol" : includeDir);
    ComPtr<ID3DBlob> code, err;
    const HRESULT hr = D3DCompile(src.data(), src.size(), name.c_str(), m.data(), &inc, entry, target,
        D3DCOMPILE_OPTIMIZATION_LEVEL3 | extraFlags, 0, &code, &err);
    if (FAILED(hr))
    {
        const std::string e = err ? static_cast<const char*>(err->GetBufferPointer()) : "unknown error";
        if (errors)
            *errors = e;
        else
            std::printf("    compile %s:%s failed: %s\n", name.c_str(), entry, e.c_str());
        return nullptr;
    }
    return code;
}

Tex2D MakeTex2D(UINT w, UINT h, DXGI_FORMAT texFmt, DXGI_FORMAT srvFmt, DXGI_FORMAT rtvFmt, const void* data, UINT pitch,
    bool uav)
{
    Tex2D t;
    t.w = w;
    t.h = h;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = texFmt;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = (srvFmt != DXGI_FORMAT_UNKNOWN ? D3D11_BIND_SHADER_RESOURCE : 0) |
        (rtvFmt != DXGI_FORMAT_UNKNOWN ? D3D11_BIND_RENDER_TARGET : 0) | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0);
    D3D11_SUBRESOURCE_DATA s{ data, pitch, 0 };
    if (FAILED(g_dev->CreateTexture2D(&d, data ? &s : nullptr, &t.tex)))
        return t;
    if (srvFmt != DXGI_FORMAT_UNKNOWN)
    {
        D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = srvFmt;
        sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sv.Texture2D.MipLevels = 1;
        g_dev->CreateShaderResourceView(t.tex.Get(), &sv, &t.srv);
    }
    if (rtvFmt != DXGI_FORMAT_UNKNOWN)
    {
        D3D11_RENDER_TARGET_VIEW_DESC rv{};
        rv.Format = rtvFmt;
        rv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        g_dev->CreateRenderTargetView(t.tex.Get(), &rv, &t.rtv);
    }
    if (uav)
        g_dev->CreateUnorderedAccessView(t.tex.Get(), nullptr, &t.uav);
    return t;
}

namespace
{
std::vector<float> Readback(ID3D11Texture2D* tex, UINT floatsPerTexel)
{
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> st;
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &st)))
        return {};
    g_ctx->CopyResource(st.Get(), tex);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(g_ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m)))
        return {};
    std::vector<float> out(static_cast<size_t>(d.Width) * d.Height * floatsPerTexel);
    for (UINT y = 0; y < d.Height; ++y)
        std::memcpy(out.data() + static_cast<size_t>(y) * d.Width * floatsPerTexel,
            static_cast<const char*>(m.pData) + static_cast<size_t>(y) * m.RowPitch, d.Width * floatsPerTexel * 4);
    g_ctx->Unmap(st.Get(), 0);
    return out;
}
}

std::vector<float> ReadbackFloat4(ID3D11Texture2D* tex) { return Readback(tex, 4); }
std::vector<float> ReadbackFloat1(ID3D11Texture2D* tex) { return Readback(tex, 1); }
std::vector<uint32_t> ReadbackU32(ID3D11Texture2D* tex)
{
    const std::vector<float> f = Readback(tex, 1);
    std::vector<uint32_t> u(f.size());
    std::memcpy(u.data(), f.data(), f.size() * 4);
    return u;
}

ComPtr<ID3D11Buffer> MakeCB(UINT bytes)
{
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = (bytes + 15) & ~15u;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ComPtr<ID3D11Buffer> b;
    g_dev->CreateBuffer(&bd, nullptr, &b);
    return b;
}

void UpdateCB(ID3D11Buffer* cb, const void* data, UINT bytes)
{
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(g_ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
    {
        std::memcpy(m.pData, data, bytes);
        g_ctx->Unmap(cb, 0);
    }
}

ComPtr<ID3D11SamplerState> GameShadowSampler()
{
    static_assert(D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT == 0x94, "s7 filter");
    static_assert(D3D11_COMPARISON_GREATER == 5, "s7 cmp");
    static_assert(D3D11_TEXTURE_ADDRESS_BORDER == 4, "s7 address");
    D3D11_SAMPLER_DESC s{};
    s.Filter = static_cast<D3D11_FILTER>(0x94);
    s.AddressU = s.AddressV = s.AddressW = static_cast<D3D11_TEXTURE_ADDRESS_MODE>(4);
    s.ComparisonFunc = static_cast<D3D11_COMPARISON_FUNC>(5);
    s.MinLOD = 0;
    s.MaxLOD = 0;
    s.MaxAnisotropy = 1;
    ComPtr<ID3D11SamplerState> st;
    g_dev->CreateSamplerState(&s, &st);
    return st;
}

void DrawFullscreen(ID3D11VertexShader* vs, ID3D11PixelShader* ps, ID3D11RenderTargetView* rtv, UINT w, UINT h,
    ID3D11BlendState* blend)
{
    g_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    const float f[4] = { 1, 1, 1, 1 };
    g_ctx->OMSetBlendState(blend, f, 0xffffffff);
    g_ctx->OMSetDepthStencilState(nullptr, 0);
    D3D11_VIEWPORT vp{ 0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1 };
    g_ctx->RSSetViewports(1, &vp);
    g_ctx->RSSetState(nullptr);
    g_ctx->IASetInputLayout(nullptr);
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_ctx->VSSetShader(vs, nullptr, 0);
    g_ctx->PSSetShader(ps, nullptr, 0);
    g_ctx->Draw(3, 0);
    ID3D11RenderTargetView* none = nullptr;
    g_ctx->OMSetRenderTargets(1, &none, nullptr);
}

double TimeGpu(int reps, const std::function<void()>& work)
{
    D3D11_QUERY_DESC qd{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
    ComPtr<ID3D11Query> disjoint, t0, t1;
    g_dev->CreateQuery(&qd, &disjoint);
    qd.Query = D3D11_QUERY_TIMESTAMP;
    g_dev->CreateQuery(&qd, &t0);
    g_dev->CreateQuery(&qd, &t1);
    work(); // warm-up
    g_ctx->Flush();
    g_ctx->Begin(disjoint.Get());
    g_ctx->End(t0.Get());
    for (int i = 0; i < reps; ++i)
        work();
    g_ctx->End(t1.Get());
    g_ctx->End(disjoint.Get());
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
    while (g_ctx->GetData(disjoint.Get(), &dj, sizeof(dj), 0) == S_FALSE)
    {
    }
    UINT64 a = 0, b = 0;
    while (g_ctx->GetData(t0.Get(), &a, sizeof(a), 0) == S_FALSE)
    {
    }
    while (g_ctx->GetData(t1.Get(), &b, sizeof(b), 0) == S_FALSE)
    {
    }
    if (dj.Disjoint || dj.Frequency == 0)
        return -1.0;
    return double(b - a) / double(dj.Frequency) * 1000.0 / reps;
}
}
