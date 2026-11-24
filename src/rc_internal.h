#pragma once
// Split RC internals shared by rc.cpp (probe core), rc_trace.cpp / rc_voxel.cpp (tracer) and rc_merge.cpp
// (merge/gather). Layouts must match docs/rc-contract.md and shaders/rc/rc_common.hlsl / rc_frame.hlsl.

#include <d3d11.h>
#include <DirectXMath.h>
#include <wrl/client.h>

#include "sssr_ffx.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <utility>

namespace rc
{
using Microsoft::WRL::ComPtr;

// --- Mirrors of rc_common.hlsl ---
inline constexpr uint32_t kCascades = 4;
inline constexpr std::array<uint32_t, 4> kCapacities = { 49152, 16384, 5120, 1536 };
inline constexpr std::array<uint32_t, 5> kDataBases = { 0, 49152, 65536, 70656, 72192 };
inline constexpr uint32_t kTotalCapacity = 72192;
inline constexpr float kBaseCell = 1.0f / 64.0f;
inline constexpr uint32_t kRecordStride = 2;
inline constexpr uint32_t kCounterCount = 64;
inline constexpr uint32_t kFrameCounters = 32;  // [0, 32) cleared every frame
inline constexpr uint32_t kLongCounters = 48, kLongCounterCount = 2; // [48, 50) also cleared every frame
inline constexpr uint32_t kArgsCount = 16;      // indirect args entries, 12 bytes each
inline constexpr uint32_t kProbeStride = 32;
inline constexpr uint32_t BinCount(uint32_t n) { return 32u << (2 * n); }
inline constexpr uint32_t kReducedTotal = 16384 * 32 + 5120 * 128 + 1536 * 512;
static_assert(kDataBases[4] == kTotalCapacity && kCapacities[0] + kCapacities[1] + kCapacities[2] + kCapacities[3] == kTotalCapacity);

// Counter indices (docs sec. 6).
enum Counter : uint32_t
{
    kCntActive = 0, kCntAllocFail = 4, kCntTableFull = 8, kCntSeeded = 12, kCntPending = 13, kCntFreed = 14,
    kCntRays = 18, kCntHits = 19, kCntExits = 20, kCntMisses = 21, kCntVoxelHits = 22, kCntDirectHits = 23,
    kCntHigh = 32, kCntFreeTop = 36, kCntPressure = 40,
    kCntLongLifetime = 48, kCntLongTouch = 49, // per frame, own clear view (docs sec. 6)
};
// Indirect args entries (byte offset = 12 * entry).
enum ArgsEntry : uint32_t { kArgsClearFreed = 0, kArgsFill = 0 /* + n */, kArgsPerProbeGroup = 4, kArgsPerProbeThread = 8 };

// cbuffer RcFrame (b0), 256 bytes.
struct FrameConstants
{
    DirectX::XMFLOAT4X4 clipToWorld;
    DirectX::XMFLOAT4X4 worldToClip;
    int32_t camCell[4];
    float camFrac[4];
    float proj[4];       // m00, m11, m22, m32
    uint32_t screen[4];  // width, height, records x, records y
    uint32_t frameInfo[4]; // frame, lifetime, flags, debug view
    float params[4];     // max distance, c0 pixels, pixel-world scale, history keep
    float camPos[4];     // abs camera (informational), near
    float reserved[4];
};
static_assert(sizeof(FrameConstants) == 256);
enum FrameFlag : uint32_t { kFlagSeedCharacters = 1, kFlagGBuffer = 2, kFlagObjectMotion = 4, kFlagCleared = 8,
                         kFlagEarlyEvict = 16 };

// Raw (byte address) buffer with SRV + UAV views.
struct RawBuffer
{
    ComPtr<ID3D11Buffer> buffer;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    UINT bytes = 0;
};

struct Resources
{
    RawBuffer table, probes, counters, args, recordProbes, merged, reduced, irradiance;
    std::array<RawBuffer, kCascades> accum;
    ComPtr<ID3D11UnorderedAccessView> frameCountersUav; // [0, 32) only, for the per-frame clear
    ComPtr<ID3D11UnorderedAccessView> longCountersUav;  // [48, 50) only, for the per-frame clear
    ComPtr<ID3D11Buffer> frameCb, passCb;
    ComPtr<ID3D11SamplerState> pointClamp, linearClamp;
    UINT recordsX = 0, recordsY = 0;
};

// Everything a pass hook needs. All views are valid for the duration of the hook call only.
struct PassContext
{
    ID3D11DeviceContext* context = nullptr;
    ID3D11Device* device = nullptr;
    Resources* res = nullptr;
    const FrameConstants* frame = nullptr;
    const sssr::ffx::Camera* camera = nullptr;
    ID3D11ShaderResourceView* depth = nullptr;        // t0
    ID3D11ShaderResourceView* gbuffer = nullptr;      // t1 (may be null)
    ID3D11ShaderResourceView* objectMotion = nullptr; // t2 (may be null)
    ID3D11ShaderResourceView* color = nullptr;        // t3
    UINT width = 0, height = 0;
    uint64_t frameIndex = 0;
    std::filesystem::path root;                        // game folder (dsr_rc.ini lives here)
};

using SrvBinding = std::pair<UINT, ID3D11ShaderResourceView*>;

// Binds b0 (RcFrame) and b1 (RcPass = passInfo), s0/s1, the given SRVs at their slots and UAVs at u0.., runs
// Dispatch(gx, gy, gz) (or DispatchIndirect(indirect, offset) when indirect is set), then unbinds SRVs/UAVs.
void Run(const PassContext& pass, ID3D11ComputeShader* shader, std::initializer_list<SrvBinding> srvs,
    std::initializer_list<ID3D11UnorderedAccessView*> uavs, UINT gx, UINT gy = 1, UINT gz = 1,
    std::array<uint32_t, 4> passInfo = {}, ID3D11Buffer* indirect = nullptr, UINT indirectOffset = 0);
// GPU timestamp after the work recorded so far, logged under `name` (at most ~14 marks per frame).
void Mark(const PassContext& pass, const char* name);
// Creates a raw buffer (zero-initialised on the first frame by rc.cpp only for the core buffers).
bool CreateRaw(ID3D11Device* device, UINT bytes, RawBuffer& out, UINT extraMisc = 0);
void LogLine(const std::string& text); // "[rc] " prefix

// Pass hooks for the later stages; register from a static initialiser in your own .cpp:
//   static const bool registered = rc::RegisterTrace(&MyRecordTrace);
// A hook returns false to report a failure (logged once); it must leave no UAV/SRV bound.
using PassFn = bool (*)(const PassContext&);
bool RegisterTrace(PassFn fn);  // voxelise/inject + trace + deposit (after the probe passes)
bool RegisterMerge(PassFn fn);  // merge, bake, gather, composite (after trace)
}
