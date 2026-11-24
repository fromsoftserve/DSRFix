// The CAS hook in src/tonemap.cpp, offline: cas_hook_test [warp]   (exit 0 = pass)
// Links the real src/tonemap.cpp + src/cas.cpp and drives them the way core.cpp does:
// tonemap::OnPSSetShader(context, hash) after each PS bind, a tonemap::DrawScope around each draw. The "game"
// records on a DEFERRED context with the tonemap module idle (no dsr_tonemap.ini: Recon 0, neutral settings):
//   bind (ColAdj hash) -> draw -> second draw without a re-bind -> unrelated PS bind + draw
// and the list is executed on the immediate context. Checks:
//   - Sharpness 0.5: exactly one CAS pass, the target equals cas::Apply's output on the same image (cas_test checks
//     that output against the CPU reference), the game's PS / RTV / viewport are bound again after the scope;
//   - Sharpness 0 (dsr_taa.ini): no pass, target byte-identical;
//   - a non-ColAdj program: no pass.
// Not covered: the DLL's own hooks re-entering tonemap::OnPSSetShader from the CAS pass's binds (cas::InPass guard);
// the game itself.
#include "cas.h"
#include "tonemap.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <windows.h>
#include <wrl/client.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#pragma comment(lib, "d3dcompiler.lib")

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace
{
int g_fail = 0;
void Check(bool ok, const std::string& what)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok)
        ++g_fail;
}
void LogSink(const std::string& s) { std::printf("  log: %s\n", s.c_str()); }
bool NoConstants(ID3D11Buffer*, void*, size_t) { return false; }

// FRPG_Fil_HDR_PBL_ColAdj's DXBC checksum (tonemap.cpp kKindHashes[kColAdj]).
const std::array<uint8_t, 16> kColAdj = { 0xac, 0x68, 0xbb, 0xad, 0xfa, 0x6b, 0xb6, 0x4b, 0xa0, 0x8b, 0x38, 0x3c, 0xc3,
    0x3a, 0xc0, 0x17 };
const std::array<uint8_t, 16> kOther = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };

const char kGameShaders[] = R"(
void vs(uint id : SV_VertexID, out float4 pos : SV_Position)
{
    float2 uv = float2((id << 1) & 2, id & 2);
    pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}
float4 ps(float4 pos : SV_Position) : SV_Target { clip(-1.0); return 0; } // the "game draw": writes nothing
)";

struct Game
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> imm, def;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps, ps2;
};

std::vector<uint8_t> Image(int w, int h)
{
    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
    uint32_t seed = 777;
    for (auto& b : px)
    {
        seed = seed * 1664525u + 1013904223u;
        b = static_cast<uint8_t>(seed >> 24);
    }
    return px;
}

ComPtr<ID3D11Texture2D> Target(Game& g, int w, int h, const std::vector<uint8_t>& img)
{
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{ img.data(), static_cast<UINT>(w * 4), 0 };
    ComPtr<ID3D11Texture2D> t;
    g.device->CreateTexture2D(&d, &init, &t);
    return t;
}

std::vector<uint8_t> Read(Game& g, ID3D11Texture2D* tex)
{
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> st;
    g.device->CreateTexture2D(&d, nullptr, &st);
    g.imm->CopyResource(st.Get(), tex);
    std::vector<uint8_t> out(static_cast<size_t>(d.Width) * d.Height * 4);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(g.imm->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m)))
    {
        for (UINT y = 0; y < d.Height; ++y)
            std::memcpy(&out[static_cast<size_t>(y) * d.Width * 4], static_cast<uint8_t*>(m.pData) + y * m.RowPitch, d.Width * 4);
        g.imm->Unmap(st.Get(), 0);
    }
    return out;
}

// The game's frame on the deferred context, as core.cpp's hooks would report it.
void RecordFrame(Game& g, ID3D11RenderTargetView* rtv, int w, int h, const std::array<uint8_t, 16>& hash,
    bool& stateOk)
{
    ID3D11DeviceContext* c = g.def.Get();
    c->OMSetRenderTargets(1, &rtv, nullptr);
    const D3D11_VIEWPORT vp{ 0, 0, float(w), float(h), 0, 1 };
    c->RSSetViewports(1, &vp);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(g.vs.Get(), nullptr, 0);
    c->PSSetShader(g.ps.Get(), nullptr, 0);
    tonemap::OnPSSetShader(c, &hash); // PSSetShaderHook
    {
        tonemap::DrawScope scope(c); // DrawHook
        c->Draw(3, 0);
    }
    ComPtr<ID3D11PixelShader> ps;
    c->PSGetShader(&ps, nullptr, nullptr);
    ComPtr<ID3D11RenderTargetView> r;
    c->OMGetRenderTargets(1, &r, nullptr);
    UINT n = 1;
    D3D11_VIEWPORT v2{};
    c->RSGetViewports(&n, &v2);
    stateOk = ps.Get() == g.ps.Get() && r.Get() == rtv && std::memcmp(&v2, &vp, sizeof(vp)) == 0;
    {
        tonemap::DrawScope scope(c); // a second draw with the same program bound (no re-bind): no second pass
        c->Draw(3, 0);
    }
    c->PSSetShader(g.ps2.Get(), nullptr, 0);
    tonemap::OnPSSetShader(c, &kOther); // the HUD's program
    {
        tonemap::DrawScope scope(c);
        c->Draw(3, 0);
    }
    ComPtr<ID3D11CommandList> list;
    c->FinishCommandList(FALSE, &list);
    g.imm->ExecuteCommandList(list.Get(), FALSE);
}

void WriteIni(const fs::path& p, const char* text)
{
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    o << text;
}
}

int main(int argc, char** argv)
{
    const bool warp = argc > 1 && std::string(argv[1]) == "warp";
    Game g;
    const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    if (FAILED(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &fl, 1,
            D3D11_SDK_VERSION, &g.device, nullptr, &g.imm)) ||
        FAILED(g.device->CreateDeferredContext(0, &g.def)))
    {
        std::printf("FAIL device\n");
        return 2;
    }
    ComPtr<ID3DBlob> vsb, psb, err;
    D3DCompile(kGameShaders, sizeof(kGameShaders) - 1, "game", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vsb, &err);
    D3DCompile(kGameShaders, sizeof(kGameShaders) - 1, "game", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &psb, &err);
    g.device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g.vs);
    g.device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g.ps);
    g.device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g.ps2);

    const fs::path root = fs::temp_directory_path() / "cas_hook_test_root";
    fs::create_directories(root);
    fs::remove(root / "dsr_tonemap.ini"); // tonemap idle: Recon 0, neutral
    WriteIni(root / "dsr_taa.ini", "[CAS]\r\nSharpness=0.5\r\n");
    tonemap::Configure(root, &LogSink, &NoConstants); // also configures cas (the hook's first line)

    const int w = 160, h = 90;
    const std::vector<uint8_t> img = Image(w, h);

    // Expected: cas::Apply on the immediate context (checked against the CPU reference by cas_test).
    ComPtr<ID3D11Texture2D> ref = Target(g, w, h, img);
    ComPtr<ID3D11RenderTargetView> refRtv;
    g.device->CreateRenderTargetView(ref.Get(), nullptr, &refRtv);
    cas::Apply(g.imm.Get(), refRtv.Get(), 0.5f, 0);
    const std::vector<uint8_t> expected = Read(g, ref.Get());
    g.imm->ClearState();

    // Sharpness 0.5, ColAdj.
    {
        ComPtr<ID3D11Texture2D> t = Target(g, w, h, img);
        ComPtr<ID3D11RenderTargetView> rtv;
        g.device->CreateRenderTargetView(t.Get(), nullptr, &rtv);
        const uint64_t n = cas::PassCount();
        bool stateOk = false;
        RecordFrame(g, rtv.Get(), w, h, kColAdj, stateOk);
        const std::vector<uint8_t> out = Read(g, t.Get());
        Check(cas::PassCount() - n == 1, "Sharpness 0.5, deferred context, tonemap idle: exactly one CAS pass for "
                                         "ColAdj + a second draw + a HUD draw");
        Check(out == expected && out != img, "the target equals cas::Apply's output (sharpened)");
        Check(stateOk, "after the scope the game's PS, RTV and viewport are bound again");
    }
    // A non-ColAdj program.
    {
        ComPtr<ID3D11Texture2D> t = Target(g, w, h, img);
        ComPtr<ID3D11RenderTargetView> rtv;
        g.device->CreateRenderTargetView(t.Get(), nullptr, &rtv);
        const uint64_t n = cas::PassCount();
        bool stateOk = false;
        RecordFrame(g, rtv.Get(), w, h, kOther, stateOk);
        Check(cas::PassCount() == n && Read(g, t.Get()) == img, "another program: no pass, target untouched");
    }
    // Sharpness 0 via the ini, picked up live.
    {
        Sleep(20);
        WriteIni(root / "dsr_taa.ini", "[CAS]\r\nSharpness=0\r\n");
        for (int i = 0; i < 15; ++i)
            tonemap::OnPresent(g.imm.Get());
        ComPtr<ID3D11Texture2D> t = Target(g, w, h, img);
        ComPtr<ID3D11RenderTargetView> rtv;
        g.device->CreateRenderTargetView(t.Get(), nullptr, &rtv);
        const uint64_t n = cas::PassCount();
        bool stateOk = false;
        RecordFrame(g, rtv.Get(), w, h, kColAdj, stateOk);
        Check(!cas::Active() && cas::PassCount() == n && Read(g, t.Get()) == img,
            "Sharpness=0 written, tonemap::OnPresent x15: no pass, target byte-identical");
    }
    fs::remove(root / "dsr_taa.ini");
    std::printf("%s: %d failure(s)\n", g_fail ? "FAILED" : "ALL PASSED", g_fail);
    return g_fail ? 1 : 0;
}
