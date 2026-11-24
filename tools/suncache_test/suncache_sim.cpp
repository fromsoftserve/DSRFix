// Offline simulation of the far-cascade cache MODULE (src/sun_cache.cpp, unmodified) against a fake "game".
//   suncache_sim <scratch dir> [warp]
// The fake game records its sun shadow pass like DSR does: alternating deferred contexts, one D24S8 atlas, four
// cascades drawn one after the other into the quadrants, one constant buffer write per caster (clip matrix at
// float 0, local-to-world matrix at byte 448, positions relative to a per-frame origin = the camera position).
// Every caster draw goes through suncache::OnDraw exactly like core.cpp's draw hook; the target-change and
// list-end hooks are called where shadow_scale.cpp and core.cpp call them. The hooks the module needs from the
// DLL (shadow::ShadowBound, prof::Scope, the constant snapshot) are stubs in this file.
// Each frame the far quadrant is compared with the same frame drawn without the cache (every-frame reference).
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include "prof.h"
#include "shadow_scale.h"
#include "sun_cache.h"
#include "sun_cache_math.h"

using Microsoft::WRL::ComPtr;
using namespace suncache;

// ---------------------------------------------------------------------------------------------- DLL stubs
namespace
{
struct Bound
{
    bool shadow = false;
    D3D11_VIEWPORT gameVp{};
};
std::unordered_map<ID3D11DeviceContext*, Bound> g_bound;
std::unordered_map<ID3D11Buffer*, std::vector<float>> g_constants;
std::vector<std::string> g_log;
constexpr UINT kScale = 2; // like [Shadow] Scale=2: hardware texels per game texel
}

namespace shadow
{
bool ShadowBound(ID3D11DeviceContext* context, D3D11_VIEWPORT* viewport, UINT* scale)
{
    const auto it = g_bound.find(context);
    if (it == g_bound.end() || !it->second.shadow)
        return false;
    if (viewport)
        *viewport = it->second.gameVp;
    if (scale)
        *scale = kScale;
    return true;
}
}
namespace prof
{
Scope::Scope(ID3D11DeviceContext* context, const char*) : m_context(context), m_on(false) {}
Scope::~Scope() {}
}

namespace
{
int g_checks = 0, g_failed = 0;
void Check(bool ok, const std::string& what)
{
    ++g_checks;
    if (!ok)
        ++g_failed;
    std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
}
std::string F(const char* fmt, ...)
{
    char b[512];
    va_list a;
    va_start(a, fmt);
    std::vsnprintf(b, sizeof(b), fmt, a);
    va_end(a);
    return b;
}

bool Snapshot(ID3D11Buffer* buffer, void* out, size_t bytes)
{
    const auto it = g_constants.find(buffer);
    if (it == g_constants.end() || it->second.size() * sizeof(float) < bytes)
        return false;
    std::memcpy(out, it->second.data(), bytes);
    return true;
}

constexpr UINT kAtlas = 2048, kQuad = kAtlas / 2;
constexpr size_t kCbFloats = 124; // 496 bytes: clip rows at 0, gVC_LocalWorldMtxArray[0] at byte 448

const char kVs[] = R"(
cbuffer C : register(b0) { float4 gClip[4]; float4 gPad[24]; float4 gLocalWorld[3]; };
float4 main(float3 p : POSITION) : SV_Position
{
    float4 l = float4(p, 1.0);
    float4 w = float4(dot(gLocalWorld[0], l), dot(gLocalWorld[1], l), dot(gLocalWorld[2], l), 1.0);
    return float4(dot(gClip[0], w), dot(gClip[1], w), dot(gClip[2], w), dot(gClip[3], w));
}
)";

// dsr_dlaa.log "[vol] last frame capture" c3 receiver matrix (camera-relative), as in suncache_test.
const double kRx[16] = { 0.618679, -0.341203, 0.725276, 82.154, 0.0260592, 0.143791, -0.471226, 164.032,
    -0.0758877, -0.418196, 0.90224, 106.808, -0.0528193, -0.291451, 0.955127, 108.169 };
const double kSun[3] = { -0.17101, -0.93969, -0.2962 };

struct Object
{
    ComPtr<ID3D11Buffer> vb, ib;
    UINT indices = 0;
    double pos[3]{};   // absolute translation
    double vel[3]{};   // m per frame (movers)
    bool skinned = false;
};

struct Sim
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> imm, deferred[2];
    ComPtr<ID3D11Texture2D> atlas, refAtlas, staging;
    ComPtr<ID3D11DepthStencilView> dsv, refDsv;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11DepthStencilState> dss;
    ComPtr<ID3D11RasterizerState> rs;
    std::vector<Object> objects;
    bool currentSkinned = false;
};
Sim* g_sim = nullptr;

bool Skinned(ID3D11DeviceContext*)
{
    return g_sim->currentSkinned;
}

void RotationAbout(const double axis[3], double angle, double out[16])
{
    const double c = std::cos(angle), s = std::sin(angle), t = 1.0 - c, x = axis[0], y = axis[1], z = axis[2];
    const double m[16] = { t * x * x + c, t * x * y - s * z, t * x * z + s * y, 0, t * x * y + s * z, t * y * y + c,
        t * y * z - s * x, 0, t * x * z - s * y, t * y * z + s * x, t * z * z + c, 0, 0, 0, 0, 1 };
    std::memcpy(out, m, sizeof(m));
}

// Cascade c's clip matrix: cascade 3 (the logged one) turned by the camera yaw; nearer cascades zoom into it.
void CascadeMatrix(int cascade, const double base[16], double out[16])
{
    const double zoom = cascade == 3 ? 1.0 : cascade == 2 ? 2.0 : cascade == 1 ? 4.0 : 8.0;
    const double z[16] = { zoom, 0, 0, 0, 0, zoom, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    math::Mul(z, base, out);
}

bool Init(Sim& s, bool warp)
{
    if (FAILED(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, &s.device, nullptr, &s.imm)))
        return false;
    for (auto& d : s.deferred)
        if (FAILED(s.device->CreateDeferredContext(0, &d)))
            return false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = kAtlas;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R24G8_TYPELESS;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    D3D11_DEPTH_STENCIL_VIEW_DESC dd{};
    dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    D3D11_TEXTURE2D_DESC st = td;
    st.Usage = D3D11_USAGE_STAGING;
    st.BindFlags = 0;
    st.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3DBlob> blob, messages;
    const D3D11_INPUT_ELEMENT_DESC el[] = { { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 } };
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = kCbFloats * sizeof(float);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    D3D11_DEPTH_STENCIL_DESC ds{};
    ds.DepthEnable = TRUE;
    ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    ds.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    return SUCCEEDED(s.device->CreateTexture2D(&td, nullptr, &s.atlas)) &&
        SUCCEEDED(s.device->CreateTexture2D(&td, nullptr, &s.refAtlas)) &&
        SUCCEEDED(s.device->CreateDepthStencilView(s.atlas.Get(), &dd, &s.dsv)) &&
        SUCCEEDED(s.device->CreateDepthStencilView(s.refAtlas.Get(), &dd, &s.refDsv)) &&
        SUCCEEDED(s.device->CreateTexture2D(&st, nullptr, &s.staging)) &&
        SUCCEEDED(D3DCompile(kVs, sizeof(kVs) - 1, "sim", nullptr, nullptr, "main", "vs_5_0", 0, 0, &blob, &messages)) &&
        SUCCEEDED(s.device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &s.vs)) &&
        SUCCEEDED(s.device->CreateInputLayout(el, 1, blob->GetBufferPointer(), blob->GetBufferSize(), &s.layout)) &&
        SUCCEEDED(s.device->CreateBuffer(&bd, nullptr, &s.cb)) && SUCCEEDED(s.device->CreateDepthStencilState(&ds, &s.dss)) &&
        SUCCEEDED(s.device->CreateRasterizerState(&rd, &s.rs));
}

// An object from local vertices (triangle list given as quads) at an absolute position. share: reuse these buffers.
Object MakeObject(Sim& s, const std::vector<float>& local, const double pos[3], const Object* share = nullptr)
{
    Object o;
    std::memcpy(o.pos, pos, sizeof(o.pos));
    if (share)
    {
        o.vb = share->vb;
        o.ib = share->ib;
        o.indices = share->indices;
        return o;
    }
    std::vector<uint16_t> idx(local.size() / 3);
    for (size_t i = 0; i < idx.size(); ++i)
        idx[i] = static_cast<uint16_t>(i);
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = static_cast<UINT>(local.size() * sizeof(float));
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA init{ local.data(), 0, 0 };
    s.device->CreateBuffer(&bd, &init, &o.vb);
    bd.ByteWidth = static_cast<UINT>(idx.size() * sizeof(uint16_t));
    bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    init.pSysMem = idx.data();
    s.device->CreateBuffer(&bd, &init, &o.ib);
    o.indices = static_cast<UINT>(idx.size());
    return o;
}

// Ground tiles and boxes spread over cascade 3's volume at frame 0 (base matrix, origin0).
void BuildScene(Sim& s, const double base[16], const double origin0[3])
{
    double inv[16];
    math::Invert(base, inv);
    const auto world = [&](double x, double y, double z, double out[3]) {
        const double in[4] = { x, y, z, 1.0 };
        double w[4];
        math::Apply(inv, in, w);
        for (int i = 0; i < 3; ++i)
            out[i] = w[i] / w[3] + origin0[i];
    };
    const auto shape = [&](const double corners[][3], int count, const int* quads, int quadCount, double centre[3]) {
        for (int a = 0; a < 3; ++a)
        {
            centre[a] = 0.0;
            for (int i = 0; i < count; ++i)
                centre[a] += corners[i][a] / count;
        }
        std::vector<float> v;
        for (int q = 0; q < quadCount; ++q)
            for (int k : { 0, 1, 2, 0, 2, 3 })
                for (int a = 0; a < 3; ++a)
                    v.push_back(static_cast<float>(corners[quads[q * 4 + k]][a] - centre[a]));
        return v;
    };
    // Ground: 8 x 8 tiles of one plane (z from 0.90 to 0.97 across the map), left out beyond x = 0.6.
    const auto gz = [](double x, double y) { return 0.935 + 0.015 * x + 0.02 * y; };
    for (int j = 0; j < 8; ++j)
        for (int i = 0; i < 8; ++i)
        {
            const double x0 = -1.4 + 2.8 * i / 8, x1 = -1.4 + 2.8 * (i + 1) / 8, y0 = -1.4 + 2.8 * j / 8, y1 = -1.4 + 2.8 * (j + 1) / 8;
            if (x0 > 0.6)
                continue;
            double c[4][3], centre[3];
            world(x0, y0, gz(x0, y0), c[0]);
            world(x1, y0, gz(x1, y0), c[1]);
            world(x1, y1, gz(x1, y1), c[2]);
            world(x0, y1, gz(x0, y1), c[3]);
            const int quad[4] = { 0, 1, 2, 3 };
            const auto v = shape(c, 4, quad, 1, centre);
            s.objects.push_back(MakeObject(s, v, centre));
        }
    std::mt19937 rng(5);
    std::uniform_real_distribution<double> xy(-0.95, 0.95), zd(0.4, 0.85), sz(0.01, 0.05), dz(0.01, 0.04);
    const int boxQuads[24] = { 0, 1, 3, 2, 4, 5, 7, 6, 0, 1, 5, 4, 2, 3, 7, 6, 0, 2, 6, 4, 1, 3, 7, 5 };
    for (int b = 0; b < 90; ++b)
    {
        const double cx = xy(rng), cy = xy(rng), cz = zd(rng), hx = sz(rng), hy = sz(rng), hz = dz(rng);
        double c[8][3], centre[3];
        for (int i = 0; i < 8; ++i)
            world(cx + (i & 1 ? hx : -hx), cy + (i & 2 ? hy : -hy), cz + (i & 4 ? hz : -hz), c[i]);
        const auto v = shape(c, 8, boxQuads, 6, centre);
        s.objects.push_back(MakeObject(s, v, centre));
        if (b % 15 == 0)
        {
            // The same model placed a second time (same buffers, another matrix).
            double other[3] = { centre[0] + 9.0, centre[1], centre[2] - 6.0 };
            const Object first = s.objects.back();
            s.objects.push_back(MakeObject(s, v, other, &first));
        }
    }
}

struct Frame
{
    double origin[3]{}; // absolute camera position = the origin of this frame's coordinates
    double yaw = 0.0;   // turn of the cascade fit about the sun axis
    double tilt = 0.0;  // turn about another axis: a different sun direction
};

void FrameMatrix(const Frame& f, double out[16])
{
    double base[16], rot[16], tilt[16], t[16];
    for (int c = 0; c < 4; ++c)
    {
        base[c] = 4.0 * kRx[c] - 3.0 * kRx[12 + c];
        base[4 + c] = 3.0 * kRx[12 + c] - 4.0 * kRx[4 + c];
        base[8 + c] = kRx[8 + c];
        base[12 + c] = kRx[12 + c];
    }
    RotationAbout(kSun, f.yaw, rot);
    const double x[3] = { 1.0, 0.0, 0.0 };
    RotationAbout(x, f.tilt, tilt);
    math::Mul(base, rot, t);
    math::Mul(t, tilt, out);
}

// Records (cache = true: through the module's hooks) or draws (reference) one shadow pass.
// Returns the number of far-cascade caster draws the module dropped.
int ShadowPass(Sim& s, ID3D11DeviceContext* ctx, ID3D11DepthStencilView* dsv, const Frame& f, bool cache)
{
    int skipped = 0;
    double farClip[16];
    FrameMatrix(f, farClip);
    ctx->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
    if (cache)
        suncache::OnTargetsChanging(ctx);
    ctx->OMSetRenderTargets(0, nullptr, dsv);
    ctx->IASetInputLayout(s.layout.Get());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(s.vs.Get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, s.cb.GetAddressOf());
    ctx->PSSetShader(nullptr, nullptr, 0);
    ctx->OMSetDepthStencilState(s.dss.Get(), 0);
    ctx->RSSetState(s.rs.Get());
    for (int cascade = 0; cascade < 4; ++cascade)
    {
        const float qx = (cascade & 1) ? static_cast<float>(kQuad) : 0.0f, qy = (cascade & 2) ? static_cast<float>(kQuad) : 0.0f;
        const D3D11_VIEWPORT vp{ qx, qy, static_cast<float>(kQuad), static_cast<float>(kQuad), 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vp);
        if (cache)
            g_bound[ctx] = { true, { qx / kScale, qy / kScale, static_cast<float>(kQuad) / kScale, static_cast<float>(kQuad) / kScale, 0.0f, 1.0f } };
        double clip[16];
        CascadeMatrix(cascade, farClip, clip);
        for (const Object& o : s.objects)
        {
            std::vector<float> k(kCbFloats, 0.0f);
            for (int i = 0; i < 16; ++i)
                k[i] = static_cast<float>(clip[i]);
            for (int r = 0; r < 3; ++r)
            {
                k[112 + r * 4 + r] = 1.0f;
                k[112 + r * 4 + 3] = static_cast<float>(o.pos[r] - f.origin[r]);
            }
            D3D11_MAPPED_SUBRESOURCE m{};
            if (FAILED(ctx->Map(s.cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
                continue;
            std::memcpy(m.pData, k.data(), k.size() * sizeof(float));
            ctx->Unmap(s.cb.Get(), 0);
            if (cache)
                g_constants[s.cb.Get()] = k; // core.cpp's UnmapHook snapshot
            const UINT stride = 12, offset = 0;
            ctx->IASetVertexBuffers(0, 1, o.vb.GetAddressOf(), &stride, &offset);
            ctx->IASetIndexBuffer(o.ib.Get(), DXGI_FORMAT_R16_UINT, 0);
            s.currentSkinned = o.skinned;
            if (cache && suncache::OnDraw(ctx, &Skinned)) // core.cpp DrawCommon / pshadow::OnDraw
            {
                skipped += cascade == 3;
                continue;
            }
            ctx->DrawIndexed(o.indices, 0, 0);
        }
    }
    if (cache)
        suncache::OnTargetsChanging(ctx); // shadow_scale.cpp OMSetRenderTargetsHook, before the original
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    if (cache)
        g_bound[ctx].shadow = false;
    return skipped;
}

std::vector<uint32_t> ReadFar(Sim& s, ID3D11Texture2D* atlas)
{
    s.imm->CopyResource(s.staging.Get(), atlas);
    std::vector<uint32_t> out(static_cast<size_t>(kQuad) * kQuad, 0xFFFFFF);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(s.imm->Map(s.staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
    {
        for (UINT y = 0; y < kQuad; ++y)
        {
            const auto* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(m.pData) + (y + kQuad) * m.RowPitch);
            for (UINT x = 0; x < kQuad; ++x)
                out[static_cast<size_t>(y) * kQuad + x] = row[x + kQuad] & 0xFFFFFFu;
        }
        s.imm->Unmap(s.staging.Get(), 0);
    }
    return out;
}

// The three near quadrants must never differ from the reference (the cache only owns the far one here).
size_t NearDifferences(Sim& s, UINT quadrants)
{
    std::vector<uint32_t> a(static_cast<size_t>(kAtlas) * kAtlas), b(a.size());
    for (int pass = 0; pass < 2; ++pass)
    {
        s.imm->CopyResource(s.staging.Get(), pass ? s.refAtlas.Get() : s.atlas.Get());
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(s.imm->Map(s.staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
            return ~size_t{};
        for (UINT y = 0; y < kAtlas; ++y)
            std::memcpy((pass ? b : a).data() + static_cast<size_t>(y) * kAtlas, static_cast<const uint8_t*>(m.pData) + y * m.RowPitch,
                kAtlas * sizeof(uint32_t));
        s.imm->Unmap(s.staging.Get(), 0);
    }
    size_t n = 0;
    for (UINT y = 0; y < kAtlas; ++y)
        for (UINT x = 0; x < kAtlas; ++x)
            if ((x >= kQuad ? 1u : 0u) + (y >= kQuad ? 2u : 0u) < quadrants && ((a[static_cast<size_t>(y) * kAtlas + x] ^ b[static_cast<size_t>(y) * kAtlas + x]) & 0xFFFFFF))
                ++n;
    return n;
}

struct Diff
{
    size_t covered = 0, coverage = 0, exactDiff = 0, smooth = 0, smoothOk = 0;
    uint32_t worst = 0;
};

Diff Compare(const std::vector<uint32_t>& ref, const std::vector<uint32_t>& got, UINT inset)
{
    Diff d;
    const auto at = [&](const std::vector<uint32_t>& v, UINT x, UINT y) { return v[static_cast<size_t>(y) * kQuad + x]; };
    for (UINT y = inset; y < kQuad - inset; ++y)
        for (UINT x = inset; x < kQuad - inset; ++x)
        {
            const uint32_t r = at(ref, x, y), t = at(got, x, y);
            const bool hr = r != 0xFFFFFF, ht = t != 0xFFFFFF;
            d.covered += hr || ht;
            if (hr != ht)
            {
                ++d.coverage;
                continue;
            }
            if (!hr)
                continue;
            const uint32_t e = r > t ? r - t : t - r;
            d.exactDiff += e > 2;
            d.worst = std::max(d.worst, e);
            if (x < 2 || y < 2 || x + 2 >= kQuad || y + 2 >= kQuad)
                continue;
            uint32_t lo = r, hi = r;
            bool full = true;
            for (int j = -2; j <= 2 && full; ++j)
                for (int i = -2; i <= 2; ++i)
                {
                    const uint32_t n = at(ref, x + i, y + j);
                    if (n == 0xFFFFFF) { full = false; break; }
                    lo = std::min(lo, n);
                    hi = std::max(hi, n);
                }
            if (!full || hi - lo > 150000)
                continue;
            ++d.smooth;
            d.smoothOk += e <= 4 + (hi - lo) / 8; // half a texel of the local slope + 4 depth steps
        }
    return d;
}

void WriteIni(const std::filesystem::path& dir, const char* text)
{
    std::ofstream(dir / "dsr_shadow.ini") << text;
}
}

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::printf("usage: suncache_sim <scratch dir> [warp]\n");
        return 2;
    }
    const std::filesystem::path scratch = argv[1];
    const bool warp = argc > 2 && std::strcmp(argv[2], "warp") == 0;
    std::filesystem::create_directories(scratch);
    WriteIni(scratch, "[Shadow]\nFarCascadeCache=1\nFarCascadeMask=8\nFarCascadeInterval=4\nFarCascadeSlack=16\nFarCascadeStats=1\n");

    Sim s;
    g_sim = &s;
    if (!Init(s, warp))
    {
        std::printf("device setup failed\n");
        return 1;
    }
    std::printf("module simulation (%s)\n", warp ? "WARP" : "hardware");
    Frame f;
    f.origin[0] = 100.0;
    f.origin[1] = 20.0;
    f.origin[2] = -300.0;
    double base[16];
    FrameMatrix(f, base);
    BuildScene(s, base, f.origin);
    const size_t mover = s.objects.size() - 3, skinned = s.objects.size() - 5;
    std::printf("  %zu casters per cascade\n", s.objects.size());

    suncache::Configure(scratch, [](const std::string& t) { g_log.push_back(t); }, &Snapshot);

    struct Phase
    {
        const char* name;
        int frames;
        bool exact;     // every frame must equal the reference to 2 depth steps (nothing moves relative to the cache)
        int minReused, maxReused;
        double smoothMin = 99.9, coverageMax = 1.0; // per frame, for the phases that are not exact
        int compareEvery = 1;
    };
    const Phase phases[] = {
        { "camera still", 21, true, 12, 16 },
        { "walking 0.08 m per frame", 40, false, 24, 30 },
        { "turning 3 degrees per frame", 20, true, 0, 0 },
        // The two moving casters lag by up to 3 frames in the cached cascade: that is the documented cost.
        { "still again, one moving and one skinned caster", 20, false, 12, 15, 97.0, 3.0 },
        { "sun direction changes (new area)", 1, true, 0, 0 },
        { "still under the new sun", 16, true, 9, 12 },
        { "FarCascadeCache=0 written to the ini", 40, true, 0, 30 },
        // Long enough for the module's 600-present report; compared every 8th frame.
        { "cache on again, walking 0.02 m per frame", 448, false, 250, 336, 99.9, 1.0, 8 },
    };
    int frame = 0;
    for (size_t p = 0; p < std::size(phases); ++p)
    {
        const Phase& ph = phases[p];
        int reused = 0, exactBad = 0, coverageBad = 0, smoothBad = 0, reusedAfterOff = 0;
        size_t nearDiff = 0, skippedTotal = 0;
        uint32_t worst = 0;
        double worstCoverage = 0.0, worstSmooth = 100.0;
        if (p == 6)
            WriteIni(scratch, "[Shadow]\nFarCascadeCache=0\n");
        if (p == 7)
            WriteIni(scratch, "[Shadow]\nFarCascadeCache=1\nFarCascadeMask=12\nFarCascadeInterval=4\nFarCascadeStats=1\n");
        for (int i = 0; i < ph.frames; ++i, ++frame)
        {
            if (p == 1)
            {
                f.origin[0] += 0.06;
                f.origin[2] += 0.05;
            }
            if (p == 2)
                f.yaw += 3.0 * 3.14159265358979 / 180.0;
            if (p == 7)
                f.origin[0] += 0.02;
            if (p == 3 && i == 0)
                f.yaw = 0.0; // back to the first view, where the moving casters are in the far cascade
            if (p == 3)
            {
                s.objects[mover].pos[0] += 0.4;
                s.objects[skinned].skinned = true;
                s.objects[skinned].pos[2] += 0.3;
            }
            if (p == 4)
                f.tilt = 0.35;
            ID3D11DeviceContext* ctx = s.deferred[frame & 1].Get();
            const int skipped = ShadowPass(s, ctx, s.dsv.Get(), f, true);
            suncache::OnFinish(ctx); // core.cpp FinishCommandListHook, before the original
            ComPtr<ID3D11CommandList> list;
            ctx->FinishCommandList(FALSE, &list);
            s.imm->ExecuteCommandList(list.Get(), FALSE);
            suncache::OnPresent(s.imm.Get());
            reused += skipped > 0;
            skippedTotal += skipped;
            if (i % ph.compareEvery)
                continue;
            ShadowPass(s, s.imm.Get(), s.refDsv.Get(), f, false);

            const auto ref = ReadFar(s, s.refAtlas.Get());
            const auto got = ReadFar(s, s.atlas.Get());
            const Diff d = Compare(ref, got, ph.exact ? 0 : 20);
            nearDiff += NearDifferences(s, p == 7 ? 2 : 3); // the last phase caches cascade 2 as well
            // After the ini change the module re-reads its keys at the next multiple of 120 presents.
            if (p == 6 && frame > 120)
                reusedAfterOff += skipped > 0;
            worst = std::max(worst, d.worst);
            const double cov = 100.0 * d.coverage / std::max<size_t>(d.covered, 1);
            const double smooth = d.smooth ? 100.0 * d.smoothOk / d.smooth : 100.0;
            worstCoverage = std::max(worstCoverage, cov);
            worstSmooth = std::min(worstSmooth, smooth);
            if (d.exactDiff || d.coverage)
                ++exactBad;
            if (cov > ph.coverageMax)
                ++coverageBad;
            if (smooth < ph.smoothMin)
                ++smoothBad;
        }
        std::printf(" %s (%d frames): reused in %d, %zu far draws dropped\n", ph.name, ph.frames, reused, skippedTotal);
        Check(reused >= ph.minReused && reused <= ph.maxReused, F("reuse frames %d (expected %d..%d)", reused, ph.minReused, ph.maxReused));
        Check(nearDiff == 0, F("cascades that are not cached are identical to the reference (%zu texels differ)", nearDiff));
        if (ph.exact)
            Check(exactBad == 0, F("far cascade equals the every-frame reference in every frame (%d frames differ, largest %u steps)", exactBad, worst));
        else
        {
            Check(smoothBad == 0, F("surfaces within half a texel of slope in every frame (worst frame %.3f %%)", worstSmooth));
            Check(coverageBad == 0, F("coverage differs only at edges / the lagging casters (worst frame %.2f %% of covered texels)", worstCoverage));
        }
        if (p == 6)
            Check(reusedAfterOff == 0, "no draw dropped once the key is read as 0");
    }
    std::printf(" module log\n");
    for (const std::string& line : g_log)
        std::printf("  %s\n", line.c_str());
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
