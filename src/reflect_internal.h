#pragma once

// Shared between reflect_recon.cpp, reflect_scale.cpp and reflect_clip.cpp (not for other modules).
#include <d3d11.h>
#include <cstddef>
#include <string>

namespace reflect
{
// reflect_recon.cpp
// Last CPU write of `buffer` on THIS context (small buffers always; a prefix of larger ones while capturing or while
// the context has the reflection pass bound). No cross-context fallback.
bool ReadContextCb(ID3D11DeviceContext* context, ID3D11Buffer* buffer, void* out, size_t bytes);
bool VertexShaderClips(ID3D11VertexShader* shader); // declares SV_ClipDistance
// Small buffer: this context's last write, else the last write on any context (*fromContext tells which).
bool ReadSmallCb(ID3D11DeviceContext* context, ID3D11Buffer* buffer, void* out, size_t bytes, bool* fromContext);
void DropContextLarge(ID3D11DeviceContext* context); // forget large-buffer prefixes written on this context
bool CameraPosition(float out[3]);                  // core's absolute scene camera

// reflect_scale.cpp
// A clip-enabled draw (ClipPlaneEnabled == 1) landed in the candidate pair bound on this context: from now on that
// pair is the planar reflection and gets substituted. Other RGBA16F + same-size depth pairs (the game's half-res
// effects pass) are never swapped.
void ConfirmReflection(ID3D11DeviceContext* context);

// reflect_clip.cpp
void NoteReflectionBound(ID3D11DeviceContext* context, bool bound); // from FilterTargets, every target bind
bool ReflectionBound(ID3D11DeviceContext* context);
void ConfigureClip(const wchar_t* ini, void (*log)(const std::string&));
void OnPresentClip();
void ReloadClip(); // every 120 presents: ClipOffset, DefaultOffset, StepCm, [Offsets]
}
