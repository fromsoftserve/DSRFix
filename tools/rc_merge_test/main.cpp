// rc_merge_test: offline D3D11 fixture for the Split RC merge / bake / gather / pack passes (docs/rc-merge.md).
// Runs the committed bytecode (shaders/rc/generated/g_rc{Merge0..3,Bake,Gather,Pack}.h) on hand-written
// accumulator deposits in the contract's format (docs/rc-contract.md §5, §10) and checks the results against a
// CPU mirror and against closed-form expectations. Never touches the game folder.
//
//   rc_merge_test.exe [--warp] [--verbose]
//
// Suites:
//   merge-mirror  random deposits over a sparse probe set with a missing trilinear parent: merged c0, reduced
//                 c1..c3, aux (V, rays) and the decayed accumulators vs the CPU mirror
//   merge-rules   T = 0 blocks the parent, T = 1 returns the renormalised trilinear parent mean (GPU inputs),
//                 RcNoReduced sentinel for an all-empty group, decay keeps the mean radiance and T
//   field-lod     lower / upper LOD probe chains with different values: gather = floor-based 0.6 / 0.4 blend
//   field-lower-only  upper LOD chain without deposits (the tracer's current state): gather falls back to the lower
//   field         constant radiance field (every cascade): merged = bake = gather = c, V as set; history pack =
//                 pow(c / exposure, 1 / gamma) * gain with the plane's view depth; an all-pass field gives 0 and V = 1
//   field-grey-high / -low  neutral grey near the per-ray clamp / the radiance quantum keeps R = G = B
//   doorway       box room with a door: CPU contract deposits, merged V vs the escape fraction (converged and live
//                 cadence with decay), and how often the V_parent = 1 fallback fires
//   decay-T       rcDecayBin keeps T in [0, 1] and single-ray bins exact
//   (field also: gather reason codes sky / no probe / no rays, pack 4x4 hole fill, dynamic-object motion threshold;
//   doorway also: VisibilityCascades 3)
#include <d3d11.h>
#include <DirectXMath.h>
#include <wrl/client.h>

#include "rc/generated/g_rcBake.h"
#include "rc/generated/g_rcGather.h"
#include "rc/generated/g_rcMerge0.h"
#include "rc/generated/g_rcMerge1.h"
#include "rc/generated/g_rcMerge2.h"
#include "rc/generated/g_rcMerge3.h"
#include "rc/generated/g_rcPack.h"
#include "rc/generated/g_rcHistFillBase.h"
#include "rc/generated/g_rcPackFill.h"
#include "rc/generated/g_rcHistFillDown.h"
#include "rc/generated/g_rcHistFillUp.h"
#include "rc/generated/g_rcAnalyze.h"
#include "rc/generated/g_aoMain.h"
#include "rc/generated/g_aoBlur.h"
#include "rc/generated/g_aoBlurSplit.h"
#include "rc/generated/g_aoDepth.h"

#include <algorithm>
#include <functional>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <numeric>
#include <random>
#include <string>
#include <tuple>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace DirectX;

namespace
{
// --- Contract mirror (rc_common.hlsl) ---
constexpr uint32_t kCascades = 4;
constexpr uint32_t kCap[4] = { 49152, 16384, 5120, 1536 };
constexpr uint32_t kBase[5] = { 0, 49152, 65536, 70656, 72192 };
constexpr uint32_t kTotal = 72192;
constexpr uint32_t kReducedBase[4] = { 0, 0, 524288, 1179648 };
constexpr uint32_t kReducedTotal = 1966080;
constexpr uint32_t kTableProbes = 32;
constexpr uint32_t kNoProbe = 0xffffffffu, kNoReduced = 0xffffffffu;
constexpr float kBaseCell = 1.0f / 64.0f;
constexpr float kRadianceScale = 1024.0f;
constexpr uint32_t kCountUnit = 16;
uint32_t Bins(uint32_t n) { return 32u << (2 * n); }
uint32_t BinSlot(uint32_t n, uint32_t index, uint32_t bin) { return (index - kBase[n]) * Bins(n) + bin; }
uint32_t ReducedSlot(uint32_t n, uint32_t index, uint32_t j) { return kReducedBase[n] + (index - kBase[n]) * Bins(n - 1) + j; }

uint32_t Hash(uint32_t x)
{
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}
std::pair<uint32_t, uint32_t> Key(int x, int y, int z, int level, uint32_t n)
{
    uint32_t h = Hash(uint32_t(x) ^ Hash(uint32_t(y) ^ Hash(uint32_t(z) ^ Hash(uint32_t(level) * 4u + n))));
    return { h, std::max(Hash(h ^ 0x9e3779b9u), 1u) };
}

uint16_t ToHalf(float f) // round to nearest even, as f32tof16
{
    uint32_t x;
    std::memcpy(&x, &f, 4);
    uint32_t sign = (x >> 16) & 0x8000u;
    int exp = int((x >> 23) & 0xff) - 127 + 15;
    uint32_t mant = x & 0x7fffffu;
    if (exp >= 31)
        return uint16_t(sign | 0x7c00u);
    if (exp <= 0)
    {
        if (exp < -10)
            return uint16_t(sign);
        mant |= 0x800000u;
        uint32_t shift = uint32_t(14 - exp);
        uint32_t h = mant >> shift, rem = mant & ((1u << shift) - 1), half = 1u << (shift - 1);
        if (rem > half || (rem == half && (h & 1)))
            ++h;
        return uint16_t(sign | h);
    }
    uint32_t h = (uint32_t(exp) << 10) | (mant >> 13), rem = mant & 0x1fffu;
    if (rem > 0x1000u || (rem == 0x1000u && (h & 1)))
        ++h;
    return uint16_t(sign | h);
}
float FromHalf(uint16_t h)
{
    uint32_t sign = uint32_t(h & 0x8000u) << 16, exp = (h >> 10) & 0x1f, mant = h & 0x3ffu, x;
    if (exp == 0)
    {
        if (!mant)
            x = sign;
        else
        {
            exp = 113;
            while (!(mant & 0x400u)) { mant <<= 1; --exp; }
            x = sign | (exp << 23) | ((mant & 0x3ffu) << 13);
        }
    }
    else if (exp == 31)
        x = sign | 0x7f800000u | (mant << 13);
    else
        x = sign | ((exp + 112) << 23) | (mant << 13);
    float f;
    std::memcpy(&f, &x, 4);
    return f;
}
uint32_t PackR11G11B10(float r, float g, float b)
{
    const auto c = [](float v) { return std::clamp(std::isnan(v) ? 0.0f : v, 0.0f, 65000.0f); };
    return ((ToHalf(c(r)) >> 4) & 0x7ffu) | (((ToHalf(c(g)) >> 4) & 0x7ffu) << 11) | (((ToHalf(c(b)) >> 5) & 0x3ffu) << 22);
}
XMFLOAT3 UnpackR11G11B10(uint32_t p)
{
    return { FromHalf(uint16_t((p & 0x7ffu) << 4)), FromHalf(uint16_t(((p >> 11) & 0x7ffu) << 4)),
        FromHalf(uint16_t(((p >> 22) & 0x3ffu) << 5)) };
}

// --- Test bookkeeping ---
int g_checks = 0, g_fails = 0;
bool g_verbose = false;
void Check(bool ok, const char* suite, const std::string& what)
{
    ++g_checks;
    if (!ok)
    {
        if (++g_fails <= 40)
            std::printf("  FAIL [%s] %s\n", suite, what.c_str());
    }
    else if (g_verbose)
        std::printf("  ok   [%s] %s\n", suite, what.c_str());
}
bool Near(float a, float b, float rel, float abs) { return std::fabs(a - b) <= abs + rel * std::max(std::fabs(a), std::fabs(b)); }

// --- D3D11 plumbing ---
ComPtr<ID3D11Device> g_dev;
ComPtr<ID3D11DeviceContext> g_ctx;

struct Raw
{
    ComPtr<ID3D11Buffer> buf;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    UINT bytes = 0;
};
Raw MakeRaw(UINT bytes, const void* init = nullptr, UINT misc = 0)
{
    bytes = (bytes + 15u) & ~15u;
    Raw r;
    r.bytes = bytes;
    D3D11_BUFFER_DESC d{ bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0,
        D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS | misc, 0 };
    std::vector<uint8_t> zero;
    if (!init)
    {
        zero.assign(bytes, 0);
        init = zero.data();
    }
    D3D11_SUBRESOURCE_DATA s{ init, 0, 0 };
    g_dev->CreateBuffer(&d, &s, &r.buf);
    D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = DXGI_FORMAT_R32_TYPELESS;
    sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
    sv.BufferEx.NumElements = bytes / 4;
    sv.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    g_dev->CreateShaderResourceView(r.buf.Get(), &sv, &r.srv);
    D3D11_UNORDERED_ACCESS_VIEW_DESC uv{};
    uv.Format = DXGI_FORMAT_R32_TYPELESS;
    uv.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    uv.Buffer.NumElements = bytes / 4;
    uv.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    g_dev->CreateUnorderedAccessView(r.buf.Get(), &uv, &r.uav);
    return r;
}
std::vector<uint32_t> ReadRaw(const Raw& r)
{
    D3D11_BUFFER_DESC d{ r.bytes, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };
    ComPtr<ID3D11Buffer> st;
    g_dev->CreateBuffer(&d, nullptr, &st);
    g_ctx->CopyResource(st.Get(), r.buf.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    g_ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m);
    std::vector<uint32_t> out(r.bytes / 4);
    std::memcpy(out.data(), m.pData, r.bytes);
    g_ctx->Unmap(st.Get(), 0);
    return out;
}

struct Tex
{
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    UINT w = 0, h = 0;
    DXGI_FORMAT fmt{};
};
Tex MakeTex(UINT w, UINT h, DXGI_FORMAT fmt, bool uav, const void* init = nullptr, UINT pitch = 0)
{
    Tex t;
    t.w = w;
    t.h = h;
    t.fmt = fmt;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = fmt;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0);
    D3D11_SUBRESOURCE_DATA s{ init, pitch, 0 };
    g_dev->CreateTexture2D(&d, init ? &s : nullptr, &t.tex);
    g_dev->CreateShaderResourceView(t.tex.Get(), nullptr, &t.srv);
    if (uav)
        g_dev->CreateUnorderedAccessView(t.tex.Get(), nullptr, &t.uav);
    return t;
}
// Reads a texture as floats (RGBA16F / RG16F / R16F: halves; R32F: floats), `channels` per texel.
std::vector<float> ReadTex(const Tex& t, int channels, bool half)
{
    D3D11_TEXTURE2D_DESC d{};
    t.tex->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> st;
    g_dev->CreateTexture2D(&d, nullptr, &st);
    g_ctx->CopyResource(st.Get(), t.tex.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    g_ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m);
    std::vector<float> out(size_t(t.w) * t.h * channels);
    for (UINT y = 0; y < t.h; ++y)
        for (UINT x = 0; x < t.w * channels; ++x)
        {
            const uint8_t* row = static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch;
            if (half)
            {
                uint16_t v;
                std::memcpy(&v, row + x * 2, 2);
                out[size_t(y) * t.w * channels + x] = FromHalf(v);
            }
            else
                std::memcpy(&out[size_t(y) * t.w * channels + x], row + x * 4, 4);
        }
    g_ctx->Unmap(st.Get(), 0);
    return out;
}

ComPtr<ID3D11Buffer> MakeCb(UINT bytes)
{
    D3D11_BUFFER_DESC d{ bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
    ComPtr<ID3D11Buffer> b;
    g_dev->CreateBuffer(&d, nullptr, &b);
    return b;
}

ComPtr<ID3D11ComputeShader> Cs(const BYTE* code, size_t size)
{
    ComPtr<ID3D11ComputeShader> s;
    if (FAILED(g_dev->CreateComputeShader(code, size, nullptr, &s)))
        std::printf("CreateComputeShader failed\n");
    return s;
}

// cbuffer layouts (rc_frame.hlsl RcFrame, rc_gather.hlsl RcMergeParams)
struct Frame
{
    XMFLOAT4X4 clipToWorld, worldToClip;
    int32_t camCell[4];
    float camFrac[4], proj[4];
    uint32_t screen[4], frameInfo[4];
    float params[4], camPos[4], reserved[4];
};
static_assert(sizeof(Frame) == 256);
struct Params
{
    float composite[4], gather[4];
    uint32_t flags[4];
    float debug[4];
    XMFLOAT4X4 clipToPrevClip;
};
static_assert(sizeof(Params) == 128);

void Dispatch(ID3D11ComputeShader* cs, std::initializer_list<std::pair<UINT, ID3D11ShaderResourceView*>> srvs,
    std::initializer_list<ID3D11UnorderedAccessView*> uavs, ID3D11Buffer* frame, ID3D11Buffer* pass, ID3D11Buffer* params,
    UINT gx, UINT gy, ID3D11Buffer* indirect = nullptr, UINT offset = 0, ID3D11SamplerState* linear = nullptr)
{
    g_ctx->CSSetShader(cs, nullptr, 0);
    ID3D11Buffer* cbs[5] = { frame, pass, nullptr, nullptr, params };
    g_ctx->CSSetConstantBuffers(0, 5, cbs);
    if (linear)
    {
        ID3D11SamplerState* s[2] = { linear, linear };
        g_ctx->CSSetSamplers(0, 2, s);
    }
    for (auto& [slot, srv] : srvs)
        g_ctx->CSSetShaderResources(slot, 1, &srv);
    std::vector<ID3D11UnorderedAccessView*> u(uavs);
    g_ctx->CSSetUnorderedAccessViews(0, UINT(u.size()), u.data(), nullptr);
    if (indirect)
        g_ctx->DispatchIndirect(indirect, offset);
    else
        g_ctx->Dispatch(gx, gy, 1);
    ID3D11ShaderResourceView* none = nullptr;
    for (auto& b : srvs)
        g_ctx->CSSetShaderResources(b.first, 1, &none);
    std::vector<ID3D11UnorderedAccessView*> nu(u.size(), nullptr);
    g_ctx->CSSetUnorderedAccessViews(0, UINT(nu.size()), nu.data(), nullptr);
}

// --- Probe set: keys, table, active lists, counters, args (as CSLifetime/CSSeed/CSFill would leave them) ---
struct Cell
{
    int x, y, z, level;
    bool operator<(const Cell& o) const { return std::tie(x, y, z, level) < std::tie(o.x, o.y, o.z, o.level); }
};
struct ProbeSet
{
    std::array<std::vector<Cell>, 4> cells;          // per cascade, entry order = active list order
    std::array<std::map<Cell, uint32_t>, 4> index;   // cell -> data index
    std::vector<uint32_t> table, probes, counters, args;

    uint32_t Add(uint32_t n, Cell c)
    {
        auto it = index[n].find(c);
        if (it != index[n].end())
            return it->second;
        uint32_t i = kBase[n] + uint32_t(cells[n].size());
        cells[n].push_back(c);
        index[n][c] = i;
        return i;
    }
    uint32_t Find(uint32_t n, Cell c) const
    {
        auto it = index[n].find(c);
        return it == index[n].end() ? kNoProbe : it->second;
    }
    void Build()
    {
        table.assign(2 * kTotal * 2, 0);
        probes.assign(kTotal * 8, 0);
        counters.assign(64, 0);
        args.assign(16 * 3, 0);
        for (uint32_t n = 0; n < kCascades; ++n)
        {
            for (uint32_t e = 0; e < cells[n].size(); ++e)
            {
                const Cell& c = cells[n][e];
                uint32_t i = kBase[n] + e;
                probes[i * 8 + 0] = uint32_t(c.x);
                probes[i * 8 + 1] = uint32_t(c.y);
                probes[i * 8 + 2] = uint32_t(c.z);
                probes[i * 8 + 3] = uint32_t(c.level + 1);
                probes[i * 8 + 4] = 32;                  // lifetime
                probes[(kBase[n] + e) * 8 + 6] = i;      // active-list entry e
                auto k = Key(c.x, c.y, c.z, c.level, n);
                uint32_t slots = 2 * kCap[n], base = 2 * kBase[n];
                bool placed = false;
                for (uint32_t t = 0; t < kTableProbes && !placed; ++t)
                {
                    uint32_t s = base + (k.first + t) % slots;
                    if (table[s * 2] == 0)
                    {
                        table[s * 2] = k.second;
                        table[s * 2 + 1] = i + 1;
                        placed = true;
                    }
                }
                if (!placed)
                    std::printf("table chain full in fixture\n");
            }
            counters[n] = uint32_t(cells[n].size());
            counters[32 + n] = uint32_t(cells[n].size());
            args[(4 + n) * 3 + 0] = uint32_t(cells[n].size());
            args[(4 + n) * 3 + 1] = 1;
            args[(4 + n) * 3 + 2] = 1;
        }
    }
    // Adds every trilinear merge parent ((c - 1) >> 1 + o) of cascade n-1 into cascade n, for n = 1..3.
    void AddParents(uint32_t n, const Cell* skip = nullptr)
    {
        std::vector<Cell> kids = cells[n - 1];
        for (const Cell& c : kids)
            for (int o = 0; o < 8; ++o)
            {
                Cell p{ ((c.x - 1) >> 1) + (o & 1), ((c.y - 1) >> 1) + ((o >> 1) & 1), ((c.z - 1) >> 1) + (o >> 2), c.level };
                if (skip && !(p < *skip) && !(*skip < p))
                    continue;
                Add(n, p);
            }
    }
};

float ParentWeight(const Cell& c, int o)
{
    const int cx[3] = { c.x, c.y, c.z };
    float w = 1.0f;
    for (int a = 0; a < 3; ++a)
        w *= (((o >> a) & 1) == (~cx[a] & 1)) ? 0.75f : 0.25f;
    return w;
}

struct GpuState
{
    Raw table, probes, counters, args, merged, reduced, mergedAux, reducedAux, mergedT0;
    std::array<Raw, 4> accum;
    ComPtr<ID3D11Buffer> frame, pass, params;
    std::array<ComPtr<ID3D11ComputeShader>, 4> merge;
    ComPtr<ID3D11ComputeShader> bake, gather, pack;
};

void Upload(GpuState& g, const ProbeSet& ps, const std::array<std::vector<uint32_t>, 4>& accum)
{
    g.table = MakeRaw(UINT(ps.table.size() * 4), ps.table.data());
    g.probes = MakeRaw(UINT(ps.probes.size() * 4), ps.probes.data());
    g.counters = MakeRaw(UINT(ps.counters.size() * 4), ps.counters.data());
    g.args = MakeRaw(UINT(ps.args.size() * 4), ps.args.data(), D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS);
    g.merged = MakeRaw(kCap[0] * 32 * 4);
    g.reduced = MakeRaw(kReducedTotal * 4);
    g.mergedAux = MakeRaw(kCap[0] * 32 * 4);
    g.reducedAux = MakeRaw(kReducedTotal * 4);
    g.mergedT0 = MakeRaw(kCap[0] * 32 * 4);
    for (uint32_t n = 0; n < 4; ++n)
        g.accum[n] = MakeRaw(UINT(accum[n].size() * 4), accum[n].data());
    g.frame = MakeCb(256);
    g.pass = MakeCb(16);
    g.params = MakeCb(sizeof(Params));
    g.merge = { Cs(g_rcMerge0, sizeof(g_rcMerge0)), Cs(g_rcMerge1, sizeof(g_rcMerge1)), Cs(g_rcMerge2, sizeof(g_rcMerge2)),
        Cs(g_rcMerge3, sizeof(g_rcMerge3)) };
    g.bake = Cs(g_rcBake, sizeof(g_rcBake));
    g.gather = Cs(g_rcGather, sizeof(g_rcGather));
    g.pack = Cs(g_rcPack, sizeof(g_rcPack));
}

void RunMerge(GpuState& g, const Frame& f, uint32_t flags)
{
    g_ctx->UpdateSubresource(g.frame.Get(), 0, nullptr, &f, 0, 0);
    for (int n = 3; n >= 0; --n)
    {
        const uint32_t pass[4] = { uint32_t(n), flags, 0, 0 };
        g_ctx->UpdateSubresource(g.pass.Get(), 0, nullptr, pass, 0, 0);
        Dispatch(g.merge[n].Get(), { { 4, g.table.srv.Get() }, { 5, g.probes.srv.Get() }, { 7, g.counters.srv.Get() } },
            { g.accum[n].uav.Get(), g.merged.uav.Get(), g.reduced.uav.Get(), g.mergedAux.uav.Get(), g.reducedAux.uav.Get(),
              g.mergedT0.uav.Get() },
            g.frame.Get(), g.pass.Get(), nullptr, 0, 0, g.args.buf.Get(), 12 * (4 + n));
    }
}

// --- CPU mirror of rc_merge.hlsl ---
struct BinValue
{
    float r = 0, g = 0, b = 0, v = 0;
    uint32_t rays = 0;
    bool valid = false;
};
struct Mirror
{
    std::vector<BinValue> merged;                  // c0 slots
    std::vector<BinValue> reduced;                 // reduced slots (valid = not RcNoReduced)
    std::array<std::vector<uint32_t>, 4> accum;    // after decay
};
Mirror MirrorMerge(const ProbeSet& ps, std::array<std::vector<uint32_t>, 4> accum, float keep, bool countWeight)
{
    Mirror m;
    m.merged.assign(kCap[0] * 32, {});
    m.reduced.assign(kReducedTotal, {});
    for (int n = 3; n >= 0; --n)
    {
        for (uint32_t e = 0; e < ps.cells[n].size(); ++e)
        {
            const Cell& c = ps.cells[n][e];
            uint32_t index = kBase[n] + e;
            uint32_t parents[8];
            float pw[8];
            for (int o = 0; o < 8; ++o)
            {
                parents[o] = kNoProbe;
                pw[o] = 0;
                if (n < 3)
                {
                    Cell p{ ((c.x - 1) >> 1) + (o & 1), ((c.y - 1) >> 1) + ((o >> 1) & 1), ((c.z - 1) >> 1) + (o >> 2), c.level };
                    parents[o] = ps.Find(n + 1, p);
                    pw[o] = ParentWeight(c, o);
                }
            }
            std::vector<BinValue> values(Bins(n));
            for (uint32_t bin = 0; bin < Bins(n); ++bin)
            {
                uint32_t* a = &accum[n][BinSlot(n, index, bin) * 4];
                uint32_t rays = a[3] & 0xffffu, pass = std::min(a[3] >> 16, rays);
                if (!rays)
                    continue;
                float scale = float(kCountUnit) / (kRadianceScale * float(rays));
                float R[3] = { float(a[0]) * scale, float(a[1]) * scale, float(a[2]) * scale };
                float T = float(pass) / float(rays);
                float P[3] = { 0, 0, 0 }, PV = 1.0f;
                if (n < 3 && T > 0)
                {
                    float s[3] = { 0, 0, 0 }, sv = 0, ws = 0;
                    for (int o = 0; o < 8; ++o)
                    {
                        if (parents[o] == kNoProbe)
                            continue;
                        const BinValue& red = m.reduced[ReducedSlot(n + 1, parents[o], bin)];
                        if (!red.valid)
                            continue;
                        float w = pw[o] * (countWeight ? float(std::min(red.rays, 0xffffu)) : 1.0f);
                        if (!(w > 0))
                            continue;
                        s[0] += w * red.r; s[1] += w * red.g; s[2] += w * red.b;
                        sv += w * red.v;
                        ws += w;
                    }
                    if (ws > 0)
                    {
                        for (int k = 0; k < 3; ++k)
                            P[k] = s[k] / ws;
                        PV = sv / ws;
                    }
                }
                BinValue v;
                v.r = R[0] + T * P[0];
                v.g = R[1] + T * P[1];
                v.b = R[2] + T * P[2];
                v.v = T * PV;
                v.rays = rays;
                v.valid = true;
                values[bin] = v;
                // decay
                uint32_t keptRays = uint32_t(float(rays) * keep);
                float ratio = float(keptRays) / float(rays);
                uint32_t keptPass = std::min(uint32_t(float(pass) * ratio + 0.5f), keptRays);
                for (int k = 0; k < 3; ++k)
                    a[k] = keptRays ? uint32_t(float(a[k]) * ratio + 0.5f) : 0u;
                a[3] = keptRays | (keptPass << 16);
            }
            if (n == 0)
            {
                for (uint32_t bin = 0; bin < 32; ++bin)
                {
                    BinValue v = values[bin];
                    if (v.valid)
                    {
                        XMFLOAT3 q = UnpackR11G11B10(PackR11G11B10(v.r, v.g, v.b));
                        v.r = q.x; v.g = q.y; v.b = q.z;
                    }
                    m.merged[BinSlot(0, index, bin)] = v;
                }
            }
            else
            {
                for (uint32_t j = 0; j < Bins(n - 1); ++j)
                {
                    BinValue sum;
                    float valid = 0;
                    for (uint32_t k = 0; k < 4; ++k)
                    {
                        const BinValue& v = values[4 * j + k];
                        if (!v.valid)
                            continue;
                        sum.r += v.r; sum.g += v.g; sum.b += v.b; sum.v += v.v;
                        sum.rays += v.rays;
                        valid += 1;
                    }
                    BinValue out;
                    if (valid > 0)
                    {
                        XMFLOAT3 q = UnpackR11G11B10(PackR11G11B10(sum.r / valid, sum.g / valid, sum.b / valid));
                        out = { q.x, q.y, q.z, float(uint32_t(std::clamp(sum.v / valid, 0.0f, 1.0f) * 65535.0f + 0.5f)) / 65535.0f,
                            std::min(sum.rays, 0xffffu), true };
                    }
                    m.reduced[ReducedSlot(n, index, j)] = out;
                }
            }
        }
    }
    m.accum = std::move(accum);
    return m;
}

Frame BaseFrame()
{
    Frame f{};
    XMStoreFloat4x4(&f.clipToWorld, XMMatrixIdentity());
    XMStoreFloat4x4(&f.worldToClip, XMMatrixIdentity());
    f.params[0] = 400.0f;
    f.params[1] = 24.0f;
    f.params[3] = 0.9f;
    return f;
}

// ------------------------------------------------------------------ suites
void SuiteMerge()
{
    const char* S = "merge-mirror";
    std::printf("suite %s / merge-rules\n", S);
    ProbeSet ps;
    // c0: 4x2x2 block at level 3 around a negative corner (tests arithmetic shifts), plus a lone probe far away.
    for (int x = -2; x < 2; ++x)
        for (int y = 5; y < 7; ++y)
            for (int z = -9; z < -7; ++z)
                ps.Add(0, { x, y, z, 3 });
    ps.Add(0, { 1000, -1000, 77, 6 });
    // c1 parents, with one deliberately missing (renormalisation over 7 parents).
    const Cell missing{ ((0 - 1) >> 1), ((5 - 1) >> 1), ((-9 - 1) >> 1), 3 };
    ps.AddParents(1, &missing);
    ps.AddParents(2);
    ps.AddParents(3);
    ps.Build();
    std::array<std::vector<uint32_t>, 4> accum;
    std::mt19937 rng(1234);
    std::uniform_int_distribution<int> pick(0, 99);
    for (uint32_t n = 0; n < 4; ++n)
    {
        accum[n].assign(size_t(kCap[n]) * Bins(n) * 4, 0);
        for (uint32_t e = 0; e < ps.cells[n].size(); ++e)
            for (uint32_t bin = 0; bin < Bins(n); ++bin)
            {
                uint32_t* a = &accum[n][BinSlot(n, kBase[n] + e, bin) * 4];
                int r = pick(rng);
                if (r < (n == 3 ? 55 : 25))
                    continue; // empty bin
                uint32_t rays = 1 + uint32_t(pick(rng)) % 40, hits = uint32_t(pick(rng)) % (rays + 1);
                float L[3] = { 0.05f * float(pick(rng)), 0.03f * float(pick(rng)), 0.01f * float(pick(rng)) };
                for (int k = 0; k < 3; ++k)
                    a[k] = hits * uint32_t(std::min(L[k], 64.0f) * kRadianceScale + 0.5f);
                a[3] = rays * kCountUnit | ((rays - hits) * kCountUnit << 16);
            }
    }
    // Rule probes: entry 0 of c0 (cell -2,5,-9), bin 0 = all hits radiance (2, 1, 0.5); bin 1 = all pass-through.
    const uint32_t ruleProbe = kBase[0];
    {
        uint32_t* a = &accum[0][BinSlot(0, ruleProbe, 0) * 4];
        a[0] = 12 * 2048; a[1] = 12 * 1024; a[2] = 12 * 512; a[3] = 12 * kCountUnit;
        uint32_t* b = &accum[0][BinSlot(0, ruleProbe, 1) * 4];
        b[0] = b[1] = b[2] = 0; b[3] = 9 * kCountUnit | (9 * kCountUnit << 16);
    }
    // Sentinel: c1 entry 0, bins 0..3 empty -> its reduced slot j = 0 must be RcNoReduced.
    for (uint32_t bin = 0; bin < 4; ++bin)
        std::fill_n(&accum[1][BinSlot(1, kBase[1], bin) * 4], 4, 0u);
    const auto before = accum;

    GpuState g;
    Upload(g, ps, accum);
    Frame f = BaseFrame();
    RunMerge(g, f, 1u /* count weight */);
    const Mirror m = MirrorMerge(ps, accum, 0.9f, true);

    auto merged = ReadRaw(g.merged), mergedAux = ReadRaw(g.mergedAux), reduced = ReadRaw(g.reduced),
         reducedAux = ReadRaw(g.reducedAux);
    std::array<std::vector<uint32_t>, 4> gpuAccum;
    for (uint32_t n = 0; n < 4; ++n)
        gpuAccum[n] = ReadRaw(g.accum[n]);

    int binsChecked = 0;
    for (uint32_t e = 0; e < ps.cells[0].size(); ++e)
        for (uint32_t bin = 0; bin < 32; ++bin)
        {
            uint32_t slot = BinSlot(0, kBase[0] + e, bin);
            const BinValue& v = m.merged[slot];
            uint32_t aux = mergedAux[slot];
            if (!v.valid)
            {
                Check(merged[slot] == 0 && aux == 0, S, "empty c0 bin writes 0");
                continue;
            }
            XMFLOAT3 q = UnpackR11G11B10(merged[slot]);
            char what[160];
            std::snprintf(what, sizeof(what), "c0 e%u bin %u merged (%g %g %g) vs mirror (%g %g %g)", e, bin, q.x, q.y, q.z,
                v.r, v.g, v.b);
            Check(Near(q.x, v.r, 0.04f, 2e-3f) && Near(q.y, v.g, 0.04f, 2e-3f) && Near(q.z, v.b, 0.07f, 2e-3f), S, what);
            Check(std::fabs(float(aux & 0xffff) / 65535.0f - v.v) < 3e-3f && (aux >> 16) == std::min(v.rays, 0xffffu), S,
                "c0 aux V / rays e" + std::to_string(e) + " bin " + std::to_string(bin));
            ++binsChecked;
        }
    int redChecked = 0;
    for (uint32_t n = 1; n < 4; ++n)
        for (uint32_t e = 0; e < ps.cells[n].size(); ++e)
            for (uint32_t j = 0; j < Bins(n - 1); ++j)
            {
                uint32_t slot = ReducedSlot(n, kBase[n] + e, j);
                const BinValue& v = m.reduced[slot];
                if (!v.valid)
                {
                    Check(reduced[slot] == kNoReduced && reducedAux[slot] == 0, S, "empty group -> RcNoReduced");
                    continue;
                }
                XMFLOAT3 q = UnpackR11G11B10(reduced[slot]);
                Check(reduced[slot] != kNoReduced && Near(q.x, v.r, 0.04f, 2e-3f) && Near(q.y, v.g, 0.04f, 2e-3f) &&
                        Near(q.z, v.b, 0.07f, 2e-3f),
                    S, "c" + std::to_string(n) + " reduced e" + std::to_string(e) + " j " + std::to_string(j));
                Check(std::fabs(float(reducedAux[slot] & 0xffff) / 65535.0f - v.v) < 3e-3f &&
                        (reducedAux[slot] >> 16) == v.rays,
                    S, "reduced aux");
                ++redChecked;
            }
    int decayChecked = 0;
    for (uint32_t n = 0; n < 4; ++n)
        for (uint32_t e = 0; e < ps.cells[n].size(); ++e)
            for (uint32_t bin = 0; bin < Bins(n); ++bin)
            {
                uint32_t s = BinSlot(n, kBase[n] + e, bin) * 4;
                bool ok = true;
                for (int k = 0; k < 4; ++k)
                    ok &= std::abs(int64_t(gpuAccum[n][s + k]) - int64_t(m.accum[n][s + k])) <= 1;
                Check(ok, S, "decayed accumulator c" + std::to_string(n));
                ++decayChecked;
            }
    std::printf("  %d c0 bins, %d reduced groups, %d decayed bins compared\n", binsChecked, redChecked, decayChecked);

    // --- rules, on GPU outputs only ---
    const char* R = "merge-rules";
    {
        XMFLOAT3 q = UnpackR11G11B10(merged[BinSlot(0, ruleProbe, 0)]);
        Check(Near(q.x, 2.0f, 0.01f, 0) && Near(q.y, 1.0f, 0.01f, 0) && Near(q.z, 0.5f, 0.01f, 0) &&
                (mergedAux[BinSlot(0, ruleProbe, 0)] & 0xffff) == 0,
            R, "T = 0: merged = own radiance, V = 0 (parent blocked)");
        // T = 1: renormalised trilinear mean over the parents that exist, weights 0.75/0.25 x ray count, read from the
        // GPU's own reduced c1 values.
        const Cell& c = ps.cells[0][0];
        float s[3] = { 0, 0, 0 }, sv = 0, ws = 0;
        int found = 0;
        for (int o = 0; o < 8; ++o)
        {
            Cell p{ ((c.x - 1) >> 1) + (o & 1), ((c.y - 1) >> 1) + ((o >> 1) & 1), ((c.z - 1) >> 1) + (o >> 2), c.level };
            uint32_t pi = ps.Find(1, p);
            if (pi == kNoProbe)
                continue;
            ++found;
            uint32_t slot = ReducedSlot(1, pi, 1);
            if (reduced[slot] == kNoReduced)
                continue;
            XMFLOAT3 v = UnpackR11G11B10(reduced[slot]);
            float w = ParentWeight(c, o) * float(reducedAux[slot] >> 16);
            s[0] += w * v.x; s[1] += w * v.y; s[2] += w * v.z;
            sv += w * float(reducedAux[slot] & 0xffff) / 65535.0f;
            ws += w;
        }
        Check(found == 7, R, "fixture: the rule probe has exactly 7 of 8 parents (" + std::to_string(found) + ")");
        XMFLOAT3 q1 = UnpackR11G11B10(merged[BinSlot(0, ruleProbe, 1)]);
        Check(ws > 0 && Near(q1.x, s[0] / ws, 0.04f, 1e-3f) && Near(q1.y, s[1] / ws, 0.04f, 1e-3f) &&
                Near(q1.z, s[2] / ws, 0.07f, 1e-3f) &&
                std::fabs(float(mergedAux[BinSlot(0, ruleProbe, 1)] & 0xffff) / 65535.0f - sv / ws) < 3e-3f,
            R, "T = 1: merged = renormalised trilinear parent mean (7 parents), V = parent V");
        Check(reduced[ReducedSlot(1, kBase[1], 0)] == kNoReduced, R, "all-empty group of 4 -> RcNoReduced");
        // weights sum: 0.75/0.25 per axis over all 8 corners is 1
        float total = 0;
        for (int o = 0; o < 8; ++o)
            total += ParentWeight(c, o);
        Check(std::fabs(total - 1.0f) < 1e-6f, R, "trilinear weights sum to 1");
    }
    int meanChecked = 0;
    for (uint32_t n = 0; n < 4; ++n)
        for (uint32_t e = 0; e < ps.cells[n].size(); ++e)
            for (uint32_t bin = 0; bin < Bins(n); ++bin)
            {
                uint32_t s = BinSlot(n, kBase[n] + e, bin) * 4;
                uint32_t r0 = before[n][s + 3] & 0xffff, r1 = gpuAccum[n][s + 3] & 0xffff;
                if (r0 < 8 * kCountUnit)
                    continue;
                bool ok = r1 == uint32_t(float(r0) * 0.9f);
                for (int k = 0; k < 3; ++k)
                    ok &= Near(float(gpuAccum[n][s + k]) / float(r1), float(before[n][s + k]) / float(r0), 0.01f, 0.05f);
                ok &= Near(float(gpuAccum[n][s + 3] >> 16) / float(r1), float(before[n][s + 3] >> 16) / float(r0), 0.02f, 0.01f);
                Check(ok, R, "decay keeps mean radiance and T (c" + std::to_string(n) + ")");
                ++meanChecked;
            }
    std::printf("  %d bins checked for mean-preserving decay\n", meanChecked);
}

// Constant field c with transmittance T in cascades 0..2 and T3 in cascade 3 over a plane: merge -> bake -> gather -> pack.
void SuiteField(const char* S, float c, float cUpper, bool allPass)
{
    std::printf("suite %s\n", S);
    const UINT W = 64, H = 48, RX = 32, RY = 24;
    const double eye[3] = { 1000.3, 2.2, -500.7 };
    const float planeZ = 4.0f;
    XMMATRIX proj = XMMatrixPerspectiveFovLH(XMConvertToRadians(60.0f), float(W) / float(H), 0.05f, 1000.0f);
    XMFLOAT4X4 pm;
    XMStoreFloat4x4(&pm, proj);
    Frame f = BaseFrame();
    XMVECTOR det;
    XMStoreFloat4x4(&f.worldToClip, proj);
    XMStoreFloat4x4(&f.clipToWorld, XMMatrixInverse(&det, proj));
    for (int i = 0; i < 3; ++i)
    {
        double cell = std::floor(eye[i] / double(kBaseCell));
        f.camCell[i] = int32_t(cell);
        f.camFrac[i] = float(eye[i] - cell * double(kBaseCell));
        f.camPos[i] = float(eye[i]);
    }
    f.proj[0] = pm._11;
    f.proj[1] = pm._22;
    f.proj[2] = pm._33;
    f.proj[3] = pm._43;
    f.screen[0] = W; f.screen[1] = H; f.screen[2] = RX; f.screen[3] = RY;
    f.frameInfo[0] = 1;
    f.frameInfo[2] = 0; // no G-buffer (depth normals), no object motion
    f.params[2] = 2.0f / (pm._11 * float(W));
    const float pixelWorld = f.params[2] * planeZ;
    const int lower = 5;                                          // 0.5 m cells
    const float wanted = 0.5f * std::exp2(0.4f);                  // upper-level weight 0.4 with LodOverlap 1
    f.params[1] = wanted / pixelWorld;

    // Probes: every c0 cell around the plane at the two levels, then all trilinear parents up to c3.
    ProbeSet ps;
    for (int level = lower; level <= lower + 1; ++level)
    {
        double size = double(kBaseCell) * std::exp2(level);
        double hx = planeZ * std::tan(XMConvertToRadians(30.0f)) * double(W) / double(H) + 3 * size, hy = planeZ * 0.58 + 3 * size;
        auto cellOf = [&](double v) { return int(std::floor(std::floor(v / double(kBaseCell)) / std::exp2(level))); };
        for (int x = cellOf(eye[0] - hx); x <= cellOf(eye[0] + hx); ++x)
            for (int y = cellOf(eye[1] - hy); y <= cellOf(eye[1] + hy); ++y)
                for (int z = cellOf(eye[2] + 0.65 * planeZ - 3 * size); z <= cellOf(eye[2] + planeZ + 3 * size); ++z) // sphere: corners at 0.72 planeZ
                    ps.Add(0, { x, y, z, level });
    }
    ps.AddParents(1);
    ps.AddParents(2);
    ps.AddParents(3);
    ps.Build();
    std::printf("  probes %zu / %zu / %zu / %zu\n", ps.cells[0].size(), ps.cells[1].size(), ps.cells[2].size(), ps.cells[3].size());
    std::array<std::vector<uint32_t>, 4> accum;
    // Field value c on the lower LOD level's probe chain, cUpper on the upper one's: the gather must return the
    // floor-based blend (1 - 0.4) c + 0.4 cUpper.
    // cUpper < 0: the upper chain gets no deposits at all (the tracer's lower-level-only state): gather must fall
    // back to the lower level, = c.
    const bool upperEmpty = cUpper < 0.0f;
    const auto fieldAt = [&](int level) { return level == lower + 1 ? cUpper : c; };
    const auto emptyProbe = [&](uint32_t n, uint32_t e) { return upperEmpty && ps.cells[n][e].level == lower + 1; };
    for (uint32_t n = 0; n < 4; ++n)
    {
        accum[n].assign(size_t(kCap[n]) * Bins(n) * 4, 0);
        for (uint32_t e = 0; e < ps.cells[n].size(); ++e)
            for (uint32_t bin = 0; bin < Bins(n); ++bin)
            {
                if (emptyProbe(n, e))
                    continue;
                uint32_t* a = &accum[n][BinSlot(n, kBase[n] + e, bin) * 4];
                // 10 rays: 6 hits + 4 pass in c0..c2, 10 hits in c3 -> merged = c everywhere, V = 0.
                uint32_t rays = 10, hits = allPass ? 0 : (n == 3 ? 10 : 6);
                const uint32_t q = uint32_t(fieldAt(ps.cells[n][e].level) * kRadianceScale + 0.5f);
                a[0] = a[1] = a[2] = hits * q;
                a[3] = rays * kCountUnit | ((rays - hits) * kCountUnit << 16);
            }
    }
    const float expectV = allPass ? 1.0f : 0.0f;
    const float expectL = allPass ? 0.0f : upperEmpty ? c : 0.6f * c + 0.4f * cUpper; // gather / pack
    const auto probeL = [&](uint32_t e) { return allPass ? 0.0f : fieldAt(ps.cells[0][e].level); };

    GpuState g;
    Upload(g, ps, accum);
    RunMerge(g, f, 1u);
    auto merged = ReadRaw(g.merged), mergedAux = ReadRaw(g.mergedAux);
    bool mergedOk = true;
    for (uint32_t e = 0; e < ps.cells[0].size(); ++e)
        for (uint32_t bin = 0; bin < 32; ++bin)
        {
            if (emptyProbe(0, e))
            {
                mergedOk &= merged[BinSlot(0, e, bin)] == 0 && mergedAux[BinSlot(0, e, bin)] == 0;
                continue;
            }
            XMFLOAT3 v = UnpackR11G11B10(merged[BinSlot(0, e, bin)]);
            float vis = float(mergedAux[BinSlot(0, e, bin)] & 0xffff) / 65535.0f;
            mergedOk &= Near(v.x, probeL(e), 0.02f, 1e-4f) && Near(v.z, probeL(e), 0.04f, 1e-4f) && std::fabs(vis - expectV) < 1e-3f;
        }
    Check(mergedOk, S, "merged c0 = field value, V as expected, on every bin");
    // AO split (P2): each c0 bin's own interval transmittance, here 4 of 10 rays pass (all when allPass).
    const float expectT0 = allPass ? 1.0f : 0.4f;
    {
        auto T0 = ReadRaw(g.mergedT0);
        bool t0Ok = true;
        for (uint32_t e = 0; e < ps.cells[0].size(); ++e)
            for (uint32_t bin = 0; bin < 32; ++bin)
            {
                float t;
                std::memcpy(&t, &T0[BinSlot(0, e, bin)], 4);
                t0Ok &= emptyProbe(0, e) ? T0[BinSlot(0, e, bin)] == 0u : std::fabs(t - expectT0) < 1e-5f;
            }
        Check(t0Ok, S, "merged T0 (split buffer) = c0 transmittance " + std::to_string(expectT0).substr(0, 4) + " on every bin, 0 on empty probes");
    }

    // Bake
    Tex bakeA = MakeTex(2048, 1536, DXGI_FORMAT_R16G16B16A16_FLOAT, true), bakeB = MakeTex(2048, 1536, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
    const float zero[4] = {};
    g_ctx->ClearUnorderedAccessViewFloat(bakeA.uav.Get(), zero);
    g_ctx->ClearUnorderedAccessViewFloat(bakeB.uav.Get(), zero);
    Params p{};
    p.composite[0] = 2.2f; p.composite[1] = 1.0f; p.composite[2] = 1.0f; p.composite[3] = 0.05f;
    p.gather[0] = 1.0f; p.gather[1] = 0.25f;
    p.flags[0] = 2u | 4u; // count weight, sky visibility
    p.debug[0] = 1.0f;
    g_ctx->UpdateSubresource(g.params.Get(), 0, nullptr, &p, 0, 0);
    Dispatch(g.bake.Get(), { { 5, g.probes.srv.Get() }, { 7, g.counters.srv.Get() }, { 17, g.merged.srv.Get() }, { 19, g.mergedAux.srv.Get() },
            { 20, g.mergedT0.srv.Get() } },
        { bakeA.uav.Get(), bakeB.uav.Get() }, g.frame.Get(), g.pass.Get(), g.params.Get(), 0, 0, g.args.buf.Get(), 12 * 4);
    auto A = ReadTex(bakeA, 4, true), B = ReadTex(bakeB, 4, true);
    bool bakeOk = true;
    int texels = 0;
    for (uint32_t e = 0; e < ps.cells[0].size(); ++e)
        for (uint32_t t = 0; t < 64; ++t)
        {
            uint32_t x = (e % 256) * 8 + (t & 7), y = (e / 256) * 8 + (t >> 3);
            size_t i = size_t(y) * 2048 + x;
            float cover = B[i * 4], rays = B[i * 4 + 1], v0 = B[i * 4 + 2];
            if (emptyProbe(0, e))
            {
                bakeOk &= cover == 0.0f && rays == 0.0f && v0 == 0.0f && A[i * 4] == 0.0f;
                continue;
            }
            bakeOk &= Near(cover, 1.0f, 2e-3f, 0) && Near(rays, 32.0f * 10.0f * float(kCountUnit) / 1024.0f, 1e-3f, 0) &&
                Near(A[i * 4] / cover, probeL(e), 0.02f, 1e-3f) && Near(A[i * 4 + 3] / cover, expectV, 0, 2e-3f) &&
                Near(v0 / cover, expectT0, 0, 2e-3f);
            ++texels;
        }
    Check(bakeOk, S, "bake: every texel (border included) = field value, coverage 1, probe ray units 32 x 10 x 16 / 1024, V0 = T0 (" + std::to_string(texels) + " texels)");

    // Gather over the plane, then pack.
    // The LOD picks levels by eye distance (rcLodDistance, review fix E), so the gather / pack checks below run on a
    // sphere of radius planeZ around the eye: every pixel centre is planeZ from the eye, one level and upper weight 0.4
    // everywhere. viewZ = each pixel's view depth on it (history depth, fade); the later checks go back to the plane.
    const std::vector<float> planeDepth(size_t(W) * H, (pm._33 * planeZ + pm._43) / planeZ);
    std::vector<float> depth(size_t(W) * H), viewZ(size_t(W) * H);
    for (UINT y = 0; y < H; ++y)
        for (UINT x = 0; x < W; ++x)
        {
            const float rx = ((float(x) + 0.5f) / float(W) * 2.0f - 1.0f) / pm._11;
            const float ry = (1.0f - (float(y) + 0.5f) / float(H) * 2.0f) / pm._22;
            const float z = planeZ / std::sqrt(1.0f + rx * rx + ry * ry);
            viewZ[size_t(y) * W + x] = z;
            depth[size_t(y) * W + x] = (pm._33 * z + pm._43) / z;
        }
    Tex depthTex = MakeTex(W, H, DXGI_FORMAT_R32_FLOAT, false, depth.data(), W * 4);
    Tex gatherTex = MakeTex(RX, RY, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
    Tex gatherSplit = MakeTex(RX, RY, DXGI_FORMAT_R16G16_FLOAT, true);
    Tex histA = MakeTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, true), histB = MakeTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    ComPtr<ID3D11SamplerState> linear;
    g_dev->CreateSamplerState(&sd, &linear);
    Dispatch(g.gather.Get(), { { 0, depthTex.srv.Get() }, { 4, g.table.srv.Get() }, { 5, g.probes.srv.Get() }, { 21, bakeA.srv.Get() },
            { 22, bakeB.srv.Get() } },
        { gatherTex.uav.Get(), gatherSplit.uav.Get() }, g.frame.Get(), g.pass.Get(), g.params.Get(), RX / 8, RY / 8, nullptr, 0,
        linear.Get());
    auto G = ReadTex(gatherTex, 4, true), GS = ReadTex(gatherSplit, 2, true);
    int valid = 0, good = 0;
    for (UINT i = 0; i < RX * RY; ++i)
    {
        if (G[i * 4 + 3] < 0)
        {
            if (g_verbose)
                std::printf("    record %u,%u not found, reason %g\n", i % RX, i / RX, G[i * 4]);
            continue;
        }
        ++valid;
        good += Near(G[i * 4], expectL, 0.02f, 1e-3f) && Near(G[i * 4 + 2], expectL, 0.03f, 1e-3f) && Near(G[i * 4 + 3], expectV, 0, 3e-3f);
    }
    Check(valid == int(RX * RY), S, "gather: every record found probes (" + std::to_string(valid) + "/" + std::to_string(RX * RY) + ")");
    Check(good == valid, S, "gather: every record = LOD blend 0.6 c + 0.4 c_upper, V (" + std::to_string(good) + "/" + std::to_string(valid) + ")");
    // Split: Vfar = (V + 0.02) / (V0 + 0.02) per level, blended by the effective upper weight (0 with the upper level
    // empty: its coverage drops out).
    const float expectVfar = std::min((expectV + 0.02f) / (expectT0 + 0.02f), 1.0f), expectWEff = upperEmpty ? 0.0f : 0.4f;
    {
        int splitGood = 0;
        for (UINT i = 0; i < RX * RY; ++i)
            splitGood += Near(GS[i * 2], expectVfar, 0, 3e-3f) && Near(GS[i * 2 + 1], float(lower) + expectWEff, 0, 8e-3f);
        Check(splitGood == int(RX * RY), S, "gather split: Vfar = (V + eps) / (V0 + eps) = " + std::to_string(expectVfar).substr(0, 5) +
            ", lower level + effective upper weight " + std::to_string(expectWEff).substr(0, 3) + " (" + std::to_string(splitGood) +
            "/" + std::to_string(RX * RY) + ")");
    }
    // AO radius rule (debug[3]): a level whose t0 is not inside the AO radius gets V0 = 1 (Vfar = V). Level 5: t0
    // 0.80 m, level 6 1.60 m: radius 0.5 m takes both, 1.2 m the upper only.
    for (float radius : { 0.5f, 1.2f })
    {
        Params q = p;
        q.debug[3] = radius;
        g_ctx->UpdateSubresource(g.params.Get(), 0, nullptr, &q, 0, 0);
        Tex g2 = MakeTex(RX, RY, DXGI_FORMAT_R16G16B16A16_FLOAT, true), s2 = MakeTex(RX, RY, DXGI_FORMAT_R16G16_FLOAT, true);
        Dispatch(g.gather.Get(), { { 0, depthTex.srv.Get() }, { 4, g.table.srv.Get() }, { 5, g.probes.srv.Get() }, { 21, bakeA.srv.Get() },
                { 22, bakeB.srv.Get() } },
            { g2.uav.Get(), s2.uav.Get() }, g.frame.Get(), g.pass.Get(), g.params.Get(), RX / 8, RY / 8, nullptr, 0, linear.Get());
        auto S2 = ReadTex(s2, 2, true);
        const float farV = (expectV + 0.02f) / (1.0f + 0.02f), nearV = (expectV + 0.02f) / (expectT0 + 0.02f);
        const float fL = radius <= 0.8f ? farV : nearV, fU = farV;
        const float expect = std::min(fL + expectWEff * (fU - fL), 1.0f);
        int good = 0;
        for (UINT i = 0; i < RX * RY; ++i)
            good += Near(S2[i * 2], expect, 0, 3e-3f);
        Check(good == int(RX * RY), S, "gather split, AO radius " + std::to_string(radius).substr(0, 3) + " m: levels with t0 >= radius "
            "get V0 = 1, Vfar " + std::to_string(expect).substr(0, 5) + " (" + std::to_string(good) + "/" + std::to_string(RX * RY) + ")");
    }
    g_ctx->UpdateSubresource(g.params.Get(), 0, nullptr, &p, 0, 0);

    Dispatch(g.pack.Get(), { { 0, depthTex.srv.Get() }, { 23, gatherTex.srv.Get() }, { 20, gatherSplit.srv.Get() } },
        { histA.uav.Get(), histB.uav.Get() }, g.frame.Get(), g.pass.Get(), g.params.Get(), W / 8, H / 8);
    auto HA = ReadTex(histA, 4, true), HB = ReadTex(histB, 4, true);
    const float e = std::pow(expectL, 1.0f / 2.2f), v = std::pow(expectV, 1.0f / 2.2f);
    int packGood = 0;
    for (UINT i = 0; i < W * H; ++i)
        packGood += Near(HA[i * 4], e, 0.02f, 2e-3f) && Near(HA[i * 4 + 3], viewZ[i], 2e-3f, 0) && Near(HB[i * 4], v, 0, 3e-3f) &&
            HB[i * 4 + 1] == -1.0f;
    Check(packGood == int(W * H), S, "pack: history = pow(c, 1/2.2), the pixel's view depth, pow(V, 1/2.2), Vfar -1 without the AO flag (" +
        std::to_string(packGood) + "/" + std::to_string(W * H) + ")");
    // With the AO split flag (RcMpAoSplit 32, no fade): Vfar = pow(Vfar, 1/2.2), plus the effective upper weight.
    {
        Params q = p;
        q.flags[0] |= 32u;
        g_ctx->UpdateSubresource(g.params.Get(), 0, nullptr, &q, 0, 0);
        Dispatch(g.pack.Get(), { { 0, depthTex.srv.Get() }, { 23, gatherTex.srv.Get() }, { 20, gatherSplit.srv.Get() } },
            { histA.uav.Get(), histB.uav.Get() }, g.frame.Get(), g.pass.Get(), g.params.Get(), W / 8, H / 8);
        auto SB = ReadTex(histB, 4, true);
        const float vf = std::pow(expectVfar, 1.0f / 2.2f);
        int good = 0;
        for (UINT i = 0; i < W * H; ++i)
            good += Near(SB[i * 4], v, 0, 3e-3f) && Near(SB[i * 4 + 1], vf, 0, 4e-3f) && Near(SB[i * 4 + 2], expectWEff, 0, 3e-3f);
        Check(good == int(W * H), S, "pack, AO split: V unchanged, Vfar = pow(Vfar, 1/2.2) = " + std::to_string(vf).substr(0, 5) +
            ", upper weight (" + std::to_string(good) + "/" + std::to_string(W * H) + ")");
        // Records across a level boundary (lower 5 + 0.98 and lower 6 + 0.02 in a checkerboard): the pixel (level 5)
        // gets its own level's weight, about 1, not the mean of the two records' own weights (0.5).
        {
            std::vector<float> straddle(size_t(RX) * RY * 2);
            for (UINT y = 0; y < RY; ++y)
                for (UINT x = 0; x < RX; ++x)
                {
                    straddle[(size_t(y) * RX + x) * 2] = 0.5f;
                    straddle[(size_t(y) * RX + x) * 2 + 1] = ((x + y) & 1) ? 6.02f : 5.98f;
                }
            Tex st = MakeTex(RX, RY, DXGI_FORMAT_R32G32_FLOAT, false, straddle.data(), RX * 8);
            Dispatch(g.pack.Get(), { { 0, depthTex.srv.Get() }, { 23, gatherTex.srv.Get() }, { 20, st.srv.Get() } },
                { histA.uav.Get(), histB.uav.Get() }, g.frame.Get(), g.pass.Get(), g.params.Get(), W / 8, H / 8);
            auto TB = ReadTex(histB, 4, true);
            int own = 0;
            for (UINT i = 0; i < W * H; ++i)
                own += Near(TB[i * 4 + 2], 1.0f, 0, 3e-2f); // 0.98 where all of a pixel's records are the 5.98 ones
            Check(own == int(W * H), S, "pack, AO split: records across a level boundary, the pixel gets its own level's upper weight "
                "(1, not 0.5) (" + std::to_string(own) + "/" + std::to_string(W * H) + ")");
        }
        // FadeDistance (debug[2]) 2.5 m: the whole sphere (view depth >= 0.72 x 4 m) is past the fade, Vfar = V there.
        q.debug[2] = 2.5f;
        g_ctx->UpdateSubresource(g.params.Get(), 0, nullptr, &q, 0, 0);
        Dispatch(g.pack.Get(), { { 0, depthTex.srv.Get() }, { 23, gatherTex.srv.Get() }, { 20, gatherSplit.srv.Get() } },
            { histA.uav.Get(), histB.uav.Get() }, g.frame.Get(), g.pass.Get(), g.params.Get(), W / 8, H / 8);
        SB = ReadTex(histB, 4, true);
        good = 0;
        for (UINT i = 0; i < W * H; ++i)
            good += Near(SB[i * 4 + 1], v, 0, 4e-3f);
        Check(good == int(W * H), S, "pack, AO split past FadeDistance: Vfar = V (" + std::to_string(good) + "/" + std::to_string(W * H) + ")");
        // LVF-AO feeds RC (RcMpLvfFar 64, t27 = the full-res V_far): with the flag off a bound texture changes nothing (bit-identical
        // to the unbound run); on, Vfar = the texture's value at the pixel (faded back to V past FadeDistance, packed like V).
        {
            std::vector<float> lvfVals(size_t(W) * H);
            for (UINT y = 0; y < H; ++y)
                for (UINT x = 0; x < W; ++x)
                    lvfVals[size_t(y) * W + x] = 0.25f + 0.5f * float(x) / float(W - 1);
            Tex lvfTex = MakeTex(W, H, DXGI_FORMAT_R32_FLOAT, false, lvfVals.data(), W * 4);
            auto runPack = [&](const Params& pr, bool bindLvf) {
                g_ctx->UpdateSubresource(g.params.Get(), 0, nullptr, &pr, 0, 0);
                if (bindLvf)
                    Dispatch(g.pack.Get(), { { 0, depthTex.srv.Get() }, { 23, gatherTex.srv.Get() }, { 20, gatherSplit.srv.Get() },
                                 { 27, lvfTex.srv.Get() } },
                        { histA.uav.Get(), histB.uav.Get() }, g.frame.Get(), g.pass.Get(), g.params.Get(), W / 8, H / 8);
                else
                    Dispatch(g.pack.Get(), { { 0, depthTex.srv.Get() }, { 23, gatherTex.srv.Get() }, { 20, gatherSplit.srv.Get() } },
                        { histA.uav.Get(), histB.uav.Get() }, g.frame.Get(), g.pass.Get(), g.params.Get(), W / 8, H / 8);
                return ReadTex(histB, 4, true);
            };
            Params off = p;
            off.flags[0] |= 32u;
            const auto unbound = runPack(off, false), boundOff = runPack(off, true);
            Check(unbound.size() == boundOff.size() &&
                    std::memcmp(unbound.data(), boundOff.data(), unbound.size() * sizeof(float)) == 0,
                S, "pack, RcMpLvfFar off: output bit-identical with or without the LVF texture bound");
            Params on = off;
            on.flags[0] |= 64u;
            const auto onB = runPack(on, true);
            int lg = 0;
            for (UINT i = 0; i < W * H; ++i)
                lg += Near(onB[i * 4 + 1], std::pow(lvfVals[i], 1.0f / 2.2f), 0, 4e-3f) && onB[i * 4] == boundOff[i * 4] &&
                    onB[i * 4 + 2] == boundOff[i * 4 + 2];
            Check(lg == int(W * H), S, "pack, RcMpLvfFar on: Vfar = pow(LVF V_far at the pixel, 1/2.2), V and upper weight bit-identical to the flag-off run (" +
                std::to_string(lg) + "/" + std::to_string(W * H) + ")");
            // FadeDistance 3.6 m: fade = saturate((z - 2.7) / 0.9) toward V at the pixel's view depth z (about 0.2 at the
            // sphere's corners, 1 at its centre).
            on.debug[2] = 3.6f;
            const auto fB = runPack(on, true);
            int fg = 0;
            for (UINT i = 0; i < W * H; ++i)
            {
                const float fade = std::clamp((viewZ[i] - 0.75f * 3.6f) / (0.25f * 3.6f), 0.0f, 1.0f);
                fg += Near(fB[i * 4 + 1], std::pow(lvfVals[i] + fade * (expectV - lvfVals[i]), 1.0f / 2.2f), 0, 4e-3f);
            }
            Check(fg == int(W * H), S, "pack, RcMpLvfFar on, FadeDistance 3.6 m: Vfar = lerp(LVF V_far, V, fade at the pixel's depth) (" + std::to_string(fg) +
                "/" + std::to_string(W * H) + ")");
            // OcclusionStrength 0.25 (debug[1] = 0.75, FadeDistance = 0): LVF V_far is already shaped by [AO] Power & Strength,
            // so Vfar stays pow(lvfVals[i], 1/2.2) while V is reduced by OcclusionStrength = 0.25.
            on.debug[1] = 0.75f;
            on.debug[2] = 0.0f;
            const auto occB = runPack(on, true);
            const float expectV25 = std::pow(1.0f - 0.25f * (1.0f - expectV), 1.0f / 2.2f);
            int og = 0;
            for (UINT i = 0; i < W * H; ++i)
                og += Near(occB[i * 4 + 1], std::pow(lvfVals[i], 1.0f / 2.2f), 0, 4e-3f) &&
                    Near(occB[i * 4], expectV25, 0, 3e-3f);
            Check(og == int(W * H), S, "pack, RcMpLvfFar on, OcclusionStrength 0.25: Vfar unchanged by OcclusionStrength, V reduced (" +
                std::to_string(og) + "/" + std::to_string(W * H) + ")");
        }
        g_ctx->UpdateSubresource(g.params.Get(), 0, nullptr, &p, 0, 0);
    }
    // OcclusionStrength (debug[1] = 1 - s): V' = 1 - s (1 - V) before the encode; E and depth untouched.
    for (float strength : { 0.5f, 0.0f })
    {
        Params q = p;
        q.debug[1] = 1.0f - strength;
        g_ctx->UpdateSubresource(g.params.Get(), 0, nullptr, &q, 0, 0);
        Dispatch(g.pack.Get(), { { 0, depthTex.srv.Get() }, { 23, gatherTex.srv.Get() } }, { histA.uav.Get(), histB.uav.Get() },
            g.frame.Get(), g.pass.Get(), g.params.Get(), W / 8, H / 8);
        auto SA = ReadTex(histA, 4, true), SB = ReadTex(histB, 4, true);
        const float vs = std::pow(1.0f - strength * (1.0f - expectV), 1.0f / 2.2f);
        int good = 0;
        for (UINT i = 0; i < W * H; ++i)
            good += Near(SA[i * 4], e, 0.02f, 2e-3f) && Near(SA[i * 4 + 3], viewZ[i], 2e-3f, 0) && Near(SB[i * 4], vs, 0, 3e-3f);
        Check(good == int(W * H), S, "pack, OcclusionStrength " + std::to_string(strength).substr(0, 3) +
            ": V = pow(1 - s (1 - V), 1/2.2), E unchanged, expected V " + std::to_string(vs) + " (" + std::to_string(good) + "/" +
            std::to_string(W * H) + ")");
    }
    g_ctx->UpdateSubresource(g.params.Get(), 0, nullptr, &p, 0, 0);
    if (std::strcmp(S, "field") != 0)
        return;
    // The checks below test reasons, hole fill and copied depth, not the LOD weight (c = cUpper here): the flat plane at
    // view depth planeZ again.
    depth = planeDepth;
    depthTex = MakeTex(W, H, DXGI_FORMAT_R32_FLOAT, false, depth.data(), W * 4);

    // Gather reason codes (a = -1, r = code; rc_gather_common.hlsl RcGather*).
    const auto gatherReasons = [&](ID3D11ShaderResourceView* depthSrv, ID3D11ShaderResourceView* table, ID3D11ShaderResourceView* a,
                                   ID3D11ShaderResourceView* b) {
        Tex out = MakeTex(RX, RY, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
        Dispatch(g.gather.Get(), { { 0, depthSrv }, { 4, table }, { 5, g.probes.srv.Get() }, { 21, a }, { 22, b } }, { out.uav.Get() },
            g.frame.Get(), g.pass.Get(), g.params.Get(), RX / 8, RY / 8, nullptr, 0, linear.Get());
        auto R = ReadTex(out, 4, true);
        std::array<int, 8> n{};
        for (UINT i = 0; i < RX * RY; ++i)
            n[R[i * 4 + 3] < 0 ? std::clamp(int(R[i * 4] + 0.5f), 0, 7) : 0] += R[i * 4 + 3] < 0;
        return std::make_pair(n, R);
    };
    {
        std::vector<float> skyDepth = depth;
        for (UINT y = 0; y < 8; ++y)
            for (UINT x = 0; x < W; ++x)
                skyDepth[y * W + x] = 1.0f; // rows 0..7: record rows 0..3 see sky
        Tex skyTex = MakeTex(W, H, DXGI_FORMAT_R32_FLOAT, false, skyDepth.data(), W * 4);
        auto [n, R] = gatherReasons(skyTex.srv.Get(), g.table.srv.Get(), bakeA.srv.Get(), bakeB.srv.Get());
        Check(n[1] == int(RX * 4) && n[1] == std::accumulate(n.begin(), n.end(), 0), S,
            "gather reason 1 (sky) on exactly the 4 sky record rows (" + std::to_string(n[1]) + ")");
        Tex zeroA = MakeTex(2048, 1536, DXGI_FORMAT_R16G16B16A16_FLOAT, true), zeroB = MakeTex(2048, 1536, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
        g_ctx->ClearUnorderedAccessViewFloat(zeroA.uav.Get(), zero);
        g_ctx->ClearUnorderedAccessViewFloat(zeroB.uav.Get(), zero);
        auto noRays = gatherReasons(depthTex.srv.Get(), g.table.srv.Get(), zeroA.srv.Get(), zeroB.srv.Get()).first;
        Check(noRays[6] == int(RX * RY), S, "gather reason 6 (probes without rays) on every record with an empty atlas");
        Raw emptyTable = MakeRaw(UINT(ps.table.size() * 4));
        auto noProbe = gatherReasons(depthTex.srv.Get(), emptyTable.srv.Get(), bakeA.srv.Get(), bakeB.srv.Get()).first;
        Check(noProbe[5] == int(RX * RY), S, "gather reason 5 (no probe) on every record with an empty table");
    }

    // Pack hole fill: a 2x2 block of records without data (a = -1); the full-resolution pixels it covers must still
    // get the field value from the 4x4 records around, not fall back to vanilla.
    {
        std::vector<uint16_t> holes(size_t(RX) * RY * 4);
        for (UINT i = 0; i < RX * RY; ++i)
            for (int k = 0; k < 4; ++k)
                holes[i * 4 + k] = ToHalf(G[i * 4 + k]);
        for (UINT y = 10; y < 12; ++y)
            for (UINT x = 10; x < 12; ++x)
            {
                const UINT i = y * RX + x;
                holes[i * 4 + 0] = ToHalf(6.0f);
                holes[i * 4 + 1] = holes[i * 4 + 2] = ToHalf(0.0f);
                holes[i * 4 + 3] = ToHalf(-1.0f);
            }
        Tex holeTex = MakeTex(RX, RY, DXGI_FORMAT_R16G16B16A16_FLOAT, false, holes.data(), RX * 8);
        Tex hA = MakeTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, true), hB = MakeTex(W, H, DXGI_FORMAT_R16_FLOAT, true);
        Dispatch(g.pack.Get(), { { 0, depthTex.srv.Get() }, { 23, holeTex.srv.Get() } }, { hA.uav.Get(), hB.uav.Get() },
            g.frame.Get(), g.pass.Get(), g.params.Get(), W / 8, H / 8);
        auto PA = ReadTex(hA, 4, true);
        int filled = 0;
        for (UINT y = 20; y < 24; ++y)
            for (UINT x = 20; x < 24; ++x)
                filled += Near(PA[(y * W + x) * 4], e, 0.02f, 2e-3f) && Near(PA[(y * W + x) * 4 + 3], planeZ, 2e-3f, 0);
        Check(filled == 16, S, "pack: the 16 pixels under a 2x2 record hole are filled from the 4x4 ring (" + std::to_string(filled) + "/16)");
    }

    // Dynamic-object threshold (review 2026-11-20: 17% "character" records). The whole plane is in the game's
    // velocity pass (x < 1) while the camera pans (clip x + 0.05 per frame, 0.025 W pixels): the left half carries
    // exactly the camera's motion (a static prop / foliage), the right half 4 px of its own on top. DynamicMotionPx 1
    // must skip only the right half; 0 (the old rule) skips everything.
    {
        const float tx = 0.05f;
        std::vector<float> motion(size_t(W) * H * 2);
        for (UINT y = 0; y < H; ++y)
            for (UINT x = 0; x < W; ++x)
            {
                float* m = &motion[(size_t(y) * W + x) * 2];
                m[0] = -0.5f * tx - (x >= W / 2 ? 4.0f / float(W) : 0.0f); // 0.5 (ndc_cur - ndc_prev)
                m[1] = 0.0f;
            }
        Tex motionTex = MakeTex(W, H, DXGI_FORMAT_R32G32_FLOAT, false, motion.data(), W * 8);
        Frame fm = f;
        fm.frameInfo[2] = 4u; // object motion bound
        g_ctx->UpdateSubresource(g.frame.Get(), 0, nullptr, &fm, 0, 0);
        constexpr float kDynamicDepth = 65024.0f; // rc_gather.hlsl RcHistDepthDynamic
        int sentinels = 0;
        int neutrals = 0;
        const auto run = [&](float px, int& skipped, int& packedLeft, int& packedRight, bool neutralDynamic = false) {
            Params pm = p;
            pm.flags[0] |= 1u | 8u | (neutralDynamic ? 16u : 0u); // skip characters, background fill, NeutralDynamic
            pm.gather[2] = px;
            XMStoreFloat4x4(&pm.clipToPrevClip, XMMatrixTranslation(tx, 0.0f, 0.0f));
            g_ctx->UpdateSubresource(g.params.Get(), 0, nullptr, &pm, 0, 0);
            Tex out = MakeTex(RX, RY, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
            Dispatch(g.gather.Get(), { { 0, depthTex.srv.Get() }, { 2, motionTex.srv.Get() }, { 4, g.table.srv.Get() },
                    { 5, g.probes.srv.Get() }, { 21, bakeA.srv.Get() }, { 22, bakeB.srv.Get() } },
                { out.uav.Get() }, g.frame.Get(), g.pass.Get(), g.params.Get(), RX / 8, RY / 8, nullptr, 0, linear.Get());
            auto R = ReadTex(out, 4, true);
            skipped = 0;
            bool sideOk = true;
            for (UINT i = 0; i < RX * RY; ++i)
            {
                const bool character = R[i * 4 + 3] < 0 && int(R[i * 4] + 0.5f) == 3;
                skipped += character;
                if (px > 0.0f)
                    sideOk &= character == (i % RX >= RX / 2);
            }
            if (!sideOk)
                skipped = -skipped;
            Tex hA = MakeTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, true), hB = MakeTex(W, H, DXGI_FORMAT_R16_FLOAT, true);
            Dispatch(g.pack.Get(), { { 0, depthTex.srv.Get() }, { 2, motionTex.srv.Get() }, { 23, out.srv.Get() } },
                { hA.uav.Get(), hB.uav.Get() }, g.frame.Get(), g.pass.Get(), g.params.Get(), W / 8, H / 8);
            auto PA = ReadTex(hA, 4, true);
            auto PB = ReadTex(hB, 1, true);
            packedLeft = packedRight = sentinels = neutrals = 0;
            for (UINT i = 0; i < W * H; ++i)
            {
                const bool neutral = PA[i * 4] == 0.0f && PA[i * 4 + 1] == 0.0f && PA[i * 4 + 2] == 0.0f &&
                    Near(PA[i * 4 + 3], planeZ, 2e-3f, 0) && PB[i] == 1.0f;
                neutrals += neutral;
                (i % W < W / 2 ? packedLeft : packedRight) += PA[i * 4 + 3] > 0.0f && PA[i * 4 + 3] < kDynamicDepth && !neutral;
                sentinels += PA[i * 4 + 3] == kDynamicDepth && PA[i * 4] == 0.0f;
            }
            // the moving half's history: background value / depth within 4 records (6 pixel columns) of the
            // static half, the dynamic sentinel depth (RcHistDepthDynamic: "far behind", vanilla even with the fill) beyond
            bool fillOk = true;
            for (UINT y = 0; y < H; ++y)
                for (UINT x = W / 2; x < W; ++x)
                {
                    const float* a = &PA[(size_t(y) * W + x) * 4];
                    fillOk &= x < W / 2 + 6 ? Near(a[0], e, 0.02f, 2e-3f) && Near(a[3], planeZ, 2e-3f, 0)
                           : neutralDynamic ? a[0] == 0.0f && Near(a[3], planeZ, 2e-3f, 0) && PB[size_t(y) * W + x] == 1.0f
                                            : a[3] == kDynamicDepth && a[0] == 0.0f;
                }
            if (px > 0.0f && !fillOk)
                packedRight = -1;
        };
        int skipped, left, right;
        run(1.0f, skipped, left, right);
        Check(skipped == int(RX * RY / 2), S, "DynamicMotionPx 1: reason 3 (character) on exactly the right-half records, 4 px own motion (" +
            std::to_string(skipped) + "/" + std::to_string(RX * RY / 2) + ")");
        Check(left == int(W * H / 2) && right == int(6 * H), S,
            "DynamicMotionPx 1: pack writes the camera-motion-only half; the moving half holds the background value and depth "
            "within 4 records of it, the dynamic sentinel beyond (" + std::to_string(left) + ", " + std::to_string(right) + ")");
        Check(sentinels == int((W / 2 - 6) * H), S, "dynamic pixels without background carry the sentinel depth (" +
            std::to_string(sentinels) + "/" + std::to_string((W / 2 - 6) * H) + ")");
        run(0.0f, skipped, left, right);
        Check(skipped == int(RX * RY) && left == 0 && right == 0, S, "DynamicMotionPx 0 (old rule): every velocity-pass pixel is a character (" +
            std::to_string(skipped) + ", pack " + std::to_string(left + right) + ")");
        Check(sentinels == int(W * H), S, "DynamicMotionPx 0: every pixel carries the sentinel depth (" + std::to_string(sentinels) + ")");
        // NeutralDynamic (review fix D): the same pixels carry their own depth with E = 0, V = 1 instead of the sentinel
        run(1.0f, skipped, left, right, true);
        Check(left == int(W * H / 2) && right == int(6 * H) && sentinels == 0 && neutrals == int((W / 2 - 6) * H), S,
            "NeutralDynamic: background value within 4 records, own depth with E = 0, V = 1 beyond, no sentinel (" +
                std::to_string(left) + ", " + std::to_string(right) + ", neutral " + std::to_string(neutrals) + ", sentinel " +
                std::to_string(sentinels) + ")");
        g_ctx->UpdateSubresource(g.frame.Get(), 0, nullptr, &f, 0, 0);
        g_ctx->UpdateSubresource(g.params.Get(), 0, nullptr, &p, 0, 0);
    }
}

// --- Doorway / alcove sky visibility (review 2026-11-19, view 7 "V ~ 1 everywhere") ---
// A box room (6 x 6 x 2.5 m, z up) with a 1.2 x 2.0 m doorway in its +x wall, inside a 36 m courtyard ring of 10 m
// walls, on an infinite floor. A floor of c0
// probes (0.25 m cells) inside and outside casts uniform-hemisphere rays on the CPU; every ray is deposited by the
// contract rule (rc_trace_passes.hlsl rcDepositChain: hit -> pass below the hit cascade, radiance at it; miss ->
// pass everywhere) into the record's chain key >> c. The GPU merge then gives per-bin V = T * V_parent, and the
// cosine-weighted bin mean for normal +z (the bake's weighting) is compared with the CPU escape fraction of the same
// rays. This tests the merge / bake V semantics on contract deposits; it does not test the tracer.
struct Aabb
{
    float lo[3], hi[3];
};
bool RayAabb(const float o[3], const float d[3], const Aabb& b, float& t)
{
    float t0 = 0.0f, t1 = 1e30f;
    for (int a = 0; a < 3; ++a)
    {
        if (std::fabs(d[a]) < 1e-12f)
        {
            if (o[a] < b.lo[a] || o[a] > b.hi[a])
                return false;
            continue;
        }
        float ta = (b.lo[a] - o[a]) / d[a], tb = (b.hi[a] - o[a]) / d[a];
        if (ta > tb)
            std::swap(ta, tb);
        t0 = std::max(t0, ta);
        t1 = std::min(t1, tb);
        if (t0 > t1)
            return false;
    }
    t = t0;
    return true;
}
uint32_t Spread(uint32_t v)
{
    v &= 0xffffu;
    v = (v | (v << 8)) & 0x00ff00ffu;
    v = (v | (v << 4)) & 0x0f0f0f0fu;
    v = (v | (v << 2)) & 0x33333333u;
    v = (v | (v << 1)) & 0x55555555u;
    return v;
}
uint32_t Compact(uint32_t v)
{
    v &= 0x55555555u;
    v = (v | (v >> 1)) & 0x33333333u;
    v = (v | (v >> 2)) & 0x0f0f0f0fu;
    v = (v | (v >> 4)) & 0x00ff00ffu;
    v = (v | (v >> 8)) & 0x0000ffffu;
    return v;
}
uint32_t DirectionBin(const float d[3], uint32_t n) // rcDirectionBin
{
    const uint32_t gy = 4u << n, gx = 2u * gy;
    float u = std::atan2(d[1], d[0]) / 6.28318530718f;
    u -= std::floor(u);
    float v = std::clamp(0.5f * d[2] + 0.5f, 0.0f, 1.0f);
    uint32_t cx = std::min(uint32_t(u * float(gx)), gx - 1), cy = std::min(uint32_t(v * float(gy)), gy - 1);
    return Spread(cx) | (Spread(cy) << 1);
}
float BinZ(uint32_t bin, uint32_t n) // rcBinDirection(bin, n).z
{
    const uint32_t gy = 4u << n;
    return 2.0f * ((float(Compact(bin >> 1)) + 0.5f) / float(gy)) - 1.0f;
}
uint32_t HitCascade(float t, float c0Cell) // rcHitCascade
{
    float k = std::ceil(std::max(0.5f * std::log2(t / (1.5957691216f * c0Cell)), 0.0f));
    return uint32_t(std::min(k, 3.0f));
}

void SuiteDoorway()
{
    const char* S = "doorway";
    std::printf("suite %s\n", S);
    const int level = 4;                               // 0.25 m c0 cells
    const float cell = kBaseCell * float(1 << level);
    // Room interior x [-6, 0], y [-3, 3], z [0, 2.5]; 0.2 m walls; doorway y [-0.6, 0.6], z [0, 2] in the x = 0 wall.
    const std::vector<Aabb> boxes = {
        { { -6.2f, -3.2f, 2.5f }, { 0.2f, 3.2f, 2.7f } },   // ceiling
        { { -6.2f, -3.2f, 0.0f }, { -6.0f, 3.2f, 2.7f } },  // back wall
        { { -6.2f, -3.2f, 0.0f }, { 0.2f, -3.0f, 2.7f } },  // side walls
        { { -6.2f, 3.0f, 0.0f }, { 0.2f, 3.2f, 2.7f } },
        { { 0.0f, -3.2f, 0.0f }, { 0.2f, -0.6f, 2.7f } },   // front wall either side of the door
        { { 0.0f, 0.6f, 0.0f }, { 0.2f, 3.2f, 2.7f } },
        { { 0.0f, -0.6f, 2.0f }, { 0.2f, 0.6f, 2.7f } },    // lintel
        // courtyard ring 18-19 m out, 10 m high (the distant walls / cliffs around an open yard)
        { { -19.0f, -19.0f, 0.0f }, { 19.0f, -18.0f, 10.0f } },
        { { -19.0f, 18.0f, 0.0f }, { 19.0f, 19.0f, 10.0f } },
        { { -19.0f, -18.0f, 0.0f }, { -18.0f, 18.0f, 10.0f } },
        { { 18.0f, -18.0f, 0.0f }, { 19.0f, 18.0f, 10.0f } },
    };
    const auto insideWall = [&](float x, float y) {
        for (const Aabb& b : boxes)
            if (b.lo[2] == 0.0f && x > b.lo[0] && x < b.hi[0] && y > b.lo[1] && y < b.hi[1])
                return true;
        return false;
    };
    ProbeSet ps;
    for (int x = -24; x < 16; ++x)       // x [-6, 4)
        for (int y = -16; y < 16; ++y)   // y [-4, 4)
            if (!insideWall((x + 0.5f) * cell, (y + 0.5f) * cell))
                ps.Add(0, { x, y, 0, level });
    ps.AddParents(1);
    ps.AddParents(2);
    ps.AddParents(3);
    ps.Build();
    std::printf("  probes %zu / %zu / %zu / %zu\n", ps.cells[0].size(), ps.cells[1].size(), ps.cells[2].size(), ps.cells[3].size());

    // One ray from probe e: uniform hemisphere (as CSDeposit), origin anywhere on the cell's floor footprint.
    struct Ray
    {
        float d[3];
        float t;     // < 0: miss
    };
    std::mt19937 rng(777);
    std::uniform_real_distribution<float> uni(0.0f, 1.0f);
    const auto cast = [&](const Cell& c) {
        Ray r;
        float o[3] = { (c.x + uni(rng)) * cell, (c.y + uni(rng)) * cell, 0.01f };
        float z = uni(rng), phi = 6.28318530718f * uni(rng), s = std::sqrt(std::max(1.0f - z * z, 0.0f));
        r.d[0] = s * std::cos(phi); r.d[1] = s * std::sin(phi); r.d[2] = z;
        r.t = -1.0f;
        for (const Aabb& b : boxes)
        {
            float t;
            if (RayAabb(o, r.d, b, t) && (r.t < 0.0f || t < r.t))
                r.t = t;
        }
        return r;
    };
    // Contract deposit of one ray into the chain of c0 probe cell c, `units` count units, hit radiance 0.1.
    const auto deposit = [&](std::array<std::vector<uint32_t>, 4>& accum, const Cell& c, const Ray& r, uint32_t units) {
        const uint32_t k = r.t >= 0.0f ? HitCascade(std::max(r.t, 1e-4f), cell) : 0u;
        for (uint32_t n = 0; n < 4; ++n)
        {
            uint32_t index = ps.Find(n, { c.x >> n, c.y >> n, c.z >> n, level });
            if (index == kNoProbe)
                continue;
            bool transmit = true;
            if (r.t >= 0.0f)
            {
                if (n > k)
                    break;
                transmit = n < k;
            }
            uint32_t* a = &accum[n][BinSlot(n, index, DirectionBin(r.d, n)) * 4];
            if (!transmit)
            {
                uint32_t q = uint32_t(0.1f * kRadianceScale * float(units) / float(kCountUnit) + 0.5f);
                a[0] += q; a[1] += q; a[2] += q;
            }
            a[3] += units | (transmit ? units << 16 : 0u);
        }
    };
    // Regions (probe centre x, |y| < 1 m) and the converged CPU truth: cosine-weighted escape fraction.
    struct Region
    {
        const char* name;
        float x0, x1;
        double truthSum = 0, truthW = 0;
    };
    std::vector<Region> regions = { { "deep inside (x -4..-2)", -4.0f, -2.0f }, { "inside, at the door (x -1..0)", -1.0f, 0.0f },
        { "in the doorway (x 0..0.25)", 0.0f, 0.25f }, { "outside the door (x 0.5..1.5)", 0.5f, 1.5f }, { "open floor (x 2.5..4)", 2.5f, 4.0f } };
    const auto regionOf = [&](const Cell& c) {
        float x = (c.x + 0.5f) * cell, y = (c.y + 0.5f) * cell;
        for (size_t i = 0; i < regions.size(); ++i)
            if (std::fabs(y) < 1.0f && x >= regions[i].x0 && x < regions[i].x1)
                return int(i);
        return -1;
    };
    // Per-probe cosine-weighted V over the c0 bins that hold rays (as CSBake for n = +z) from the GPU aux words.
    const auto probeV = [&](const std::vector<uint32_t>& aux, uint32_t e, bool& any) {
        double s = 0, w = 0;
        for (uint32_t b = 0; b < 32; ++b)
        {
            uint32_t a = aux[BinSlot(0, e, b)];
            float c = std::max(BinZ(b, 0), 0.0f);
            if (!(a >> 16) || c <= 0.0f)
                continue;
            s += c * double(a & 0xffffu) / 65535.0;
            w += c;
        }
        any = w > 0;
        return any ? s / w : 0.0;
    };
    // Bins with T > 0 at c0 whose 8 trilinear c1 parents all lack the group (merge falls back to V_parent = 1).
    const auto parentEmpty = [&](const std::array<std::vector<uint32_t>, 4>& accumBefore, const std::vector<uint32_t>& reduced,
                                 uint64_t& transmitting, uint64_t& orphan) {
        transmitting = orphan = 0;
        for (uint32_t e = 0; e < ps.cells[0].size(); ++e)
        {
            const Cell& c = ps.cells[0][e];
            for (uint32_t b = 0; b < 32; ++b)
            {
                const uint32_t* a = &accumBefore[0][BinSlot(0, e, b) * 4];
                if (!(a[3] & 0xffffu) || !(a[3] >> 16))
                    continue;
                ++transmitting;
                bool found = false;
                for (int o = 0; o < 8 && !found; ++o)
                {
                    Cell p{ ((c.x - 1) >> 1) + (o & 1), ((c.y - 1) >> 1) + ((o >> 1) & 1), ((c.z - 1) >> 1) + (o >> 2), level };
                    uint32_t pi = ps.Find(1, p);
                    found = pi != kNoProbe && reduced[ReducedSlot(1, pi, b)] != kNoReduced;
                }
                orphan += !found;
            }
        }
    };
    const auto regionMeans = [&](const std::vector<uint32_t>& aux) {
        std::vector<double> sum(regions.size(), 0), cnt(regions.size(), 0);
        for (uint32_t e = 0; e < ps.cells[0].size(); ++e)
        {
            int r = regionOf(ps.cells[0][e]);
            bool any;
            double v = probeV(aux, e, any);
            if (r >= 0 && any)
            {
                sum[r] += v;
                cnt[r] += 1;
            }
        }
        for (size_t i = 0; i < sum.size(); ++i)
            sum[i] = cnt[i] > 0 ? sum[i] / cnt[i] : -1.0;
        return sum;
    };
    const auto report = [&](const char* mode, const std::vector<uint32_t>& aux, double tol) {
        std::vector<double> sum(regions.size(), 0), cnt(regions.size(), 0);
        uint32_t empty = 0;
        for (uint32_t e = 0; e < ps.cells[0].size(); ++e)
        {
            int r = regionOf(ps.cells[0][e]);
            bool any;
            double v = probeV(aux, e, any);
            if (!any)
            {
                empty += r >= 0;
                continue;
            }
            if (r >= 0)
            {
                sum[r] += v;
                cnt[r] += 1;
            }
        }
        for (size_t i = 0; i < regions.size(); ++i)
        {
            double truth = regions[i].truthSum / regions[i].truthW, got = cnt[i] > 0 ? sum[i] / cnt[i] : -1.0;
            std::printf("  %-9s %-32s V merged %.3f  escape fraction %.3f  (%d probes)\n", mode, regions[i].name, got, truth, int(cnt[i]));
            char what[200];
            std::snprintf(what, sizeof what, "%s: %s mean V %.3f within %.2f of the escape fraction %.3f", mode, regions[i].name, got, tol, truth);
            Check(cnt[i] > 0 && std::fabs(got - truth) <= tol, S, what);
        }
        std::printf("  %-9s probes in the regions without any upper-hemisphere bin: %u\n", mode, empty);
    };

    // Converged: 4096 rays per c0 probe (16 units each, lower chain only), merge with no decay.
    std::array<std::vector<uint32_t>, 4> accum;
    for (uint32_t n = 0; n < 4; ++n)
        accum[n].assign(size_t(kCap[n]) * Bins(n) * 4, 0);
    for (const Cell& c : ps.cells[0])
    {
        int r = regionOf(c);
        for (int i = 0; i < 4096; ++i)
        {
            Ray ray = cast(c);
            deposit(accum, c, ray, kCountUnit);
            if (r >= 0)
            {
                regions[r].truthSum += ray.d[2] * (ray.t < 0.0f ? 1.0 : 0.0);
                regions[r].truthW += ray.d[2];
            }
        }
    }
    {
        GpuState g;
        Upload(g, ps, accum);
        RunMerge(g, BaseFrame(), 1u | 2u); // count weight, no decay
        uint64_t transmitting, orphan;
        parentEmpty(accum, ReadRaw(g.reduced), transmitting, orphan);
        std::printf("  converged: c0 bins with T > 0: %llu, of those with no c1 parent data (V_parent = 1 fallback): %llu\n",
            (unsigned long long)transmitting, (unsigned long long)orphan);
        report("converged", ReadRaw(g.mergedAux), 0.08);
        Check(orphan == 0, S, "converged: every transmitting c0 bin has c1 parent data");
        const std::vector<double> all = regionMeans(ReadRaw(g.mergedAux));

        // VisibilityCascades = 3 (merge flag bits 8..10): V counts occluders within the c2 interval end only
        // (1.6 x 0.25 m x 16 = 6.4 m here), so the ring is ignored and the room is not; the radiance is unchanged.
        RunMerge(g, BaseFrame(), 1u | 2u | (3u << 8));
        const auto merged3 = ReadRaw(g.merged);
        const std::vector<double> r3 = regionMeans(ReadRaw(g.mergedAux));
        for (size_t i = 0; i < regions.size(); ++i)
            std::printf("  vis-3     %-32s V merged %.3f  (all cascades %.3f)\n", regions[i].name, r3[i], all[i]);
        Check(r3[0] < 0.1, S, "vis-3: deep inside stays occluded (V < 0.1)");
        Check(r3[4] > all[4] + 0.1, S, "vis-3: the open floor no longer counts the courtyard ring 18 m out as occlusion");
        bool notLower = true;
        for (size_t i = 0; i < regions.size(); ++i)
            notLower &= r3[i] >= all[i] - 1e-3;
        Check(notLower, S, "vis-3: V never drops below the all-cascade V");
        RunMerge(g, BaseFrame(), 1u | 2u);
        Check(ReadRaw(g.merged) == merged3, S, "vis-3: merged radiance identical to the all-cascade merge");
    }

    // Live cadence: 2 rays per c0 probe per frame (one per 2x2 record block every 4 frames, ~8 records per probe),
    // 10 units each (the lower chain's share at wUpper 0.4), merge with the 0.9 floor decay, from empty, 64 frames.
    {
        std::array<std::vector<uint32_t>, 4> live;
        for (uint32_t n = 0; n < 4; ++n)
            live[n].assign(size_t(kCap[n]) * Bins(n) * 4, 0);
        GpuState g;
        Upload(g, ps, live);
        Frame f = BaseFrame();
        uint64_t transmitting = 0, orphan = 0;
        for (int frame = 0; frame < 64; ++frame)
        {
            // only the used probe rows travel (the buffers are 150 MB in all)
            for (uint32_t n = 0; n < 4; ++n)
            {
                const UINT used = UINT(ps.cells[n].size() * Bins(n) * 16);
                D3D11_BUFFER_DESC d{ used, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };
                ComPtr<ID3D11Buffer> st;
                g_dev->CreateBuffer(&d, nullptr, &st);
                D3D11_BOX box{ 0, 0, 0, used, 1, 1 };
                g_ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, g.accum[n].buf.Get(), 0, &box);
                D3D11_MAPPED_SUBRESOURCE m{};
                g_ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m);
                std::memcpy(live[n].data(), m.pData, used);
                g_ctx->Unmap(st.Get(), 0);
            }
            for (const Cell& c : ps.cells[0])
                for (int i = 0; i < 2; ++i)
                    deposit(live, c, cast(c), 10u);
            for (uint32_t n = 0; n < 4; ++n)
            {
                const UINT used = UINT(ps.cells[n].size() * Bins(n) * 16);
                D3D11_BOX box{ 0, 0, 0, used, 1, 1 };
                g_ctx->UpdateSubresource(g.accum[n].buf.Get(), 0, &box, live[n].data(), 0, 0);
            }
            f.frameInfo[0] = uint32_t(frame + 1);
            RunMerge(g, f, 1u);
        }
        parentEmpty(live, ReadRaw(g.reduced), transmitting, orphan);
        std::printf("  live (64 frames): c0 bins with T > 0: %llu, with no c1 parent data: %llu (%.2f%%)\n",
            (unsigned long long)transmitting, (unsigned long long)orphan, transmitting ? 100.0 * double(orphan) / double(transmitting) : 0.0);
        report("live", ReadRaw(g.mergedAux), 0.15);
        Check(transmitting > 0 && double(orphan) < 0.01 * double(transmitting), S,
            "live: under 1% of transmitting c0 bins fall back to V_parent = 1");
    }

    // Starvation (review item 2, magenta): a probe fed by a single record gets one ray every 4 frames, and its lower
    // chain share can be as low as 3 units near the octave top. Report the probes without any upper-hemisphere
    // merged bin after 8 / 32 / 64 frames from empty (what views 1-5 show as "no rays"). Informational: no check.
    struct Feed
    {
        int period;     // one ray per probe every `period` frames
        uint32_t units; // lower-chain units per ray
    };
    for (const Feed& feed : { Feed{ 4, 16 }, Feed{ 4, 10 }, Feed{ 4, 3 }, Feed{ 16, 10 } })
    {
        std::array<std::vector<uint32_t>, 4> live;
        for (uint32_t n = 0; n < 4; ++n)
            live[n].assign(size_t(kCap[n]) * Bins(n) * 4, 0);
        GpuState g;
        Upload(g, ps, live);
        Frame f = BaseFrame();
        uint32_t emptyAt[3] = {};
        for (int frame = 0; frame < 64; ++frame)
        {
            for (uint32_t n = 0; n < 4; ++n)
            {
                const UINT used = UINT(ps.cells[n].size() * Bins(n) * 16);
                D3D11_BUFFER_DESC d{ used, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };
                ComPtr<ID3D11Buffer> st;
                g_dev->CreateBuffer(&d, nullptr, &st);
                D3D11_BOX box{ 0, 0, 0, used, 1, 1 };
                g_ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, g.accum[n].buf.Get(), 0, &box);
                D3D11_MAPPED_SUBRESOURCE m{};
                g_ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m);
                std::memcpy(live[n].data(), m.pData, used);
                g_ctx->Unmap(st.Get(), 0);
            }
            for (uint32_t e = 0; e < ps.cells[0].size(); ++e)
                if ((frame + int(e)) % feed.period == 0)
                    deposit(live, ps.cells[0][e], cast(ps.cells[0][e]), feed.units);
            for (uint32_t n = 0; n < 4; ++n)
            {
                const UINT used = UINT(ps.cells[n].size() * Bins(n) * 16);
                D3D11_BOX box{ 0, 0, 0, used, 1, 1 };
                g_ctx->UpdateSubresource(g.accum[n].buf.Get(), 0, &box, live[n].data(), 0, 0);
            }
            f.frameInfo[0] = uint32_t(frame + 1);
            RunMerge(g, f, 1u);
            if (frame == 7 || frame == 31 || frame == 63)
            {
                auto aux = ReadRaw(g.mergedAux);
                uint32_t empty = 0;
                for (uint32_t e = 0; e < ps.cells[0].size(); ++e)
                {
                    bool any;
                    probeV(aux, e, any);
                    empty += !any;
                }
                emptyAt[frame == 7 ? 0 : frame == 31 ? 1 : 2] = empty;
            }
        }
        const double all = double(ps.cells[0].size());
        std::printf("  starvation: 1 ray / %d frames, %u units: probes without an upper-hemisphere bin after 8 / 32 / 64 "
                    "frames: %.1f%% / %.1f%% / %.1f%%\n",
            feed.period, feed.units, 100.0 * emptyAt[0] / all, 100.0 * emptyAt[1] / all, 100.0 * emptyAt[2] / all);
    }
}

// History fill pyramid (FillFallback; rc_gather.hlsl CSFillBase / CSFillDown / CSFillUp, run as rc_merge.cpp does):
// level-0 cells over valid history keep their mean exactly, empty cells get a convex mix of the valid values, and a
// history without any valid pixel resolves to a = -1 (the lit shaders then keep vanilla).
void SuiteHistoryFill()
{
    const char* S = "history-fill";
    const UINT W = 200, H = 72; // 25 x 9 level-0 cells: odd sizes exercise the rounded-up levels
    auto fillBase = Cs(g_rcHistFillBase, sizeof(g_rcHistFillBase)), fillDown = Cs(g_rcHistFillDown, sizeof(g_rcHistFillDown)),
         fillUp = Cs(g_rcHistFillUp, sizeof(g_rcHistFillUp));
    auto frame = MakeCb(256), pass = MakeCb(16), params = MakeCb(sizeof(Params));
    Frame f{};
    f.screen[0] = W;
    f.screen[1] = H;
    g_ctx->UpdateSubresource(frame.Get(), 0, nullptr, &f, 0, 0);
    const float A[4] = { 1.0f, 0.5f, 0.25f, 0.8f }, B[4] = { 0.1f, 0.2f, 0.4f, 0.2f };
    // mode 0: cells x < 8 hold A, cells x >= 17 hold B, the middle is empty (depth 0); cells x = 8 are half covered
    // (left 4 pixel columns A). mode 1: nothing valid. mode 2: as mode 0, but cells 9..12 hold NeutralDynamic pixels
    // (own depth, E = 0, V = 1) in the velocity pass, which CSFillBase must skip by the same dynamic test as CSPack.
    std::vector<float> zeroMotion(size_t(W) * H * 2, 0.0f), halfDepth(size_t(W) * H, 0.5f);
    Tex motionTex = MakeTex(W, H, DXGI_FORMAT_R32G32_FLOAT, false, zeroMotion.data(), W * 8);
    Tex depthTex = MakeTex(W, H, DXGI_FORMAT_R32_FLOAT, false, halfDepth.data(), W * 4);
    for (int mode = 0; mode < 3; ++mode)
    {
        Frame fm = f;
        Params pm{};
        if (mode == 2)
        {
            fm.frameInfo[2] = 4u;          // object motion bound
            pm.flags[0] = 1u | 16u;        // skip characters, NeutralDynamic
        }
        g_ctx->UpdateSubresource(frame.Get(), 0, nullptr, &fm, 0, 0);
        g_ctx->UpdateSubresource(params.Get(), 0, nullptr, &pm, 0, 0);
        std::vector<uint16_t> ha(size_t(W) * H * 4), hb(size_t(W) * H);
        for (UINT y = 0; y < H; ++y)
            for (UINT x = 0; x < W; ++x)
            {
                const UINT cx = x / 8;
                const float* v = mode == 1 ? nullptr : (cx < 8 || (cx == 8 && x % 8 < 4)) ? A : cx >= 17 ? B : nullptr;
                const size_t i = size_t(y) * W + x;
                // cells 9..12 of the empty middle: dynamic pixels without background (pack's sentinel depth, E = V = 0),
                // which must not enter the mean either
                const bool sentinel = !v && mode == 0 && cx >= 9 && cx <= 12;
                const bool neutral = !v && mode == 2 && cx >= 9 && cx <= 12;
                for (int k = 0; k < 3; ++k)
                    ha[i * 4 + k] = ToHalf(v ? v[k] : (sentinel || neutral) ? 0.0f : 7.0f); // junk colour where invalid: must not leak
                ha[i * 4 + 3] = ToHalf(v ? 5.0f : sentinel ? 65024.0f : neutral ? 5.0f : 0.0f);
                hb[i] = ToHalf(v ? v[3] : sentinel ? 0.0f : neutral ? 1.0f : 7.0f);
            }
        Tex hA = MakeTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, false, ha.data(), W * 8);
        Tex hB = MakeTex(W, H, DXGI_FORMAT_R16_FLOAT, false, hb.data(), W * 2);
        std::vector<Tex> mean, weight, out;
        std::vector<std::pair<UINT, UINT>> size;
        for (UINT fw = (W + 7) / 8, fh = (H + 7) / 8;; fw = (fw + 1) / 2, fh = (fh + 1) / 2)
        {
            mean.push_back(MakeTex(fw, fh, DXGI_FORMAT_R16G16B16A16_FLOAT, true));
            weight.push_back(MakeTex(fw, fh, DXGI_FORMAT_R16_FLOAT, true));
            out.push_back(MakeTex(fw, fh, DXGI_FORMAT_R16G16B16A16_FLOAT, true));
            size.emplace_back(fw, fh);
            if (fw == 1 && fh == 1)
                break;
        }
        const auto groups = [](UINT n) { return (n + 7) / 8; };
        Dispatch(fillBase.Get(), { { 0, depthTex.srv.Get() }, { 2, motionTex.srv.Get() }, { 24, hA.srv.Get() }, { 25, hB.srv.Get() } },
            { mean[0].uav.Get(), weight[0].uav.Get() },
            frame.Get(), pass.Get(), params.Get(), groups(size[0].first), groups(size[0].second));
        for (size_t k = 0; k + 1 < size.size(); ++k)
            Dispatch(fillDown.Get(), { { 24, mean[k].srv.Get() }, { 25, weight[k].srv.Get() } },
                { mean[k + 1].uav.Get(), weight[k + 1].uav.Get() }, frame.Get(), pass.Get(), params.Get(),
                groups(size[k + 1].first), groups(size[k + 1].second));
        for (size_t k = size.size(); k-- > 0;)
        {
            const uint32_t info[4] = { k + 1 == size.size() ? 1u : 0u, 0, 0, 0 };
            g_ctx->UpdateSubresource(pass.Get(), 0, nullptr, info, 0, 0);
            ID3D11ShaderResourceView* parent = k + 1 == size.size() ? nullptr : out[k + 1].srv.Get();
            Dispatch(fillUp.Get(), { { 24, mean[k].srv.Get() }, { 25, weight[k].srv.Get() }, { 26, parent } },
                { out[k].uav.Get() }, frame.Get(), pass.Get(), params.Get(), groups(size[k].first), groups(size[k].second));
        }
        auto F = ReadTex(out[0], 4, true);
        const UINT cw = size[0].first, ch = size[0].second;
        if (mode == 1)
        {
            int none = 0;
            for (UINT i = 0; i < cw * ch; ++i)
                none += F[i * 4 + 3] < 0.0f;
            Check(none == int(cw * ch), S, "no valid history: every fill cell has a = -1 (" + std::to_string(none) + "/" +
                std::to_string(cw * ch) + ")");
            continue;
        }
        int exactA = 0, exactB = 0, convex = 0, partial = 0, cellsA = 0, cellsB = 0, cellsMid = 0;
        for (UINT y = 0; y < ch; ++y)
            for (UINT x = 0; x < cw; ++x)
            {
                const float* v = &F[(size_t(y) * cw + x) * 4];
                bool isA = true, isB = true, mix = v[3] >= 0.0f;
                for (int k = 0; k < 4; ++k)
                {
                    isA = isA && Near(v[k], A[k], 2e-3f, 1e-3f);
                    isB = isB && Near(v[k], B[k], 2e-3f, 1e-3f);
                    const float lo = std::min(A[k], B[k]) - 2e-3f, hi = std::max(A[k], B[k]) + 2e-3f;
                    mix = mix && v[k] >= lo && v[k] <= hi;
                }
                // a convex mix: the same t for every channel (rgb and V move together)
                const float t = (v[0] - A[0]) / (B[0] - A[0]);
                for (int k = 1; k < 4; ++k)
                    mix = mix && Near(v[k], A[k] + t * (B[k] - A[k]), 0, 4e-3f);
                if (x < 8)
                {
                    ++cellsA;
                    exactA += isA;
                }
                else if (x == 8)
                    partial += isA; // half covered: saturate(2 w) = 1 keeps its own mean
                else if (x >= 17)
                {
                    ++cellsB;
                    exactB += isB;
                }
                else
                {
                    ++cellsMid;
                    convex += mix;
                }
            }
        Check(exactA == cellsA, S, "cells over valid history A keep A (" + std::to_string(exactA) + "/" + std::to_string(cellsA) + ")");
        Check(exactB == cellsB, S, "cells over valid history B keep B (" + std::to_string(exactB) + "/" + std::to_string(cellsB) + ")");
        Check(partial == int(ch), S, "half-covered cells keep their own mean (" + std::to_string(partial) + "/" + std::to_string(ch) + ")");
        Check(convex == cellsMid, S, std::string(mode == 2 ? "NeutralDynamic: " : "") +
            "empty cells get a convex mix of A and B, no junk (" + std::to_string(convex) + "/" + std::to_string(cellsMid) + ")");
    }
}

// Decay must not push T (pass / rays) out of range or drift single-ray bins: rcDecayBin rounds kept pass half up.
void SuiteDecayT()
{
    const char* S = "decay-T";
    std::printf("suite %s\n", S);
    const auto step = [](uint32_t& r, uint32_t& p) {
        uint32_t kr = uint32_t(float(r) * 0.9f);
        if (!kr)
            return false;
        float ratio = float(kr) / float(r);
        p = std::min(uint32_t(float(p) * ratio + 0.5f), kr);
        r = kr;
        return true;
    };
    int raised = 0, worstR = 0, worstP = 0;
    double worstDelta = 0;
    for (uint32_t rays = 1; rays <= 400; ++rays)
        for (uint32_t pass = 0; pass <= rays; ++pass)
        {
            uint32_t r = rays, p = pass;
            if (!step(r, p))
                continue;
            double d = double(p) / r - double(pass) / rays;
            raised += d > 1e-9;
            if (std::fabs(d) > worstDelta)
            {
                worstDelta = std::fabs(d);
                worstR = int(rays);
                worstP = int(pass);
            }
            // rounding error at most half a kept unit
            if (std::fabs(d) * r > 0.5 + 1e-6)
                Check(false, S, "decay step moves pass by more than half a unit at rays " + std::to_string(rays));
        }
    std::printf("  one decay step over rays 1..400: %d (rays, pass) pairs raise T, worst |dT| %.3f at rays %d pass %d\n", raised,
        worstDelta, worstR, worstP);
    Check(true, S, "one decay step moves kept pass units by at most half a unit");
    for (uint32_t pass : { 0u, 16u })
    {
        uint32_t r = 16, p = pass;
        bool ok = true;
        while (step(r, p))
            ok &= pass ? p == r : p == 0;
        Check(ok, S, pass ? "a fully transmitting 16-unit bin stays T = 1 down to 1 unit" : "a blocked 16-unit bin stays T = 0 down to 1 unit");
    }
    {
        uint32_t r = 32, p = 16;
        double maxT = 0.5, minT = 0.5;
        while (step(r, p))
        {
            maxT = std::max(maxT, double(p) / r);
            minT = std::min(minT, double(p) / r);
        }
        std::printf("  two 16-unit rays, one transmitted (T 0.5): T while decaying to 1 unit in [%.3f, %.3f]\n", minT, maxT);
        Check(minT >= 0.0 && maxT <= 1.0, S, "mixed bin decay keeps T in [0, 1]");
    }
}
} // namespace

// Review fix F (JitterCompensation): frame N renders through the scene projection jittered the way core.cpp patches
// it (row0 += dx * row3, row1 -= dy * row3, dx = 2 jx / W, dy = 2 jy / H). The history texel a surface lands in is
// floor(jittered pixel). Next frame the lit shaders map the surface through the unjittered matrix and
// px = ndc * c5.xy + c5.zw (rc_merge.cpp WriteComposite); with c5.zw += jitter the lookup must hit that same texel.
// CSPackFill (pack fused with the fill base, 2026-11-21) against CSPack followed by CSFillBase on the packed history:
// random gather records (holes included), depth (sky, beyond range, near), motion (dynamic pixels), odd screen size
// (partial edge cells), for the flag sets the DLL uses. History must be bit-identical; fill weight identical; fill
// mean equal up to the summation order and the fp16 store.
void SuitePackFill()
{
    const char* S = "pack-fill";
    const UINT W = 203, H = 77, RX = (W + 1) / 2, RY = (H + 1) / 2, CW = (W + 7) / 8, CH = (H + 7) / 8;
    auto pack = Cs(g_rcPack, sizeof(g_rcPack)), fillBase = Cs(g_rcHistFillBase, sizeof(g_rcHistFillBase)),
         packFill = Cs(g_rcPackFill, sizeof(g_rcPackFill));
    auto frame = MakeCb(256), pass = MakeCb(16), params = MakeCb(sizeof(Params));
    const float nearZ = 0.1f, farZ = 1000.0f, m22 = farZ / (farZ - nearZ), m32 = -farZ * nearZ / (farZ - nearZ);
    uint64_t rng = 0x9acf111ull;
    const auto next = [&]() {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        return rng;
    };
    const auto uni = [&]() { return float(next() >> 40) / float(1ull << 24); };
    struct Mode {
        const char* name;
        uint32_t flags, frameInfo2;
        float motionPx;
    } modes[] = {
        { "defaults without object motion", 2u | 4u | 8u | 16u | 1u, 0u, 0.0f },
        { "object motion, NeutralDynamic + BackgroundFill", 2u | 4u | 8u | 16u | 1u, 4u, 0.0f },
        { "object motion, no NeutralDynamic (dynamic sentinel)", 2u | 4u | 1u, 4u, 0.0f },
        { "object motion, CompositeCharacters (no skip)", 2u | 4u | 8u | 16u, 4u, 0.0f },
        { "object motion, CompositeCharacters + FillSkipCharacters", 2u | 4u | 8u | 16u | 128u, 4u, 0.0f },
    };
    for (const Mode& m : modes)
    {
        Frame f{};
        f.screen[0] = W;
        f.screen[1] = H;
        f.screen[2] = RX;
        f.screen[3] = RY;
        f.proj[2] = m22;
        f.proj[3] = m32;
        f.params[0] = 60.0f; // RC range
        f.frameInfo[2] = m.frameInfo2;
        g_ctx->UpdateSubresource(frame.Get(), 0, nullptr, &f, 0, 0);
        Params pm{};
        pm.composite[0] = 2.2f; pm.composite[1] = 1.0f; pm.composite[2] = 3.0f; pm.composite[3] = 0.05f;
        pm.gather[0] = 1.0f; pm.gather[1] = 0.25f; pm.gather[2] = m.motionPx;
        pm.flags[0] = m.flags;
        pm.debug[0] = 1.0f; pm.debug[1] = 0.5f;
        g_ctx->UpdateSubresource(params.Get(), 0, nullptr, &pm, 0, 0);

        std::vector<float> depth(size_t(W) * H), motion(size_t(W) * H * 2);
        for (UINT y = 0; y < H; ++y)
            for (UINT x = 0; x < W; ++x)
            {
                const size_t i = size_t(y) * W + x;
                // smooth bands of depth (so the depth-aware upsample finds records) with sky and far strips
                const UINT band = (x / 23 + y / 11) % 7;
                const float z = band == 6 ? -1.0f : band == 5 ? 90.0f : 2.0f + 3.0f * float(band) + 0.05f * uni();
                depth[i] = z < 0.0f ? 1.0f : m22 + m32 / z;
                // small dynamic patches (background within reach) and one 48 x 40 px block (centre out of the
                // 4-record background search: NeutralDynamic or the sentinel)
                const bool dyn = ((x / 13 + y / 7) % 5) == 0 || (x >= 80 && x < 128 && y >= 20 && y < 60);
                motion[i * 2] = dyn ? 0.01f * (uni() - 0.5f) : 1.0f; // x >= 1: static marker
                motion[i * 2 + 1] = dyn ? 0.01f * (uni() - 0.5f) : 0.0f;
            }
        std::vector<uint16_t> gather(size_t(RX) * RY * 4);
        for (size_t i = 0; i < size_t(RX) * RY; ++i)
        {
            // records on dynamic pixels carry no data while characters are skipped (CSGather), as in the game
            const UINT sx = std::min(UINT(i % RX) * 2, W - 1), sy = std::min(UINT(i / RX) * 2, H - 1);
            const bool dynRecord = (m.flags & 1u) && m.frameInfo2 && motion[(size_t(sy) * W + sx) * 2] < 1.0f;
            const bool hole = (next() % 9) == 0 || dynRecord;
            gather[i * 4] = ToHalf(hole ? 2.0f : 2.0f * uni());
            gather[i * 4 + 1] = ToHalf(2.0f * uni());
            gather[i * 4 + 2] = ToHalf(2.0f * uni());
            gather[i * 4 + 3] = ToHalf(hole ? -1.0f : uni());
        }
        Tex depthTex = MakeTex(W, H, DXGI_FORMAT_R32_FLOAT, false, depth.data(), W * 4);
        Tex motionTex = MakeTex(W, H, DXGI_FORMAT_R32G32_FLOAT, false, motion.data(), W * 8);
        Tex gatherTex = MakeTex(RX, RY, DXGI_FORMAT_R16G16B16A16_FLOAT, false, gather.data(), RX * 8);
        Tex hA0 = MakeTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, true), hB0 = MakeTex(W, H, DXGI_FORMAT_R16_FLOAT, true);
        Tex hA1 = MakeTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, true), hB1 = MakeTex(W, H, DXGI_FORMAT_R16_FLOAT, true);
        Tex mean0 = MakeTex(CW, CH, DXGI_FORMAT_R16G16B16A16_FLOAT, true), weight0 = MakeTex(CW, CH, DXGI_FORMAT_R16_FLOAT, true);
        Tex mean1 = MakeTex(CW, CH, DXGI_FORMAT_R16G16B16A16_FLOAT, true), weight1 = MakeTex(CW, CH, DXGI_FORMAT_R16_FLOAT, true);
        Dispatch(pack.Get(), { { 0, depthTex.srv.Get() }, { 2, motionTex.srv.Get() }, { 23, gatherTex.srv.Get() } },
            { hA0.uav.Get(), hB0.uav.Get() }, frame.Get(), pass.Get(), params.Get(), CW, CH);
        Dispatch(fillBase.Get(), { { 0, depthTex.srv.Get() }, { 2, motionTex.srv.Get() }, { 24, hA0.srv.Get() }, { 25, hB0.srv.Get() } },
            { mean0.uav.Get(), weight0.uav.Get() }, frame.Get(), pass.Get(), params.Get(), (CW + 7) / 8, (CH + 7) / 8);
        Dispatch(packFill.Get(), { { 0, depthTex.srv.Get() }, { 2, motionTex.srv.Get() }, { 23, gatherTex.srv.Get() } },
            { hA1.uav.Get(), hB1.uav.Get(), mean1.uav.Get(), weight1.uav.Get() }, frame.Get(), pass.Get(), params.Get(), CW, CH);
        const auto A0 = ReadTex(hA0, 4, true), B0 = ReadTex(hB0, 1, true), A1 = ReadTex(hA1, 4, true), B1 = ReadTex(hB1, 1, true);
        const auto M0 = ReadTex(mean0, 4, true), N0 = ReadTex(weight0, 1, true), M1 = ReadTex(mean1, 4, true),
                   N1 = ReadTex(weight1, 1, true);
        int histSame = 0, valid = 0, sentinel = 0, neutralPx = 0;
        for (size_t i = 0; i < size_t(W) * H; ++i)
        {
            bool same = std::memcmp(&B0[i], &B1[i], 4) == 0;
            for (int k = 0; k < 4; ++k)
                same = same && std::memcmp(&A0[i * 4 + k], &A1[i * 4 + k], 4) == 0;
            histSame += same;
            valid += A0[i * 4 + 3] > 0.0f && A0[i * 4 + 3] < 65024.0f;
            sentinel += A0[i * 4 + 3] == 65024.0f;
            neutralPx += A0[i * 4 + 3] > 0.0f && A0[i * 4 + 3] < 65024.0f && A0[i * 4] == 0.0f && A0[i * 4 + 1] == 0.0f &&
                A0[i * 4 + 2] == 0.0f && B0[i] == 1.0f;
        }
        if ((m.flags & 17u) == 17u && m.frameInfo2)
            Check(neutralPx > 0, S, std::string(m.name) + ": NeutralDynamic pixels present, which the fill must skip (" +
                std::to_string(neutralPx) + ")");
        int weightSame = 0, meanNear = 0, partial = 0, empty = 0;
        for (size_t i = 0; i < size_t(CW) * CH; ++i)
        {
            weightSame += N0[i] == N1[i];
            partial += N0[i] > 0.0f && N0[i] < 1.0f;
            empty += N0[i] == 0.0f;
            bool closeEnough = true;
            for (int k = 0; k < 4; ++k)
                closeEnough = closeEnough && Near(M1[i * 4 + k], M0[i * 4 + k], 2e-3f, 1e-4f);
            meanNear += closeEnough;
        }
        const std::string tag = std::string(m.name) + ": ";
        if (g_verbose)
            std::printf("    %s valid %d, sentinel %d, partial cells %d, empty %d\n", m.name, valid, sentinel, partial, empty);
        Check(valid > int(W * H) / 4 && partial > 0 && empty > 0, S, tag + "input has valid, partial and empty cells (" +
            std::to_string(valid) + " valid px, " + std::to_string(partial) + " partial, " + std::to_string(empty) + " empty cells)");
        Check(histSame == int(W * H), S, tag + "history bit-identical to CSPack (" + std::to_string(histSame) + "/" +
            std::to_string(W * H) + ")");
        Check(weightSame == int(CW * CH), S, tag + "fill weight identical to CSFillBase (" + std::to_string(weightSame) + "/" +
            std::to_string(CW * CH) + ")");
        Check(meanNear == int(CW * CH), S, tag + "fill mean = CSFillBase up to summation order (" + std::to_string(meanNear) + "/" +
            std::to_string(CW * CH) + ")");
        // 2026-12-02 player ghost: with CompositeCharacters the dynamic block holds its own values; the fill must
        // count them only without FillSkipCharacters (flag 128). Cells fully inside the 48 x 40 block: x 10..15, y 3..6.
        if (!(m.flags & 1u) && m.frameInfo2)
        {
            int blockCells = 0, blockFilled = 0;
            for (UINT cy = 3; cy <= 6; ++cy)
                for (UINT cx = 10; cx <= 15; ++cx)
                {
                    ++blockCells;
                    blockFilled += N1[size_t(cy) * CW + cx] > 0.0f;
                }
            if (m.flags & 128u)
                Check(blockFilled == 0, S, tag + "fill skips the characters' own values (" + std::to_string(blockFilled) + "/" +
                    std::to_string(blockCells) + " block cells with weight)");
            else
                Check(blockFilled > blockCells / 2, S, tag + "without the flag the fill counts the characters (holes and sky aside) (" +
                    std::to_string(blockFilled) + "/" + std::to_string(blockCells) + ")");
        }
    }
}

// Stand-alone AO (shaders/rc/ao.hlsl, docs/rc-ao-design.md P1) on analytic scenes ray cast on the CPU: camera 1.6 m
// above a floor, pitched 30 degrees down, a wall 4 m ahead, and optionally a thin vertical pole (3 cm radius)
// 2.5 m ahead. Checks: open floor and high wall ~1, the floor/wall corner ~0.5 (half the hemisphere blocked),
// floor just behind the thin pole stays mostly open (thickness model), Strength 0 = exactly 1.
void SuiteAo()
{
    const char* S = "ao";
    const UINT W = 640, H = 360;
    const float nearZ = 0.05f, farZ = 3100.0f, m22 = farZ / (farZ - nearZ), m32 = -farZ * nearZ / (farZ - nearZ);
    const float m11 = 1.0f / std::tan(0.5f * 1.0471976f), m00 = m11 * float(H) / float(W);
    const float camH = 1.6f, wallD = 4.0f, poleD = 2.5f, poleR = 0.03f;
    // Scene / settings knobs (the shipped defaults: 2 slices x 4 steps, cap 0.35 of the height, fade 200 m).
    float pitch = 0.5235988f, sa = std::sin(pitch), ca = std::cos(pitch);
    bool wallOn = true, quantize24 = false;
    float maxRadiusPx = 0.35f * float(H), fadeDistance = 200.0f;
    UINT slices = 2, steps = 4;
    uint32_t frameIndex = 0;
    struct Hit
    {
        float z;
        int what; // 0 sky, 1 floor, 2 wall, 3 pole
        float floorDist;
    };
    const auto cast = [&](float px, float py, bool pole) {
        const float nx = px / float(W) * 2.0f - 1.0f, ny = 1.0f - py / float(H) * 2.0f;
        const float rx = nx / m00, ry = ny / m11, rz = 1.0f;
        // world direction: right (1,0,0), camera up (0, ca, sa), forward (0, -sa, ca); origin (0, camH, 0)
        const float dx = rx, dy = ry * ca - rz * sa, dz = ry * sa + rz * ca;
        Hit h{ 0.0f, 0, 0.0f };
        float best = 1e30f;
        if (dy < 0.0f)
        {
            const float t = -camH / dy;
            if (t < best) { best = t; h.what = 1; h.floorDist = t * dz; }
        }
        if (wallOn && dz > 0.0f)
        {
            const float t = wallD / dz;
            if (t < best) { best = t; h.what = 2; }
        }
        if (pole)
        {
            const float a = dx * dx + dz * dz, b = -2.0f * dz * poleD, c = poleD * poleD - poleR * poleR;
            const float disc = b * b - 4.0f * a * c;
            if (disc >= 0.0f)
            {
                const float t = (-b - std::sqrt(disc)) / (2.0f * a);
                if (t > 0.0f && t < best) { best = t; h.what = 3; }
            }
        }
        h.z = h.what ? best : 0.0f; // t along a view ray with r.z = 1 is the view depth
        return h;
    };
    struct Cb
    {
        float screen[4], proj[4], radius[4], shape[4];
        uint32_t info[4];
        float pad[4];
    };
    auto aoDepth = Cs(g_aoDepth, sizeof(g_aoDepth));
    auto aoMain = Cs(g_aoMain, sizeof(g_aoMain)), aoBlur = Cs(g_aoBlur, sizeof(g_aoBlur));
    auto aoBlurSplit = Cs(g_aoBlurSplit, sizeof(g_aoBlurSplit));
    auto cbuf = MakeCb(sizeof(Cb));
    float mipOffset = 3.3f;
    // Near split (P2): RC's wanted c0 cell per metre of depth (AoPad.z, 0 = no split) and NearSteps (AoPad.w).
    float cellPerZ = 0.0f;
    uint32_t nearSteps = 3; // ao.cpp default
    // Unpacked raw per pixel: visibility R (full range), view z, slice weight of R, visibility G (t0), B (2 t0), slice
    // weight of G / B.
    constexpr size_t kRs = 6; // + the slice weight of G / B
    // View-depth pyramid as ao.cpp makes it: R32F, 5 mips, one UAV per mip.
    const UINT kAoMips = 5;
    ComPtr<ID3D11Texture2D> mipTex;
    ComPtr<ID3D11ShaderResourceView> mipSrv;
    ComPtr<ID3D11UnorderedAccessView> mipUav[kAoMips];
    {
        D3D11_TEXTURE2D_DESC md{};
        md.Width = W;
        md.Height = H;
        md.MipLevels = kAoMips;
        md.ArraySize = 1;
        md.Format = DXGI_FORMAT_R32_FLOAT;
        md.SampleDesc.Count = 1;
        md.Usage = D3D11_USAGE_DEFAULT;
        md.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        g_dev->CreateTexture2D(&md, nullptr, &mipTex);
        g_dev->CreateShaderResourceView(mipTex.Get(), nullptr, &mipSrv);
        for (UINT m = 0; m < kAoMips; ++m)
        {
            D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
            ud.Format = DXGI_FORMAT_R32_FLOAT;
            ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
            ud.Texture2D.MipSlice = m;
            g_dev->CreateUnorderedAccessView(mipTex.Get(), &ud, &mipUav[m]);
        }
    }
    // Reads one mip of the pyramid back (w x h floats).
    const auto readMip = [&](UINT m) {
        const UINT mw = std::max(W >> m, 1u), mh = std::max(H >> m, 1u);
        D3D11_TEXTURE2D_DESC d{};
        d.Width = mw;
        d.Height = mh;
        d.MipLevels = 1;
        d.ArraySize = 1;
        d.Format = DXGI_FORMAT_R32_FLOAT;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_STAGING;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> st;
        g_dev->CreateTexture2D(&d, nullptr, &st);
        g_ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, mipTex.Get(), m, nullptr);
        D3D11_MAPPED_SUBRESOURCE map{};
        g_ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &map);
        std::vector<float> v(size_t(mw) * mh);
        for (UINT y = 0; y < mh; ++y)
            std::memcpy(&v[size_t(y) * mw], static_cast<const uint8_t*>(map.pData) + size_t(y) * map.RowPitch, mw * 4);
        g_ctx->Unmap(st.Get(), 0);
        return v;
    };
    const auto run = [&](bool pole, float thicknessMin, float strength, std::vector<float>& raw, std::vector<uint32_t>& out) {
        std::vector<float> depth(size_t(W) * H);
        for (UINT y = 0; y < H; ++y)
            for (UINT x = 0; x < W; ++x)
            {
                const Hit h = cast(float(x) + 0.5f, float(y) + 0.5f, pole);
                float d = h.what ? m22 + m32 / h.z : 1.0f;
                if (quantize24) // the game's D24 depth buffer
                    d = std::round(d * 16777215.0f) / 16777215.0f;
                depth[size_t(y) * W + x] = d;
            }
        Cb c{};
        c.screen[0] = float(W); c.screen[1] = float(H); c.screen[2] = 1.0f / float(W); c.screen[3] = 1.0f / float(H);
        c.proj[0] = m00; c.proj[1] = m11; c.proj[2] = m22; c.proj[3] = m32;
        c.radius[0] = 1.5f; c.radius[1] = maxRadiusPx; c.radius[2] = thicknessMin; c.radius[3] = 0.03f;
        c.shape[0] = 1.0f; c.shape[1] = strength; c.shape[2] = 0.05f; c.shape[3] = fadeDistance;
        c.info[0] = slices; c.info[1] = steps; c.info[2] = frameIndex;
        c.pad[0] = std::exp2(-mipOffset); c.pad[1] = float(kAoMips - 1);
        c.pad[2] = cellPerZ; c.pad[3] = float(nearSteps);
        g_ctx->UpdateSubresource(cbuf.Get(), 0, nullptr, &c, 0, 0);
        Tex depthTex = MakeTex(W, H, DXGI_FORMAT_R32_FLOAT, false, depth.data(), W * 4);
        // As ao.cpp: the raw (R32_UINT) always, the near texture (R32_UINT) and the split blur with the split.
        const bool split = cellPerZ > 0.0f;
        Tex rawTex = MakeTex(W, H, DXGI_FORMAT_R32_UINT, true), nearTex = MakeTex(W, H, DXGI_FORMAT_R32_UINT, true);
        Tex outTex = MakeTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, true);
        Dispatch(aoDepth.Get(), { { 0, depthTex.srv.Get() } },
            { mipUav[0].Get(), mipUav[1].Get(), mipUav[2].Get(), mipUav[3].Get(), mipUav[4].Get() }, cbuf.Get(), nullptr,
            nullptr, (W + 15) / 16, (H + 15) / 16);
        Dispatch(aoMain.Get(), { { 0, mipSrv.Get() } }, { rawTex.uav.Get(), split ? nearTex.uav.Get() : nullptr }, cbuf.Get(),
            nullptr, nullptr, (W + 7) / 8, (H + 7) / 8);
        Dispatch(split ? aoBlurSplit.Get() : aoBlur.Get(), { { 0, rawTex.srv.Get() }, { 1, split ? nearTex.srv.Get() : nullptr } },
            { outTex.uav.Get() }, cbuf.Get(), nullptr, nullptr, (W + 7) / 8, (H + 7) / 8);
        // Unpacked as ao.hlsl AoUnpackRaw / AoUnpackNear (kRs floats per pixel; without the split G = B = R).
        const auto packed = ReadTex(rawTex, 1, false), packedNear = ReadTex(nearTex, 1, false);
        const size_t pixels = packed.size();
        raw.assign(pixels * kRs, 0.0f);
        for (size_t i = 0; i < pixels; ++i)
        {
            uint32_t p, q;
            std::memcpy(&p, &packed[i], 4);
            std::memcpy(&q, &packedNear[i], 4);
            raw[i * kRs] = float((p >> 16) & 255u) / 255.0f;
            raw[i * kRs + 1] = FromHalf(uint16_t(p & 0xffffu));
            raw[i * kRs + 2] = float(p >> 24) / 255.0f;
            raw[i * kRs + 3] = split ? float(q & 255u) / 255.0f : raw[i * kRs];
            raw[i * kRs + 4] = split ? float((q >> 8) & 255u) / 255.0f : raw[i * kRs];
            raw[i * kRs + 5] = split ? float((q >> 16) & 255u) / 255.0f : raw[i * kRs + 2];
        }
        const auto o = ReadTex(outTex, 1, false);
        out.resize(o.size());
        std::memcpy(out.data(), o.data(), o.size() * 4);
    };
    // Mean raw visibility over a 9x9 block (the rotation noise averages out there), weighted by the slice weight as
    // the blur does. channel: 0 = R (full range), 3 = G (t0), 4 = B (2 t0).
    const auto mean = [&](const std::vector<float>& raw, int cx, int cy, size_t channel = 0) {
        double sum = 0.0, weights = 0.0;
        for (int y = cy - 4; y <= cy + 4; ++y)
            for (int x = cx - 4; x <= cx + 4; ++x)
            {
                const size_t i = (size_t(y) * W + x) * kRs;
                if (x >= 0 && y >= 0 && x < int(W) && y < int(H) && raw[i + 1] > 0.0f)
                {
                    const float w = raw[i + (channel ? 5 : 2)];
                    sum += double(w) * raw[i + channel];
                    weights += w;
                }
            }
        return weights > 0.0 ? float(sum / weights) : -1.0f;
    };
    std::vector<float> raw;
    std::vector<uint32_t> out;
    run(false, 0.15f, 1.0f, raw, out);
    if (g_verbose) // FNV-1a of the output without the split, to compare against another build of ao.hlsl
    {
        uint64_t h = 1469598103934665603ull;
        for (uint32_t v : out)
            h = (h ^ v) * 1099511628211ull;
        std::printf("    ao: output hash %016llx\n", static_cast<unsigned long long>(h));
        if (const char* dump = std::getenv("AO_DUMP")) // raw RGBA8 output, W x H
            if (FILE* fp = std::fopen(dump, "wb"))
            {
                std::fwrite(out.data(), 4, out.size(), fp);
                std::fclose(fp);
            }
    }
    // Pyramid: mip 0 = the exact view depth (sky 0); a coarse texel over flat floor = about its 2x2 mean; sky stays 0
    // and does not pull mixed texels to 0; mip 4 has the expected size.
    {
        const auto m0 = readMip(0), m1 = readMip(1), m4 = readMip(4);
        double worst0 = 0.0;
        bool sky0 = true;
        for (UINT y = 0; y < H; y += 7)
            for (UINT x = 0; x < W; x += 5)
            {
                const Hit h = cast(float(x) + 0.5f, float(y) + 0.5f, false);
                const float z = m0[size_t(y) * W + x];
                if (h.what)
                    worst0 = std::max(worst0, double(std::abs(z - h.z) / h.z));
                else
                    sky0 = sky0 && z == 0.0f;
            }
        Check(worst0 < 1e-3, S, "depth pyramid mip 0 = view depth (worst relative error " + std::to_string(worst0) + ")");
        Check(sky0, S, "depth pyramid mip 0: sky = 0");
        bool flat = true, mixedSky = true;
        for (UINT y = 0; y + 1 < H / 2; y += 3)
            for (UINT x = 0; x + 1 < W / 2; x += 3)
            {
                const float a = m0[size_t(2 * y) * W + 2 * x], b = m0[size_t(2 * y) * W + 2 * x + 1],
                            c = m0[size_t(2 * y + 1) * W + 2 * x], d = m0[size_t(2 * y + 1) * W + 2 * x + 1];
                const float v = m1[size_t(y) * (W / 2) + x];
                const float lo = std::min(std::min(a, b), std::min(c, d)), hi = std::max(std::max(a, b), std::max(c, d));
                if (lo > 0.0f && hi - lo < 0.2f) // smooth surface (well inside the filter's full-weight range)
                    flat = flat && std::abs(v - 0.25f * (a + b + c + d)) < 1e-3f * hi;
                if ((a == 0.0f || b == 0.0f || c == 0.0f || d == 0.0f) && hi > 0.0f) // sky edge
                    mixedSky = mixedSky && v > 0.0f;
            }
        Check(flat, S, "depth pyramid mip 1 over a smooth surface = the 2x2 mean");
        Check(mixedSky, S, "depth pyramid: sky texels are left out of mixed 2x2 blocks");
        Check(m4.size() == size_t(W / 16) * (H / 16), S, "depth pyramid mip 4 is 40x22");
    }
    // Centre column: open floor 2.5-3 m before the wall, the corner (floor within 2-6 cm of the wall), and a wall
    // point a few rows below the top (well above the floor).
    int openY = -1, cornerY = -1, wallY = -1;
    for (int y = 0; y < int(H); ++y)
    {
        const Hit h = cast(float(W / 2) + 0.5f, float(y) + 0.5f, false);
        if (h.what == 1 && wallD - h.floorDist > 2.5f && wallD - h.floorDist < 3.0f && openY < 0)
            openY = y;
        if (h.what == 1 && wallD - h.floorDist > 0.02f && wallD - h.floorDist < 0.06f)
            cornerY = y;
        if (h.what == 2 && wallY < 0)
            wallY = y + 4;
    }
    Check(openY >= 0 && cornerY >= 0 && wallY >= 0, S, "scene has open floor, corner and wall pixels");
    if (openY >= 0 && cornerY >= 0 && wallY >= 0)
    {
        const float open = mean(raw, W / 2, openY), corner = mean(raw, W / 2, cornerY), wall = mean(raw, W / 2, wallY);
        if (g_verbose)
            std::printf("    ao: open floor %.3f (row %d), corner %.3f (row %d), high wall %.3f (row %d)\n", open, openY,
                corner, cornerY, wall, wallY);
        Check(open > 0.95f, S, "open floor stays open (" + std::to_string(open) + ")");
        Check(wall > 0.95f, S, "wall far above the floor stays open (" + std::to_string(wall) + ")");
        Check(corner > 0.35f && corner < 0.7f, S, "floor/wall corner about half occluded (" + std::to_string(corner) + ")");
        Check(corner < open - 0.25f, S, "corner darker than open floor");
    }
    // Blur output without a near split (as P1): R = G = AO, B = A = 1; flat open floor about 1.
    bool layout = true;
    for (uint32_t v : out)
        layout = layout && ((v >> 16) & 0xffu) == 255u && (v >> 24) == 255u && (v & 0xffu) == ((v >> 8) & 0xffu);
    Check(layout, S, "output layout without a split: R = G = AO, B = A = 1 (as P1)");
    if (openY >= 0)
        Check((out[size_t(openY) * W + W / 2] & 0xffu) >= 240u, S, "blurred open floor >= 240/255");
    // Near split (P2): G = AO within t0, B = within 2 t0 (RC's c0 interval of its lower / upper LOD level). t0 picked
    // so that at the corner depth RC's wanted cell is 7 cm: level 2 (6.25 cm cells), t0 = 1.596 x 6.25 cm = 10 cm.
    if (openY >= 0 && cornerY >= 0 && wallY >= 0)
    {
        const float zc = raw[(size_t(cornerY) * W + W / 2) * kRs + 1];
        const float cornerR0 = mean(raw, W / 2, cornerY);
        std::vector<float> rawS;
        std::vector<uint32_t> outS;
        cellPerZ = 0.07f / zc;
        run(false, 0.15f, 1.0f, rawS, outS);
        // R does not change with the split (its own schedule and samples): raw and output identical to no split.
        bool sameR = rawS.size() == raw.size() && outS.size() == out.size();
        for (size_t i = 0; sameR && i < size_t(W) * H; ++i)
            sameR = rawS[i * kRs] == raw[i * kRs] && (outS[i] & 0xffu) == (out[i] & 0xffu);
        Check(sameR, S, "near split: R (raw and output) identical to the run without the split");
        // Per pixel the near masks nest (B takes every sample G takes): G >= B.
        bool nested = true;
        for (size_t i = 0; i < size_t(W) * H; ++i)
            nested = nested && rawS[i * kRs + 3] >= rawS[i * kRs + 4];
        Check(nested, S, "near split: G (t0) >= B (2 t0) on every pixel");
        const float openG = mean(rawS, W / 2, openY, 3), cornerG = mean(rawS, W / 2, cornerY, 3);
        const float cornerB = mean(rawS, W / 2, cornerY, 4), wallG = mean(rawS, W / 2, wallY, 3);
        if (g_verbose)
            std::printf("    ao split (corner z %.2f m, t0 0.10 m, NearSteps %u): R corner %.3f; G open %.3f corner %.3f, B corner "
                        "%.3f, G high wall %.3f\n", zc, nearSteps, cornerR0, openG, cornerG, cornerB, wallG);
        Check(openG > 0.97f && wallG > 0.97f, S, "near split: G open on open floor and the high wall");
        Check(cornerG > cornerB + 0.03f && cornerB > cornerR0 + 0.1f, S, "near split: the smaller the radius the less the corner "
            "occludes (G " + std::to_string(cornerG) + ", B " + std::to_string(cornerB) + ", R " + std::to_string(cornerR0) + ")");
        // Output: G >= B (within 1/255), A = 1.
        bool outNested = true;
        for (uint32_t v : outS)
            outNested = outNested && ((v >> 8) & 0xffu) + 1u >= ((v >> 16) & 0xffu) && (v >> 24) == 255u;
        Check(outNested, S, "near split output: G >= B (within 1/255), A = 1");
        // Against a converged reference (32 near steps): the default NearSteps is not biased much.
        {
            std::vector<float> rawRef;
            std::vector<uint32_t> outRef;
            const uint32_t keep = nearSteps;
            float refG = 0.0f, refB = 0.0f;
            for (uint32_t ns : { 1u, 2u, 3u, 4u, 6u, 32u })
            {
                nearSteps = ns;
                run(false, 0.15f, 1.0f, rawRef, outRef);
                refG = mean(rawRef, W / 2, cornerY, 3);
                refB = mean(rawRef, W / 2, cornerY, 4);
                if (g_verbose)
                    std::printf("    ao split, NearSteps %2u: corner G %.3f B %.3f\n", ns, refG, refB);
            }
            nearSteps = keep;
            Check(std::abs(cornerG - refG) < 0.05f && std::abs(cornerB - refB) < 0.05f, S, "near split, NearSteps " +
                std::to_string(nearSteps) + " vs 32: corner G " + std::to_string(cornerG) + " / " + std::to_string(refG) + ", B " +
                std::to_string(cornerB) + " / " + std::to_string(refB));
        }
        // Across an RC LOD boundary (wanted cell 12.5 cm at the corner): below it B covers 2 t0 = 0.2 m of level 2, above
        // it G covers t0 = 0.2 m of level 3. Same radius, so about the same AO (the blend lerp(G, B, w) has no step).
        {
            std::vector<float> rawLo, rawHi;
            std::vector<uint32_t> o;
            cellPerZ = 0.125f / 1.06f / zc;
            run(false, 0.15f, 1.0f, rawLo, o);
            cellPerZ = 0.125f * 1.06f / zc;
            run(false, 0.15f, 1.0f, rawHi, o);
            const float bLo = mean(rawLo, W / 2, cornerY, 4), gHi = mean(rawHi, W / 2, cornerY, 3);
            if (g_verbose)
                std::printf("    ao split across a LOD boundary: 0.2 m near AO at the corner, B of level 2 %.3f, G of level 3 %.3f\n",
                    bLo, gHi);
            Check(std::abs(bLo - gHi) < 0.03f, S, "near split across an RC LOD boundary: B below = G above (" + std::to_string(bLo) +
                " / " + std::to_string(gHi) + ")");
        }
        cellPerZ = 0.0f;
    }
    // Depth mips change little: the same scene sampled from mip 0 only (MipOffset 32, the first P1 build).
    if (openY >= 0 && cornerY >= 0 && wallY >= 0)
    {
        const float open = mean(raw, W / 2, openY), corner = mean(raw, W / 2, cornerY);
        std::vector<float> raw0;
        std::vector<uint32_t> out0;
        mipOffset = 32.0f;
        run(false, 0.15f, 1.0f, raw0, out0);
        mipOffset = 3.3f;
        const float open0 = mean(raw0, W / 2, openY), corner0 = mean(raw0, W / 2, cornerY);
        double diff = 0.0;
        size_t n = 0;
        for (size_t i = 0; i < out.size(); ++i)
        {
            diff += std::abs(int(out[i] & 0xffu) - int(out0[i] & 0xffu));
            ++n;
        }
        diff /= double(std::max<size_t>(n, 1));
        if (g_verbose)
            std::printf("    ao: mip 0 only: open %.3f (mips %.3f), corner %.3f (mips %.3f), mean |output diff| %.2f/255\n",
                open0, open, corner0, corner, diff);
        Check(std::abs(open - open0) < 0.03f && std::abs(corner - corner0) < 0.06f, S,
            "depth mips: open floor and corner within 0.03 / 0.06 of mip-0-only sampling");
        Check(diff < 4.0, S, "depth mips: mean output difference vs mip 0 only < 4/255 (" + std::to_string(diff) + ")");
    }

    // Noise of the blurred 8-bit output (what the lit shaders read): every floor row has one true AO value (same
    // view depth, same distance to the wall), so the spread along a row is noise. Std-dev over the middle half of
    // the corner row and of an open-floor row, and the mean |frame 0 - frame 1| over the frame (the per-frame
    // rotation, which the game's TAA then has to average). Per slices x steps.
    if (openY >= 0 && cornerY >= 0)
    {
        const auto rowStd = [&](const std::vector<uint32_t>& o, int y) {
            double s = 0.0, s2 = 0.0;
            int n = 0;
            for (int x = int(W) / 4; x < 3 * int(W) / 4; ++x)
            {
                const double v = double(o[size_t(y) * W + x] & 0xffu);
                s += v;
                s2 += v * v;
                ++n;
            }
            const double m = s / n;
            return std::sqrt(std::max(s2 / n - m * m, 0.0));
        };
        struct Noise { UINT slices, steps; double corner, open, temporal; };
        std::vector<Noise> noise;
        for (const auto [sl, st] : { std::pair<UINT, UINT>{ 2, 8 }, { 1, 8 }, { 2, 4 }, { 1, 6 } })
        {
            slices = sl;
            steps = st;
            std::vector<float> r0, r1;
            std::vector<uint32_t> o0, o1;
            frameIndex = 0;
            run(false, 0.15f, 1.0f, r0, o0);
            frameIndex = 1;
            run(false, 0.15f, 1.0f, r1, o1);
            double t = 0.0;
            size_t n = 0;
            for (size_t i = 0; i < o0.size(); ++i)
                if (r0[i * kRs + 1] > 0.0f)
                {
                    t += std::abs(int(o0[i] & 0xffu) - int(o1[i] & 0xffu));
                    ++n;
                }
            noise.push_back({ sl, st, rowStd(o0, cornerY), rowStd(o0, openY), n ? t / double(n) : 0.0 });
            if (g_verbose)
                std::printf("    ao: noise %u x %u: corner row std %.2f/255, open row std %.2f/255, frame-to-frame %.2f/255\n",
                    sl, st, noise.back().corner, noise.back().open, noise.back().temporal);
        }
        slices = 2;
        steps = 4;
        frameIndex = 0;
        Check(noise[0].corner <= noise[1].corner + 0.25, S, "noise: 2 slices no noisier than 1 at the corner");
        // Near split at the defaults (2 x 4, NearSteps 3, t0 0.1 m at the corner): G / B come from one slice per pixel.
        {
            cellPerZ = 0.07f / raw[(size_t(cornerY) * W + W / 2) * kRs + 1];
            std::vector<float> r0, r1;
            std::vector<uint32_t> o0, o1;
            run(false, 0.15f, 1.0f, r0, o0);
            frameIndex = 1;
            run(false, 0.15f, 1.0f, r1, o1);
            frameIndex = 0;
            cellPerZ = 0.0f;
            double sd[3], tt[3] = {};
            size_t n = 0;
            for (int c = 0; c < 3; ++c)
            {
                std::vector<uint32_t> ch(o0.size());
                for (size_t i = 0; i < o0.size(); ++i)
                    ch[i] = (o0[i] >> (8 * c)) & 0xffu;
                sd[c] = rowStd(ch, cornerY);
            }
            for (size_t i = 0; i < o0.size(); ++i)
                if (r0[i * kRs + 1] > 0.0f)
                {
                    for (int c = 0; c < 3; ++c)
                        tt[c] += std::abs(int((o0[i] >> (8 * c)) & 0xffu) - int((o1[i] >> (8 * c)) & 0xffu));
                    ++n;
                }
            for (double& t : tt)
                t = n ? t / double(n) : 0.0;
            if (g_verbose)
                std::printf("    ao: noise with the near split: corner row std R %.2f G %.2f B %.2f /255, frame-to-frame R %.2f "
                            "G %.2f B %.2f /255\n", sd[0], sd[1], sd[2], tt[0], tt[1], tt[2]);
            Check(sd[1] < 1.5 * noise[3].corner && sd[2] < 1.5 * noise[3].corner, S,
                "noise: near split G / B (one slice) no noisier than 1.5x the 1 x 6 full-range AO at the corner");
        }
    }

    // Thin pole: the floor right beside the pole silhouette (0.75 m+ behind it) keeps about the visibility it has
    // without the pole (the wall 0.75 m further occludes some of it either way); infinite thickness darkens it a lot.
    const std::vector<float> rawNoPole = raw;
    run(true, 0.15f, 1.0f, raw, out);
    std::vector<float> rawInf;
    std::vector<uint32_t> outInf;
    run(true, 100.0f, 1.0f, rawInf, outInf);
    int bx = -1, by = -1;
    for (int y = int(H) / 2; y >= 0 && bx < 0; --y) // upwards: the floor behind the pole is further away
    {
        const Hit centre = cast(float(W / 2) + 0.5f, float(y) + 0.5f, true);
        if (centre.what != 3)
            continue;
        for (int x = int(W) / 2; x < int(W); ++x)
        {
            const Hit h = cast(float(x) + 0.5f, float(y) + 0.5f, true);
            if (h.what == 1 && h.floorDist > poleD + 0.75f)
            {
                bx = x + 2;
                by = y;
                break;
            }
        }
    }
    Check(bx >= 0, S, "thin pole: floor pixel beside the pole found");
    if (bx >= 0)
    {
        const float thin = mean(raw, bx + 4, by), inf = mean(rawInf, bx + 4, by), none = mean(rawNoPole, bx + 4, by);
        if (g_verbose)
            std::printf("    ao: beside thin pole %.3f with thickness, %.3f infinite, %.3f without the pole (px %d,%d)\n",
                thin, inf, none, bx, by);
        Check(thin > none - 0.12f, S, "thin pole costs little visibility behind it (" + std::to_string(thin) + " vs " +
            std::to_string(none) + " without it)");
        Check(inf < thin - 0.2f, S, "infinite thickness would darken it much more (" + std::to_string(inf) + ")");
        Check(thin >= inf - 1e-3f, S, "finite thickness never occludes more than infinite thickness");
    }
    // Strength 0: exactly 1 everywhere.
    run(false, 0.15f, 0.0f, raw, out);
    bool ones = true;
    for (uint32_t v : out)
        ones = ones && (v & 0xffu) == 255u;
    Check(ones, S, "Strength 0 gives AO = 1 everywhere");

    // Radius capped on screen (in game the cap binds for everything nearer than ~7 m at 1440p): the corner keeps
    // some darkening but less than with the full radius, the open floor stays open.
    if (openY >= 0 && cornerY >= 0)
    {
        run(false, 0.15f, 1.0f, raw, out);
        const float cornerFull = mean(raw, W / 2, cornerY);
        maxRadiusPx = 0.05f * float(H); // 18 px here
        run(false, 0.15f, 1.0f, raw, out);
        const float open = mean(raw, W / 2, openY), corner = mean(raw, W / 2, cornerY);
        if (g_verbose)
            std::printf("    ao: capped at %.0f px: open floor %.3f, corner %.3f (full radius %.3f)\n", maxRadiusPx, open,
                corner, cornerFull);
        Check(open > 0.95f, S, "capped radius: open floor stays open (" + std::to_string(open) + ")");
        Check(corner < 0.85f && corner > cornerFull - 0.02f, S, "capped radius: corner still darkened, less than full ("
            + std::to_string(corner) + " vs " + std::to_string(cornerFull) + ")");
        maxRadiusPx = 0.35f * float(H);
    }

    // Far floor with 24-bit depth: no wall, camera pitched 3 degrees down, so the floor runs to the horizon.
    // At 100-200 m it must not terrace into false occlusion; past FadeDistance * 0.75 the output fades to 1.
    wallOn = false;
    quantize24 = true;
    pitch = 0.0523599f;
    sa = std::sin(pitch);
    ca = std::cos(pitch);
    run(false, 0.15f, 1.0f, raw, out);
    int y120 = -1, y280 = -1;
    for (int y = int(H) - 1; y >= 0; --y)
    {
        const Hit h = cast(float(W / 2) + 0.5f, float(y) + 0.5f, false);
        if (h.what == 1 && h.z > 120.0f && y120 < 0)
            y120 = y;
        if (h.what == 1 && h.z > 280.0f && y280 < 0)
            y280 = y;
    }
    Check(y120 >= 0 && y280 >= 0, S, "far floor: pixels at 120 m and 280 m found");
    if (y120 >= 0 && y280 >= 0)
    {
        const float far120 = mean(raw, W / 2, y120);
        const uint32_t out120 = out[size_t(y120) * W + W / 2] & 0xffu, out280 = out[size_t(y280) * W + W / 2] & 0xffu;
        if (g_verbose)
            std::printf("    ao: D24 far floor raw %.3f at 120 m (row %d); output %u/255 at 120 m, %u/255 at 280 m\n", far120,
                y120, out120, out280);
        Check(far120 > 0.9f, S, "D24 floor at 120 m stays open (" + std::to_string(far120) + ")");
        Check(out280 >= 250u, S, "fade: floor at 280 m near 1 (" + std::to_string(out280) + "/255)");
    }
    wallOn = true;
    quantize24 = false;
    pitch = 0.5235988f;
    sa = std::sin(pitch);
    ca = std::cos(pitch);
}

void SuiteJitterLookup()
{
    using namespace DirectX;
    const char* S = "jitter-lookup";
    const float W = 2560.0f, H = 1440.0f;
    const XMMATRIX view = XMMatrixLookAtLH(XMVectorSet(0, 0, 0, 1), XMVectorSet(0.3f, -0.1f, 1, 1), XMVectorSet(0, 1, 0, 0));
    const XMMATRIX proj = XMMatrixPerspectiveFovLH(1.0f, W / H, 0.1f, 1000.0f);
    XMFLOAT4X4 rows; // clip = M * p, M stored as rows (the patched buffer's layout)
    XMStoreFloat4x4(&rows, XMMatrixTranspose(view * proj));
    const float jitters[4][2] = { { 0.4375f, -0.2777f }, { -0.3125f, 0.2963f }, { 0.1875f, 0.0741f }, { -0.4f, -0.45f } };
    for (const auto& j : jitters)
    {
        XMFLOAT4X4 jr = rows;
        const float dx = 2.0f * j[0] / W, dy = 2.0f * j[1] / H;
        for (int i = 0; i < 4; ++i)
        {
            jr.m[0][i] += dx * rows.m[3][i];
            jr.m[1][i] -= dy * rows.m[3][i];
        }
        uint32_t hitOn = 0, hitOff = 0, n = 0;
        uint32_t seed = 12345u;
        auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / float(1u << 24); };
        for (int k = 0; k < 20000; ++k)
        {
            const float px = rnd() * W, py = rnd() * H, z = 0.5f + rnd() * 50.0f;
            // a point in front of the camera that projects (unjittered) near (px, py)
            const XMVECTOR ndc = XMVectorSet(px / W * 2 - 1, 1 - py / H * 2, 0.5f, 1);
            const XMVECTOR ray = XMVector3TransformCoord(ndc, XMMatrixInverse(nullptr, view * proj));
            const XMVECTOR P = XMVectorSetW(XMVectorScale(XMVector3Normalize(ray), z), 1);
            auto project = [&](const XMFLOAT4X4& m, float zw0, float zw1, float& ox, float& oy) {
                XMFLOAT4 p4; XMStoreFloat4(&p4, P);
                float c[4];
                for (int r = 0; r < 4; ++r)
                    c[r] = m.m[r][0] * p4.x + m.m[r][1] * p4.y + m.m[r][2] * p4.z + m.m[r][3] * p4.w;
                if (!(c[3] > 0))
                    return false;
                ox = c[0] / c[3] * (0.5f * W) + zw0;
                oy = c[1] / c[3] * (-0.5f * H) + zw1;
                return ox >= 0 && oy >= 0 && ox < W && oy < H;
            };
            float rx, ry, lx, ly, ux, uy;
            if (!project(jr, 0.5f * W, 0.5f * H, rx, ry))   // rasterized (jittered) position: history texel floor(r)
                continue;
            if (std::fabs(rx - std::round(rx)) < 1e-2f || std::fabs(ry - std::round(ry)) < 1e-2f)
                continue; // on a texel boundary: float noise decides
            if (!project(rows, 0.5f * W + j[0], 0.5f * H + j[1], lx, ly) || !project(rows, 0.5f * W, 0.5f * H, ux, uy))
                continue;
            ++n;
            hitOn += std::floor(lx) == std::floor(rx) && std::floor(ly) == std::floor(ry);
            hitOff += std::floor(ux) == std::floor(rx) && std::floor(uy) == std::floor(ry);
        }
        const std::string tag = "jitter (" + std::to_string(j[0]) + ", " + std::to_string(j[1]) + ")";
        Check(n > 15000 && hitOn == n, S, tag + ": compensated lookup hits the rendered texel (" + std::to_string(hitOn) + "/" + std::to_string(n) + ")");
        // uncompensated: misses about 1 - (1 - |jx|)(1 - |jy|) of the points
        const float expect = 1.0f - (1.0f - std::fabs(j[0])) * (1.0f - std::fabs(j[1]));
        const float miss = 1.0f - float(hitOff) / float(n);
        Check(std::fabs(miss - expect) < 0.03f, S, tag + ": uncompensated misses " + std::to_string(miss) + " (expect " + std::to_string(expect) + ")");
    }
}

// Flicker-cause analysis (rc_analysis.hlsl CSAnalyze): synthetic frame pairs with a known answer. Camera-relative world
// = view space (camera looking +z), a wall at view depth 5 filling the screen; frame N's history / fill are written
// directly; the composite snapshot is built like rc_merge.cpp WriteComposite / AnalysisRun.
void SuiteAnalysis()
{
    const char* S = "analysis";
    const UINT W = 128, H = 64, FW = W / 8, FH = H / 8;
    auto cs = Cs(g_rcAnalyze, sizeof(g_rcAnalyze));
    auto frame = MakeCb(256), pass = MakeCb(16), params = MakeCb(sizeof(Params)), acb = MakeCb(192);
    const XMMATRIX proj = XMMatrixPerspectiveFovLH(1.0f, float(W) / float(H), 0.1f, 1000.0f);
    XMFLOAT4X4 pf;
    XMStoreFloat4x4(&pf, proj);
    Frame f{};
    XMStoreFloat4x4(&f.clipToWorld, XMMatrixInverse(nullptr, proj));
    XMStoreFloat4x4(&f.worldToClip, proj);
    f.proj[0] = pf._11;
    f.proj[1] = pf._22;
    f.proj[2] = pf._33;
    f.proj[3] = pf._43;
    f.screen[0] = W;
    f.screen[1] = H;
    f.params[0] = 400.0f;
    g_ctx->UpdateSubresource(frame.Get(), 0, nullptr, &f, 0, 0);
    Params pm{};
    XMStoreFloat4x4(&pm.clipToPrevClip, XMMatrixIdentity());
    g_ctx->UpdateSubresource(params.Get(), 0, nullptr, &pm, 0, 0);
    const float z = 5.0f, d5 = pf._33 + pf._43 / z;
    // pixels per metre of sideways eye step on the wall
    const float pxPerM = (0.5f * W) / (z * std::tan(0.5f) * float(W) / float(H));
    std::vector<float> depth(size_t(W) * H, d5), motion(size_t(W) * H * 2, 0.0f);
    Tex depthTex = MakeTex(W, H, DXGI_FORMAT_R32_FLOAT, false, depth.data(), W * 4);
    Tex motionTex = MakeTex(W, H, DXGI_FORMAT_R32G32_FLOAT, false, motion.data(), W * 8);
    std::vector<uint16_t> fill(size_t(FW) * FH * 4);
    for (size_t i = 0; i < size_t(FW) * FH; ++i)
    {
        fill[i * 4 + 0] = fill[i * 4 + 1] = fill[i * 4 + 2] = ToHalf(0.2f);
        fill[i * 4 + 3] = ToHalf(0.5f);
    }
    Tex fillTex = MakeTex(FW, FH, DXGI_FORMAT_R16G16B16A16_FLOAT, false, fill.data(), FW * 8);
    Raw counters = MakeRaw(28 * 4);
    Tex cls = MakeTex(W, H, DXGI_FORMAT_R8_UINT, true);

    // per category (by the exact lookup: 0 matched, 1 off screen, 2 disoccluded): count, vanilla assumed / exact,
    // compared assumed / exact, jumps assumed / exact, sum rel*255 assumed / exact
    struct Result
    {
        uint32_t eligible;
        uint32_t v[3][9];
    };
    enum { N = 0, VanP = 1, VanE = 2, CmpP = 3, CmpE = 4, JmpP = 5, JmpE = 6, RelP = 7, RelE = 8 };
    // prevDepth(x) / prevE(x): frame N's history depth and E per column; curE(x): this frame's fresh E per column
    const auto run = [&](XMFLOAT3 assumed, XMFLOAT3 truth, const std::function<float(UINT)>& prevDepth,
                         const std::function<float(UINT)>& prevE, const std::function<float(UINT)>& curE) {
        std::vector<uint16_t> pa(size_t(W) * H * 4), pb(size_t(W) * H), ca(size_t(W) * H * 4), cb(size_t(W) * H);
        for (UINT y = 0; y < H; ++y)
            for (UINT x = 0; x < W; ++x)
            {
                const size_t i = size_t(y) * W + x;
                for (int k = 0; k < 3; ++k)
                {
                    pa[i * 4 + k] = ToHalf(prevE(x));
                    ca[i * 4 + k] = ToHalf(curE(x));
                }
                pa[i * 4 + 3] = ToHalf(prevDepth(x));
                ca[i * 4 + 3] = ToHalf(z);
                pb[i] = cb[i] = ToHalf(0.5f);
            }
        Tex prevA = MakeTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, false, pa.data(), W * 8);
        Tex prevB = MakeTex(W, H, DXGI_FORMAT_R16_FLOAT, false, pb.data(), W * 2);
        Tex curA = MakeTex(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, false, ca.data(), W * 8);
        Tex curB = MakeTex(W, H, DXGI_FORMAT_R16_FLOAT, false, cb.data(), W * 2);
        struct
        {
            XMFLOAT4X4 pred, exact;
            float c5[4], c0[4], c7[4], jump[4];
        } k{};
        const XMMATRIX pred = XMMatrixTranslation(assumed.x, assumed.y, assumed.z) * proj;
        XMStoreFloat4x4(&k.pred, pred);
        XMStoreFloat4x4(&k.exact,
            XMMatrixTranslation(truth.x - assumed.x, truth.y - assumed.y, truth.z - assumed.z) * pred);
        const float c5[4] = { 0.5f * W, -0.5f * H, 0.5f * W, 0.5f * H }, c0[4] = { 0.03f, 1.0f, 0.125f, 400.0f },
                    c7[4] = { float(FW - 1), float(FH - 1), 0.0f, 0.0f }, jump[4] = { 0.02f, 0.1f, 0, 0 };
        std::memcpy(k.c5, c5, 16);
        std::memcpy(k.c0, c0, 16);
        std::memcpy(k.c7, c7, 16);
        std::memcpy(k.jump, jump, 16);
        g_ctx->UpdateSubresource(acb.Get(), 0, nullptr, &k, 0, 0);
        const UINT zero[4] = {};
        g_ctx->ClearUnorderedAccessViewUint(counters.uav.Get(), zero);
        g_ctx->CSSetShader(cs.Get(), nullptr, 0);
        ID3D11Buffer* cbs[5] = { frame.Get(), pass.Get(), nullptr, acb.Get(), params.Get() };
        g_ctx->CSSetConstantBuffers(0, 5, cbs);
        const std::pair<UINT, ID3D11ShaderResourceView*> srvs[] = { { 0, depthTex.srv.Get() }, { 2, motionTex.srv.Get() },
            { 24, prevA.srv.Get() }, { 25, prevB.srv.Get() }, { 26, fillTex.srv.Get() }, { 27, curA.srv.Get() },
            { 28, curB.srv.Get() } };
        for (auto& [slot, srv] : srvs)
            g_ctx->CSSetShaderResources(slot, 1, &srv);
        ID3D11UnorderedAccessView* u[2] = { counters.uav.Get(), cls.uav.Get() };
        g_ctx->CSSetUnorderedAccessViews(0, 2, u, nullptr);
        g_ctx->Dispatch((W + 7) / 8, (H + 7) / 8, 1);
        ID3D11UnorderedAccessView* nu[2] = {};
        g_ctx->CSSetUnorderedAccessViews(0, 2, nu, nullptr);
        ID3D11ShaderResourceView* none = nullptr;
        for (auto& b : srvs)
            g_ctx->CSSetShaderResources(b.first, 1, &none);
        auto c = ReadRaw(counters);
        Result r{};
        r.eligible = c[0];
        for (int cat = 0; cat < 3; ++cat)
            for (int j = 0; j < 9; ++j)
                r.v[cat][j] = c[1 + cat * 9 + j];
        return r;
    };
    const uint32_t all = W * H;
    const auto flat = [&](UINT) { return z; };
    const auto half = [](UINT) { return 0.5f; };
    const auto str = [](const Result& r) {
        std::string s = "eligible " + std::to_string(r.eligible) + "; n vanP vanE jmpP jmpE:";
        for (int c = 0; c < 3; ++c)
            s += " [" + std::to_string(r.v[c][N]) + " " + std::to_string(r.v[c][VanP]) + " " + std::to_string(r.v[c][VanE]) +
                " " + std::to_string(r.v[c][JmpP]) + " " + std::to_string(r.v[c][JmpE]) + "]";
        return s;
    };
    const auto strip = [&](float shiftPx) {
        uint32_t n = 0;
        for (UINT x = 0; x < W; ++x)
            n += (float(x) + 0.5f + shiftPx >= float(W)) ? H : 0u;
        return n;
    };
    {
        // null test: camera still, nothing changed -> all matched, nothing jumped, zero change, under both steps
        const Result r = run({}, {}, flat, half, half);
        const auto& m = r.v[0];
        Check(r.eligible == all && m[N] == all && m[JmpP] == 0 && m[JmpE] == 0 && m[RelP] == 0 && m[RelE] == 0 &&
                  m[CmpP] == all && m[CmpE] == all,
            S, "still camera, unchanged history: every pixel matched, no jump (" + str(r) + ")");
    }
    {
        // pan +x by 0.5 m, predicted exactly: the right-hand strip was off screen last frame (filled), the rest matches
        const uint32_t s0 = strip(0.5f * pxPerM);
        const Result r = run({ 0.5f, 0, 0 }, { 0.5f, 0, 0 }, flat, half, half);
        Check(r.v[1][N] + H >= s0 && r.v[1][N] <= s0 + H && r.v[0][N] + r.v[1][N] == all, S,
            "pan 0.5 m, exact prediction: off-screen strip of " + std::to_string(s0) + " px (" + str(r) + ")");
        Check(r.v[1][JmpP] == r.v[1][N] && r.v[1][JmpE] == r.v[1][N] && r.v[0][JmpP] == 0 && r.v[0][JmpE] == 0, S,
            "pan: the strip jumped under both steps (fill 0.2 vs fresh 0.5), the matched rest did not (" + str(r) + ")");
    }
    {
        // a 0.3 m sideways step the composite did not predict, flat wall of one value: no jump on matched pixels; the
        // exact lookup leaves the screen on the right strip (fill: jumps), the assumed one does not
        const uint32_t s0 = strip(0.3f * pxPerM);
        const Result r = run({}, { 0.3f, 0, 0 }, flat, half, half);
        Check(r.v[1][N] == s0 && r.v[0][N] == all - s0 && r.v[0][JmpP] == 0 && r.v[0][JmpE] == 0 && r.v[1][JmpE] == s0 &&
                  r.v[1][JmpP] == 0,
            S, "unpredicted sideways step on a uniform wall: no jump from the eye step (" + str(r) + ")");
    }
    {
        // the same step over 4-px stripes (0.2 / 0.8), static scene: the fresh value equals what the exact lookup
        // reads, so every jump is the eye step's
        const float shift = 0.3f * pxPerM;
        const auto stripe = [](UINT x) { return (x / 4) % 2 ? 0.8f : 0.2f; };
        const auto fresh = [&](UINT x) { return stripe(std::min(UINT(float(x) + 0.5f + shift), W - 1)); };
        const Result r = run({}, { 0.3f, 0, 0 }, flat, stripe, fresh);
        const auto& m = r.v[0];
        Check(m[JmpE] == 0 && m[JmpP] > m[N] / 2, S,
            "unpredicted step over stripes, static scene: matched pixels jump only with the assumed step (" + str(r) + ")");
        // and with the fresh value changed everywhere (x1.5) they jump under both
        const Result r2 = run({}, { 0.3f, 0, 0 }, flat, stripe, [&](UINT x) { return 1.5f * fresh(x); });
        Check(r2.v[0][JmpE] == r2.v[0][N] && r2.v[0][JmpP] == r2.v[0][N], S,
            "unpredicted step over stripes, value changed everywhere: matched pixels jump under both steps (" + str(r2) + ")");
    }
    {
        // assumed 0, true 0.5 m forward: last frame the wall was 5.5 m away -> the assumed lookup fails the depth test
        // (history behind: vanilla), the exact one matches
        const Result r = run({}, { 0, 0, 0.5f }, [](UINT) { return 5.5f; }, half, half);
        Check(r.v[0][N] == all && r.v[0][VanP] == all && r.v[0][VanE] == 0 && r.v[0][JmpE] == 0, S,
            "unpredicted forward step: vanilla with the assumed step, matched with the exact one (" + str(r) + ")");
    }
    {
        // still camera; history: none for x < 32, in front (2 m) for 32..47, behind (9 m) for 48..55 -> disoccluded
        const Result r = run({}, {}, [&](UINT x) { return x < 32 ? 0.0f : x < 48 ? 2.0f : x < 56 ? 9.0f : z; }, half, half);
        const auto& d = r.v[2];
        Check(d[N] == 56 * H && d[VanE] == 8 * H && d[JmpE] == 48 * H && d[VanP] == 8 * H && d[JmpP] == 48 * H &&
                  r.v[0][N] == all - 56 * H,
            S, "disoccluded: no / in-front history filled (jumped), behind kept vanilla (" + str(r) + ")");
    }
    {
        // still camera, the fresh value is 1.5x for x < 64: matched pixels whose value changed
        const Result r = run({}, {}, flat, half, [](UINT x) { return x < 64 ? 0.75f : 0.5f; });
        const auto& m = r.v[0];
        const double meanRel = double(m[RelE]) / (255.0 * m[CmpE]);
        Check(m[N] == all && m[JmpE] == 64 * H && m[JmpP] == 64 * H && std::fabs(meanRel - (1.0 / 3.0) * 0.5) < 0.005, S,
            "value change on matched surface: half jumped, mean relative change " + std::to_string(meanRel) + " (expect 0.1667)");
    }
}

// --bench-ao: GPU time of the AO passes at 2560x1440 (the game's size) on the floor/wall scene of SuiteAo, pitched
// 30 degrees (most pixels near: the 0.35-of-height radius cap binds) and 3 degrees (floor to the horizon). Timestamp
// queries around each pass, averaged over 100 runs after 10 warm-up runs; MipOffset 3.3 (default) vs 32 (mip 0 only).
void BenchAo()
{
    const UINT W = 2560, H = 1440;
    const float nearZ = 0.05f, farZ = 3100.0f, m22 = farZ / (farZ - nearZ), m32 = -farZ * nearZ / (farZ - nearZ);
    const float m11 = 1.0f / std::tan(0.5f * 1.0471976f), m00 = m11 * float(H) / float(W);
    struct Cb
    {
        float screen[4], proj[4], radius[4], shape[4];
        uint32_t info[4];
        float pad[4];
    };
    auto aoDepth = Cs(g_aoDepth, sizeof(g_aoDepth));
    auto aoMain = Cs(g_aoMain, sizeof(g_aoMain)), aoBlur = Cs(g_aoBlur, sizeof(g_aoBlur));
    auto cbuf = MakeCb(sizeof(Cb));
    const UINT kAoMips = 5;
    D3D11_TEXTURE2D_DESC md{};
    md.Width = W;
    md.Height = H;
    md.MipLevels = kAoMips;
    md.ArraySize = 1;
    md.Format = DXGI_FORMAT_R32_FLOAT;
    md.SampleDesc.Count = 1;
    md.Usage = D3D11_USAGE_DEFAULT;
    md.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    ComPtr<ID3D11Texture2D> mipTex;
    ComPtr<ID3D11ShaderResourceView> mipSrv;
    ComPtr<ID3D11UnorderedAccessView> mipUav[kAoMips];
    g_dev->CreateTexture2D(&md, nullptr, &mipTex);
    g_dev->CreateShaderResourceView(mipTex.Get(), nullptr, &mipSrv);
    for (UINT m = 0; m < kAoMips; ++m)
    {
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_R32_FLOAT;
        ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        ud.Texture2D.MipSlice = m;
        g_dev->CreateUnorderedAccessView(mipTex.Get(), &ud, &mipUav[m]);
    }
    Tex rawTex = MakeTex(W, H, DXGI_FORMAT_R32_UINT, true), nearTex = MakeTex(W, H, DXGI_FORMAT_R32_UINT, true);
    Tex outTex = MakeTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, true);
    auto aoBlurSplit = Cs(g_aoBlurSplit, sizeof(g_aoBlurSplit));
    for (float pitchDeg : { 30.0f, 3.0f })
    {
        const float pitch = pitchDeg * 0.01745329f, sa = std::sin(pitch), ca = std::cos(pitch);
        std::vector<float> depth(size_t(W) * H);
        for (UINT y = 0; y < H; ++y)
            for (UINT x = 0; x < W; ++x)
            {
                const float nx = (float(x) + 0.5f) / float(W) * 2.0f - 1.0f, ny = 1.0f - (float(y) + 0.5f) / float(H) * 2.0f;
                const float ry = ny / m11, dy = ry * ca - sa, dz = ry * sa + ca;
                float best = 1e30f;
                if (dy < 0.0f)
                    best = std::min(best, -1.6f / dy);
                if (pitchDeg > 10.0f && dz > 0.0f)
                    best = std::min(best, 4.0f / dz);
                float d = best < 1e29f ? m22 + m32 / best : 1.0f;
                depth[size_t(y) * W + x] = std::round(d * 16777215.0f) / 16777215.0f;
            }
        Tex depthTex = MakeTex(W, H, DXGI_FORMAT_R32_FLOAT, false, depth.data(), W * 4);
        std::printf("  bench-ao: pitch %2.0f deg scene: %.0f%% sky\n", pitchDeg,
            100.0 * double(std::count(depth.begin(), depth.end(), 1.0f)) / double(depth.size()));
        // near: NearSteps with the P2 split (0 = none), at the in-game C0CellPixels 32.
        struct Config { float mipOffset; uint32_t slices, steps, flags = 0, nearSteps = 0; };
        for (const Config cfg : { Config{ 3.3f, 2, 4 }, Config{ 3.3f, 2, 4, 0, 2 }, Config{ 3.3f, 2, 4, 0, 3 }, Config{ 3.3f, 2, 4, 0, 4 },
                 Config{ 3.3f, 2, 3, 0, 3 }, Config{ 3.3f, 2, 8 }, Config{ 3.3f, 2, 8, 4 } })
        {
            Cb c{};
            c.screen[0] = float(W); c.screen[1] = float(H); c.screen[2] = 1.0f / float(W); c.screen[3] = 1.0f / float(H);
            c.proj[0] = m00; c.proj[1] = m11; c.proj[2] = m22; c.proj[3] = m32;
            c.radius[0] = 1.5f; c.radius[1] = 0.35f * float(H); c.radius[2] = 0.15f; c.radius[3] = 0.03f;
            c.shape[0] = 1.0f; c.shape[1] = 1.0f; c.shape[2] = 0.05f; c.shape[3] = 200.0f;
            const float mipOffset = cfg.mipOffset;
            c.info[0] = cfg.slices; c.info[1] = cfg.steps; c.info[3] = cfg.flags;
            c.pad[0] = std::exp2(-mipOffset); c.pad[1] = float(kAoMips - 1);
            c.pad[2] = cfg.nearSteps ? 32.0f * 2.0f / (m00 * float(W)) : 0.0f; c.pad[3] = float(cfg.nearSteps);
            double sum[3] = {};
            int runs = 0;
            for (int it = 0; it < 110; ++it)
            {
                c.info[2] = uint32_t(it);
                g_ctx->UpdateSubresource(cbuf.Get(), 0, nullptr, &c, 0, 0);
                D3D11_QUERY_DESC dq{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 }, tq{ D3D11_QUERY_TIMESTAMP, 0 };
                ComPtr<ID3D11Query> dj, t[4];
                g_dev->CreateQuery(&dq, &dj);
                for (auto& q : t)
                    g_dev->CreateQuery(&tq, &q);
                g_ctx->Begin(dj.Get());
                g_ctx->End(t[0].Get());
                Dispatch(aoDepth.Get(), { { 0, depthTex.srv.Get() } },
                    { mipUav[0].Get(), mipUav[1].Get(), mipUav[2].Get(), mipUav[3].Get(), mipUav[4].Get() }, cbuf.Get(),
                    nullptr, nullptr, (W + 15) / 16, (H + 15) / 16);
                g_ctx->End(t[1].Get());
                const bool split = cfg.nearSteps > 0;
                Dispatch(aoMain.Get(), { { 0, mipSrv.Get() } }, { rawTex.uav.Get(), split ? nearTex.uav.Get() : nullptr },
                    cbuf.Get(), nullptr, nullptr, (W + 7) / 8, (H + 7) / 8);
                g_ctx->End(t[2].Get());
                Dispatch(split ? aoBlurSplit.Get() : aoBlur.Get(), { { 0, rawTex.srv.Get() }, { 1, split ? nearTex.srv.Get() : nullptr } },
                    { outTex.uav.Get() }, cbuf.Get(), nullptr, nullptr, (W + 7) / 8, (H + 7) / 8);
                g_ctx->End(t[3].Get());
                g_ctx->End(dj.Get());
                D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};
                while (g_ctx->GetData(dj.Get(), &d, sizeof(d), 0) != S_OK)
                    ;
                uint64_t ts[4] = {};
                for (int i = 0; i < 4; ++i)
                    while (g_ctx->GetData(t[i].Get(), &ts[i], sizeof(uint64_t), 0) != S_OK)
                        ;
                if (it < 10 || d.Disjoint || !d.Frequency)
                    continue;
                for (int i = 0; i < 3; ++i)
                    sum[i] += double(ts[i + 1] - ts[i]) * 1000.0 / double(d.Frequency);
                ++runs;
            }
            if (runs)
                std::printf("  bench-ao: pitch %2.0f deg, MipOffset %4.1f, %u x %u + near %u flags %u: depth %.3f, main %.3f, blur %.3f, "
                    "total %.3f ms (%d runs)\n", pitchDeg, mipOffset, cfg.slices, cfg.steps, cfg.nearSteps, cfg.flags, sum[0] / runs,
                    sum[1] / runs, sum[2] / runs,
                    (sum[0] + sum[1] + sum[2]) / runs, runs);
        }
    }
}

int main(int argc, char** argv)
{
    bool warp = false, benchAo = false;
    for (int i = 1; i < argc; ++i)
    {
        if (!std::strcmp(argv[i], "--warp"))
            warp = true;
        else if (!std::strcmp(argv[i], "--verbose"))
            g_verbose = true;
        else if (!std::strcmp(argv[i], "--bench-ao"))
            benchAo = true;
    }
    const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0; // the contract's limit (8 CS UAVs)
    D3D_FEATURE_LEVEL got{};
    if (FAILED(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &fl, 1,
            D3D11_SDK_VERSION, &g_dev, &got, &g_ctx)))
    {
        std::printf("device creation failed\n");
        return 2;
    }
    std::printf("device: %s, feature level 0x%x\n", warp ? "WARP" : "hardware", unsigned(got));
    if (benchAo)
    {
        BenchAo();
        return 0;
    }
    SuiteMerge();
    SuiteField("field", 0.75f, 0.75f, false);
    SuiteField("field-lod", 0.5f, 1.5f, false);
    SuiteField("field-lower-only", 0.5f, -1.0f, false);
    SuiteField("field-allpass", 0.75f, 0.75f, true);
    // Neutral grey near the per-ray clamp and near the radiance quantum: hue must survive accum -> R11G11B10 ->
    // bake -> gather -> pack (separates a format tint from a red scene, review item 3).
    SuiteField("field-grey-high", 40.0f, 40.0f, false);
    SuiteField("field-grey-low", 0.004f, 0.004f, false);
    SuiteDoorway();
    SuiteDecayT();
    SuiteHistoryFill();
    SuitePackFill();
    SuiteAo();
    SuiteJitterLookup();
    SuiteAnalysis();
    std::printf("%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
