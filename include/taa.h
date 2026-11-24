#pragma once

#include <d3d11.h>
#include <cstdint>
#include <filesystem>
#include <string>

// New TAA resolve at the game's FRPG_Fil_ResolveTAA draw (route A, docs/taa-contract.md). CAS sharpening is not
// here: it runs after the final tonemap (src/cas.cpp, dsr_taa.ini [CAS], placement ruling 2026-11-23).
// dsr_taa.ini [TAA], re-read every 30 presents and on menu writes:
//   Mode=1                 ; 0 = the game's TAA (unjittered, as vanilla), 1 = the new resolve (jittered, default)
//   Blend=0.06             ; minimum current-frame weight
//   Clip=1.0               ; variance clip width
//   HistorySharpness=1.0   ; history resampling sharpness (bilinear .. Catmull-Rom)
//   AntiFlicker=0.5        ; luma-weighted blend strength
//   UnjitterObjectMotion=1 ; subtract the jitter baked into the game's object motion vectors
//   JitterPhases=8         ; Halton(2,3) length, 4..32
//   JitterScale=1.0        ; jitter amplitude 0..1
//   Debug=0                ; resolve debug view 0..3
// DLAA ([DLAA] Enabled=1 / F9) wins: nothing here runs while it is on.
namespace taa
{
using LogFn = void (*)(const std::string&);

void Configure(const std::filesystem::path& root, LogFn log);
void HookDevice(ID3D11Device* device); // creates our states lazily on this device
void OnPresent();                      // live ini reload
void RequestReload();                  // menu write

// Settings as read (cheap atomics; safe from any thread).
bool ModeNew();          // Mode == 1 and the resolve program exists
bool WantsJitter();      // ModeNew() and JitterScale > 0
uint32_t JitterPhases();
float JitterScale();
bool WantsSplit();       // ModeNew(): needs the native pre-TAA split / execute hook

// Plan for one TAA draw, made at record time (deferred or immediate context).
struct Plan
{
    bool resolve = false;  // our PS replaces the game's (false = the game's TAA as is)
    int read = -1;         // history index read (t5)
    int write = -1;        // history index written
    uint64_t seq = 0;
    UINT width = 0, height = 0;
};

// Callbacks into core.cpp: the original (unhooked) PSSetShader and the game's draw.
struct DrawHooks
{
    void (*setPs)(void* user, ID3D11DeviceContext* context, ID3D11PixelShader* shader);
    void (*draw)(void* user);
    void* user;
};

// At the game TAA draw with DLAA off: decides what runs and validates the bindings. resolve false = vanilla.
Plan MakePlan(ID3D11DeviceContext* context, uint64_t seq);
// Issues the draw (substituted or vanilla) for `plan`, restoring the state it touched.
void Draw(ID3D11DeviceContext* context, const Plan& plan, const DrawHooks& hooks);

// Writes our b1 constants for `plan`. Immediate context right before the draw executes (split lists), or the
// recording context itself (no split / immediate draw). jitter = pixels as rendered; applied = jitter was in the frame.
void WriteConstants(ID3D11DeviceContext* context, const Plan& plan, float jitterX, float jitterY, bool applied);

// DLAA ran this frame (our history is stale when Mode 1 comes back).
void NoteDlaaFrame();
} // namespace taa
