// Offline tests for the 2026-11-22 Undead Burg 40-fps work (branch burg40). No game needed.
//   burg40_test [warp] [bench]
// 1. rc_replay_budget.h: ReplayMaxPerFrame stride selection (pure logic).
// 2. constant_capture.h: the sharded constant-buffer capture against the old single-mutex code, same operations from
//    several threads; "bench" also prints the time per Map/Unmap pair for both (lock contention, no D3D involved).
// 3. sun_two_sided_gs.h: SunTwoSidedFused. The fused draw (one draw, the game's CULL_BACK state, fused GS) must leave
//    the same depth buffer as the game's draw plus the back-face replay (CULL_FRONT copy, replay GS), texel for texel,
//    on the same device. Run on the hardware adapter and with "warp".
#include "constant_capture.h"
#include "rc_replay_budget.h"
#include "sun_two_sided_gs.h"

#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace
{
int g_checks = 0, g_failed = 0;

void Check(bool ok, const char* what)
{
    ++g_checks;
    if (!ok)
    {
        ++g_failed;
        std::printf("FAIL: %s\n", what);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// 1. Replay budget
// ---------------------------------------------------------------------------------------------------------------
// OnCaster's rule for one context and one cascade: draw `index` is replayed in `frame` when (index + frame) % stride == 0.
uint32_t Picked(uint32_t draws, uint32_t frame, uint32_t stride, std::vector<uint32_t>* last)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < draws; ++i)
        if ((i + frame) % stride == 0)
        {
            ++n;
            if (last)
                (*last)[i] = frame;
        }
    return n;
}

void TestBudget()
{
    using rcv::ReplayStrideFor;
    // Off: always the ini stride, whatever the scene and the current value.
    bool off = true;
    for (uint32_t seen : { 0u, 55u, 2800u, 9800u, 100000u })
        for (uint32_t cur : { 1u, 32u, 80u, 4096u })
            off = off && ReplayStrideFor(32, 0, seen, cur) == 32;
    Check(off, "budget 0 keeps ReplayStride (old behaviour)");
    // A normal view stays on the ini stride: 2.8k draws at stride 32 is 88 replays, under a budget of 128.
    Check(ReplayStrideFor(32, 128, 2800, 32) == 32, "2.8k draws, budget 128: stride stays 32");
    Check(ReplayStrideFor(32, 128, 4096, 32) == 32, "4096 draws, budget 128: stride stays 32 (exactly at budget)");
    // The Burg view: 9805 draws.
    const uint32_t burg = ReplayStrideFor(32, 128, 9805, 32);
    Check(burg == 80, "9805 draws, budget 128: stride 80 (ceil 76.6, up to a multiple of 8)");
    Check((9805 + burg - 1) / burg <= 128, "9805 draws at that stride: at most 128 replays per frame");
    // Hysteresis: a draw count that wobbles does not move the stride.
    bool stable = true;
    uint32_t cur = burg;
    for (uint32_t seen = 9300; seen <= 10200; seen += 37)
    {
        cur = ReplayStrideFor(32, 128, seen, cur);
        stable = stable && cur == burg;
    }
    Check(stable, "9.3k..10.2k draws: stride holds at 80");
    // Grows at once when over budget, comes back when the scene is well below it.
    Check(ReplayStrideFor(32, 128, 20000, 80) == 160, "20k draws: grows to 160");
    Check(ReplayStrideFor(32, 128, 7000, 80) == 56, "7k draws: back down to 56 (needed 55 < 3/4 of 80)");
    Check(ReplayStrideFor(32, 128, 3000, 80) == 32, "3k draws: back to the ini stride");
    Check(ReplayStrideFor(32, 128, 0, 80) == 32, "no draws: ini stride");
    Check(ReplayStrideFor(32, 128, 4000000000u, 32) == rcv::kReplayStrideMax, "huge count clamps");
    Check(ReplayStrideFor(64, 128, 9805, 64) == 80, "ini stride 64: needed 77 -> 80");
    Check(ReplayStrideFor(96, 128, 9805, 96) == 96, "ini stride above the needed one: unchanged");

    // Simulation, static scene of 9805 draws in one cascade run: every frame is within budget once the stride has
    // settled, and every draw is replayed once per `stride` frames (nothing starves).
    const uint32_t draws = 9805;
    uint32_t stride = 32, maxAfter = 0;
    std::vector<uint32_t> last(draws, 0);
    std::vector<uint32_t> gapMax(draws, 0);
    for (uint32_t frame = 1; frame <= 1000; ++frame)
    {
        std::vector<uint32_t> before = last;
        const uint32_t n = Picked(draws, frame, stride, &last);
        if (frame > 2)
            maxAfter = std::max(maxAfter, n);
        if (frame > 200)
            for (uint32_t i = 0; i < draws; ++i)
                if (last[i] == frame)
                    gapMax[i] = std::max(gapMax[i], frame - before[i]);
        stride = ReplayStrideFor(32, 128, draws, stride);
    }
    Check(stride == 80, "simulation: settles at 80");
    Check(maxAfter <= 128, "simulation: never over 128 replays per frame after the first frame");
    Check(*std::min_element(last.begin(), last.end()) > 1000 - 80, "simulation: every draw replayed in the last 80 frames");
    Check(*std::max_element(gapMax.begin(), gapMax.end()) == 80, "simulation: each draw comes round every 80 frames");
    // Budget off, same scene: the old numbers (stride 32, about 306 per frame).
    Check(Picked(draws, 7, ReplayStrideFor(32, 0, draws, 32), nullptr) >= 306, "budget off: 306+ replays per frame");
}

// ---------------------------------------------------------------------------------------------------------------
// 2. Constant capture
// ---------------------------------------------------------------------------------------------------------------
// The sharded store copies after TakeMapped (as core.cpp does); the legacy one copied inside TakeMapped.
void StoreWrite(ccap::Store& s, const ccap::Mapped& m) { s.Write(m.buffer, m.data, 0, m.size, m.size); }
void StoreWrite(ccap::LegacyStore&, const ccap::Mapped&) {}

template<typename StoreT>
double RunStore(StoreT& store, int threads, int buffersPerThread, int writesPerThread, uint32_t bytes,
    std::vector<std::vector<uint8_t>>* finals, bool sharedBuffers)
{
    std::atomic<bool> go{ false };
    std::vector<std::thread> pool;
    std::vector<std::vector<uint8_t>> scratch(static_cast<size_t>(threads));
    // Keys are fake addresses (never dereferenced), spaced like heap objects.
    const auto bufferKey = [&](int thread, int b) {
        const int owner = sharedBuffers ? 0 : thread;
        return reinterpret_cast<const void*>(static_cast<uintptr_t>(0x10000000u + owner * 0x100000u + b * 0x1c0u));
    };
    const auto start = std::chrono::steady_clock::now();
    for (int t = 0; t < threads; ++t)
        pool.emplace_back([&, t] {
            std::vector<uint8_t>& data = scratch[static_cast<size_t>(t)];
            data.resize(bytes);
            const void* context = reinterpret_cast<const void*>(static_cast<uintptr_t>(0x7000000u + t * 0x2a40u));
            while (!go.load(std::memory_order_acquire))
                std::this_thread::yield();
            for (int i = 0; i < writesPerThread; ++i)
            {
                const void* buffer = bufferKey(t, i % buffersPerThread);
                // "Map": the game gets a pointer, writes its constants, "Unmap": the hook copies them.
                store.OnMap(context, buffer, buffer, data.data(), bytes, 4);
                const uint32_t stamp = static_cast<uint32_t>(t * 1000003 + i);
                for (uint32_t k = 0; k + 4 <= bytes; k += 64)
                    std::memcpy(data.data() + k, &stamp, 4);
                const ccap::Mapped m = store.TakeMapped(context, buffer);
                if (m.buffer)
                    StoreWrite(store, m);
            }
        });
    go.store(true, std::memory_order_release);
    for (auto& th : pool)
        th.join();
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (finals)
    {
        finals->clear();
        for (int t = 0; t < (sharedBuffers ? 1 : threads); ++t)
            for (int b = 0; b < buffersPerThread; ++b)
            {
                std::vector<uint8_t> out(bytes);
                if (!store.Read(bufferKey(t, b), out.data(), bytes))
                    out.clear();
                finals->push_back(std::move(out));
            }
    }
    return seconds * 1e9 / (double(threads) * double(writesPerThread));
}
void TestConstantStore(bool bench)
{
    // Same contents as the old code: each thread owns its buffers, so the final copy of every buffer is defined.
    {
        ccap::Store a;
        ccap::LegacyStore b;
        std::vector<std::vector<uint8_t>> fa, fb;
        RunStore(a, 6, 37, 20000, 368, &fa, false);
        RunStore(b, 6, 37, 20000, 368, &fb, false);
        Check(fa.size() == fb.size() && fa.size() == 6u * 37u, "constant store: all buffers readable");
        bool same = fa.size() == fb.size();
        for (size_t i = 0; same && i < fa.size(); ++i)
            same = fa[i] == fb[i] && !fa[i].empty();
        Check(same, "constant store: final copies identical to the single-mutex code (6 threads x 20000 writes)");
    }
    // Single thread, the documented interface.
    {
        ccap::Store s;
        const void* ctx = reinterpret_cast<const void*>(uintptr_t(0x1000));
        const void* buf = reinterpret_cast<const void*>(uintptr_t(0x2000));
        const void* res = reinterpret_cast<const void*>(uintptr_t(0x2008)); // resource pointer differs from the key
        uint8_t bytes[96];
        for (int i = 0; i < 96; ++i)
            bytes[i] = static_cast<uint8_t>(i);
        uint8_t out[96]{};
        Check(!s.Read(buf, out, 4), "read before any write fails");
        Check(s.TakeMapped(ctx, res).buffer == nullptr, "unmap without map: nothing pending");
        s.OnMap(ctx, res, buf, bytes, 96, 4);
        const ccap::Mapped m = s.TakeMapped(ctx, res);
        Check(m.buffer == buf && m.data == bytes && m.size == 96 && m.type == 4, "pending map found by resource pointer");
        Check(s.TakeMapped(ctx, res).buffer == nullptr, "pending map is removed");
        s.Write(m.buffer, m.data, 0, m.size, m.size);
        Check(s.Read(buf, out, 96) && std::memcmp(out, bytes, 96) == 0, "copy readable");
        Check(!s.Read(buf, out, 97), "longer read than the copy fails");
        const uint8_t patch[4] = { 9, 9, 9, 9 };
        s.Write(buf, patch, 16, 4, 96); // UpdateSubresource with a box
        Check(s.Read(buf, out, 96) && out[15] == 15 && out[16] == 9 && out[19] == 9 && out[20] == 20, "partial write");
        // Two maps of the same buffer on one context: the later one wins, as before.
        uint8_t other[96]{};
        s.OnMap(ctx, res, buf, bytes, 96, 4);
        s.OnMap(ctx, res, buf, other, 96, 5);
        const ccap::Mapped m2 = s.TakeMapped(ctx, res);
        Check(m2.data == other && m2.type == 5 && s.TakeMapped(ctx, res).buffer == nullptr, "re-map replaces the pending map");
        // The same buffer mapped on two contexts: each context's Unmap finds its own.
        const void* ctx2 = reinterpret_cast<const void*>(uintptr_t(0x9000));
        s.OnMap(ctx, res, buf, bytes, 96, 4);
        s.OnMap(ctx2, res, buf, other, 96, 4);
        Check(s.TakeMapped(ctx2, res).data == other && s.TakeMapped(ctx, res).data == bytes, "per-context pending maps");
    }
    // Second round (per-context records, per-thread slot memory): the cases the fast paths must not lose.
    {
        ccap::Store s;
        const void* ctx = reinterpret_cast<const void*>(uintptr_t(0x5000));
        uint8_t data[6][96];
        for (int b = 0; b < 6; ++b)
            std::memset(data[b], b + 1, 96);
        const auto key = [](int b) { return reinterpret_cast<const void*>(uintptr_t(0x8000 + b * 0x100)); };
        // More maps pending on one context than a record holds inline, unmapped in another order.
        for (int b = 0; b < 6; ++b)
            s.OnMap(ctx, key(b), key(b), data[b], 96, 4);
        bool all = true;
        for (int b : { 4, 0, 5, 2, 1, 3 })
        {
            const ccap::Mapped m = s.TakeMapped(ctx, key(b));
            all = all && m.buffer == key(b) && m.data == data[b];
        }
        Check(all && s.TakeMapped(ctx, key(0)).buffer == nullptr, "six maps pending on one context, any unmap order");
        // Map on one thread, Unmap on another (a context handed over between the two calls).
        s.OnMap(ctx, key(1), key(1), data[1], 96, 4);
        ccap::Mapped other{};
        std::thread([&] { other = s.TakeMapped(ctx, key(1)); }).join();
        Check(other.buffer == key(1) && other.data == data[1], "Map on one thread, Unmap on another");
        // A write from one thread is read by another, and the later of two writes wins whichever thread made it.
        s.Write(key(2), data[2], 0, 96, 96);
        std::thread([&] { s.Write(key(2), data[3], 0, 96, 96); }).join();
        uint8_t out[96]{};
        Check(s.Read(key(2), out, 96) && out[0] == 4 && out[95] == 4, "writes from two threads: the later one is read");
        s.Write(key(2), data[5], 0, 96, 96);
        Check(s.Read(key(2), out, 96) && out[0] == 6, "the first thread's remembered slot is still the buffer's slot");
        // More contexts than the record table holds: the rest use the sharded path, with the same results.
        bool many = true;
        for (int c = 0; c < 600; ++c)
        {
            const void* cx = reinterpret_cast<const void*>(uintptr_t(0x100000 + c * 0x2a40));
            s.OnMap(cx, key(c % 6), key(c % 6), data[c % 6], 96, 4);
        }
        for (int c = 599; c >= 0; --c)
        {
            const void* cx = reinterpret_cast<const void*>(uintptr_t(0x100000 + c * 0x2a40));
            const ccap::Mapped m = s.TakeMapped(cx, key(c % 6));
            many = many && m.buffer == key(c % 6) && m.data == data[c % 6] && s.TakeMapped(cx, key(c % 6)).buffer == nullptr;
        }
        Check(many, "600 contexts (record table holds 256): every pending map found once");
        // A second Store at work on the same thread does not see the first one's remembered pointers.
        ccap::Store t;
        Check(t.TakeMapped(ctx, key(1)).buffer == nullptr && !t.Read(key(2), out, 4), "a second Store starts empty");
        t.Write(key(2), data[0], 0, 96, 96);
        Check(t.Read(key(2), out, 96) && out[0] == 1 && s.Read(key(2), out, 96) && out[0] == 6, "two Stores stay apart");
    }
    if (bench)
    {
        // One 368-byte constant write per draw (the size of the game's caster $Globals prefix the cache reads).
        std::printf("constant-capture hook cost per Map/Unmap pair (ns), old single mutex vs sharded:\n");
        for (int threads : { 1, 2, 4, 6, 8 })
        {
            double oldNs = 1e30, newNs = 1e30;
            for (int rep = 0; rep < 5; ++rep)
            {
                ccap::LegacyStore b;
                ccap::Store a;
                oldNs = std::min(oldNs, RunStore(b, threads, 64, 200000, 368, nullptr, false));
                newNs = std::min(newNs, RunStore(a, threads, 64, 200000, 368, nullptr, false));
            }
            std::printf("  %d threads: old %7.1f  new %6.1f  (x%.1f)   10k writes/frame on the slowest thread share: "
                        "old %.2f ms, new %.2f ms\n", threads, oldNs, newNs, oldNs / newNs,
                oldNs * 1e-6 * 10000.0, newNs * 1e-6 * 10000.0);
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// 3. Sun two-sided: fused draw == game draw + back-face replay
// ---------------------------------------------------------------------------------------------------------------
const char kCasterVs[] = R"(
cbuffer Globals : register(b0)
{
    float4 gVC_WorldViewClipMtx[4]; // clip[i] = dot(row[i], world)
};
struct Out { float4 pos : SV_Position; float2 zw : TEXCOORD0; };
Out main(float3 p : POSITION)
{
    float4 w = float4(p, 1.0);
    Out o;
    o.pos = float4(dot(gVC_WorldViewClipMtx[0], w), dot(gVC_WorldViewClipMtx[1], w),
                   dot(gVC_WorldViewClipMtx[2], w), dot(gVC_WorldViewClipMtx[3], w));
    o.zw = o.pos.zw;
    return o;
}
)";

constexpr UINT kAtlas = 2048;

struct Gpu
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11Texture2D> depth, staging;
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11GeometryShader> replayGs, fusedGs;
    ComPtr<ID3D11RasterizerState> back, front, none;
    ComPtr<ID3D11DepthStencilState> less, greater;
    ComPtr<ID3D11Buffer> vsCb, cutCb;
};

ComPtr<ID3DBlob> Compile(const char* src, size_t size, const char* target)
{
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(src, size, "burg40_test", nullptr, nullptr, "main", target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
            &code, &errors)))
    {
        std::printf("compile %s failed: %s\n", target, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
        return nullptr;
    }
    return code;
}

bool Init(Gpu& g, bool warp)
{
    D3D_FEATURE_LEVEL level{};
    if (FAILED(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, &g.device, &level, &g.ctx)))
        return false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = kAtlas;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R24G8_TYPELESS; // the game's atlas format
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    D3D11_DEPTH_STENCIL_VIEW_DESC dd{};
    dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    if (FAILED(g.device->CreateTexture2D(&td, nullptr, &g.depth)) ||
        FAILED(g.device->CreateDepthStencilView(g.depth.Get(), &dd, &g.dsv)))
        return false;
    td.BindFlags = 0;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(g.device->CreateTexture2D(&td, nullptr, &g.staging)))
        return false;
    const auto vs = Compile(kCasterVs, sizeof(kCasterVs) - 1, "vs_5_0");
    const auto replay = Compile(pshadow::kSunGeometryShader, sizeof(pshadow::kSunGeometryShader) - 1, "gs_5_0");
    const auto fused = Compile(pshadow::kSunFusedGeometryShader, sizeof(pshadow::kSunFusedGeometryShader) - 1, "gs_5_0");
    if (!vs || !replay || !fused)
        return false;
    const D3D11_INPUT_ELEMENT_DESC il[] = { { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
        D3D11_INPUT_PER_VERTEX_DATA, 0 } };
    if (FAILED(g.device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &g.vs)) ||
        FAILED(g.device->CreateInputLayout(il, 1, vs->GetBufferPointer(), vs->GetBufferSize(), &g.layout)) ||
        FAILED(g.device->CreateGeometryShader(replay->GetBufferPointer(), replay->GetBufferSize(), nullptr, &g.replayGs)) ||
        FAILED(g.device->CreateGeometryShader(fused->GetBufferPointer(), fused->GetBufferSize(), nullptr, &g.fusedGs)))
        return false;
    // The game's caster state (dsr_dlaa.log "[pshadow] game sun caster state"): CULL_BACK, FrontCCW 1, no bias,
    // depth clip on. The replay uses the same description with CULL_FRONT (point_shadow.cpp).
    D3D11_RASTERIZER_DESC rd{ D3D11_FILL_SOLID, D3D11_CULL_BACK, TRUE, 0, 0.0f, 0.0f, TRUE, FALSE, FALSE, FALSE };
    if (FAILED(g.device->CreateRasterizerState(&rd, &g.back)))
        return false;
    rd.CullMode = D3D11_CULL_FRONT;
    if (FAILED(g.device->CreateRasterizerState(&rd, &g.front)))
        return false;
    rd.CullMode = D3D11_CULL_NONE;
    if (FAILED(g.device->CreateRasterizerState(&rd, &g.none)))
        return false;
    D3D11_DEPTH_STENCIL_DESC ds{};
    ds.DepthEnable = TRUE;
    ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    ds.DepthFunc = D3D11_COMPARISON_LESS;
    if (FAILED(g.device->CreateDepthStencilState(&ds, &g.less)))
        return false;
    ds.DepthFunc = D3D11_COMPARISON_GREATER;
    if (FAILED(g.device->CreateDepthStencilState(&ds, &g.greater)))
        return false;
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = 64;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(g.device->CreateBuffer(&bd, nullptr, &g.vsCb)))
        return false;
    bd.ByteWidth = 16;
    return SUCCEEDED(g.device->CreateBuffer(&bd, nullptr, &g.cutCb));
}

struct V3 { float x, y, z; };
V3 Sub(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
V3 Cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 Norm(V3 a) { const float l = std::sqrt(Dot(a, a)); return { a.x / l, a.y / l, a.z / l }; }

// Rows of a world -> clip matrix: a light looking along `dir` from `eye`; perspective (LiSPSM-like, what the game
// uses) or orthographic.
void LightMatrix(float rows[16], V3 eye, V3 dir, bool perspective, float extent, float nearZ, float farZ)
{
    const V3 f = Norm(dir);
    const V3 r = Norm(Cross({ 0.123f, 1.0f, 0.2f }, f));
    const V3 u = Cross(f, r);
    const float tx = -Dot(r, eye), ty = -Dot(u, eye), tz = -Dot(f, eye);
    if (perspective)
    {
        const float s = nearZ / extent, q = farZ / (farZ - nearZ);
        const float m[16] = { r.x * s, r.y * s, r.z * s, tx * s, u.x * s, u.y * s, u.z * s, ty * s,
            f.x * q, f.y * q, f.z * q, tz * q - nearZ * q, f.x, f.y, f.z, tz };
        std::memcpy(rows, m, sizeof(m));
    }
    else
    {
        const float s = 1.0f / extent, q = 1.0f / (farZ - nearZ);
        const float m[16] = { r.x * s, r.y * s, r.z * s, tx * s, u.x * s, u.y * s, u.z * s, ty * s,
            f.x * q, f.y * q, f.z * q, (tz - nearZ) * q, 0.0f, 0.0f, 0.0f, 1.0f };
        std::memcpy(rows, m, sizeof(m));
    }
}

// Casters around the camera (origin; the cut measures from it): boxes and loose triangles near, a "sky dome" beyond
// the cut with faces of both windings, slivers, and triangles that cross the light's near plane.
void BuildScene(std::vector<V3>& verts, std::vector<uint32_t>& draws, uint32_t seed, float cut)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> uni(-1.0f, 1.0f);
    const auto tri = [&](V3 a, V3 b, V3 c) { verts.push_back(a); verts.push_back(b); verts.push_back(c); };
    const auto mark = [&] { draws.push_back(static_cast<uint32_t>(verts.size())); };
    // Open one-sided walls and closed boxes, 60 draws.
    for (int d = 0; d < 60; ++d)
    {
        const V3 c{ uni(rng) * 90.0f, uni(rng) * 25.0f, uni(rng) * 90.0f };
        const V3 e{ 1.0f + 6.0f * std::abs(uni(rng)), 1.0f + 8.0f * std::abs(uni(rng)), 1.0f + 6.0f * std::abs(uni(rng)) };
        const V3 p[8] = { { c.x - e.x, c.y - e.y, c.z - e.z }, { c.x + e.x, c.y - e.y, c.z - e.z },
            { c.x + e.x, c.y + e.y, c.z - e.z }, { c.x - e.x, c.y + e.y, c.z - e.z }, { c.x - e.x, c.y - e.y, c.z + e.z },
            { c.x + e.x, c.y - e.y, c.z + e.z }, { c.x + e.x, c.y + e.y, c.z + e.z }, { c.x - e.x, c.y + e.y, c.z + e.z } };
        static const int q[6][4] = { { 0, 1, 2, 3 }, { 5, 4, 7, 6 }, { 4, 0, 3, 7 }, { 1, 5, 6, 2 }, { 3, 2, 6, 7 },
            { 4, 5, 1, 0 } };
        const int faces = d % 3 == 0 ? 2 : 6; // every third "mesh" is an open sheet: its back faces matter
        for (int f = 0; f < faces; ++f)
        {
            tri(p[q[f][0]], p[q[f][1]], p[q[f][2]]);
            tri(p[q[f][0]], p[q[f][2]], p[q[f][3]]);
        }
        mark();
    }
    // Loose triangles of both windings, some tiny, some slivers, 40 draws of 200.
    for (int d = 0; d < 40; ++d)
    {
        for (int t = 0; t < 200; ++t)
        {
            const V3 c{ uni(rng) * 110.0f, uni(rng) * 30.0f, uni(rng) * 110.0f };
            const float size = t % 7 == 0 ? 0.02f : (t % 5 == 0 ? 12.0f : 2.0f);
            V3 a{ c.x + uni(rng) * size, c.y + uni(rng) * size, c.z + uni(rng) * size };
            V3 b{ c.x + uni(rng) * size, c.y + uni(rng) * size, c.z + uni(rng) * size };
            V3 e{ c.x + uni(rng) * size, c.y + uni(rng) * size, c.z + uni(rng) * size };
            if (t % 11 == 0) // sliver: third vertex almost on the edge
                e = { a.x + (b.x - a.x) * 0.5f + 1e-4f, a.y + (b.y - a.y) * 0.5f, a.z + (b.z - a.z) * 0.5f };
            if (t % 13 == 0) // degenerate
                e = b;
            tri(a, b, e);
        }
        mark();
    }
    // Sky dome beyond the cut (the game's dome is why the cut exists), one winding per scene: with one of them the
    // dome's light-facing side is back faces, which a plain CULL_NONE draw lets shadow the whole scene.
    for (int d = 1; d < 2; ++d)
    {
        const float radius = cut * 1.6f;
        const int rings = 12, segs = 24;
        for (int i = 0; i < rings; ++i)
            for (int j = 0; j < segs; ++j)
            {
                const auto at = [&](int ri, int sj) {
                    const float th = 1.5707963f * float(ri) / float(rings), ph = 6.2831853f * float(sj) / float(segs);
                    return V3{ radius * std::cos(th) * std::cos(ph), radius * std::sin(th) - 5.0f,
                        radius * std::cos(th) * std::sin(ph) };
                };
                const V3 a = at(i, j), b = at(i, j + 1), c = at(i + 1, j + 1), e = at(i + 1, j);
                if (d == 0) { tri(a, b, c); tri(a, c, e); }
                else { tri(a, c, b); tri(a, e, c); }
            }
        mark();
    }
    // Triangles that straddle the cut (one vertex inside): they keep their back face.
    for (int t = 0; t < 64; ++t)
    {
        const float ang = 6.2831853f * float(t) / 64.0f;
        const V3 in{ cut * 0.9f * std::cos(ang), 4.0f, cut * 0.9f * std::sin(ang) };
        const V3 o1{ cut * 1.2f * std::cos(ang + 0.05f), 30.0f, cut * 1.2f * std::sin(ang + 0.05f) };
        const V3 o2{ cut * 1.2f * std::cos(ang - 0.05f), -10.0f, cut * 1.2f * std::sin(ang - 0.05f) };
        if (t & 1) tri(in, o1, o2); else tri(in, o2, o1);
    }
    mark();
    // Long triangles through the light's position (cross its near plane, w <= 0 on some vertices): 1 draw.
    for (int t = 0; t < 40; ++t)
    {
        const V3 a{ uni(rng) * 30.0f, 400.0f + uni(rng) * 50.0f, uni(rng) * 30.0f };
        const V3 b{ uni(rng) * 60.0f, -20.0f, uni(rng) * 60.0f };
        const V3 c{ uni(rng) * 60.0f, 10.0f, uni(rng) * 60.0f };
        if (t & 1) tri(a, b, c); else tri(a, c, b);
    }
    mark();
}

enum class Path { GameOnly, Replay, Fused, CullNone };

// Renders the scene into the given atlas quadrant and reads the 24-bit depth back.
bool Render(Gpu& g, ID3D11Buffer* vb, const std::vector<uint32_t>& draws, Path path, bool greater, UINT quadrant,
    std::vector<uint32_t>& out)
{
    ID3D11DeviceContext* c = g.ctx.Get();
    c->ClearDepthStencilView(g.dsv.Get(), D3D11_CLEAR_DEPTH, greater ? 0.0f : 1.0f, 0);
    c->OMSetRenderTargets(0, nullptr, g.dsv.Get());
    c->OMSetDepthStencilState(greater ? g.greater.Get() : g.less.Get(), 0);
    const float half = float(kAtlas / 2);
    const D3D11_VIEWPORT vp{ (quadrant & 1u) ? half : 0.0f, (quadrant & 2u) ? half : 0.0f, half, half, 0.0f, 1.0f };
    c->RSSetViewports(1, &vp);
    const UINT stride = sizeof(V3), offset = 0;
    c->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    c->IASetInputLayout(g.layout.Get());
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(g.vs.Get(), nullptr, 0);
    ID3D11Buffer* vsCb = g.vsCb.Get();
    c->VSSetConstantBuffers(0, 1, &vsCb);
    c->PSSetShader(nullptr, nullptr, 0);
    ID3D11Buffer* gsCbs[2] = { g.cutCb.Get(), g.vsCb.Get() };
    ID3D11Buffer* noCbs[2] = { nullptr, nullptr };
    uint32_t first = 0;
    for (const uint32_t end : draws)
    {
        const UINT count = end - first;
        // The state the game has bound for its caster draw.
        c->RSSetState(g.back.Get());
        c->GSSetShader(nullptr, nullptr, 0);
        switch (path)
        {
        case Path::GameOnly:
            c->Draw(count, first);
            break;
        case Path::CullNone:
            c->RSSetState(g.none.Get());
            c->Draw(count, first);
            break;
        case Path::Replay: // point_shadow.cpp SunBackFaces, SunTwoSidedFused=0: the replay, then the game's own draw
            c->RSSetState(g.front.Get());
            c->GSSetShader(g.replayGs.Get(), nullptr, 0);
            c->GSSetConstantBuffers(0, 2, gsCbs);
            c->Draw(count, first);
            c->RSSetState(g.back.Get());
            c->GSSetShader(nullptr, nullptr, 0);
            c->GSSetConstantBuffers(0, 2, noCbs);
            c->Draw(count, first);
            break;
        case Path::Fused: // SunTwoSidedFused=1: one draw, the game's rasterizer state
            c->GSSetShader(g.fusedGs.Get(), nullptr, 0);
            c->GSSetConstantBuffers(0, 2, gsCbs);
            c->Draw(count, first);
            c->GSSetShader(nullptr, nullptr, 0);
            c->GSSetConstantBuffers(0, 2, noCbs);
            break;
        }
        first = end;
    }
    c->OMSetRenderTargets(0, nullptr, nullptr);
    c->CopyResource(g.staging.Get(), g.depth.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(c->Map(g.staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
        return false;
    out.resize(size_t(kAtlas) * kAtlas);
    for (UINT y = 0; y < kAtlas; ++y)
    {
        const uint32_t* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch);
        for (UINT x = 0; x < kAtlas; ++x)
            out[size_t(y) * kAtlas + x] = row[x] & 0x00FFFFFFu;
    }
    c->Unmap(g.staging.Get(), 0);
    return true;
}

struct Diff { size_t texels = 0; uint32_t maxStep = 0; };
Diff Compare(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b)
{
    Diff d;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i] != b[i])
        {
            ++d.texels;
            d.maxStep = std::max(d.maxStep, a[i] > b[i] ? a[i] - b[i] : b[i] - a[i]);
        }
    return d;
}

void TestSunTwoSided(bool warp)
{
    Gpu g;
    if (!Init(g, warp))
    {
        std::printf("no %s D3D11 device or shader compile failed\n", warp ? "WARP" : "hardware");
        Check(false, "sun two-sided: device and shaders");
        return;
    }
    const float cut = 500.0f; // SunTwoSidedMaxDistance default
    const float cutValue[4] = { cut, 0.0f, 0.0f, 0.0f };
    g.ctx->UpdateSubresource(g.cutCb.Get(), 0, nullptr, cutValue, 0, 0);
    struct Case { const char* name; uint32_t seed; bool perspective; bool greater; UINT quadrant; V3 dir; };
    const Case cases[] = {
        { "perspective, LESS, cascade 0", 1, true, false, 0, { 0.171f, -0.940f, 0.296f } },
        { "perspective, LESS, cascade 1", 2, true, false, 1, { -0.152f, -0.682f, 0.715f } },
        { "perspective, GREATER, cascade 2", 3, true, true, 2, { 0.372f, -0.866f, -0.335f } },
        { "orthographic, LESS, cascade 3", 4, false, false, 3, { 0.171f, -0.940f, 0.296f } },
        { "orthographic, GREATER, cascade 0", 5, false, true, 0, { -0.6f, -0.4f, 0.69f } },
        { "perspective, LESS, low sun", 6, true, false, 1, { 0.9f, -0.2f, 0.39f } },
    };
    int cutSensitive = 0, backSensitive = 0;
    for (const Case& k : cases)
    {
        std::vector<V3> verts;
        std::vector<uint32_t> draws;
        BuildScene(verts, draws, k.seed, cut);
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = static_cast<UINT>(verts.size() * sizeof(V3));
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA init{ verts.data(), 0, 0 };
        ComPtr<ID3D11Buffer> vb;
        if (FAILED(g.device->CreateBuffer(&bd, &init, &vb)))
        {
            Check(false, "vertex buffer");
            return;
        }
        float rows[16];
        const V3 dir = Norm(k.dir);
        // The light sits outside the dome (radius 800 m), like the sun.
        // Near plane in front of the dome, 160 m half-width at the camera.
        LightMatrix(rows, { -dir.x * 1400.0f, -dir.y * 1400.0f, -dir.z * 1400.0f }, dir, k.perspective,
            k.perspective ? 160.0f * 300.0f / 1400.0f : 160.0f, 300.0f, 3200.0f);
        g.ctx->UpdateSubresource(g.vsCb.Get(), 0, nullptr, rows, 0, 0);
        std::vector<uint32_t> game, replay, fused, none;
        const bool ok = Render(g, vb.Get(), draws, Path::GameOnly, k.greater, k.quadrant, game) &&
            Render(g, vb.Get(), draws, Path::Replay, k.greater, k.quadrant, replay) &&
            Render(g, vb.Get(), draws, Path::Fused, k.greater, k.quadrant, fused) &&
            Render(g, vb.Get(), draws, Path::CullNone, k.greater, k.quadrant, none);
        Check(ok, "sun two-sided: render + readback");
        if (!ok)
            return;
        // Diagnostic: the fused GS with the cut at 0 emits no back faces, so it must equal the game's own draw.
        std::vector<uint32_t> passThrough;
        const float noCut[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        g.ctx->UpdateSubresource(g.cutCb.Get(), 0, nullptr, noCut, 0, 0);
        Render(g, vb.Get(), draws, Path::Fused, k.greater, k.quadrant, passThrough);
        g.ctx->UpdateSubresource(g.cutCb.Get(), 0, nullptr, cutValue, 0, 0);
        const Diff front = Compare(game, passThrough);
        const Diff same = Compare(replay, fused);
        const Diff twoSided = Compare(game, replay);  // the replay must matter in this scene
        const Diff cutMatters = Compare(none, replay); // and so must the cut (CULL_NONE draws the dome's back faces)
        size_t covered = 0;
        const uint32_t clear = k.greater ? 0u : 0x00FFFFFFu;
        for (const uint32_t v : fused)
            covered += v != clear;
        std::printf("  %-34s %zu tris, %zu texels covered | fused vs replay: %zu texels differ (max %u steps of 2^-24)"
                    " | front faces through the GS vs without: %zu (max %u) | replay vs one-sided: %zu | replay vs"
                    " CULL_NONE: %zu\n", k.name, verts.size() / 3, covered, same.texels, same.maxStep, front.texels,
            front.maxStep, twoSided.texels, cutMatters.texels);
        cutSensitive += cutMatters.texels > 1000;
        backSensitive += twoSided.texels > 1000;
        const std::string name = std::string("sun two-sided [") + (warp ? "WARP" : "hardware") + "] " + k.name;
        // Hardware: identical. WARP rasterizes a back-facing triangle (the replay) a few 2^-24 steps away from the
        // same triangle wound the other way (whichever two vertices are swapped: tried all three), so there the
        // bound is 128 steps = 7.6e-6 of the depth range, far below any shadow bias.
        if (warp)
            Check(same.maxStep <= 128, (name + ": fused draw within 128 steps of 2^-24 of game draw + replay").c_str());
        else
            Check(same.texels == 0, (name + ": fused draw == game draw + back-face replay, every texel").c_str());
        Check(front.texels == 0, (name + ": front faces through the fused GS == the game's draw, every texel").c_str());
        Check(covered > 100000, (name + ": the scene covers the cascade").c_str());
    }
    // Sensitivity of the comparison above. Where the dome's light-facing side is front faces it hides the whole
    // scene in every path, so these are counted over the scenes rather than required in each.
    Check(cutSensitive >= 2, "sun two-sided: the cut changes the map in at least two scenes (test is sensitive)");
    Check(backSensitive >= 3, "sun two-sided: back faces change the map in at least three scenes (test is sensitive)");
}
} // namespace

int main(int argc, char** argv)
{
    bool warp = false, bench = false;
    for (int i = 1; i < argc; ++i)
    {
        warp = warp || std::strcmp(argv[i], "warp") == 0;
        bench = bench || std::strcmp(argv[i], "bench") == 0;
    }
    TestBudget();
    TestConstantStore(bench);
    TestSunTwoSided(warp);
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
