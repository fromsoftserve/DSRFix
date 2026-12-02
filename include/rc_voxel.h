#pragma once
// Split RC tracer: voxel clipmap (docs/rc-tracer.md). CPU mirror of shaders/rc/rc_voxel_common.hlsl and
// rc_voxel_frame.hlsl, voxel resources, caster replay and lit-pass sampling (src/rc_voxel.cpp).
//
// GPU layouts (all raw buffers, R32_TYPELESS views; FL 11.0 has no typed UAV loads beyond R32):
//   RcVoxOcc (t8)   per level kLevelWords uint words; word = one 4x4x2 brick of 32 voxels.
//                   word(level, t) = level * 65536 + ((t.z >> 1) * 32 + (t.y >> 2)) * 32 + (t.x >> 2)
//                   bit(t) = ((t.z & 1) * 4 + (t.y & 3)) * 4 + (t.x & 3), t = absVoxel & 127 (toroidal)
//   RcVoxRad (t9)   per level 128^3 uint2, index(level, t) = level * 128^3 + (t.z * 128 + t.y) * 128 + t.x
//                   .x RGB R11G11B10 (scene-colour units), .y aux: 0-11 oct normal, 12-15 injection confidence
//                   (0 = never seen), 16-23 sun visibility * 255, 24 sun valid, 25 normal from occupancy gradient
//   RcLightList (t14) uint4 header (count, referenced, 0, 0) + up to 64 x 48 B: float4 pos.xyz (camera-relative) +
//                   attenuation scale, float4 rgb + radius, uint4 (t18 slot, tag channel or ~0, 0, 0)
//   RcHiZ (t12)     Texture2D R32_FLOAT, full mip chain, min device depth, characters = 1 (rays pass through)

#include <d3d11_3.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

namespace rcv
{
using Microsoft::WRL::ComPtr;

inline constexpr uint32_t kRes = 128;
inline constexpr uint32_t kMaxLevels = 4;
inline constexpr uint32_t kLevelWords = 65536;
inline constexpr uint32_t kLevelVoxels = kRes * kRes * kRes;
inline constexpr int32_t kSnap = 8;
inline constexpr uint32_t kLightListMax = 64;
inline constexpr uint32_t kLightListBytes = 16 + kLightListMax * 48;
inline constexpr uint32_t kLightTagMagic = 0x564c4352; // 'RCLV' at t18 byte 44; byte 40 = channel 0..kTagChannels-1
// 'PLAO' at t18 byte 44 of the player light; byte 40 = unorm16 diffuse | unorm16 specular << 16 AO strengths
// ([AO] PlayerLight / PlayerLightSpec in dsr_rc.ini; = playerao_patch.py MAGIC)
inline constexpr uint32_t kPlayerAoMagic = 0x4f414c50;
// Tag channels (2026-11-22: 8 for the cube shadows; the voxel lit-shadow mask uses channels 0..3 only).
inline constexpr int kTagChannels = 8;

// RcTrFrame.w flags (rc_voxel_common.hlsl RcTrFlag*).
enum TraceFlag : uint32_t
{
    kFlagVoxels = 1, kFlagCharsPass = 2, kFlagOutsideExit = 4, kFlagInjectOcc = 8, kFlagCarve = 16, kFlagSun = 32,
    kFlagPoint = 64, kFlagVerifyMiss = 128, kFlagLights = 256, kFlagStats = 512,
};

// cbuffer RcVoxel (b2), rc_voxel_frame.hlsl.
struct VoxelConstants
{
    int32_t origin[4][4];     // absolute voxel coordinate of each level's corner, w = 128
    float size[4];            // x level-0 voxel size, y level count, z reset, w conservative raster
    float originRel[4][4];    // camera-relative corner (CPU double), w = voxel size
    float sunDir[4];          // towards the sun, w = valid
    float sunColor[4];        // gamma-space light units
    uint32_t lightInfo[4];
    float reserved[4][4];
    int32_t oldOrigin[4][4];  // previous origins (CSVoxelClear)
    float screen[4];          // thickness min, thickness scale, min tMin, backoff extra
    float voxel[4];           // cone ratio, self-skip voxels, carve margin, carve margin scale
    float shade[4];           // unseen albedo, ambient, exposure, gamma
    float sky[4];             // MISS radiance rgb, w injection min blend
    uint32_t steps[4];        // Hi-Z iterations, voxel steps, shadow steps, max lights per hit
    uint32_t frame[4];        // frame, update first word, update word count, flags
    uint32_t debug[4];        // view, level, Hi-Z mips, lit-shadow steps
};
static_assert(sizeof(VoxelConstants) == 432 && sizeof(VoxelConstants) <= 512);

// Per-deferred-context cbuffer (b0 of the voxelizer GS): camera in level-0 voxel units. 32 bytes on purpose (core's
// jitter matcher only inspects constant buffers of 80 bytes or more).
struct CasterCamera
{
    int32_t cell[4];
    float frac[4];
};
static_assert(sizeof(CasterCamera) == 32);

// dsr_rc_trace.ini [RCTrace], see docs/rc-tracer.md §10.
struct Settings
{
    bool loaded = false;
    bool enabled = true;
    bool voxels = true;
    uint32_t levels = 4;
    float voxelSize = 0.25f;
    // Replay, ReplaySpread, ReplayStride and CascadeMask are re-read about every 120 frames (live). A caster draw is
    // replayed when its cascade is in the mask, cascade % spread == frame % spread, and (its index among this
    // context's draws of that cascade + frame / spread) % stride == 0: every draw about once per spread x stride
    // frames, at 1 / (spread x stride) of the cost of replaying every draw (2026-11-21: replaying one whole cascade
    // per frame, spread 4 stride 1, was the Undead Burg slowdown).
    bool replay = true;
    uint32_t replaySpread = 1;
    uint32_t replayStride = 32;
    uint32_t cascadeMask = 15;
    int alphaCasters = 0;          // caster draws with a game PS (alpha-tested): 0 skip, 1 thin (centre raster, no
                                   // dilation), 2 solid (as opaque)
    bool skipSkinned = true;       // skip casters whose input layout has BLENDWEIGHT (characters)
    int skipVsCbSlot = -1;
    uint32_t skipVsCbMinBytes = 0;
    float casterCameraLead = 0.0f;
    bool conservative = true; // use conservative rasterization when the device supports it (FL 11.3+ caps)
    bool inject = true;
    bool injectOccupancy = true;
    float injectOccMinDistance = 40.0f; // inject marks occupancy only beyond this view distance (replay covers nearer)
    float injectAlpha = 0.1f;
    uint32_t updateFrames = 32;
    bool carve = true;
    float carveMargin = 0.05f;
    float carveMarginScale = 0.02f;
    float resetDistance = 50.0f;
    bool charactersPass = true;
    uint32_t hizIterations = 64;
    float thicknessMin = 0.15f;
    float thicknessScale = 0.03f;
    float minTMin = 0.02f;
    float backoffExtra = 0.0f;
    uint32_t voxelSteps = 96;
    float coneRatio = 0.08f;
    float selfSkip = 1.5f;         // voxels of the start level ignored along the ray
    float normalOffset = 1.5f;     // voxel-ray / shadow-ray start offset along the surface normal (start-level voxels)
    float shadowCone = 0.02f;      // cone ratio of visibility rays (sun, point lights)
    float lightClearRadius = 0.75f; // metres around a point light not tested for occlusion
    bool outsideIsExit = false;
    bool verifyScreenMiss = false;
    uint32_t shadowSteps = 48;      // visibility rays at unseen voxel hits (deposit); exhausted counts as lit
    uint32_t sunCacheSteps = 48;    // CSVoxelUpdate sun cache
    float sunCacheCone = 0.06f;     // CSVoxelUpdate sun cache cone (coarser than ShadowCone: cheaper, low-frequency)
    uint32_t leadSkip = 2;          // voxels of a leading occupied run ignored (embedded start), see rc-tracer.md
    uint32_t maxLightsPerHit = 4;
    bool sun = true;
    float sunColor[3] = { 1.0f, 1.0f, 1.0f };
    float sunIntensity = 1.0f;
    bool sunDirOverride = false;
    float sunDir[3] = { 0.0f, 1.0f, 0.0f };
    bool pointLights = true;
    float unseenAlbedo = 0.35f;
    float ambient = 0.05f;
    float exposure = 1.0f;
    float gamma = 2.2f;
    float sky[3] = { 0.0f, 0.0f, 0.0f };
    bool litShadows = false;
    // ExcludePlayerLight (default 1): never tag the player-attached light (it sits in the character, which is not
    // voxelized, so its shadow rays start inside whatever the character overlaps). Recon 2026-11-19: slot 0, radius 5,
    // atten w 0.25, flag p32 = 1, 2-4 m from the third-person camera (bonfires: radius 5, w 0.2, p32 1).
    bool excludePlayerLight = true;
    // DisablePlayerLight (default 1, user request 2026-11-22): zero the player light's colour in lightParamBuffer,
    // so it lights nothing (game shaders and the tracer). Same detection as ExcludePlayerLight.
    // [RCTrace] PlayerLightStrength (RGB scale, live, works with GI off) is not in Settings: rc_voxel.cpp
    // ScalePlayerLight reads it on its own (include/player_light.h).
    bool disablePlayerLight = true;
    uint32_t litShadowSteps = 96;
    int debug = 0;
    int debugKey = 0x21; // Page Up (F1-F11, Insert, Home are taken)
    uint32_t debugLevel = 0;
    uint32_t sampleEvery = 60;
    uint32_t logInterval = 240;
    bool depositUpper = true;       // deposit into the upper LOD chain too (merge two-LOD gather)
    float lodOverlap = 1.0f;        // must equal [RCMerge] LodOverlap
    uint32_t traceStats = 0;        // 0 off; N = deposit diagnostics every Nth frame (needs [RC] Diagnostics)
    bool diagnostics = false;       // [RC] Diagnostics: GPU timers and the periodic [rctrace] lines
};
inline constexpr int kDebugViews = 9; // 0 off, 1..8 (rc-tracer.md §10; 8 = phantom voxels)

// Reads the ini once (later calls return the cached settings). Starts the debug-key thread.
const Settings& LoadSettings(const std::filesystem::path& root);
const Settings& CurrentSettings();
int DebugView();          // live (DebugKey cycles)

// Sampled from the lit pass (draws with PS t18 bound): gFC_ShadowLightDir cb0[73], exposure cb0[88].x, cb0[19].
struct LitSample
{
    bool valid = false;
    float shadowLightDir[3]{};
    float exposure = 1.0f;
    float lsSunColor[4]{};
    uint64_t frame = 0;
};
LitSample LatestLitSample();
// The game's clustered light SRVs (t16 numLights, t17 lightIDs, t18 lightParams) last seen on a lit draw.
bool GameLightViews(std::array<ComPtr<ID3D11ShaderResourceView>, 3>& out);

struct VoxelResources
{
    ComPtr<ID3D11Buffer> occBuffer, radBuffer;
    ComPtr<ID3D11ShaderResourceView> occSrv, radSrv;
    ComPtr<ID3D11UnorderedAccessView> occUav, radUav;
    ComPtr<ID3D11Buffer> constants; // RcVoxel (b2), DEFAULT usage, updated on the immediate context
    uint32_t levels = 0;
    float voxelSize = 0.0f;
    bool conservative = false; // voxelizer uses a conservative rasterizer (RcVoxSize.w = 1)
    D3D_FEATURE_LEVEL featureLevel = D3D_FEATURE_LEVEL_11_0;
};

// Creates (or recreates for a new shape) the voxel buffers and the voxelizer pipeline. Immediate-context thread.
bool EnsureResources(ID3D11Device* device, const Settings& s);
VoxelResources& Resources();

// Per-frame CPU step: new snapped origins from the camera, scroll/reset decision, fills the clipmap part of `out`.
// Returns the number of levels whose origin moved (CSVoxelClear needed when > 0 and !reset).
struct FrameScroll
{
    bool reset = false;
    uint32_t moved = 0;
};
FrameScroll BeginFrame(const double camAbs[3], uint64_t frame, VoxelConstants& out);
// The clipmap as of the last BeginFrame (immediate-context thread, the one that calls BeginFrame): what the occupancy buffer
// on the GPU holds for the commands executed from now on. False before the first frame, tracer / voxels off, or RC has not run for 500 ms.
struct ClipmapState
{
    int32_t origin[kMaxLevels][3];
    float voxelSize;
    uint32_t levels;
};
bool CurrentClipmap(ClipmapState& out);
// After the constants are uploaded: lets the caster replay use this frame's camera, origins and frame index.
void PublishFrame(uint64_t frame);

// Replay statistics since the last call (caster draws seen / replayed per cascade, skipped by filter).
struct ReplayStats
{
    std::array<uint64_t, 4> seen{}, replayed{};
    uint64_t skippedAlpha = 0, skippedVsCb = 0, skippedSkinned = 0, thin = 0, cameraUpdates = 0;
    uint64_t layoutsSeen = 0, layoutsSkinned = 0; // CreateInputLayout totals (not reset)
    bool layoutHook = false;
    uint64_t maxPerFrame = 0; // most draws replayed between two PublishFrame calls (burst check)
    uint32_t stride = 0;      // stride in use (ReplayStride, or more under ReplayMaxPerFrame)
};
ReplayStats TakeReplayStats();
std::string SignatureReport(); // one-time caster draw signature histogram ("" until collected)

// Lit-shadow tagging (rc-tracer.md §7 b): referenced lights read back from RcLightList (camera-relative positions
// of the frame whose camera is camAbs).
void SetReferencedLights(const float* entries, uint32_t count, const double camAbs[3]);
// Lights are tagged (and the referenced list read back) for the voxel lit-shadow mask or for the cube shadows.
bool Tagging(const Settings& s);
std::string TagReport();
// Player light AO tag count since the last report + the live strengths (logged every 1800 frames when not Tagging).
std::string PlayerAoReport();

void LogLine(const std::string& text); // "[rc] [rctrace] " prefix
}
