// vol_harness: offline D3D11 device, shader compile from the implementer's files, textures, readback, timers.
#pragma once

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <functional>
#include <string>
#include <vector>

namespace vh
{
using Microsoft::WRL::ComPtr;

bool InitDevice(bool warp, D3D_FEATURE_LEVEL maxLevel = D3D_FEATURE_LEVEL_12_1);
void ShutdownDevice();
ID3D11Device* Dev();
ID3D11DeviceContext* Ctx();
D3D_FEATURE_LEVEL FeatureLevel();
std::string AdapterName();

bool ReadText(const std::string& path, std::string& out);
bool FileExists(const std::string& path);
// The GATE-0 HLSL as committed: the raw string `kGate0` in src/vol_probe.cpp. Empty if the markers moved.
std::string Gate0Source();

// Compiles HLSL text. includeDir resolves #include "..." (the implementer's shaders/vol directory).
ComPtr<ID3DBlob> Compile(const std::string& src, const std::string& name, const char* entry, const char* target,
    const std::vector<std::pair<std::string, std::string>>& defines = {}, const std::string& includeDir = {},
    std::string* errors = nullptr, UINT extraFlags = 0);

struct Tex2D
{
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    UINT w = 0, h = 0;
};
// texFmt is the resource format; srvFmt / rtvFmt the views (UNKNOWN = none). data may be null.
Tex2D MakeTex2D(UINT w, UINT h, DXGI_FORMAT texFmt, DXGI_FORMAT srvFmt, DXGI_FORMAT rtvFmt, const void* data, UINT pitch,
    bool uav = false);
// Reads back a 2D texture of 16-byte texels (R32G32B32A32_FLOAT) or 4-byte texels (R32_FLOAT etc.).
std::vector<float> ReadbackFloat4(ID3D11Texture2D* tex);
std::vector<float> ReadbackFloat1(ID3D11Texture2D* tex);
std::vector<uint32_t> ReadbackU32(ID3D11Texture2D* tex); // 4-byte texels, raw bits

ComPtr<ID3D11Buffer> MakeCB(UINT bytes);
void UpdateCB(ID3D11Buffer* cb, const void* data, UINT bytes);

// The game's s7: filter 0x94 (COMPARISON_MIN_MAG_LINEAR_MIP_POINT), address 4 (BORDER), cmp 5 (GREATER), border 0,
// lod 0..0 (dsr_dlaa.log "s7 filter 0x94 addr 4/4 cmp 5 border 0,0,0,0 lod 0..0").
ComPtr<ID3D11SamplerState> GameShadowSampler();

// Full-screen VS + PS draw into rtv (viewport = w x h), no blend.
void DrawFullscreen(ID3D11VertexShader* vs, ID3D11PixelShader* ps, ID3D11RenderTargetView* rtv, UINT w, UINT h,
    ID3D11BlendState* blend = nullptr);

// GPU timestamp pair around a lambda; returns ms (averaged over `reps`).
double TimeGpu(int reps, const std::function<void()>& work);
}
