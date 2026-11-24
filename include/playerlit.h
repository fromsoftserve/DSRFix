#pragma once
// Player light boost (2026-11-23; "dsrr shader mod/metal_roughness_patch/playerlit_patch.py").
//
// The player, enemies and objects share the LightBank row of the collision they stand on (light_match/ makes that
// row equal the map's). To make the player stand out a little, every patched lit program (FRPG_Phn_ / FRPG_Gst_)
// ends with
//     o0.rgb = lerp(c, (L + Saturation * (c - L)) * Boost, cb3[0].x)       L = luminance(c)
// and this module binds PS b3 = (1, Boost, Saturation, 0) around each draw it classifies as the player's, leaving
// b3 unbound (reads 0 = unchanged) for every other draw.
//
// Player draw: the VS has the FLVER $Globals (cb0 >= 2288 bytes, gVC_LocalWorldMtxArray at byte 448) and bone
// matrix 0's translation lies within Radius (horizontal) / -1 .. +2.5 m (vertical) of the player's position
// (mapdetect::PlayerWorldPosition, read once per present). A skin matrix's translation stays near the model
// origin, so body, armour, weapon and shield parts all pass. The matrices output camera-relative world (what
// gVC_WorldViewClipMtx takes, docs/rc-tracer.md), so the test adds the camera position (Frame=1 = absolute).
//
// dsr_lights.ini [PlayerLit], re-read live (write time checked every 30 presents):
//   Enabled=1        ; 0 = never bind b3 (vanilla output everywhere)
//   Boost=1.25       ; diffuse + specular multiplier for the player
//   Saturation=0.8   ; 1 = unchanged colour, 0 = grey
//   Radius=1.2       ; metres, horizontal, around the player position
//   Debug=0          ; 1 = Boost 3, Saturation 0 (player draws obvious grey-white) to check the classification
//   Frame=2          ; bone matrix frame: 2 = camera-relative (default), 1 = absolute world
// Log: "[playerlit] ..." every 600 presents: player draws flagged (skinned / not), matches per frame, candidates, nearest
// miss, player and camera position.
#include <d3d11.h>
#include <filesystem>
#include <string>

namespace playerlit
{
using LogFn = void (*)(const std::string&);
using SnapshotFn = bool (*)(ID3D11Buffer* buffer, void* out, size_t bytes);
using CameraFn = bool (*)(float out[3]);

void Configure(const std::filesystem::path& root, LogFn log, SnapshotFn snapshot, CameraFn camera);
// Present thread: player position, ini re-read, periodic log line.
void OnPresent();

// Binds b3 for a player draw; the destructor restores the previous b3.
class DrawScope
{
public:
    explicit DrawScope(ID3D11DeviceContext* context);
    ~DrawScope();
    DrawScope(const DrawScope&) = delete;
    DrawScope& operator=(const DrawScope&) = delete;

private:
    ID3D11DeviceContext* context_ = nullptr;
    ID3D11Buffer* restore_ = nullptr;
};

// --- shared with tools/playerlit_test ---------------------------------------------------------------------------
// 0 = no, 1 = matches as absolute world, 2 = as camera-relative, 3 = both.
int Classify(const float bone0Translation[3], const float player[3], const float camera[3], float radius);
} // namespace playerlit
