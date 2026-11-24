// Smoke test of the TAA host path in the built DLL without the game (branch taa, 2026-11-23, lead lane).
//
// A stand-in "game" that renders the way DSR does around its TAA: on a deferred context, a scene pass whose VS
// $Globals starts with a camera-relative view-projection (rows, row 3 = w; what the DLL's jitter matcher patches),
// then the game's own FRPG_Fil_ResolveTAA bytecode (analysis/shaders/*.fpo|vpo, so the DLL matches its hash) with
// t0 colour R11G11B10, t1 history (= last frame's RTV0), t2 depth R24G8, t3 motion R16G16F ("reproject" marker),
// t4 = last frame's RTV1, a 1408-byte cb0 laid out like the game's, RTV0 R11G11B10 + RTV1 R16G16F (ping-pong like
// the game), then a post pass reading RTV0. The list is finished, executed on the immediate context, Present.
//
// Phases (dsr_taa.ini rewritten live; the DLL re-reads it every 30 presents):
//   A  Mode=0                 vanilla: no jitter patches, output = the game program's own output
//   B  Mode=1 JitterScale=0   new resolve without jitter: o1 (RTV1) must equal phase A bit for bit (contract 1.2)
//   C  Mode=1 JitterScale=1   jitter patches arrive (log), output finite, differs from A
//   D  [CAS] Sharpness=0.6    read by cas.cpp from the same file; the TAA draw is untouched (CAS runs after the
//                             game's ColAdj tonemap, which this stand-in does not draw; tools/cas_test covers it)
//   E  Mode=0                 back to vanilla: settled and unjittered again
// Checks that need a shader a lane has not delivered are reported as SKIP from the DLL log.
//
// Setup (a scratch folder, never the game root):
//   copy bin/Release/{dsr_dlaa.dll,d3d11.dll,dxgi.dll} next to taa_hosttest.exe; WITHOUT the sl.*.dll files this
//   is also the "no Streamline" test (the DLL must still hook and run the TAA path).
//   taa_hosttest.exe <analysis/shaders folder>
// Exit code 0 = all checks passed.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <DirectXMath.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;
using namespace DirectX;

namespace
{
constexpr UINT kW = 640, kH = 360;
int g_checks = 0, g_failed = 0;
void Check(bool ok, const std::string& what)
{
    ++g_checks;
    if (!ok)
        ++g_failed;
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
}
void Skip(const std::string& what) { std::printf("SKIP %s\n", what.c_str()); }

void WriteIni(const fs::path& p, const std::string& text)
{
    std::ofstream(p, std::ios::binary) << text;
}
std::vector<char> ReadFile(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::vector<char>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
std::string ReadText(const fs::path& p)
{
    auto v = ReadFile(p);
    return std::string(v.begin(), v.end());
}

const char kSceneVs[] = R"(
cbuffer Globals : register(b0) { float4 gVC_WorldViewClipMtx[4]; float4 gVC_CameraPos; float4 pad[11]; };
struct Out { float4 pos : SV_Position; float3 col : COLOR0; };
Out main(uint id : SV_VertexID)
{
    // 24 thin slanted triangles across the view at 3..12 m (camera-relative world, +z forward), plus a back wall.
    uint tri = id / 3, v = id % 3;
    float3 p;
    if (tri == 24) { float2 c = float2(v == 1 ? 3 : -1, v == 2 ? 3 : -1); p = float3(c * 40.0, 30.0); }
    else
    {
        float x = -6.0 + tri * 0.5, z = 3.0 + (tri % 6) * 1.8;
        p = v == 0 ? float3(x, -4, z) : v == 1 ? float3(x + 0.13, -4, z) : float3(x + 2.5, 4, z);
    }
    Out o;
    o.pos = float4(dot(gVC_WorldViewClipMtx[0], float4(p, 1)), dot(gVC_WorldViewClipMtx[1], float4(p, 1)),
                   dot(gVC_WorldViewClipMtx[2], float4(p, 1)), dot(gVC_WorldViewClipMtx[3], float4(p, 1)));
    o.col = tri == 24 ? float3(0.05, 0.07, 0.1) : float3(4.0 * frac(tri * 0.37), 1.5, 0.3 + (tri & 1) * 6.0);
    return o;
}
)";
const char kScenePs[] = R"(float4 main(float4 p : SV_Position, float3 c : COLOR0) : SV_Target { return float4(c, 1); })";
const char kPostVs[] = R"(float4 main(uint id : SV_VertexID) : SV_Position
{ float2 uv = float2((id << 1) & 2, id & 2); return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); })";
const char kPostPs[] = R"(Texture2D t0 : register(t0);
float4 main(float4 p : SV_Position) : SV_Target { float3 c = t0.Load(int3(p.xy, 0)).rgb; return float4(c / (1 + c), 1); })";

ComPtr<ID3DBlob> Compile(const char* src, const char* profile)
{
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(src, std::strlen(src), nullptr, nullptr, nullptr, "main", profile, 0, 0, &code, &errors)))
    {
        std::printf("compile failed: %s\n", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
        return nullptr;
    }
    return code;
}

struct Rt
{
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
};
bool MakeRt(ID3D11Device* d, DXGI_FORMAT f, Rt& r)
{
    D3D11_TEXTURE2D_DESC td{};
    td.Width = kW;
    td.Height = kH;
    td.MipLevels = td.ArraySize = 1;
    td.Format = f;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    return SUCCEEDED(d->CreateTexture2D(&td, nullptr, &r.tex)) && SUCCEEDED(d->CreateRenderTargetView(r.tex.Get(), nullptr, &r.rtv)) &&
        SUCCEEDED(d->CreateShaderResourceView(r.tex.Get(), nullptr, &r.srv));
}

struct Game
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> imm, def;
    ComPtr<IDXGISwapChain> swap;
    ComPtr<ID3D11RenderTargetView> back;
    ComPtr<ID3D11VertexShader> sceneVs, postVs, taaVs;
    ComPtr<ID3D11PixelShader> scenePs, postPs, taaPs;
    ComPtr<ID3D11Buffer> sceneCb, taaCb;
    Rt color, motion, taaOut[2], o1[2];
    ComPtr<ID3D11Texture2D> depth;
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11ShaderResourceView> depthSrv;
    ComPtr<ID3D11SamplerState> samp;
    ComPtr<ID3D11DepthStencilState> depthLess, depthOff;
    ComPtr<ID3D11RasterizerState> noCull;
    XMFLOAT4X4 viewClip{};   // column-vector rows (clip = M * p), camera-relative
    XMFLOAT4X4 clipToWorld{};
    float nearZ = 0.05f, farZ = 3100.0f;
    int frame = 0;
};

bool Init(Game& g, HWND window, const fs::path& shaders)
{
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Width = kW;
    sd.BufferDesc.Height = kH;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = window;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    const D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0;
    D3D_FEATURE_LEVEL got{};
    if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &want, 1, D3D11_SDK_VERSION,
            &sd, &g.swap, &g.device, &got, &g.imm)))
        return false;
    ID3D11Device* d = g.device.Get();
    if (FAILED(d->CreateDeferredContext(0, &g.def)))
        return false;
    ComPtr<ID3D11Texture2D> backTex;
    g.swap->GetBuffer(0, IID_PPV_ARGS(&backTex));
    d->CreateRenderTargetView(backTex.Get(), nullptr, &g.back);

    auto sceneVs = Compile(kSceneVs, "vs_5_0"), scenePs = Compile(kScenePs, "ps_5_0"), postVs = Compile(kPostVs, "vs_5_0"),
         postPs = Compile(kPostPs, "ps_5_0");
    if (!sceneVs || !scenePs || !postVs || !postPs)
        return false;
    d->CreateVertexShader(sceneVs->GetBufferPointer(), sceneVs->GetBufferSize(), nullptr, &g.sceneVs);
    d->CreatePixelShader(scenePs->GetBufferPointer(), scenePs->GetBufferSize(), nullptr, &g.scenePs);
    d->CreateVertexShader(postVs->GetBufferPointer(), postVs->GetBufferSize(), nullptr, &g.postVs);
    d->CreatePixelShader(postPs->GetBufferPointer(), postPs->GetBufferSize(), nullptr, &g.postPs);
    const auto taaPs = ReadFile(shaders / "FRPG_Fil_ResolveTAA.fpo"), taaVs = ReadFile(shaders / "FRPG_Fil_ResolveTAA.vpo");
    if (taaPs.empty() || taaVs.empty() || FAILED(d->CreatePixelShader(taaPs.data(), taaPs.size(), nullptr, &g.taaPs)) ||
        FAILED(d->CreateVertexShader(taaVs.data(), taaVs.size(), nullptr, &g.taaVs)))
    {
        std::printf("could not load the game's ResolveTAA program from %s\n", shaders.string().c_str());
        return false;
    }

    D3D11_BUFFER_DESC bd{};
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    bd.ByteWidth = 256;
    d->CreateBuffer(&bd, nullptr, &g.sceneCb);
    bd.ByteWidth = 1408;
    d->CreateBuffer(&bd, nullptr, &g.taaCb);

    bool ok = MakeRt(d, DXGI_FORMAT_R11G11B10_FLOAT, g.color) && MakeRt(d, DXGI_FORMAT_R16G16_FLOAT, g.motion);
    for (int i = 0; i < 2; ++i)
        ok = ok && MakeRt(d, DXGI_FORMAT_R11G11B10_FLOAT, g.taaOut[i]) && MakeRt(d, DXGI_FORMAT_R16G16_FLOAT, g.o1[i]);
    D3D11_TEXTURE2D_DESC td{};
    td.Width = kW;
    td.Height = kH;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R24G8_TYPELESS;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    D3D11_DEPTH_STENCIL_VIEW_DESC dd{};
    dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
    vd.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    vd.Texture2D.MipLevels = 1;
    ok = ok && SUCCEEDED(d->CreateTexture2D(&td, nullptr, &g.depth)) &&
        SUCCEEDED(d->CreateDepthStencilView(g.depth.Get(), &dd, &g.dsv)) &&
        SUCCEEDED(d->CreateShaderResourceView(g.depth.Get(), &vd, &g.depthSrv));
    D3D11_SAMPLER_DESC smp{};
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp.MaxLOD = D3D11_FLOAT32_MAX;
    d->CreateSamplerState(&smp, &g.samp);
    D3D11_DEPTH_STENCIL_DESC ds{};
    ds.DepthEnable = TRUE;
    ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    ds.DepthFunc = D3D11_COMPARISON_LESS;
    d->CreateDepthStencilState(&ds, &g.depthLess);
    ds.DepthEnable = FALSE;
    d->CreateDepthStencilState(&ds, &g.depthOff);
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE; // the scene triangles are counter-clockwise
    rd.DepthClipEnable = TRUE;
    d->CreateRasterizerState(&rd, &g.noCull);

    // Camera: +z forward, camera-relative, standard Z. m00 / m11 = H / W (what the matcher checks).
    const float m11 = 2.53865f, m00 = m11 * float(kH) / float(kW);
    const float m22 = g.farZ / (g.farZ - g.nearZ), m23 = -g.nearZ * m22;
    const XMMATRIX vc = XMMatrixSet(m00, 0, 0, 0, 0, m11, 0, 0, 0, 0, m22, m23, 0, 0, 1, 0);
    XMStoreFloat4x4(&g.viewClip, vc);
    XMVECTOR det;
    XMStoreFloat4x4(&g.clipToWorld, XMMatrixInverse(&det, vc));
    return ok;
}

void MapWrite(ID3D11DeviceContext* c, ID3D11Buffer* b, const void* data, size_t size)
{
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(c->Map(b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
    {
        std::memcpy(m.pData, data, size);
        c->Unmap(b, 0);
    }
}

void RenderFrame(Game& g)
{
    ID3D11DeviceContext* c = g.def.Get();
    const D3D11_VIEWPORT vp{ 0, 0, float(kW), float(kH), 0, 1 };
    c->RSSetViewports(1, &vp);
    c->RSSetState(g.noCull.Get());
    // Scene pass.
    float scene[64]{};
    std::memcpy(scene, &g.viewClip, 64); // rows: [0..15]; camera-relative eye at [16..18] = 0
    MapWrite(c, g.sceneCb.Get(), scene, sizeof(scene));
    const float clear[4] = { 0, 0, 0, 0 };
    const float noMotion[4] = { 2.0f, 0, 0, 0 }; // t3.x >= 1: "reproject from depth"
    c->ClearRenderTargetView(g.color.rtv.Get(), clear);
    c->ClearRenderTargetView(g.motion.rtv.Get(), noMotion);
    c->ClearDepthStencilView(g.dsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    ID3D11RenderTargetView* rt = g.color.rtv.Get();
    c->OMSetRenderTargets(1, &rt, g.dsv.Get());
    c->OMSetDepthStencilState(g.depthLess.Get(), 0);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->IASetInputLayout(nullptr);
    c->VSSetShader(g.sceneVs.Get(), nullptr, 0);
    ID3D11Buffer* cb = g.sceneCb.Get();
    c->VSSetConstantBuffers(0, 1, &cb);
    c->PSSetShader(g.scenePs.Get(), nullptr, 0);
    c->Draw(25 * 3, 0);

    // TAA draw, laid out like the game's.
    const int cur = g.frame & 1, prev = cur ^ 1;
    float k[352]{};
    k[32] = g.nearZ; k[33] = g.farZ; k[34] = -(g.farZ - g.nearZ); k[35] = g.nearZ * g.farZ; // cb0[8]
    k[48] = float(kW); k[49] = float(kH); k[50] = 1.0f / kW; k[51] = 1.0f / kH;            // cb0[12]
    k[224] = 0.5f;                                                                            // cb0[56].x
    k[228] = 0.01f; k[229] = 0.01f; k[230] = 0.05f;                                           // cb0[57]
    std::memcpy(&k[232], &g.clipToWorld, 64);                                                 // cb0[58..61]
    std::memcpy(&k[296], &g.viewClip, 64);                                                    // cb0[74..77]
    k[315] = 1.0f;                                                                            // cb0[78].w
    MapWrite(c, g.taaCb.Get(), k, sizeof(k));
    c->OMSetDepthStencilState(g.depthOff.Get(), 0);
    ID3D11RenderTargetView* rts[2] = { g.taaOut[cur].rtv.Get(), g.o1[cur].rtv.Get() };
    c->OMSetRenderTargets(2, rts, nullptr);
    ID3D11ShaderResourceView* srvs[5] = { g.color.srv.Get(), g.taaOut[prev].srv.Get(), g.depthSrv.Get(), g.motion.srv.Get(),
        g.o1[prev].srv.Get() };
    c->PSSetShaderResources(0, 5, srvs);
    ID3D11SamplerState* s[5] = { g.samp.Get(), g.samp.Get(), g.samp.Get(), g.samp.Get(), g.samp.Get() };
    c->PSSetSamplers(0, 5, s);
    cb = g.taaCb.Get();
    c->PSSetConstantBuffers(0, 1, &cb);
    c->VSSetShader(g.taaVs.Get(), nullptr, 0);
    c->PSSetShader(g.taaPs.Get(), nullptr, 0);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    c->Draw(4, 0);

    // Post pass reading the TAA target.
    ID3D11ShaderResourceView* none[5]{};
    c->PSSetShaderResources(0, 5, none);
    rt = g.back.Get();
    c->OMSetRenderTargets(1, &rt, nullptr);
    c->VSSetShader(g.postVs.Get(), nullptr, 0);
    c->PSSetShader(g.postPs.Get(), nullptr, 0);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11ShaderResourceView* t0 = g.taaOut[cur].srv.Get();
    c->PSSetShaderResources(0, 1, &t0);
    c->Draw(3, 0);
    c->PSSetShaderResources(0, 1, none);

    ComPtr<ID3D11CommandList> list;
    c->FinishCommandList(FALSE, &list);
    g.imm->ExecuteCommandList(list.Get(), FALSE);
    g.swap->Present(0, 0);
    ++g.frame;
}

// Reads the last frame's RTV0 (as float rgb) and RTV1 (raw 32-bit words).
struct Readback
{
    std::vector<uint32_t> out, o1;
};
std::vector<uint32_t> ReadRaw(Game& g, ID3D11Texture2D* tex)
{
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    td.BindFlags = 0;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> st;
    g.device->CreateTexture2D(&td, nullptr, &st);
    g.imm->CopyResource(st.Get(), tex);
    std::vector<uint32_t> v(size_t(kW) * kH);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(g.imm->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m)))
    {
        for (UINT y = 0; y < kH; ++y)
            std::memcpy(&v[size_t(y) * kW], static_cast<const char*>(m.pData) + size_t(y) * m.RowPitch, kW * 4);
        g.imm->Unmap(st.Get(), 0);
    }
    return v;
}
Readback Read(Game& g)
{
    const int last = (g.frame - 1) & 1;
    return { ReadRaw(g, g.taaOut[last].tex.Get()), ReadRaw(g, g.o1[last].tex.Get()) };
}
size_t Diff(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b)
{
    size_t n = 0;
    for (size_t i = 0; i < a.size() && i < b.size(); ++i)
        n += a[i] != b[i];
    return n;
}
// R11G11B10 field decode (unsigned small floats, 5-bit exponent, 6/6/5-bit mantissa).
float DecodeSmallFloat(uint32_t bits, int mantissaBits)
{
    const uint32_t m = bits & ((1u << mantissaBits) - 1), e = bits >> mantissaBits;
    const float frac = float(m) / float(1u << mantissaBits);
    return e == 0 ? std::ldexp(frac, -14) : std::ldexp(1.0f + frac, int(e) - 15);
}
// Texels whose channels differ by more than `ulps` steps of the 5-bit-mantissa format (relative) plus a tiny absolute
// floor. The game's TAA on a static scene settles only to within a few ulps (its history wobbles in R11G11B10 and
// the two ping-pong targets differ slightly), so vanilla-vs-vanilla checks use this instead of a bit compare.
size_t DiffTol(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b, float ulps = 3.0f)
{
    size_t n = 0;
    const float rel = ulps / 32.0f;
    for (size_t i = 0; i < a.size() && i < b.size(); ++i)
    {
        if (a[i] == b[i])
            continue;
        const int shifts[3] = { 0, 11, 22 }, widths[3] = { 11, 11, 10 }, mants[3] = { 6, 6, 5 };
        for (int c = 0; c < 3; ++c)
        {
            const float x = DecodeSmallFloat((a[i] >> shifts[c]) & ((1u << widths[c]) - 1), mants[c]);
            const float y = DecodeSmallFloat((b[i] >> shifts[c]) & ((1u << widths[c]) - 1), mants[c]);
            if (std::fabs(x - y) > rel * std::fmax(x, y) + 1e-4f)
            {
                ++n;
                break;
            }
        }
    }
    return n;
}
// R11G11B10: a field is inf/NaN when its exponent bits are all ones.
size_t NonFinite(const std::vector<uint32_t>& v)
{
    size_t n = 0;
    for (uint32_t p : v)
        n += ((p >> 6) & 31) == 31 || ((p >> 17) & 31) == 31 || ((p >> 27) & 31) == 31;
    return n;
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }

void Pump()
{
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        DispatchMessageW(&msg);
}
} // namespace

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    const fs::path root = fs::path(exePath).parent_path();
    if (fs::exists(root / "DarkSoulsRemastered.exe"))
    {
        std::printf("refusing to run in the game folder\n");
        return 2;
    }
    const fs::path shaders = argc > 1 ? fs::path(argv[1]) : root / "shaders";
    const bool haveDll = fs::exists(root / "dsr_dlaa.dll") && fs::exists(root / "d3d11.dll");
    const bool haveSl = fs::exists(root / "sl.interposer.dll");
    std::printf("DLL %s, Streamline %s\n", haveDll ? "present" : "MISSING", haveSl ? "present" : "absent");
    // Options after the shaders folder: --effects ([DLAA] EffectsWithoutDlaa=1, the user's setting: RC / SSSR / fog
    // before the TAA, then our constants), --dlaa ([DLAA] Enabled=1 with [TAA] Mode=1: DLAA must evaluate and win),
    // --fresh-ini (below).
    bool optEffects = false, optDlaa = false;
    for (int i = 2; i < argc; ++i)
    {
        optEffects |= std::string(argv[i]) == "--effects";
        optDlaa |= std::string(argv[i]) == "--dlaa";
    }
    WriteIni(root / "dsr_dlaa.ini", std::string("[DLAA]\r\nEnabled=") + (optDlaa ? "1" : "0") + "\r\nEffectsWithoutDlaa=" +
        (optEffects ? "1" : "0") + "\r\nForceVsync=0\r\nJitter=1\r\n");
    if (optEffects)
        std::printf("option: EffectsWithoutDlaa=1\n");
    WriteIni(root / "dsr_prof.ini", "[Prof]\r\nEnabled=0\r\n");
    WriteIni(root / "dsr_shadow.ini", "[Shadow]\r\nScale=1\r\nFarCascadeCache=0\r\n");
    // --fresh-ini: no dsr_taa.ini; the DLL must write one with the shipped defaults ([TAA] Mode 1, HistorySharpness 1.0,
    // [CAS] Sharpness 0.5) when the device is created. Checks that file and exits.
    // --no-mode-key: an existing dsr_taa.ini without a Mode key must run the built-in default, Mode 1.
    const bool optNoModeKey = argc > 2 && std::string(argv[2]) == "--no-mode-key";
    if (argc > 2 && (std::string(argv[2]) == "--fresh-ini" || optNoModeKey))
    {
        std::error_code rm;
        fs::remove(root / "dsr_taa.ini", rm);
        fs::remove(root / "dsr_dlaa.log", rm);
        if (optNoModeKey)
            WriteIni(root / "dsr_taa.ini", "[TAA]\r\nBlend=0.06\r\n");
        WNDCLASSW fw{};
        fw.lpfnWndProc = DefWindowProcW;
        fw.hInstance = GetModuleHandleW(nullptr);
        fw.lpszClassName = L"TaaHostTestFresh";
        RegisterClassW(&fw);
        const HWND w = CreateWindowW(fw.lpszClassName, L"taa fresh ini", WS_OVERLAPPEDWINDOW, 50, 50, kW, kH, nullptr, nullptr,
            fw.hInstance, nullptr);
        Game fg;
        Init(fg, w, shaders);
        const std::string t = ReadText(root / "dsr_taa.ini");
        const auto has = [&](const char* s) { return t.find(s) != std::string::npos; };
        if (optNoModeKey)
        {
            Check(!has("Mode="), "dsr_taa.ini left as written (no Mode key)");
            Check(ReadText(root / "dsr_dlaa.log").find("[taa] settings: Mode 1") != std::string::npos,
                "no Mode key: built-in default Mode 1 (log: [taa] settings: Mode 1)");
            DestroyWindow(w);
            std::printf("%d checks, %d failed\n", g_checks, g_failed);
            return g_failed == 0 ? 0 : 1;
        }
        Check(!t.empty(), "fresh dsr_taa.ini written by the DLL");
        Check(has("[TAA]") && has("Mode=1") && !has("Mode=0") && has("HistorySharpness=1.0") && !has("KernelSharp") && !has("\nSharpness=0.0"),
            "fresh [TAA]: Mode=1, HistorySharpness=1.0, no KernelSharp / [TAA] Sharpness");
        Check(has("[CAS]") && has("Sharpness=0.5") && has("Ramp=0"), "fresh [CAS]: Sharpness=0.5, Ramp=0");
        Check(ReadText(root / "dsr_dlaa.log").find("[taa] settings: Mode 1") != std::string::npos,
            "fresh start runs Mode 1 (log: [taa] settings: Mode 1)");
        DestroyWindow(w);
        std::printf("%d checks, %d failed\n", g_checks, g_failed);
        return g_failed == 0 ? 0 : 1;
    }
    const auto taaIni = [&](const char* mode, const char* sharp, const char* scale) {
        WriteIni(root / "dsr_taa.ini", std::string("[TAA]\r\nMode=") + mode + "\r\nJitterScale=" + scale +
            "\r\n[CAS]\r\nSharpness=" + sharp + "\r\n");
    };
    taaIni("0", "0", "1");
    std::error_code ec;
    fs::remove(root / "dsr_dlaa.log", ec);

    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"TaaHostTest";
    RegisterClassW(&wc);
    const HWND window = CreateWindowW(wc.lpszClassName, L"taa host test", WS_OVERLAPPEDWINDOW, 50, 50, kW, kH, nullptr,
        nullptr, wc.hInstance, nullptr);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    Game g;
    if (!Init(g, window, shaders))
    {
        std::printf("device / resources failed\n");
        return 2;
    }
    const auto run = [&](int frames) {
        for (int i = 0; i < frames; ++i)
        {
            Pump();
            RenderFrame(g);
        }
        g.imm->Flush();
    };
    const auto logText = [&] { return ReadText(root / "dsr_dlaa.log"); };
    const auto logCount = [&](const std::string& needle) {
        const std::string t = logText();
        size_t n = 0;
        for (size_t p = t.find(needle); p != std::string::npos; p = t.find(needle, p + 1))
            ++n;
        return n;
    };

    if (optDlaa)
    {
        // DLAA on (needs Streamline next to the test), Mode=1 asked for: DLAA must evaluate with jitter, the new TAA
        // must stay out (no plan, no history), output finite.
        taaIni("1", "0", "1");
        run(150);
        const Readback r = Read(g);
        const std::string t = logText();
        if (!haveSl)
        {
            Check(t.find("Enabled forced to 0") != std::string::npos, "no Streamline: DLAA Enabled forced to 0 (logged)");
        }
        else
        {
            const size_t ok = t.find("DLAA evaluation succeeded");
            Check(ok != std::string::npos, "DLAA evaluates in the stand-in (slEvaluateFeature succeeded)");
            Check(ok != std::string::npos && t.find("(applied 1, scene buffer patches 1", ok) != std::string::npos,
                "DLAA frames are jittered (a success line with applied 1, scene buffer patches 1)");
            Check(t.find("[taa] history targets") == std::string::npos && t.find("[taa] bindings") == std::string::npos,
                "the new TAA stays out while DLAA is on (no plan, no history)");
        }
        Check(NonFinite(r.out) == 0, "output finite with DLAA on");
        DestroyWindow(window);
        std::printf("%d checks, %d failed\n", g_checks, g_failed);
        return g_failed == 0 ? 0 : 1;
    }

    // A: vanilla.
    run(120);
    const Readback a = Read(g);
    const std::string logA = logText();
    if (haveDll)
    {
        Check(logA.find("Matched DSR FRPG_Fil_ResolveTAA pixel shader") != std::string::npos, "DLL matched the game's TAA program");
        Check(logA.find("D3D11 hooks installed") != std::string::npos,
            std::string("device hooks installed") + (haveSl ? "" : " without Streamline"));
        Check(logA.find("[taa] settings: Mode 0") != std::string::npos, "dsr_taa.ini read (Mode 0)");
        Check(logA.find("t1 VERIFIED") != std::string::npos && logA.find("t4 VERIFIED") != std::string::npos,
            "runtime check: t1 = previous RTV0, t4 = previous RTV1 (stand-in ping-pong)");
        Check(logA.find("scene buffer patches 0") != std::string::npos ||
                logA.find("Recorded frame closed") == std::string::npos,
            "Mode 0: no jitter patches");
    }
    // o1 compares. On the static back wall o1.x = 1/blur length of a zero velocity, and the game's own program writes
    // it as +inf (0x7c00) in some runs and 65504 (0x7bff, a residual of ~1e-6 px saturating the fp16 store) in others,
    // also across phases of one run (seen in phase A, game program only; not pinned down). Nothing in DSR reads that
    // value (MotionBlur is never bound; the next TAA reads only the sign of o1.y), so the two count as equal here.
    // Everything else in o1 must be bit-equal; the byte-exact check on identical inputs is taa_harness's.
    std::vector<std::vector<uint32_t>> vanillaO1{ a.o1 };
    for (int i = 0; i < 4; ++i)
    {
        run(1);
        vanillaO1.push_back(Read(g).o1);
    }
    {
        size_t maxRaw = 0, inf = 0, sat = 0;
        for (const auto& v : vanillaO1)
            maxRaw = std::max(maxRaw, Diff(v, a.o1));
        for (uint32_t p : a.o1)
        {
            inf += (p & 0xFFFF) == 0x7c00;
            sat += (p & 0xFFFF) == 0x7bff;
        }
        std::printf("info: phase A o1 (game program%s): %zu texels .x = +inf, %zu = 65504; max raw diff over 5 frames %zu\n",
            haveDll ? ", DLL loaded" : ", no DLL", inf, sat, maxRaw);
    }
    const auto o1Norm = [](uint32_t v) { return (v & 0xFFFF) == 0x7bff ? (v & 0xFFFF0000u) | 0x7c00 : v; };
    const auto o1Off = [&](const std::vector<uint32_t>& o1) {
        size_t best = SIZE_MAX;
        for (const auto& v : vanillaO1)
        {
            size_t n = 0;
            for (size_t i = 0; i < v.size() && i < o1.size(); ++i)
                n += o1Norm(v[i]) != o1Norm(o1[i]);
            best = std::min(best, n);
        }
        return best;
    };
    const auto o1Explain = [&](const char* name, const std::vector<uint32_t>& o1) {
        size_t dx = 0, dy = 0, first = SIZE_MAX, minX = SIZE_MAX, maxX = 0, minY = SIZE_MAX, maxY = 0;
        for (size_t i = 0; i < o1.size(); ++i)
        {
            if (o1Norm(o1[i]) == o1Norm(a.o1[i]))
                continue;
            dx += (o1[i] & 0xFFFF) != (a.o1[i] & 0xFFFF);
            dy += (o1[i] >> 16) != (a.o1[i] >> 16);
            first = std::min(first, i);
            minX = std::min(minX, i % kW); maxX = std::max(maxX, i % kW);
            minY = std::min(minY, i / kW); maxY = std::max(maxY, i / kW);
        }
        if (first != SIZE_MAX)
            std::printf("info: o1 %s vs A: %zu texels .x (1/blur length) differ, %zu .y (depth); box (%zu,%zu)-(%zu,%zu); "
                        "first A 0x%08x %s 0x%08x\n",
                name, dx, dy, minX, minY, maxX, maxY, a.o1[first], name, o1[first]);
    };
    run(5);
    const Readback a2 = Read(g);
    {
        size_t nz = 0, distinct = 0;
        uint32_t last = 0;
        for (uint32_t p : a.out) { nz += p != 0; distinct += p != last; last = p; }
        std::printf("info: vanilla output: %zu non-zero texels, %zu value changes along rows, centre 0x%08x\n", nz, distinct,
            a.out[size_t(kH / 2) * kW + kW / 2]);
    }
    Check(DiffTol(a.out, a2.out) == 0, "Mode 0 is stable frame to frame within 3 ulps (no jitter; " +
        std::to_string(DiffTol(a.out, a2.out)) + " texels off, " + std::to_string(Diff(a.out, a2.out)) + " not bit-equal)");

    const bool resolveBuilt = logA.find("resolve shader not built") == std::string::npos && logA.find("resolve built") != std::string::npos;
    // B: new resolve, no jitter.
    taaIni("1", "0", "0");
    run(120);
    const Readback b = Read(g);
    const std::string logB = logText();
    const bool resolveReady = logB.find("ready: resolve built") != std::string::npos;
    (void)resolveBuilt;
    if (!haveDll)
        Skip("DLL checks (no DLL next to the test)");
    else if (!resolveReady)
    {
        Check(logB.find("[taa] settings: Mode 1") != std::string::npos, "Mode 1 picked up live from dsr_taa.ini");
        Check(DiffTol(a.out, b.out) == 0 && o1Off(b.o1) == 0,
            "Mode 1 without the resolve shader falls back to the game's TAA (output within 3 ulps, o1 a vanilla state; " +
            std::to_string(DiffTol(a.out, b.out)) + " texels off)");
        Skip("resolve checks (g_taaResolvePS not built into this DLL)");
    }
    else
    {
        o1Explain("B", b.o1);
        Check(o1Off(b.o1) == 0, "o1 (RTV1) bit-equal to a state of the game program, JitterScale=0 (" +
            std::to_string(o1Off(b.o1)) + " texels off the nearest)");
        Check(NonFinite(b.out) == 0, "Mode 1 output finite");
        std::printf("info: Mode 1 vs Mode 0 output: %zu texels differ\n", Diff(a.out, b.out));
        // C: jitter.
        taaIni("1", "0", "1");
        const size_t patchesBefore = logCount("Matched camera-relative");
        run(150);
        const Readback c1 = Read(g);
        run(1);
        const Readback c2 = Read(g);
        const std::string logC = logText();
        Check(logC.find("Matched camera-relative") != std::string::npos || patchesBefore > 0,
            "Mode 1: the scene projection is jittered (matcher hit)");
        Check(Diff(c1.out, c2.out) > 0, "Mode 1 + jitter: consecutive frames differ (jitter reaches the scene; " +
            std::to_string(Diff(c1.out, c2.out)) + " texels)");
        Check(NonFinite(c1.out) == 0, "Mode 1 + jitter: output finite");
        // D: [CAS] keys in the same file do not disturb the TAA path.
        taaIni("1", "0.6", "0");
        run(120);
        const Readback d = Read(g);
        const std::string logD = logText();
        Check(logD.find("[cas] configured: Sharpness 0.6") != std::string::npos, "[CAS] Sharpness read from dsr_taa.ini by cas.cpp");
        o1Explain("D", d.o1);
        Check(o1Off(d.o1) == 0 && NonFinite(d.out) == 0, "[CAS] keys and the jitter phase leave o1 a vanilla state (" +
            std::to_string(o1Off(d.o1)) + " texels off the nearest)");
        Check(logD.find("[cas] first pass") == std::string::npos, "no CAS pass at the TAA draw (no ColAdj in the stand-in)");
    }
    // E: back to vanilla.
    taaIni("0", "0", "1");
    run(120);
    const Readback e = Read(g);
    // The game's resolve (about 5% of the new frame per frame, into R11G11B10) stops moving once the history is within a
    // few ulps of the target, so where it settles depends on the history it started from (black in phase A, our output
    // here): a bit compare with phase A is not a valid test. What the DLL owns is that Mode 0 is back to an unjittered,
    // settled game TAA: after 360 frames, frames 2 and 4 apart (same ping-pong parity, different jitter phases) must be
    // bit-equal. (A texel or two can still be creeping at 120 frames; that is the game's slow convergence, reported.)
    run(240);
    const Readback e2 = Read(g);
    run(2);
    const Readback e3 = Read(g);
    run(2);
    const Readback e4 = Read(g);
    std::printf("info: back in Mode 0: %zu texels beyond 3 ulps of phase A (%zu not bit-equal; history-dependent fixed point); "
                "%zu texels still moved between frame 120 and 360\n",
        DiffTol(a.out, e3.out), Diff(a.out, e3.out), Diff(e.out, e2.out));
    if (!optEffects)
        Check(Diff(e2.out, e3.out) == 0 && Diff(e3.out, e4.out) == 0, "back to Mode 0: settled and unjittered (" +
            std::to_string(Diff(e2.out, e3.out)) + " / " + std::to_string(Diff(e3.out, e4.out)) + " texels change)");
    else // the effects (volumetric fog noise / history) change the image every frame even in phase A
        Check(DiffTol(e2.out, e3.out) == 0 && DiffTol(e3.out, e4.out) == 0,
            "back to Mode 0 with effects: stable within 3 ulps like phase A (" + std::to_string(DiffTol(e2.out, e3.out)) +
                " / " + std::to_string(DiffTol(e3.out, e4.out)) + " texels off)");
    if (haveDll)
    {
        const std::string t = logText();
        const size_t back = t.rfind("[taa] settings: Mode 0");
        const size_t jittered = t.find("scene buffer patches 1", back == std::string::npos ? 0 : back);
        Check(back != std::string::npos && jittered == std::string::npos, "back to Mode 0: no jitter patches after the switch");
    }
    Check(o1Off(e.o1) == 0, "back to Mode 0: o1 a vanilla state (" + std::to_string(o1Off(e.o1)) + " texels off)");
    if (haveDll)
        Check(logText().find("[taa] settings: Mode 0") != logText().rfind("[taa] settings: Mode 0") ||
                logText().find("[taa] settings: Mode 1") == std::string::npos,
            "Mode switched back live");
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    DestroyWindow(window);
    return g_failed == 0 ? 0 : 1;
}
