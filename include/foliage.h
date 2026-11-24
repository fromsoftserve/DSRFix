#pragma once
// Foliage mode: per-map-piece wind sway, tuned in game (Developer tab -> "Foliage mode" window).
//
// Shader side (dsrr shader mod/metal_roughness_patch/wind_patch.py): every FRPG_*Wind* vertex shader declares VS b5,
// 8 float4. Unbound it reads zero and the shader is vanilla. Per draw this module binds its own b5:
//   c0 = W0 multiplier - 1  (W0 = gVC_WindParam_0: dir.x, dir.z, speed, prevSpeed)
//   c1 = W0 addend
//   c2 = W1 multiplier - 1  (W1 = gVC_WindParam_1: time, strength, verticality, phase scale)
//   c3 = W1 addend
//   c4 = highlight colour * h, c5.x = -h (vertex colour lerps to the highlight)
// Every pass of the piece (colour, depth, shadow, velocity) gets the same block, so its shadow and motion vectors
// follow the leaves.
//
// A piece = one draw of a patched VS: hash of its vertex buffer's initial data + offset + index range (stable across
// sessions). Saved per map in dsr_foliage.ini: [mAA_BB] <16 hex key>=speed,strength,vert,phase,timeOffset,
// dirOverride,angleDeg,dirScale. Lookup ignores the section (a neighbouring map's pieces can draw here).
// [Foliage] Enabled (1), Recon (1: log every new piece once), NextKey / PrevKey (vk, default ] and [).

#include <d3d11.h>

#include <cstdint>
#include <filesystem>
#include <string>

namespace foliage
{
using LogFn = void (*)(const std::string&);
using ConstantsFn = bool (*)(ID3D11Buffer* buffer, void* out, size_t bytes); // core ConstantSnapshot

void Configure(const std::filesystem::path& root, LogFn log, ConstantsFn constants);
// After lights::HookDevice: hooks CreateBuffer itself unless the lights module already did (it then forwards).
void HookDevice(ID3D11Device* device, bool createBufferOwnedElsewhere);

// Forwarded from the hooks other modules own.
void OnCreateVertexShader(ID3D11VertexShader* shader, const void* bytecode, size_t length); // reflect_recon.cpp
void OnCreateBuffer(const D3D11_BUFFER_DESC* desc, const D3D11_SUBRESOURCE_DATA* initial, ID3D11Buffer* buffer);
void OnCreateInputLayout(const D3D11_INPUT_ELEMENT_DESC* elements, UINT count, ID3D11InputLayout* layout); // rc_voxel
void OnVSSetShader(ID3D11DeviceContext* context, ID3D11VertexShader* shader); // core.cpp VSSetShader hook

// core.cpp draw hooks, before DrawCommon (thread-local; read by DrawScope).
void SetDrawArgs(bool indexed, UINT count, UINT start, INT baseVertex, UINT instances);

// In DrawCommon, before the shadow replays: binds b5 for a tuned or highlighted piece, restores the slot after.
class DrawScope
{
public:
    explicit DrawScope(ID3D11DeviceContext* context);
    ~DrawScope();
    DrawScope(const DrawScope&) = delete;
    DrawScope& operator=(const DrawScope&) = delete;

private:
    ID3D11DeviceContext* m_context = nullptr;
    ID3D11Buffer* m_restore = nullptr;
};

void OnPresent(); // present thread: hotkeys, piece list, periodic log
} // namespace foliage
