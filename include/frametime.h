#pragma once

#include <d3d11.h>
#include <dxgi.h>
#include <filesystem>
#include <string>

// Per-frame frametime recorder (2026-11-28). Inert unless dsr_frametime.ini [FrameTime] Enabled=1 (read at start).
// One CSV row per presented frame in dsr_frametime_<timestamp>.csv (written by a background thread, never on the
// render thread):
//   CPU: Present-to-Present interval, render-thread time (Present return to next Present), time blocked in Present;
//   GPU: frame time (end-stamp delta), busy (first ExecuteCommandList to Present), idle before the frame;
//   DXGI: PresentCount / SyncRefreshCount (frames actually shown late or repeated);
//   camera: rotation (deg) and movement (m) since the previous frame;
//   mod work: draws, sun-atlas draws, skipped draws, replays, hook ms (prof CPU counters, forced on while recording);
//   resource creation: pixel / vertex shaders, 2D textures, buffers created this frame (streaming hitches).
// Overlay=1 draws the frame index as a 16-bit black/white strip in the top-left corner of the back buffer, so the
// video's frames map to CSV rows exactly (and repeated / dropped video frames show).
//   [FrameTime]
//   Enabled=0
//   Overlay=1      ; frame-index strip in the video
//   Cell=12        ; strip cell size in pixels
//   SummaryEvery=600 ; frames between "[ft]" summary lines in dsrfix.log (0 = none)
namespace ft
{
using LogFn = void (*)(const std::string&);
using CameraFn = bool (*)(float position[3], float forward[3]);

enum class Ev : int
{
    PsCreate,
    VsCreate,
    TexCreate,
    BufCreate,
    SunCacheCapture,
    SunCacheRestore,
    PcubeStatic,
    PcubeDynamic,
    Count
};

void Configure(const std::filesystem::path& root, LogFn log, CameraFn camera, ID3D11Device* device);
bool Enabled();
void Count(Ev what);
// Before ExecuteCommandList on the immediate context (GPU busy start of the frame).
void OnExecute(ID3D11DeviceContext* context);
// Present hook, before the real Present (after the menu was drawn).
void OnPresent(IDXGISwapChain* swapChain, ID3D11DeviceContext* immediate);
// Right after the real Present returned.
void OnPresented(IDXGISwapChain* swapChain);
void Shutdown();
}
