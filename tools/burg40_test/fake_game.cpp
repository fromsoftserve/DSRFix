// Smoke test of the built DLL without the game (branch burg40, 2026-11-22).
//
// A stand-in "game": a window, a device and swap chain created through the proxy d3d11.dll in its own folder (so
// dsr_dlaa.dll hooks it exactly as it hooks the game), a sun shadow atlas, and four worker threads that each record
// one cascade on a deferred context the way the game does: per draw one Map(WRITE_DISCARD) of the caster constants,
// CULL_BACK, no pixel shader. The main thread executes the lists, draws a lit-looking pass and presents.
//
// What it exercises that no other offline test reaches: the draw / Map / Unmap / Execute / Present hooks running on
// several threads at once (per-thread hook tables, sharded constant capture, lock-free ShadowBound), the profiler's
// GPU rows and CPU lines, the sun back-face replay and, after it rewrites dsr_pointshadow.ini mid-run, the fused
// two-sided draw with the GS unbound per draw (SunTwoSidedFused=1) and kept bound (=2). Alpha-tested and CULL_NONE
// casters are mixed in, and another pass follows the casters on the same context. It reads the atlas and that
// pass's target back at the end of each phase: all three must be identical.
//   burg40_fakegame.exe serial     the same with the four cascades recorded one after another on one thread
//   burg40_fakegame.exe bench <draws per cascade> [prof] [small] [serial]   timings only (see main)
//
// Setup (a scratch folder, never the game root):
//   copy bin/Release/{dsr_dlaa.dll,d3d11.dll,dxgi.dll} and bin/{sl.*.dll,nvngx_dlss.dll} next to burg40_fakegame.exe
//   burg40_fakegame.exe            (writes its own dsr_*.ini files there, reads dsr_dlaa.log afterwards)
// Exit code 0 = all checks passed. Without the DLL next to it the system d3d11.dll loads and the run only proves the
// stand-in itself (reported as SKIP for the DLL checks).
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace
{
int g_checks = 0, g_failed = 0;
void Check(bool ok, const std::string& what)
{
    ++g_checks;
    if (!ok)
        ++g_failed;
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
}

const char kCasterVs[] = R"(
cbuffer Globals : register(b0)
{
    float4 gVC_WorldViewClipMtx[4];
    float4 pad[24];        // the game's caster $Globals: 448 bytes, then the local-to-world rows
    float4 gLocalWorld[3]; // (the far-cascade cache follows casters by them)
    float4 tail;           // 512 bytes
};
struct Out { float4 pos : SV_Position; float2 zw : TEXCOORD0; };
Out main(float3 p : POSITION)
{
    float4 w = float4(p, 1.0);
    Out o;
    o.pos = float4(dot(gVC_WorldViewClipMtx[0], w), dot(gVC_WorldViewClipMtx[1], w),
                   dot(gVC_WorldViewClipMtx[2], w), dot(gVC_WorldViewClipMtx[3], w));
    o.zw = o.pos.zw;
    return o;
}
)";
const char kScreenVs[] = R"(
float4 main(uint id : SV_VertexID) : SV_Position
{
    return float4(float((id << 1) & 2) * 2.0 - 1.0, 1.0 - float(id & 2) * 2.0, 0.5, 1.0);
}
)";
const char kScreenPs[] = R"(
cbuffer C : register(b0) { float4 tint[8]; };
float4 main(float4 p : SV_Position) : SV_Target { return float4(frac(p.xy / 64.0), 0.3, 1.0) * tint[0]; }
)";

// A draw whose pixel shader needs a varying the fused GS does not pass on: it comes out wrong if the GS that
// SunTwoSidedFused=2 keeps bound between casters is still bound when this draw is issued on the same context.
const char kLeakVs[] = R"(
struct Out { float4 pos : SV_Position; float4 col : COLOR0; };
Out main(uint id : SV_VertexID)
{
    Out o;
    o.pos = float4(float((id << 1) & 2) * 2.0 - 1.0, 1.0 - float(id & 2) * 2.0, 0.5, 1.0);
    o.col = float4(0.25, 0.5, 0.75, 1.0);
    return o;
}
)";
const char kLeakPs[] = R"(
float4 main(float4 p : SV_Position, float4 col : COLOR0) : SV_Target { return col + float4(frac(p.xy / 32.0), 0.0, 0.0); }
)";
// Stands for the game's alpha-tested caster program: with a PS bound the mod must leave the draw one-sided.
const char kAlphaPs[] = R"(
void main(float4 p : SV_Position, float2 zw : TEXCOORD0) { if (zw.y < -1.0) discard; }
)";

constexpr UINT kAtlas = 2048;
constexpr int kCascades = 4;
int g_drawsPerCascade = 300; // "bench <n>" changes it
float g_triScale = 1.0f;     // "small": tiny triangles, so the pass is bound by draw calls and not by depth fill
bool g_plain = false;        // bench: casters only (no alpha-tested / two-sided draws in between)
constexpr int kTrisPerDraw = 24;

struct V3 { float x, y, z; };

ComPtr<ID3DBlob> Compile(const char* src, size_t size, const char* target)
{
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(src, size, "fake_game", nullptr, nullptr, "main", target, 0, 0, &code, &errors)))
        std::printf("compile %s: %s\n", target, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
    return code;
}

void WriteIni(const fs::path& file, const char* text)
{
    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    f << text;
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }

struct Game
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> imm;
    ComPtr<IDXGISwapChain> swap;
    ComPtr<ID3D11RenderTargetView> backRtv;
    ComPtr<ID3D11Texture2D> atlas, staging, scene, sceneStaging;
    ComPtr<ID3D11RenderTargetView> sceneRtv;
    ComPtr<ID3D11DepthStencilView> atlasDsv;
    ComPtr<ID3D11VertexShader> casterVs, screenVs, leakVs;
    ComPtr<ID3D11PixelShader> screenPs, leakPs, alphaPs;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11RasterizerState> cullBack, cullNone;
    ComPtr<ID3D11DepthStencilState> less;
    ComPtr<ID3D11Buffer> vb, screenCb;
    ComPtr<ID3D11DeviceContext> deferred[kCascades];
    ComPtr<ID3D11Buffer> casterCb[kCascades];
    float rows[kCascades][16]{};
};

// Light looking down a steep sun direction, orthographic, one footprint per cascade.
void CascadeRows(float rows[16], int cascade)
{
    const float extent = 40.0f * float(1 << cascade);
    const V3 f{ 0.171f, -0.940f, 0.296f };
    const float fl = std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z);
    const V3 fn{ f.x / fl, f.y / fl, f.z / fl };
    V3 r{ fn.z, 0.0f, -fn.x };
    const float rl = std::sqrt(r.x * r.x + r.z * r.z);
    r = { r.x / rl, 0.0f, r.z / rl };
    const V3 u{ fn.y * r.z - fn.z * r.y, fn.z * r.x - fn.x * r.z, fn.x * r.y - fn.y * r.x };
    const float s = 1.0f / extent, q = 1.0f / 1200.0f;
    const float m[16] = { r.x * s, r.y * s, r.z * s, 0.0f, u.x * s, u.y * s, u.z * s, 0.0f,
        fn.x * q, fn.y * q, fn.z * q, 0.5f, 0.0f, 0.0f, 0.0f, 1.0f };
    std::memcpy(rows, m, sizeof(m));
}

// Open sheets and boxes with both windings around the origin: back faces change the map.
void BuildVerts(std::vector<V3>& verts)
{
    uint32_t seed = 12345;
    const auto rnd = [&] {
        seed = seed * 1664525u + 1013904223u;
        return float(seed >> 8) / float(1u << 24) * 2.0f - 1.0f;
    };
    for (int d = 0; d < g_drawsPerCascade; ++d)
        for (int t = 0; t < kTrisPerDraw; ++t)
        {
            const V3 c{ rnd() * 250.0f, rnd() * 20.0f, rnd() * 250.0f };
            const float size = (1.0f + 5.0f * std::abs(rnd())) * g_triScale;
            const V3 a{ c.x + rnd() * size, c.y + rnd() * size, c.z + rnd() * size };
            const V3 b{ c.x + rnd() * size, c.y + rnd() * size, c.z + rnd() * size };
            const V3 e{ c.x + rnd() * size, c.y + rnd() * size, c.z + rnd() * size };
            verts.push_back(a);
            verts.push_back(b);
            verts.push_back(e);
        }
}

bool Init(Game& g, HWND window)
{
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Width = 640;
    sd.BufferDesc.Height = 360;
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
    ComPtr<ID3D11Texture2D> back;
    g.swap->GetBuffer(0, IID_PPV_ARGS(&back));
    g.device->CreateRenderTargetView(back.Get(), nullptr, &g.backRtv);

    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = kAtlas;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R24G8_TYPELESS;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE; // what the DLL recognises as a shadow map
    D3D11_DEPTH_STENCIL_VIEW_DESC dd{};
    dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    if (FAILED(g.device->CreateTexture2D(&td, nullptr, &g.atlas)) ||
        FAILED(g.device->CreateDepthStencilView(g.atlas.Get(), &dd, &g.atlasDsv)))
        return false;
    g.atlas->GetDesc(&td); // the DLL may have scaled it ([Shadow] Scale): the staging copy must match
    td.BindFlags = 0;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(g.device->CreateTexture2D(&td, nullptr, &g.staging)))
        return false;
    D3D11_TEXTURE2D_DESC sc{};
    sc.Width = 640;
    sc.Height = 360;
    sc.MipLevels = sc.ArraySize = 1;
    sc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    sc.SampleDesc.Count = 1;
    sc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(g.device->CreateTexture2D(&sc, nullptr, &g.scene)) ||
        FAILED(g.device->CreateRenderTargetView(g.scene.Get(), nullptr, &g.sceneRtv)))
        return false;
    sc.BindFlags = 0;
    sc.Usage = D3D11_USAGE_STAGING;
    sc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(g.device->CreateTexture2D(&sc, nullptr, &g.sceneStaging)))
        return false;

    const auto cvs = Compile(kCasterVs, sizeof(kCasterVs) - 1, "vs_5_0");
    const auto svs = Compile(kScreenVs, sizeof(kScreenVs) - 1, "vs_5_0");
    const auto sps = Compile(kScreenPs, sizeof(kScreenPs) - 1, "ps_5_0");
    const auto lvs = Compile(kLeakVs, sizeof(kLeakVs) - 1, "vs_5_0");
    const auto lps = Compile(kLeakPs, sizeof(kLeakPs) - 1, "ps_5_0");
    const auto aps = Compile(kAlphaPs, sizeof(kAlphaPs) - 1, "ps_5_0");
    if (!cvs || !svs || !sps || !lvs || !lps || !aps)
        return false;
    g.device->CreateVertexShader(lvs->GetBufferPointer(), lvs->GetBufferSize(), nullptr, &g.leakVs);
    g.device->CreatePixelShader(lps->GetBufferPointer(), lps->GetBufferSize(), nullptr, &g.leakPs);
    g.device->CreatePixelShader(aps->GetBufferPointer(), aps->GetBufferSize(), nullptr, &g.alphaPs);
    const D3D11_INPUT_ELEMENT_DESC il[] = { { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
        D3D11_INPUT_PER_VERTEX_DATA, 0 } };
    g.device->CreateVertexShader(cvs->GetBufferPointer(), cvs->GetBufferSize(), nullptr, &g.casterVs);
    g.device->CreateInputLayout(il, 1, cvs->GetBufferPointer(), cvs->GetBufferSize(), &g.layout);
    g.device->CreateVertexShader(svs->GetBufferPointer(), svs->GetBufferSize(), nullptr, &g.screenVs);
    g.device->CreatePixelShader(sps->GetBufferPointer(), sps->GetBufferSize(), nullptr, &g.screenPs);
    // The game's caster state: CULL_BACK, FrontCCW, no bias.
    D3D11_RASTERIZER_DESC rd{ D3D11_FILL_SOLID, D3D11_CULL_BACK, TRUE, 0, 0.0f, 0.0f, TRUE, FALSE, FALSE, FALSE };
    g.device->CreateRasterizerState(&rd, &g.cullBack);
    rd.CullMode = D3D11_CULL_NONE;
    g.device->CreateRasterizerState(&rd, &g.cullNone);
    D3D11_DEPTH_STENCIL_DESC ds{};
    ds.DepthEnable = TRUE;
    ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    ds.DepthFunc = D3D11_COMPARISON_LESS;
    g.device->CreateDepthStencilState(&ds, &g.less);

    std::vector<V3> verts;
    BuildVerts(verts);
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = static_cast<UINT>(verts.size() * sizeof(V3));
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA init{ verts.data(), 0, 0 };
    if (FAILED(g.device->CreateBuffer(&bd, &init, &g.vb)))
        return false;
    D3D11_BUFFER_DESC cd{};
    cd.ByteWidth = 512;
    cd.Usage = D3D11_USAGE_DYNAMIC;
    cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    for (int c = 0; c < kCascades; ++c)
    {
        if (FAILED(g.device->CreateBuffer(&cd, nullptr, &g.casterCb[c])) ||
            FAILED(g.device->CreateDeferredContext(0, &g.deferred[c])))
            return false;
        CascadeRows(g.rows[c], c);
    }
    cd.ByteWidth = 128;
    return SUCCEEDED(g.device->CreateBuffer(&cd, nullptr, &g.screenCb)) && g.casterVs && g.layout && g.screenVs &&
        g.screenPs && g.cullBack && g.less;
}

// One cascade, recorded like the game's caster pass.
void RecordCascade(Game& g, int c, ComPtr<ID3D11CommandList>& list)
{
    ID3D11DeviceContext* ctx = g.deferred[c].Get();
    ctx->OMSetRenderTargets(0, nullptr, g.atlasDsv.Get());
    const float half = float(kAtlas / 2);
    const D3D11_VIEWPORT vp{ (c & 1) ? half : 0.0f, (c & 2) ? half : 0.0f, half, half, 0.0f, 1.0f };
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(g.cullBack.Get());
    ctx->OMSetDepthStencilState(g.less.Get(), 0);
    ctx->IASetInputLayout(g.layout.Get());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const UINT stride = sizeof(V3), offset = 0;
    ID3D11Buffer* vb = g.vb.Get();
    ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    ctx->VSSetShader(g.casterVs.Get(), nullptr, 0);
    ctx->PSSetShader(nullptr, nullptr, 0);
    ID3D11Buffer* cb = g.casterCb[c].Get();
    for (int d = 0; d < g_drawsPerCascade; ++d)
    {
        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        {
            std::memset(m.pData, 0, 512);
            std::memcpy(m.pData, g.rows[c], sizeof(g.rows[c]));
            // Each draw is its own object at its own place (camera-relative, like the game's).
            const float local[12] = { 1.0f, 0.0f, 0.0f, float(d % 50) * 4.0f - 100.0f, 0.0f, 1.0f, 0.0f, float(d % 7),
                0.0f, 0.0f, 1.0f, float(d / 50) * 4.0f - 100.0f };
            std::memcpy(static_cast<uint8_t*>(m.pData) + 448, local, sizeof(local));
            ctx->Unmap(cb, 0);
        }
        ctx->VSSetConstantBuffers(0, 1, &cb);
        // Like the game's pass, not every caster is a plain one: some are alpha-tested (a PS is bound: the mod
        // leaves them one-sided), some are drawn two-sided by the game itself (CULL_NONE: nothing to add).
        const bool alpha = !g_plain && d % 7 == 3, twoSided = !g_plain && d % 11 == 5;
        if (alpha)
            ctx->PSSetShader(g.alphaPs.Get(), nullptr, 0);
        if (twoSided)
            ctx->RSSetState(g.cullNone.Get());
        ctx->Draw(kTrisPerDraw * 3, d * kTrisPerDraw * 3);
        if (alpha)
            ctx->PSSetShader(nullptr, nullptr, 0);
        if (twoSided)
            ctx->RSSetState(g.cullBack.Get());
    }
    if (c == 0 && !g_plain)
    {
        // Another pass on the same context right after the casters (kLeakVs).
        ID3D11RenderTargetView* rtv = g.sceneRtv.Get();
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        const D3D11_VIEWPORT full{ 0.0f, 0.0f, 640.0f, 360.0f, 0.0f, 1.0f };
        ctx->RSSetViewports(1, &full);
        ctx->RSSetState(g.cullNone.Get());
        ctx->IASetInputLayout(nullptr);
        ctx->VSSetShader(g.leakVs.Get(), nullptr, 0);
        ctx->PSSetShader(g.leakPs.Get(), nullptr, 0);
        ctx->Draw(3, 0);
    }
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ctx->FinishCommandList(FALSE, &list);
}

bool ReadAtlas(Game& g, std::vector<uint32_t>& out)
{
    g.imm->CopyResource(g.staging.Get(), g.atlas.Get());
    D3D11_TEXTURE2D_DESC td{};
    g.staging->GetDesc(&td);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(g.imm->Map(g.staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
        return false;
    out.resize(size_t(td.Width) * td.Height);
    for (UINT y = 0; y < td.Height; ++y)
    {
        const uint32_t* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch);
        for (UINT x = 0; x < td.Width; ++x)
            out[size_t(y) * td.Width + x] = row[x] & 0x00FFFFFFu;
    }
    g.imm->Unmap(g.staging.Get(), 0);
    return true;
}

double Ms(const LARGE_INTEGER& a, const LARGE_INTEGER& b)
{
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return 1000.0 * double(b.QuadPart - a.QuadPart) / double(f.QuadPart);
}

// recordMs: wall time until all four cascades are recorded; restMs: execute, immediate passes, Present.
bool ReadScene(Game& g, std::vector<uint8_t>& out)
{
    g.imm->CopyResource(g.sceneStaging.Get(), g.scene.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(g.imm->Map(g.sceneStaging.Get(), 0, D3D11_MAP_READ, 0, &m)))
        return false;
    out.resize(size_t(640) * 360 * 8);
    for (UINT y = 0; y < 360; ++y)
        std::memcpy(out.data() + size_t(y) * 640 * 8, static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, 640 * 8);
    g.imm->Unmap(g.sceneStaging.Get(), 0);
    return true;
}

void Frame(Game& g, bool threaded, double* recordMs = nullptr, double* restMs = nullptr)
{
    LARGE_INTEGER t0, t1, t2;
    QueryPerformanceCounter(&t0);
    ComPtr<ID3D11CommandList> lists[kCascades];
    if (threaded)
    {
        std::thread workers[kCascades];
        for (int c = 0; c < kCascades; ++c)
            workers[c] = std::thread([&, c] { RecordCascade(g, c, lists[c]); });
        for (auto& w : workers)
            w.join();
    }
    else
        for (int c = 0; c < kCascades; ++c)
            RecordCascade(g, c, lists[c]);
    QueryPerformanceCounter(&t1);
    g.imm->ClearDepthStencilView(g.atlasDsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    for (int c = 0; c < kCascades; ++c)
    {
        if (lists[c])
            g.imm->ExecuteCommandList(lists[c].Get(), FALSE);
        g.imm->OMSetRenderTargets(0, nullptr, nullptr); // the game unbinds on the immediate context between lists
    }
    // A back-buffer pass on the immediate context, with a constant write (the scene target keeps what the
    // deferred context drew into it).
    ID3D11RenderTargetView* targets[2] = { g.sceneRtv.Get(), g.backRtv.Get() };
    for (int pass = 1; pass < 2; ++pass)
    {
        const float clear[4] = { 0.1f, 0.1f, 0.12f, 1.0f };
        g.imm->OMSetRenderTargets(1, &targets[pass], nullptr);
        g.imm->ClearRenderTargetView(targets[pass], clear);
        const D3D11_VIEWPORT vp{ 0.0f, 0.0f, 640.0f, 360.0f, 0.0f, 1.0f };
        g.imm->RSSetViewports(1, &vp);
        g.imm->RSSetState(g.cullNone.Get());
        g.imm->IASetInputLayout(nullptr);
        g.imm->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        g.imm->VSSetShader(g.screenVs.Get(), nullptr, 0);
        g.imm->PSSetShader(g.screenPs.Get(), nullptr, 0);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(g.imm->Map(g.screenCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        {
            const float tint[4] = { 1.0f, pass ? 0.8f : 1.0f, 1.0f, 1.0f };
            std::memset(m.pData, 0, 128);
            std::memcpy(m.pData, tint, sizeof(tint));
            g.imm->Unmap(g.screenCb.Get(), 0);
        }
        ID3D11Buffer* cb = g.screenCb.Get();
        g.imm->PSSetConstantBuffers(0, 1, &cb);
        g.imm->Draw(3, 0);
    }
    g.imm->OMSetRenderTargets(0, nullptr, nullptr);
    g.swap->Present(0, 0);
    QueryPerformanceCounter(&t2);
    if (recordMs)
        *recordMs = Ms(t0, t1);
    if (restMs)
        *restMs = Ms(t1, t2);
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        DispatchMessageW(&msg);
}

std::string ReadLog(const fs::path& file)
{
    std::ifstream f(file, std::ios::binary);
    std::ostringstream s;
    s << f.rdbuf();
    return s.str();
}

size_t Count(const std::string& text, const std::string& what)
{
    size_t n = 0;
    for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + what.size()))
        ++n;
    return n;
}

// The largest number that follows `key` anywhere in the log (0 if never).
double MaxAfter(const std::string& text, const std::string& key)
{
    double best = 0.0;
    for (size_t at = text.find(key); at != std::string::npos; at = text.find(key, at + key.size()))
        best = std::max(best, std::atof(text.c_str() + at + key.size()));
    return best;
}
} // namespace

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    // bench <draws per cascade> [prof] [small] [serial] [onesided]: no checks; prints the time to record and to execute + present a frame in the
    // replay phase and in the fused phase (profiler off unless "prof", then with ReplayScopes=0). Run it against two
    // DLL builds in two folders to compare their hook cost.
    bool bench = false, benchProf = false, serial = false, oneSided = false;
    for (int i = 1; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "bench") == 0 && i + 1 < argc)
        {
            bench = true;
            g_plain = true;
            g_drawsPerCascade = std::max(1, std::atoi(argv[++i]));
        }
        else if (std::strcmp(argv[i], "prof") == 0)
            benchProf = true;
        else if (std::strcmp(argv[i], "small") == 0)
            g_triScale = 0.05f;
        else if (std::strcmp(argv[i], "onesided") == 0)
            oneSided = true; // bench: SunTwoSided=0 in every phase (hook cost of a plain caster draw, no replay)
        else if (std::strcmp(argv[i], "serial") == 0)
            serial = true; // the four cascades one after another on one thread, which is how the game records them
                           // (its far-cascade cache log never reports overlapping passes)
    }
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    const fs::path root = fs::path(exePath).parent_path();
    const bool haveDll = fs::exists(root / "dsr_dlaa.dll") && fs::exists(root / "d3d11.dll");
    if (fs::exists(root / "DarkSoulsRemastered.exe"))
    {
        std::printf("refusing to run in the game folder\n");
        return 2;
    }
    // The stand-in's own settings (the DLL reads them next to itself).
    // The far-cascade cache stays off: it needs the game's real caster constants to find its origin
    // (tools/suncache_test/suncache_sim.cpp is its own stand-in).
    WriteIni(root / "dsr_shadow.ini", "[Shadow]\r\nScale=1\r\nFarCascadeCache=0\r\n");
    WriteIni(root / "dsr_pointshadow.ini",
        "[PointShadow]\r\nEnabled=1\r\nSize=64\r\nMaxDistance=0\r\nLogEvery=100\r\nSunTwoSided=1\r\n"
        "SunTwoSidedCascades=15\r\nSunTwoSidedFused=0\r\n");
    if (oneSided)
        WriteIni(root / "dsr_pointshadow.ini",
            "[PointShadow]\r\nEnabled=1\r\nSize=64\r\nMaxDistance=0\r\nLogEvery=100\r\nSunTwoSided=0\r\n");
    // Off at start, on at frame 5: the profiler opens its first window 30 frames after it sees the switch.
    const char* const kProfOn = bench
        ? (benchProf ? "[Prof]\r\nEnabled=1\r\nFrames=16\r\nEvery=60\r\nTop=30\r\nStats=1\r\nCpu=1\r\nReplayScopes=0\r\n"
                     : "[Prof]\r\nEnabled=0\r\n")
        : "[Prof]\r\nEnabled=1\r\nFrames=8\r\nEvery=40\r\nTop=30\r\nStats=1\r\nCpu=1\r\nReplayScopes=3\r\n";
    WriteIni(root / "dsr_prof.ini", "[Prof]\r\nEnabled=0\r\n");
    WriteIni(root / "dsr_dlaa.ini", "[DLAA]\r\nEnabled=0\r\nEffectsWithoutDlaa=1\r\nForceVsync=0\r\n");
    std::error_code ec;
    fs::remove(root / "dsr_dlaa.log", ec);

    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"Burg40FakeGame";
    RegisterClassW(&wc);
    const HWND window = CreateWindowW(wc.lpszClassName, L"burg40 fake game", WS_OVERLAPPEDWINDOW, 50, 50, 640, 360, nullptr,
        nullptr, wc.hInstance, nullptr);
    ShowWindow(window, SW_SHOWNOACTIVATE);

    Game g;
    if (!Init(g, window))
    {
        std::printf("device / resources failed\n");
        return 2;
    }
    // Phase 0 (frames 0..419): back-face replay. Phase 1 (420..699): SunTwoSidedFused=1. Phase 2 (700..979):
    // SunTwoSidedFused=2. The ini is re-read within 120 presents; each phase is read back at its end, after one
    // serially recorded frame.
    constexpr int kPhaseEnd[3] = { 420, 700, 980 };
    static const char* const kPhaseIni[3] = {
        "[PointShadow]\r\nEnabled=1\r\nSize=64\r\nMaxDistance=0\r\nLogEvery=100\r\nSunTwoSided=1\r\n"
        "SunTwoSidedCascades=15\r\nSunTwoSidedFused=0\r\n",
        "[PointShadow]\r\nEnabled=1\r\nSize=64\r\nMaxDistance=0\r\nLogEvery=100\r\nSunTwoSided=1\r\n"
        "SunTwoSidedCascades=15\r\nSunTwoSidedFused=1\r\n",
        "[PointShadow]\r\nEnabled=1\r\nSize=64\r\nMaxDistance=0\r\nLogEvery=100\r\nSunTwoSided=1\r\n"
        "SunTwoSidedCascades=15\r\nSunTwoSidedFused=2\r\n" };
    static const char* const kPhaseName[3] = { "replay  ", "fused 1 ", "fused 2 " };
    std::vector<uint32_t> atlasMap[3], serialMap;
    std::vector<uint8_t> sceneMap[3];
    double sumRecord[3]{}, sumRest[3]{};
    int sumFrames[3]{};
    int phase = 0;
    for (int frame = 0; frame < kPhaseEnd[2]; ++frame)
    {
        if (frame == 5)
            WriteIni(root / "dsr_prof.ini", kProfOn);
        if (frame == kPhaseEnd[phase])
        {
            ReadAtlas(g, atlasMap[phase]);
            ReadScene(g, sceneMap[phase]);
            ++phase;
            if (!oneSided)
                WriteIni(root / "dsr_pointshadow.ini", kPhaseIni[phase]);
        }
        double recordMs = 0.0, restMs = 0.0;
        Frame(g, !serial && frame != kPhaseEnd[phase] - 1, &recordMs, &restMs); // one serial frame before each readback
        if (frame >= kPhaseEnd[phase] - 260 + 130 && frame < kPhaseEnd[phase] - 10) // after the live switch
        {
            sumRecord[phase] += recordMs;
            sumRest[phase] += restMs;
            ++sumFrames[phase];
        }
        if (frame == kPhaseEnd[0] - 2)
            ReadAtlas(g, serialMap);
    }
    ReadAtlas(g, atlasMap[2]);
    ReadScene(g, sceneMap[2]);
    Frame(g, !serial);
    g.imm->ClearState();
    g.imm->Flush();

    size_t covered = 0, differ = 0, differSerial = 0, sceneDiffer = 0, sceneLit = 0;
    for (size_t i = 0; i < atlasMap[0].size(); ++i)
    {
        covered += atlasMap[0][i] != 0x00FFFFFFu;
        differ += atlasMap[1].size() != atlasMap[0].size() || atlasMap[0][i] != atlasMap[1][i];
        differ += atlasMap[2].size() != atlasMap[0].size() || atlasMap[0][i] != atlasMap[2][i];
        differSerial += serialMap.size() != atlasMap[0].size() || serialMap[i] != atlasMap[0][i];
    }
    for (size_t i = 0; i < sceneMap[0].size(); ++i)
    {
        sceneLit += sceneMap[0][i] != 0;
        sceneDiffer += sceneMap[1].size() != sceneMap[0].size() || sceneMap[0][i] != sceneMap[1][i];
        sceneDiffer += sceneMap[2].size() != sceneMap[0].size() || sceneMap[0][i] != sceneMap[2][i];
    }
    std::printf("atlas %zu texels, %zu covered; replay vs fused 1 and fused 2: %zu differ; threaded vs serial frame: %zu; "
                "pass after the casters: %zu bytes differ\n", atlasMap[0].size(), covered, differ, differSerial, sceneDiffer);
    Check(!atlasMap[0].empty() && atlasMap[0].size() == atlasMap[2].size(), "atlas read back in all phases");
    Check(covered > 100000 || g_triScale < 1.0f, "the casters cover the atlas");
    Check(differSerial == 0, "threaded recording == serial recording (same atlas)");
    for (int ph = 0; ph < 3; ++ph)
        std::printf("%s phase: %d draws/cascade x 4 cascades, record %.3f ms/frame (wall; %s), "
                    "execute + present %.3f ms/frame, %d frames\n", kPhaseName[ph], g_drawsPerCascade,
            sumFrames[ph] ? sumRecord[ph] / sumFrames[ph] : 0.0, serial ? "one thread" : "4 threads in parallel", sumFrames[ph] ? sumRest[ph] / sumFrames[ph] : 0.0,
            sumFrames[ph]);
    if (bench)
    {
        std::printf("bench: %zu texels differ between the phases\n", differ);
        return 0;
    }
    const std::string log = ReadLog(root / "dsr_dlaa.log");
    if (!haveDll || log.empty())
    {
        std::printf("SKIP DLL checks: dsr_dlaa.dll / d3d11.dll proxy not next to the exe (or no log)\n");
        std::printf("%d checks, %d failed\n", g_checks, g_failed);
        return g_failed ? 1 : 3;
    }
    const bool drawHooks = log.find("Draw hook is active") != std::string::npos;
    Check(drawHooks, "DLL draw hooks active (DLAA device path initialised)");
    Check(log.find("[pshadow]") != std::string::npos && log.find("geometry shader ready") != std::string::npos,
        "point-shadow resources ready (sun two-sided needs them)");
    Check(MaxAfter(log, "back-face replays ") > 1000.0, "phase 0: back-face replays ran");
    Check(log.find("SunTwoSidedFused 1") != std::string::npos && log.find("SunTwoSidedFused 2") != std::string::npos,
        "live switches to SunTwoSidedFused=1 and =2 logged");
    Check(MaxAfter(log, "fused two-sided draws ") > 1000.0, "fused two-sided draws ran");
    Check(differ == 0, "atlas after both fused phases == atlas after the replay phase, every texel");
    Check(sceneLit > 1000 && sceneDiffer == 0,
        "the pass after the casters on the same context is unchanged in both fused phases (no GS left bound)");
    // Mode 2 keeps the GS bound: the last status line (all of it in phase 2) has far fewer binds than fused draws.
    {
        const size_t last = log.rfind("fused two-sided draws ");
        const double draws = last == std::string::npos ? 0.0 : std::atof(log.c_str() + last + 22);
        const size_t with = last == std::string::npos ? std::string::npos : log.find(" with ", last);
        const double binds = with == std::string::npos ? 1e30 : std::atof(log.c_str() + with + 6);
        std::printf("last status line: %.0f fused draws with %.0f GS binds\n", draws, binds);
        Check(draws > 1000.0 && binds * 2.0 < draws, "SunTwoSidedFused=2: GS kept bound across casters");
    }
    Check(Count(log, "[prof] window") >= 5, "profiler windows reported");
    Check(log.find("(between lists: immediate context") != std::string::npos, "profiler: between-lists row");
    Check(log.find("[imm]") != std::string::npos, "profiler: immediate-context rows marked");
    Check(log.find("ours: sun back-face replay") != std::string::npos, "profiler: back-face replay scope row");
    Check(log.find("cpu between GPU windows") != std::string::npos && log.find("cpu inside the GPU window") != std::string::npos,
        "profiler: cpu lines for both sets");
    Check(log.find("    draw hooks: ") != std::string::npos, "profiler: draw hooks counted");
    Check(log.find("sun pass recording by cascade") != std::string::npos, "profiler: cascade recording spans");
    Check(log.find("never resolved") == std::string::npos && log.find("OVERFLOW") == std::string::npos,
        "profiler: every query resolved");
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
