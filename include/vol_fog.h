#pragma once

#include <d3d11.h>
#include <filesystem>
#include <string>

// Volumetric fog (internal to the vol module; docs/vol-fog.md). Called by src/vol_probe.cpp at the TAA point.
namespace vol::fog
{
using LogFn = void (*)(const std::string&);

// Light data of the frame, taken from the probe's capture (a cascaded lit draw's $Globals + t7/s7).
struct Light
{
    bool valid = false;           // validated capture: unit ShadowLightDir, non-zero matrices, t7 + s7 bound
    float dir[3]{};               // ShadowLightDir (direction the light travels)
    float mtx[16][4]{};           // 4 cascades x 4 rows
    float clamp[4][4]{};
    float splits[4]{};
    float param[4]{};             // ShadowMapParam
    float shadowColor[4]{};
    float fogCol[4]{};            // 0 when the program has no FogCol
    float lsSun[4]{};             // LsSunColor
    float powExp = 1.0f;          // shadow-rate exponent (.z), GATE-0 only
    float exposure = 1.0f;        // family A cb0[88].x
    bool hasExposure = false;
    float autoExposure = -1.0f;   // family A cb0[91].x (t6 auto-exposure switch; log only), -1 = not read
    bool hasFogCol = false, hasLsSun = false;
    // Light bank (family A $Globals, always written whole): cb0[3] EnvDifMapMulCol, cb0[5] SpcLightVec, cb0[6]
    // SpcLightCol (the bank's specular = sun light), cb0[7] / cb0[8] HemAmbCol_u / _d. The fog's sun colour source.
    float envDif[4]{}, spcVec[4]{}, spcCol[4]{}, hemUp[4]{}, hemDown[4]{};
    bool hasBank = false;
    // Frame-wide ShadowColor over all cascaded lit draws executed before the TAA this frame (sunless rule).
    uint32_t frameCascaded = 0;      // 0 = not available (use shadowColor of the capture)
    float frameShadowRgbMax = 0.0f;  // max over draws of max(ShadowColor.rgb)
    float frameShadowWFrac = 0.0f;   // fraction of draws with ShadowColor.w > 0.01
    ID3D11ShaderResourceView* atlas = nullptr;  // not owned
    ID3D11SamplerState* cmp = nullptr;          // not owned
};

// TAA camera of the frame being resolved: core's unjittered clip -> world (eye-relative, DirectXMath row-vector
// layout) and the absolute eye.
struct View
{
    const float* clipToWorld = nullptr;
    const float* eyeAbs = nullptr;
};

void Configure(LogFn log);
// (Re)reads the fog keys of [Vol] in the ini and logs them.
void LoadSettings(const std::filesystem::path& ini);
bool FogEnabled();

// Runs inject / integrate / composite into `color` (debug modes 4..6 replace the composite). captureResidual is
// the probe's capture-vs-TAA view row residual for this frame (-1 = not measured), used for diagnostics only.
void Evaluate(ID3D11DeviceContext* context, ID3D11Texture2D* color, const D3D11_TEXTURE2D_DESC& colorDesc,
    ID3D11ShaderResourceView* depth, const View& view, const Light& light, int debugMode, float captureResidual);

// GATE-0 debug view (modes 1..3). Returns an empty string on success, else why it was skipped.
std::string DrawGate0(ID3D11DeviceContext* context, ID3D11Texture2D* color, const D3D11_TEXTURE2D_DESC& colorDesc,
    ID3D11ShaderResourceView* depth, const View& view, const Light& light, int mode);

// Tells the fog its history is stale (the frame skipped the fog, e.g. a GATE-0 mode or effects off).
void Skipped();
}
