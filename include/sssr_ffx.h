#pragma once

#include <DirectXMath.h>
#include <d3d11.h>
#include <string>

// AMD FidelityFX SSSR 1.5 (SDK v1.1.4, MIT) passes ported to D3D11 compute. Runs on the immediate context at the TAA
// evaluate point; the caller saves and restores pipeline state.
namespace sssr::ffx
{
struct Settings
{
    float roughnessThreshold = 0.2f;     // linear roughness (perceptual^2) below which rays are traced
    float depthBufferThickness = 0.05f;  // view-space units (~metres) a hit may lie behind the depth surface
    UINT maxTraversalIntersections = 128;
    UINT minTraversalOccupancy = 4;
    UINT mostDetailedMip = 0;
    UINT samplesPerQuad = 1;
    UINT dsrFlags = 0;  // 1 strict hit, 2 grazing clamp, 4 mirror rays (debug)
};

// DirectXMath (row-vector) matrices from the game's TAA constants.
struct Camera
{
    DirectX::XMFLOAT4X4 clipToWorld;    // unjittered, camera-relative world
    DirectX::XMFLOAT4X4 projection;     // view -> clip (D3D, depth 0..1, non-inverted)
    DirectX::XMFLOAT4X4 clipToPrevClip; // current clip -> previous frame clip
    DirectX::XMFLOAT3 position{};       // absolute camera position (camera-relative world = absolute - position)
    DirectX::XMFLOAT2 jitterPx{};       // subpixel jitter this frame was rendered with: image shift in pixels, x right / y down (0 = none)
};

struct Inputs
{
    ID3D11ShaderResourceView* color = nullptr;    // lit scene (TAA input), R11G11B10
    ID3D11ShaderResourceView* depth = nullptr;    // scene depth, R24_UNORM_X8
    ID3D11ShaderResourceView* gbuffer = nullptr;  // RGBA16F: world normal xyz, perceptual roughness w
    ID3D11ShaderResourceView* environment = nullptr; // per-pixel fallback radiance (null = black)
    ID3D11ShaderResourceView* objectMotion = nullptr;  // game TAA motion buffer: dynamic objects pass rays through (null = off)
    ID3D11Texture2D* motion = nullptr;  // full motion vectors (core.cpp), R16G16 UV units, prev_uv = uv + mv (null = none)
    bool denoise = true;                // run the FFX reflection denoiser (reproject, prefilter, resolve temporal)
    bool keepRaw = false;               // keep a copy of the raw intersection result for RawRadiance()
    UINT width = 0, height = 0;
    Camera camera{};
};

using LogFn = void (*)(const std::string&);

// Classify + trace. Returns false (and logs once) when resources or shaders could not be created.
bool Trace(ID3D11DeviceContext* context, const Inputs& in, const Settings& settings, LogFn log);
// Final result of the last Trace (denoised when Inputs::denoise): rgb radiance, or null.
ID3D11ShaderResourceView* Radiance();
// Raw intersection result of the last Trace (rgb radiance, a = ray length) when Inputs::keepRaw, else null.
ID3D11ShaderResourceView* RawRadiance();
// Denoiser sample count written this frame (0..32 accumulated samples), or null when not denoising.
ID3D11ShaderResourceView* SampleCount();
}
