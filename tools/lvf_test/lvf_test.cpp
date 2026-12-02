// Offline WARP test of LVF-AO v1 (docs/lvf-ao-port.md, section Verification 3): lvf_test [hw]   (exit 0 = pass)
//
// The shaders are the shipped blobs (shaders/rc/generated/g_lvf*.h, g_ao*.h) and the camera / constant buffer maths is
// include/lvf_ao.h, the code ao.cpp uses. The pass sequence (depth pyramid, near, far, resolve, blur) is a copy of
// ao.cpp RunLvf, driven on the immediate context of a WARP device (ao.cpp itself needs the game's hooks).
// Synthetic scene: floor + wall + box. A CPU ray caster makes the depth buffer and the RC-style occupancy clipmap
// (4 levels x 128^3, toroidal 4x4x2 brick words, snapped origins) of the same geometry; the camera is given the way
// core.cpp gives it (the transposed clipToWorld bytes of the TAA constants, plus the eye).
//
//  A  world position: CSLvfDebugPos (the shader's LvfWorldRel) vs the CPU ray caster, max error (m)
//  B  normals: the near pass's world normal (aux1) vs the analytic one on floor / wall pixels
//  C  far field: floor next to the wall < open floor (floor-only occupancy), floor next to the box < without the box
//  D  sky pixels = 1; no voxels (grid invalid in LvfCamera) -> V_far = 1 everywhere
//  E  camera: reprojection of a world point into the previous camera through the cbuffer's prevW2C vs the analytic
//     pixel; camera cut (eye jump > 2 m) clears the history flag; invalid capture -> everything off
//  F  temporal: accumulation lowers the frame-to-frame noise; a moved camera keeps the far field consistent
//  G  Option A t8 ownership contract: CSLvfResolve writes LvfFarFull (u0) only and never touches AoRawOut, so t8.R
//     stays pure V_near (matching GTAO <= 1/255) with and without farOn and split, while LvfFarFull carries V_far
//  I  RC GI link: I1 filtered RC feed (LvfFarFull vs LvfHist[cur]), I2 exact lerp(t0, 2*t0, wUpper) far start,
//     I3 corner halo regression (vn <= 0.02 still traces V_far along B, no 1.0 spike)
//  H  GPU ms per pass (WARP: only a sanity figure, the real GPU numbers come from the in-game [ao] timing report)
#include <d3d11.h>
#include <d3dcompiler.h>
#include <windows.h>
#include <wrl/client.h>
#include <DirectXPackedVector.h>

#include "lvf_ao.h"

#include "rc/generated/g_aoBlur.h"
#include "rc/generated/g_aoBlurSplit.h"
#include "rc/generated/g_aoDepth.h"
#include "rc/generated/g_aoMain.h"
namespace lvf_blob
{
#include "rc/generated/g_lvfFar.h"
#include "rc/generated/g_lvfNear.h"
#include "rc/generated/g_lvfResolve.h"
} // namespace lvf_blob

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#pragma comment(lib, "d3dcompiler.lib")

using Microsoft::WRL::ComPtr;

namespace
{
int g_fail = 0;
void Check(bool ok, const char* what, const std::string& detail = std::string())
{
    std::printf("%s %s%s%s\n", ok ? "PASS" : "FAIL", what, detail.empty() ? "" : "  ", detail.c_str());
    if (!ok)
        ++g_fail;
}
std::string Fmt(const char* f, double a = 0, double b = 0, double c = 0, double d = 0, double e = 0, double g = 0)
{
    char buf[256];
    std::snprintf(buf, sizeof(buf), f, a, b, c, d, e, g);
    return buf;
}

constexpr int kW = 320, kH = 180;
constexpr double kPi = 3.14159265358979323846;
constexpr uint32_t kMips = 5;

struct V3
{
    double x = 0, y = 0, z = 0;
};
V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
V3 operator*(V3 a, double s) { return { a.x * s, a.y * s, a.z * s }; }
double Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 Cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
V3 Norm(V3 a) { return a * (1.0 / std::sqrt(Dot(a, a))); }

// ---- scene (absolute world, metres) ----
struct Scene
{
    bool wall = false, box = false;
};
constexpr double kWallZ = -534.0, kWallX0 = 1190.0, kWallX1 = 1215.0, kWallH = 3.0;
constexpr double kBoxLo[3] = { 1201.5, 0.0, -538.0 }, kBoxHi[3] = { 1202.5, 1.0, -537.0 };

enum Kind { kSky, kFloor, kWall, kBox };
struct Hit
{
    Kind kind = kSky;
    double t = 0;
    V3 n;
};

Hit Cast(const Scene& sc, V3 eye, V3 dir) // dir: eye-relative direction, t = view z of the hit for the camera's rays
{
    Hit best;
    best.t = 1e30;
    if (dir.y < 0.0)
    {
        const double t = -eye.y / dir.y;
        if (t > 0.0 && t < best.t)
            best = { kFloor, t, { 0, 1, 0 } };
    }
    if (sc.wall && dir.z > 0.0)
    {
        const double t = (kWallZ - eye.z) / dir.z;
        const V3 p = eye + dir * t;
        if (t > 0.0 && t < best.t && p.x >= kWallX0 && p.x <= kWallX1 && p.y >= 0.0 && p.y <= kWallH)
            best = { kWall, t, { 0, 0, -1 } };
    }
    if (sc.box)
    {
        double t0 = 0.0, t1 = 1e30;
        int axisIn = -1;
        const double o[3] = { eye.x, eye.y, eye.z }, d[3] = { dir.x, dir.y, dir.z };
        bool ok = true;
        for (int a = 0; a < 3 && ok; ++a)
        {
            if (std::fabs(d[a]) < 1e-12)
            {
                ok = o[a] >= kBoxLo[a] && o[a] <= kBoxHi[a];
                continue;
            }
            double ta = (kBoxLo[a] - o[a]) / d[a], tb = (kBoxHi[a] - o[a]) / d[a];
            if (ta > tb)
                std::swap(ta, tb);
            if (ta > t0)
            {
                t0 = ta;
                axisIn = a;
            }
            t1 = std::min(t1, tb);
            ok = t0 <= t1;
        }
        if (ok && axisIn >= 0 && t0 > 0.0 && t0 < best.t)
        {
            V3 n;
            const double dv[3] = { d[0], d[1], d[2] };
            double* comp[3] = { &n.x, &n.y, &n.z };
            *comp[axisIn] = dv[axisIn] > 0.0 ? -1.0 : 1.0;
            best = { kBox, t0, n };
        }
    }
    return best;
}

bool Overlap(double lo, double hi, double a, double b) { return lo <= b && hi >= a; }

// Occupancy of the cell [c * s, (c + 1) * s] in each axis (closed), per scene.
bool CellOccupied(const Scene& sc, const int32_t c[3], double s)
{
    const double lo[3] = { c[0] * s, c[1] * s, c[2] * s }, hi[3] = { (c[0] + 1) * s, (c[1] + 1) * s, (c[2] + 1) * s };
    if (Overlap(lo[1], hi[1], -0.01, 0.01))
        return true; // floor slab
    if (sc.wall && Overlap(lo[2], hi[2], kWallZ - 0.01, kWallZ + 0.01) && Overlap(lo[0], hi[0], kWallX0, kWallX1) &&
        Overlap(lo[1], hi[1], 0.0, kWallH))
        return true;
    if (sc.box && Overlap(lo[0], hi[0], kBoxLo[0], kBoxHi[0]) && Overlap(lo[1], hi[1], kBoxLo[1], kBoxHi[1]) &&
        Overlap(lo[2], hi[2], kBoxLo[2], kBoxHi[2]))
        return true;
    return false;
}

lvf::Clipmap FillOccupancy(const Scene& sc, V3 eye, std::vector<uint32_t>& words)
{
    lvf::Clipmap g;
    g.valid = true;
    g.levels = 4;
    g.voxelSize = 0.25f;
    words.assign(4u * 65536u, 0u);
    const double e[3] = { eye.x, eye.y, eye.z };
    for (uint32_t l = 0; l < 4; ++l)
    {
        const double size = 0.25 * double(1u << l);
        for (int i = 0; i < 3; ++i)
            g.origin[l][i] = int32_t(std::floor(std::floor(e[i] / size) / 8.0) * 8.0) - 64; // rc_voxel.cpp BeginFrame
        for (int z = 0; z < 128; ++z)
            for (int y = 0; y < 128; ++y)
                for (int x = 0; x < 128; ++x)
                {
                    const int32_t c[3] = { g.origin[l][0] + x, g.origin[l][1] + y, g.origin[l][2] + z };
                    if (!CellOccupied(sc, c, size))
                        continue;
                    const uint32_t tx = uint32_t(c[0]) & 127u, ty = uint32_t(c[1]) & 127u, tz = uint32_t(c[2]) & 127u;
                    const uint32_t word = l * 65536u + ((tz >> 1) * 32u + (ty >> 2)) * 32u + (tx >> 2);
                    const uint32_t bit = ((tz & 1u) * 4u + (ty & 3u)) * 4u + (tx & 3u);
                    words[word] |= 1u << bit;
                }
    }
    return g;
}

// ---- camera ----
struct Cam
{
    V3 eye;
    double yaw = 0, pitch = 0, m00 = 0, m11 = 0, m22 = 0, m32 = 0;
    V3 ex, ey, ez;
};
Cam MakeCam(V3 eye, double yawDeg, double pitchDeg)
{
    Cam c;
    c.eye = eye;
    const double yaw = yawDeg * kPi / 180.0, pit = pitchDeg * kPi / 180.0;
    const double fovy = 60.0 * kPi / 180.0, aspect = double(kW) / double(kH), nearZ = 0.1, farZ = 1000.0;
    c.m11 = 1.0 / std::tan(fovy * 0.5);
    c.m00 = c.m11 / aspect;
    c.m22 = farZ / (farZ - nearZ);
    c.m32 = -nearZ * c.m22;
    c.ez = { std::cos(pit) * std::sin(yaw), -std::sin(pit), std::cos(pit) * std::cos(yaw) };
    c.ex = Norm(Cross({ 0, 1, 0 }, c.ez));
    c.ey = Cross(c.ez, c.ex);
    return c;
}
V3 PixelDir(const Cam& c, double px, double py) // eye-relative, view z = 1
{
    const double nx = px / kW * 2.0 - 1.0, ny = 1.0 - py / kH * 2.0;
    return c.ex * (nx / c.m00) + c.ey * (ny / c.m11) + c.ez;
}
// The TAA constants as core.cpp stores them: the transposed clipToWorld (row-vector convention = inverse of the
// eye-relative world -> clip matrix) at byte 928, the eye at 1248.
void StoredClipToWorld(const Cam& c, float stored[16])
{
    double m[16] = {};
    const V3 ax[3] = { c.ex, c.ey, c.ez };
    const double sc[3] = { c.m00, c.m11, c.m22 };
    for (int i = 0; i < 3; ++i)
    {
        const double comp[3] = { i == 0 ? ax[0].x : i == 1 ? ax[0].y : ax[0].z, i == 0 ? ax[1].x : i == 1 ? ax[1].y : ax[1].z,
            i == 0 ? ax[2].x : i == 1 ? ax[2].y : ax[2].z };
        m[i * 4 + 0] = comp[0] * sc[0];
        m[i * 4 + 1] = comp[1] * sc[1];
        m[i * 4 + 2] = comp[2] * sc[2];
        m[i * 4 + 3] = comp[2];
    }
    m[3 * 4 + 2] = c.m32;
    double inv[16];
    lvf::detail::Invert4(m, inv);
    for (int r = 0; r < 4; ++r)
        for (int cc = 0; cc < 4; ++cc)
            stored[cc * 4 + r] = float(inv[r * 4 + cc]);
}
lvf::CameraState State(const Cam& c)
{
    float stored[16];
    StoredClipToWorld(c, stored);
    const float eye[3] = { float(c.eye.x), float(c.eye.y), float(c.eye.z) };
    return lvf::MakeCameraState(stored, eye);
}

// ---- GPU ----
struct AoParamsCb
{
    float screen[4], proj[4], radius[4], shape[4];
    uint32_t info[4];
    float pad[4];
};
static_assert(sizeof(AoParamsCb) == 96);

#define HR(x) do { const HRESULT hr_ = (x); if (FAILED(hr_)) { std::printf("FATAL %s -> 0x%08x (line %d)\n", #x, unsigned(hr_), __LINE__); std::exit(2); } } while (0)

struct Gpu
{
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11ComputeShader> depthCs, mainCs, blurCs, blurSplitCs, nearCs, farCs, resolveCs, debugCs;
    ComPtr<ID3D11Buffer> cbAo, cbCam, cbParams, occ;
    ComPtr<ID3D11ShaderResourceView> occSrv;
    ComPtr<ID3D11Texture2D> depth, mips, raw, nearT, aux0, aux1, hist[2], out, debug, farFull;
    ComPtr<ID3D11ShaderResourceView> depthSrv, mipsSrv, rawSrv, nearSrv, aux0Srv, aux1Srv, histSrv[2];
    ComPtr<ID3D11UnorderedAccessView> mipUav[kMips], rawUav, nearUav, aux0Uav, aux1Uav, histUav[2], outUav, debugUav, farFullUav;
    uint32_t runs = 0;
    bool histValid = false;
    double ms[6] = {}; // depth, near, far, resolve, blur (GPU, WARP)
};

void MakeTex(Gpu& g, int w, int h, DXGI_FORMAT fmt, UINT mipLevels, ComPtr<ID3D11Texture2D>& t, ComPtr<ID3D11ShaderResourceView>* srv,
    ComPtr<ID3D11UnorderedAccessView>* uav)
{
    D3D11_TEXTURE2D_DESC d{};
    d.Width = UINT(w);
    d.Height = UINT(h);
    d.MipLevels = mipLevels;
    d.ArraySize = 1;
    d.Format = fmt;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    HR(g.dev->CreateTexture2D(&d, nullptr, &t));
    if (srv)
        HR(g.dev->CreateShaderResourceView(t.Get(), nullptr, srv->GetAddressOf()));
    if (uav)
        HR(g.dev->CreateUnorderedAccessView(t.Get(), nullptr, uav->GetAddressOf()));
}

ComPtr<ID3D11ComputeShader> Cs(Gpu& g, const void* blob, size_t n)
{
    ComPtr<ID3D11ComputeShader> s;
    HR(g.dev->CreateComputeShader(blob, n, nullptr, &s));
    return s;
}

bool InitGpu(Gpu& g, bool hw)
{
    D3D_FEATURE_LEVEL fl;
    const D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    HRESULT hr = D3D11CreateDevice(nullptr, hw ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP, nullptr, 0, want, 2,
        D3D11_SDK_VERSION, &g.dev, &fl, &g.ctx);
    if (FAILED(hr)) // no 11.1 runtime
        hr = D3D11CreateDevice(nullptr, hw ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP, nullptr, 0, want + 1, 1,
            D3D11_SDK_VERSION, &g.dev, &fl, &g.ctx);
    if (FAILED(hr))
        return false;
    g.depthCs = Cs(g, g_aoDepth, sizeof(g_aoDepth));
    g.mainCs = Cs(g, g_aoMain, sizeof(g_aoMain));
    g.blurCs = Cs(g, g_aoBlur, sizeof(g_aoBlur));
    g.blurSplitCs = Cs(g, g_aoBlurSplit, sizeof(g_aoBlurSplit));
    g.nearCs = Cs(g, lvf_blob::g_lvfNear, sizeof(lvf_blob::g_lvfNear));
    g.farCs = Cs(g, lvf_blob::g_lvfFar, sizeof(lvf_blob::g_lvfFar));
    g.resolveCs = Cs(g, lvf_blob::g_lvfResolve, sizeof(lvf_blob::g_lvfResolve));
    {
        // The debug entry is not in compile.py: compile it here from the shipped source.
        const D3D_SHADER_MACRO defs[] = { { "LVF_PASS_DEBUGPOS", "1" }, { nullptr, nullptr } };
        ComPtr<ID3DBlob> code, err;
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        // <repo>/bin/test[/Release]/lvf_test.exe -> <repo>/shaders/rc/lvf_ao.hlsl: walk up to the repo root.
        std::filesystem::path path;
        for (std::filesystem::path dir = std::filesystem::path(exe).parent_path(); !dir.empty() && dir != dir.parent_path();
             dir = dir.parent_path())
            if (std::filesystem::exists(dir / "shaders" / "rc" / "lvf_ao.hlsl"))
            {
                path = dir / "shaders" / "rc" / "lvf_ao.hlsl";
                break;
            }
        hr = D3DCompileFromFile(path.c_str(), defs, nullptr, "CSLvfDebugPos", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
        if (FAILED(hr))
        {
            std::printf("FATAL compile CSLvfDebugPos: %s\n", err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
            std::exit(2);
        }
        HR(g.dev->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g.debugCs));
    }
    auto cb = [&](UINT bytes, ComPtr<ID3D11Buffer>& b) {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = bytes;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        HR(g.dev->CreateBuffer(&bd, nullptr, &b));
    };
    cb(sizeof(AoParamsCb), g.cbAo);
    cb(sizeof(lvf::CameraCb), g.cbCam);
    cb(sizeof(lvf::ParamsCb), g.cbParams);
    {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = 4u * 65536u * 4u;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        HR(g.dev->CreateBuffer(&bd, nullptr, &g.occ));
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = DXGI_FORMAT_R32_TYPELESS;
        sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
        sd.BufferEx.NumElements = 4u * 65536u;
        sd.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
        HR(g.dev->CreateShaderResourceView(g.occ.Get(), &sd, &g.occSrv));
    }
    MakeTex(g, kW, kH, DXGI_FORMAT_R32_FLOAT, 1, g.depth, &g.depthSrv, nullptr);
    {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = kW;
        d.Height = kH;
        d.MipLevels = kMips;
        d.ArraySize = 1;
        d.Format = DXGI_FORMAT_R32_FLOAT;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        HR(g.dev->CreateTexture2D(&d, nullptr, &g.mips));
        HR(g.dev->CreateShaderResourceView(g.mips.Get(), nullptr, &g.mipsSrv));
        for (UINT m = 0; m < kMips; ++m)
        {
            D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
            ud.Format = DXGI_FORMAT_R32_FLOAT;
            ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
            ud.Texture2D.MipSlice = m;
            HR(g.dev->CreateUnorderedAccessView(g.mips.Get(), &ud, &g.mipUav[m]));
        }
    }
    MakeTex(g, kW, kH, DXGI_FORMAT_R32_UINT, 1, g.raw, &g.rawSrv, &g.rawUav);
    MakeTex(g, kW, kH, DXGI_FORMAT_R32_UINT, 1, g.nearT, &g.nearSrv, &g.nearUav);
    MakeTex(g, kW, kH, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, g.aux0, &g.aux0Srv, &g.aux0Uav);
    MakeTex(g, kW, kH, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, g.aux1, &g.aux1Srv, &g.aux1Uav);
    for (int i = 0; i < 2; ++i)
        MakeTex(g, (kW + 1) / 2, (kH + 1) / 2, DXGI_FORMAT_R16G16_FLOAT, 1, g.hist[i], &g.histSrv[i], &g.histUav[i]);
    MakeTex(g, kW, kH, DXGI_FORMAT_R16_FLOAT, 1, g.farFull, nullptr, &g.farFullUav); // CSLvfResolve u0 (ao.cpp g_lvfFarFull)
    MakeTex(g, kW, kH, DXGI_FORMAT_R8G8B8A8_UNORM, 1, g.out, nullptr, &g.outUav);
    MakeTex(g, kW, kH, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, g.debug, nullptr, &g.debugUav);
    return true;
}

// Reads a whole texture (mip 0) through a staging copy; `fn(x, y, const uint8_t* texel)`.
template <class F>
void Readback(Gpu& g, ID3D11Texture2D* tex, F fn)
{
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MipLevels = 1;
    ComPtr<ID3D11Texture2D> st;
    HR(g.dev->CreateTexture2D(&d, nullptr, &st));
    g.ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, tex, 0, nullptr);
    D3D11_MAPPED_SUBRESOURCE m{};
    HR(g.ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m));
    UINT bytes = 0;
    switch (d.Format)
    {
    case DXGI_FORMAT_R16_FLOAT: bytes = 2; break;
    case DXGI_FORMAT_R32_FLOAT: case DXGI_FORMAT_R32_UINT: case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R16G16_FLOAT: bytes = 4; break;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: bytes = 8; break;
    default: bytes = 16; break;
    }
    for (UINT y = 0; y < d.Height; ++y)
        for (UINT x = 0; x < d.Width; ++x)
            fn(int(x), int(y), static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch + size_t(x) * bytes);
    g.ctx->Unmap(st.Get(), 0);
}
float H(const uint8_t* p, int i)
{
    uint16_t h;
    std::memcpy(&h, p + i * 2, 2);
    return DirectX::PackedVector::XMConvertHalfToFloat(h);
}

void UploadDepth(Gpu& g, const Cam& cam, const Scene& sc, std::vector<Hit>* hits = nullptr)
{
    std::vector<float> d(size_t(kW) * kH);
    if (hits)
        hits->assign(size_t(kW) * kH, Hit{});
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x)
        {
            const V3 dir = PixelDir(cam, x + 0.5, y + 0.5);
            const Hit h = Cast(sc, cam.eye, dir);
            d[size_t(y) * kW + x] = h.kind == kSky ? 1.0f : float(cam.m22 + cam.m32 / h.t);
            if (hits)
                (*hits)[size_t(y) * kW + x] = h;
        }
    g.ctx->UpdateSubresource(g.depth.Get(), 0, nullptr, d.data(), kW * 4, 0);
}

struct Cfg
{
    float nearR = 1.0f, farR = 8.0f, cone = 0.08f, temporal = 0.1f;
    float power = 1.0f, strength = 1.0f;
    uint32_t rays = 4, slices = 2, steps = 6;
    bool gtao = false; // run ao.hlsl's CSAoMain instead (the t8 contract reference)
    bool split = false;
    float cellPerZ = 0.03f; // RC's wanted c0 cell per metre of depth (t0 about 0.8 m at 25 m)
    float lodOverlap = 1.0f;
    bool lvfOwnsSplit = false; // LvfSplit.y: 1 = LVF feeds RC t27 so split at nearR; 0 = RC V/V0 split at t0
    bool fold = false;         // LvfSplit.z: CSLvfResolve multiplies V_far into the raw AO (u1), as ao.cpp RunLvf now does
};

void SetCamera(Gpu& g, const Cam& cur, const Cam* prev, const lvf::Clipmap& grid, lvf::CameraCb* outCb = nullptr)
{
    lvf::CameraCb k;
    const lvf::CameraState c = State(cur);
    lvf::CameraState p;
    if (prev)
        p = State(*prev);
    lvf::BuildCameraCb(c, prev ? &p : nullptr, grid, 2.0, k);
    g.ctx->UpdateSubresource(g.cbCam.Get(), 0, nullptr, &k, 0, 0);
    if (outCb)
        *outCb = k;
}

double Gpums(Gpu& g, ID3D11Query* a, ID3D11Query* b, ID3D11Query* dj)
{
    UINT64 t0 = 0, t1 = 0;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};
    while (g.ctx->GetData(dj, &d, sizeof(d), 0) != S_OK) {}
    while (g.ctx->GetData(a, &t0, 8, 0) != S_OK) {}
    while (g.ctx->GetData(b, &t1, 8, 0) != S_OK) {}
    return d.Disjoint ? 0.0 : double(t1 - t0) / double(d.Frequency) * 1000.0;
}

void FillAoCb(Gpu& g, const Cam& cam, const Cfg& cfg, uint32_t frame)
{
    AoParamsCb c{};
    c.screen[0] = kW;
    c.screen[1] = kH;
    c.screen[2] = 1.0f / kW;
    c.screen[3] = 1.0f / kH;
    c.proj[0] = float(cam.m00);
    c.proj[1] = float(cam.m11);
    c.proj[2] = float(cam.m22);
    c.proj[3] = float(cam.m32);
    c.radius[0] = cfg.nearR;
    c.radius[1] = 0.35f * kH;
    c.radius[2] = 0.15f;
    c.radius[3] = 0.03f;
    c.shape[0] = cfg.power;
    c.shape[1] = cfg.strength;
    c.shape[2] = 0.05f;
    c.shape[3] = 200.0f;
    c.info[0] = cfg.slices;
    c.info[1] = cfg.steps;
    c.info[2] = frame;
    c.pad[0] = std::exp2(-3.3f);
    c.pad[1] = float(kMips - 1);
    c.pad[2] = cfg.split ? cfg.cellPerZ : 0.0f;
    c.pad[3] = 3.0f;
    g.ctx->UpdateSubresource(g.cbAo.Get(), 0, nullptr, &c, 0, 0);
}

void FillLvfParamsCb(Gpu& g, const Cfg& cfg, uint32_t frame, UINT hw, UINT hh)
{
    lvf::ParamsCb p{};
    p.range[0] = cfg.farR;
    p.range[1] = cfg.nearR;
    p.range[2] = cfg.cone;
    p.range[3] = 1.5f;
    p.temporal[0] = 1.5f;
    p.temporal[1] = cfg.temporal;
    p.temporal[2] = float(hw);
    p.temporal[3] = float(hh);
    p.rays[0] = cfg.rays;
    p.rays[1] = frame;
    p.rays[2] = g.histValid ? 1u : 0u;
    p.rays[3] = 96u;
    p.split[0] = cfg.lodOverlap;
    p.split[1] = cfg.lvfOwnsSplit ? 1.0f : 0.0f;
    p.split[2] = cfg.fold ? 1.0f : 0.0f;
    g.ctx->UpdateSubresource(g.cbParams.Get(), 0, nullptr, &p, 0, 0);
}

// ao.cpp RunLvf (or GTAO's RunGtao for cfg.gtao). Camera and occupancy are set by the caller. `frame` = AoInfo.z.
void Run(Gpu& g, const Cam& cam, const Cfg& cfg, uint32_t frame, bool farWanted, bool timed = false)
{
    FillAoCb(g, cam, cfg, frame);
    const UINT hw = (kW + 1) / 2, hh = (kH + 1) / 2;
    const bool farOn = !cfg.gtao && farWanted && cfg.farR > cfg.nearR;
    const UINT cur = g.runs & 1u, prev = cur ^ 1u;
    FillLvfParamsCb(g, cfg, frame, hw, hh);
    ID3D11Buffer* cbs[3] = { g.cbAo.Get(), g.cbCam.Get(), g.cbParams.Get() };
    g.ctx->CSSetConstantBuffers(0, 3, cbs);
    ID3D11ShaderResourceView* nullSrv[5] = {};
    ID3D11UnorderedAccessView* nullUav[5] = {};
    const UINT gx = (kW + 7) / 8, gy = (kH + 7) / 8;
    ComPtr<ID3D11Query> dj, q[6];
    if (timed)
    {
        D3D11_QUERY_DESC qd{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
        HR(g.dev->CreateQuery(&qd, &dj));
        qd.Query = D3D11_QUERY_TIMESTAMP;
        for (auto& x : q)
            HR(g.dev->CreateQuery(&qd, &x));
        g.ctx->Begin(dj.Get());
        g.ctx->End(q[0].Get());
    }
    g.ctx->CSSetShader(g.depthCs.Get(), nullptr, 0);
    ID3D11UnorderedAccessView* mips[kMips];
    for (UINT m = 0; m < kMips; ++m)
        mips[m] = g.mipUav[m].Get();
    g.ctx->CSSetUnorderedAccessViews(0, kMips, mips, nullptr);
    ID3D11ShaderResourceView* depth = g.depthSrv.Get();
    g.ctx->CSSetShaderResources(0, 1, &depth);
    g.ctx->Dispatch((kW + 15) / 16, (kH + 15) / 16, 1);
    if (timed)
        g.ctx->End(q[1].Get());

    g.ctx->CSSetUnorderedAccessViews(0, 5, nullUav, nullptr);
    ID3D11ShaderResourceView* mipsSrv = g.mipsSrv.Get();
    g.ctx->CSSetShaderResources(0, 1, &mipsSrv);
    if (cfg.gtao)
    {
        g.ctx->CSSetShader(g.mainCs.Get(), nullptr, 0);
        ID3D11UnorderedAccessView* u[2] = { g.rawUav.Get(), cfg.split ? g.nearUav.Get() : nullptr };
        g.ctx->CSSetUnorderedAccessViews(0, 2, u, nullptr);
    }
    else
    {
        g.ctx->CSSetShader(g.nearCs.Get(), nullptr, 0);
        ID3D11UnorderedAccessView* u[4] = { g.rawUav.Get(), cfg.split ? g.nearUav.Get() : nullptr, g.aux0Uav.Get(),
            g.aux1Uav.Get() };
        g.ctx->CSSetUnorderedAccessViews(0, 4, u, nullptr);
    }
    g.ctx->Dispatch(gx, gy, 1);
    if (timed)
        g.ctx->End(q[2].Get());
    if (farOn)
    {
        g.ctx->CSSetUnorderedAccessViews(0, 5, nullUav, nullptr);
        ID3D11ShaderResourceView* s[5] = { g.mipsSrv.Get(), g.aux0Srv.Get(), g.aux1Srv.Get(), g.occSrv.Get(), g.histSrv[prev].Get() };
        g.ctx->CSSetShaderResources(0, 5, s);
        g.ctx->CSSetShader(g.farCs.Get(), nullptr, 0);
        ID3D11UnorderedAccessView* hu = g.histUav[cur].Get();
        g.ctx->CSSetUnorderedAccessViews(0, 1, &hu, nullptr);
        g.ctx->Dispatch((hw + 7) / 8, (hh + 7) / 8, 1);
        if (timed)
            g.ctx->End(q[3].Get());
        g.ctx->CSSetUnorderedAccessViews(0, 5, nullUav, nullptr);
        g.ctx->CSSetShaderResources(0, 5, nullSrv);
        // Option A CSLvfResolve: t0 = LvfFarIn (histSrv[cur]), t1 = AoDepthMips (mipsSrv); u0 = LvfFarFull (farFullUav).
        // u1 = the raw AO (AoRawIO), read and written only with cfg.fold (as ao.cpp RunLvf binds it).
        ID3D11ShaderResourceView* rs[2] = { g.histSrv[cur].Get(), g.mipsSrv.Get() };
        g.ctx->CSSetShaderResources(0, 2, rs);
        g.ctx->CSSetShader(g.resolveCs.Get(), nullptr, 0);
        ID3D11UnorderedAccessView* ru[2] = { g.farFullUav.Get(), g.rawUav.Get() };
        g.ctx->CSSetUnorderedAccessViews(0, 2, ru, nullptr);
        g.ctx->Dispatch(gx, gy, 1);
        if (timed)
            g.ctx->End(q[4].Get());
        ++g.runs;
        g.histValid = true;
    }
    else
    {
        g.histValid = false;
        if (timed)
        {
            g.ctx->End(q[3].Get());
            g.ctx->End(q[4].Get());
        }
    }
    g.ctx->CSSetUnorderedAccessViews(0, 5, nullUav, nullptr);
    g.ctx->CSSetShaderResources(0, 5, nullSrv);
    ID3D11ShaderResourceView* bs[2] = { g.rawSrv.Get(), cfg.split ? g.nearSrv.Get() : nullptr };
    g.ctx->CSSetShaderResources(0, 2, bs);
    g.ctx->CSSetShader(cfg.split ? g.blurSplitCs.Get() : g.blurCs.Get(), nullptr, 0);
    ID3D11UnorderedAccessView* ou = g.outUav.Get();
    g.ctx->CSSetUnorderedAccessViews(0, 1, &ou, nullptr);
    g.ctx->Dispatch(gx, gy, 1);
    g.ctx->CSSetUnorderedAccessViews(0, 5, nullUav, nullptr);
    g.ctx->CSSetShaderResources(0, 5, nullSrv);
    if (timed)
    {
        g.ctx->End(q[5].Get());
        g.ctx->End(dj.Get());
        g.ctx->Flush();
        g.ms[0] = Gpums(g, q[0].Get(), q[1].Get(), dj.Get());
        g.ms[1] = Gpums(g, q[1].Get(), q[2].Get(), dj.Get());
        g.ms[2] = farOn ? Gpums(g, q[2].Get(), q[3].Get(), dj.Get()) : 0.0;
        g.ms[3] = farOn ? Gpums(g, q[3].Get(), q[4].Get(), dj.Get()) : 0.0;
        g.ms[4] = Gpums(g, farOn ? q[4].Get() : q[2].Get(), q[5].Get(), dj.Get());
    }
}

void UploadOcc(Gpu& g, const std::vector<uint32_t>& words)
{
    g.ctx->UpdateSubresource(g.occ.Get(), 0, nullptr, words.data(), UINT(words.size() * 4), 0);
}

struct Img
{
    std::vector<float> r, g, b, a;
    void Init() { r.assign(size_t(kW) * kH, 0); g = r; b = r; a = r; }
};
Img ReadOut(Gpu& g)
{
    Img im;
    im.Init();
    Readback(g, g.out.Get(), [&](int x, int y, const uint8_t* p) {
        const size_t i = size_t(y) * kW + x;
        im.r[i] = p[0] / 255.0f;
        im.g[i] = p[1] / 255.0f;
        im.b[i] = p[2] / 255.0f;
        im.a[i] = p[3] / 255.0f;
    });
    return im;
}
// Half-res far field (V_far, view z) of the last run.
std::vector<float> ReadHist(Gpu& g, std::vector<float>* z = nullptr)
{
    const int hw = (kW + 1) / 2, hh = (kH + 1) / 2;
    std::vector<float> v(size_t(hw) * hh);
    if (z)
        z->assign(v.size(), 0.0f);
    Readback(g, g.hist[(g.runs - 1) & 1u].Get(), [&](int x, int y, const uint8_t* p) {
        v[size_t(y) * hw + x] = H(p, 0);
        if (z)
            (*z)[size_t(y) * hw + x] = H(p, 1);
    });
    return v;
}

// Full-res upsampled V_far of the last far-field run (CSLvfResolve u0).
std::vector<float> ReadFarFull(Gpu& g)
{
    std::vector<float> v(size_t(kW) * kH);
    Readback(g, g.farFull.Get(), [&](int x, int y, const uint8_t* p) { v[size_t(y) * kW + x] = H(p, 0); });
    return v;
}

} // namespace

int main(int argc, char** argv)
{
    const bool hw = argc > 1 && std::strcmp(argv[1], "hw") == 0;
    Gpu g;
    if (!InitGpu(g, hw))
    {
        std::printf("SKIP no %s device\n", hw ? "hardware" : "WARP");
        return 0;
    }
    std::printf("device: %s, %dx%d\n", hw ? "hardware" : "WARP", kW, kH);

    const V3 eyeAbs{ 1203.5, 1.7, -540.25 };
    const Cam cam = MakeCam(eyeAbs, 25.0, 8.0);
    Scene sOpen;                       // floor only
    Scene sWall;  sWall.wall = true;   // floor + wall
    Scene sBox;   sBox.wall = true; sBox.box = true;
    std::vector<uint32_t> occOpen, occWall, occBox;
    const lvf::Clipmap gOpen = FillOccupancy(sOpen, eyeAbs, occOpen);
    const lvf::Clipmap gWall = FillOccupancy(sWall, eyeAbs, occWall);
    const lvf::Clipmap gBox = FillOccupancy(sBox, eyeAbs, occBox);

    // ---------------- A: world position ----------------
    std::vector<Hit> hits;
    UploadDepth(g, cam, sBox, &hits);
    UploadOcc(g, occBox);
    SetCamera(g, cam, nullptr, gBox);
    {
        ID3D11Buffer* cbs[3] = { g.cbAo.Get(), g.cbCam.Get(), g.cbParams.Get() };
        Cfg cfg;
        Run(g, cam, cfg, 0, false); // fills the pyramid and sets cbAo
        g.ctx->CSSetConstantBuffers(0, 3, cbs);
        ID3D11ShaderResourceView* mipsSrv = g.mipsSrv.Get();
        g.ctx->CSSetShaderResources(0, 1, &mipsSrv);
        g.ctx->CSSetShader(g.debugCs.Get(), nullptr, 0);
        ID3D11UnorderedAccessView* u = g.debugUav.Get();
        g.ctx->CSSetUnorderedAccessViews(0, 1, &u, nullptr);
        g.ctx->Dispatch((kW + 7) / 8, (kH + 7) / 8, 1);
        ID3D11UnorderedAccessView* nu = nullptr;
        g.ctx->CSSetUnorderedAccessViews(0, 1, &nu, nullptr);
        double maxErr = 0, sumErr = 0, maxFar = 0;
        int n = 0, bad = 0, nFar = 0;
        Readback(g, g.debug.Get(), [&](int x, int y, const uint8_t* p) {
            const Hit& h = hits[size_t(y) * kW + x];
            if (h.kind == kSky)
                return;
            float f[4];
            std::memcpy(f, p, 16);
            const V3 expect = PixelDir(cam, x + 0.5, y + 0.5) * h.t; // eye-relative
            const V3 got{ f[0], f[1], f[2] };
            const V3 dlt = got - expect;
            const double e = std::sqrt(Dot(dlt, dlt));
            if (h.t > 40.0)
            {
                maxFar = std::max(maxFar, e);
                ++nFar;
                return;
            }
            maxErr = std::max(maxErr, e);
            sumErr += e;
            ++n;
            bad += e > 0.01;
        });
        // Beyond 40 m the test's own float depth (d = m22 + m32 / z, near 0.1, far 1000) is the limit, not the camera.
        Check(n > 10000 && maxErr < 0.01, "A world position (view z <= 40 m): shader LvfWorldRel vs CPU ray caster",
            Fmt("(%.0f px, max err %.2f mm, mean %.3f mm, > 1 cm: %.0f)", n, maxErr * 1000, sumErr / std::max(n, 1) * 1000, bad));
        std::printf("INFO world position beyond 40 m (float depth quantisation): %d px, max err %.1f mm\n", nFar, maxFar * 1000);
        // The CPU-side camera maths on its own, through the same stored bytes: clip -> eye-relative world.
        const lvf::CameraState st = State(cam);
        double w[3];
        const double nx = 0.3, ny = -0.2, dd = 0.7; // an arbitrary clip point
        lvf::UnprojectRel(st, nx, ny, dd, w);
        const double z = cam.m32 / (dd - cam.m22);
        const V3 expect = cam.ex * (nx * z / cam.m00) + cam.ey * (ny * z / cam.m11) + cam.ez * z;
        const V3 dl = V3{ w[0], w[1], w[2] } - expect;
        Check(std::sqrt(Dot(dl, dl)) < 0.01, "A' lvf::UnprojectRel (stored clipToWorld bytes) vs the analytic camera",
            Fmt("(err %.3f mm)", std::sqrt(Dot(dl, dl)) * 1000));
    }

    // ---------------- B: normals (near pass aux1) ----------------
    Cfg cfg;
    cfg.rays = 4;
    SetCamera(g, cam, nullptr, gBox);
    g.runs = 0;
    g.histValid = false;
    Run(g, cam, cfg, 1, true);
    {
        double dotFloor = 0, dotWall = 0, dotBox = 0;
        int nf = 0, nw = 0, nb = 0;
        Readback(g, g.aux1.Get(), [&](int x, int y, const uint8_t* p) {
            const Hit& h = hits[size_t(y) * kW + x];
            if (h.kind == kSky || x < 2 || y < 2 || x >= kW - 2 || y >= kH - 2)
                return;
            const V3 n{ H(p, 0), H(p, 1), H(p, 2) };
            // Skip pixels next to a depth edge (the normal there is a mix).
            const Hit& hr = hits[size_t(y) * kW + x + 1];
            const Hit& hd = hits[size_t(y + 1) * kW + x];
            const Hit& hl = hits[size_t(y) * kW + x - 1];
            const Hit& hu = hits[size_t(y - 1) * kW + x];
            if (hr.kind != h.kind || hd.kind != h.kind || hl.kind != h.kind || hu.kind != h.kind)
                return;
            const double d = Dot(Norm(n), h.n);
            if (h.kind == kFloor) { dotFloor += d; ++nf; }
            else if (h.kind == kWall) { dotWall += d; ++nw; }
            else { dotBox += d; ++nb; }
        });
        Check(nf > 1000 && nw > 500 && dotFloor / nf > 0.99 && dotWall / nw > 0.99 && (nb == 0 || dotBox / nb > 0.95),
            "B world-space normals match the analytic ones (floor / wall / box)",
            Fmt("(mean dot floor %.4f [%.0f px], wall %.4f [%.0f px])", dotFloor / std::max(nf, 1), nf, dotWall / std::max(nw, 1), nw) +
                Fmt(" box %.4f [%.0f px]", nb ? dotBox / nb : 0.0, nb));
    }

    // ---------------- C: far field ----------------
    // Same depth for every case (floor + wall + box visible), only the occupancy differs.
    const int hw2 = (kW + 1) / 2, hh2 = (kH + 1) / 2;
    auto farField = [&](const std::vector<uint32_t>& occ, const lvf::Clipmap& grid, int frames, std::vector<float>* zOut = nullptr) {
        UploadOcc(g, occ);
        SetCamera(g, cam, nullptr, grid);
        g.runs = 0;
        g.histValid = false;
        Cfg c;
        c.rays = 4;
        c.temporal = 1.0f; // no accumulation: each frame's rays alone; averaged below
        std::vector<float> acc(size_t(hw2) * hh2, 0.0f);
        for (int f = 0; f < frames; ++f)
        {
            Run(g, cam, c, uint32_t(f + 1), true);
            const std::vector<float> v = ReadHist(g, zOut);
            for (size_t i = 0; i < v.size(); ++i)
                acc[i] += v[i] / float(frames);
        }
        return acc;
    };
    const int kFrames = 8;
    std::vector<float> zHist;
    std::vector<float> zOpen;
    const std::vector<float> vOpen = farField(occOpen, gOpen, kFrames, &zOpen);
    {
        // Open scene (floor only): V_far of the floor by view distance. Far floor is seen at grazing angles, where a
        // 32-bit depth and the 2 / 4 m clipmap levels are coarse; the near floor must be ~1.
        const float edges[5] = { 0.0f, 8.0f, 16.0f, 32.0f, 1e9f };
        for (int b = 0; b < 4; ++b)
        {
            double sum = 0;
            int n = 0;
            for (size_t i = 0; i < vOpen.size(); ++i)
                if (zOpen[i] > edges[b] && zOpen[i] <= edges[b + 1] &&
                    Cast(sBox, cam.eye, PixelDir(cam, 2.0 * double(i % size_t(hw2)) + 1.0, 2.0 * double(i / size_t(hw2)) + 1.0)).kind == kFloor)
                {
                    sum += vOpen[i];
                    ++n;
                }
            std::printf("INFO open floor V_far, view z %.0f-%.0f m: %.3f (%d texels)\n", edges[b], std::min(edges[b + 1], 999.0f),
                n ? sum / n : 0.0, n);
        }
    }
    const std::vector<float> vWall = farField(occWall, gWall, kFrames);
    const std::vector<float> vBox = farField(occBox, gBox, kFrames, &zHist);
    {
        // Half-res texel -> its 2x2 block's centre pixel on the CPU ray caster.
        double sumOpenNearWall = 0, sumWallNearWall = 0, sumOpenFar = 0, sumWallFar = 0;
        double sumWallNearBox = 0, sumBoxNearBox = 0, sumOpenNearBox = 0;
        int nNearWall = 0, nFar = 0, nNearBox = 0;
        for (int y = 0; y < hh2; ++y)
            for (int x = 0; x < hw2; ++x)
            {
                const Hit h = Cast(sBox, cam.eye, PixelDir(cam, 2.0 * x + 1.0, 2.0 * y + 1.0));
                if (h.kind != kFloor)
                    continue;
                const V3 P = cam.eye + PixelDir(cam, 2.0 * x + 1.0, 2.0 * y + 1.0) * h.t;
                const double dWall = std::fabs(P.z - kWallZ);
                const double dBox = std::max({ std::max(kBoxLo[0] - P.x, P.x - kBoxHi[0]), std::max(kBoxLo[2] - P.z, P.z - kBoxHi[2]), 0.0 });
                const size_t i = size_t(y) * hw2 + x;
                if (dWall > 1.2 && dWall < 2.5 && P.x > kWallX0 + 2 && P.x < kWallX1 - 2)
                {
                    sumOpenNearWall += vOpen[i];
                    sumWallNearWall += vWall[i];
                    ++nNearWall;
                }
                if (dWall > 12.0)
                {
                    sumOpenFar += vOpen[i];
                    sumWallFar += vWall[i];
                    ++nFar;
                }
                if (dBox > 1.1 && dBox < 2.2 && dWall > 3.0)
                {
                    sumWallNearBox += vWall[i];
                    sumBoxNearBox += vBox[i];
                    sumOpenNearBox += vOpen[i];
                    ++nNearBox;
                }
            }
        const double mOpenNW = sumOpenNearWall / std::max(nNearWall, 1), mWallNW = sumWallNearWall / std::max(nNearWall, 1);
        Check(nNearWall > 50 && mWallNW < mOpenNW - 0.15 && mOpenNW > 0.9,
            "C1 V_far: floor 1.2-2.5 m from the wall < the same floor in an open scene",
            Fmt("(wall scene %.3f vs open %.3f, %.0f texels)", mWallNW, mOpenNW, nNearWall));
        if (nFar > 0)
            Check(sumWallFar / nFar > 0.9 * sumOpenFar / nFar, "C2 V_far: floor > 12 m from the wall is not darkened",
                Fmt("(wall scene %.3f vs open %.3f, %.0f texels)", sumWallFar / nFar, sumOpenFar / nFar, nFar));
        else
            std::printf("SKIP C2 (no floor > 12 m from the wall in view)\n");
        Check(nNearBox > 20 && sumBoxNearBox / nNearBox < sumWallNearBox / nNearBox - 0.01,
            "C3 V_far: floor next to the box < the same floor without the box",
            Fmt("(with box %.3f vs without %.3f, %.0f texels)", sumBoxNearBox / std::max(nNearBox, 1), sumWallNearBox / std::max(nNearBox, 1), nNearBox));
        (void)sumOpenNearBox;
    }

    // ---------------- D: sky, no voxels ----------------
    {
        // Sky: pixels with depth 1 -> V_far texel (1, 0) and t8.R = 1.
        UploadOcc(g, occBox);
        SetCamera(g, cam, nullptr, gBox);
        g.runs = 0;
        g.histValid = false;
        Cfg c;
        Run(g, cam, c, 1, true);
        const Img im = ReadOut(g);
        std::vector<float> z;
        const std::vector<float> v = ReadHist(g, &z);
        int nSky = 0, badSky = 0, badSkyFar = 0;
        float minSky = 1;
        for (int y = 0; y < kH; ++y)
            for (int x = 0; x < kW; ++x)
                if (hits[size_t(y) * kW + x].kind == kSky)
                {
                    ++nSky;
                    const float r = im.r[size_t(y) * kW + x];
                    minSky = std::min(minSky, r);
                    badSky += std::fabs(r - 1.0f) > 1.0f / 255.0f;
                }
        for (int y = 0; y < hh2; ++y)
            for (int x = 0; x < hw2; ++x)
            {
                const size_t i = size_t(y) * hw2 + x;
                if (z[i] == 0.0f)
                    badSkyFar += v[i] != 1.0f;
            }
        Check(nSky > 500 && badSky == 0 && badSkyFar == 0, "D1 sky = 1 (t8.R and the far field)",
            Fmt("(%.0f sky px, min R %.4f, bad far texels %.0f)", nSky, minSky, badSkyFar));

        // No voxels: the clipmap invalid in LvfCamera.
        lvf::Clipmap none;
        SetCamera(g, cam, nullptr, none);
        g.runs = 0;
        g.histValid = false;
        Run(g, cam, c, 1, true);
        const std::vector<float> vn = ReadHist(g);
        float minV = 1;
        for (float f : vn)
            minV = std::min(minV, f);
        Check(minV == 1.0f, "D2 no voxels (grid flag 0) -> V_far = 1 everywhere", Fmt("(min V_far %.4f)", minV));
        // Camera never written (zeroed cbuffer, as created): the same.
        lvf::CameraCb zero{};
        g.ctx->UpdateSubresource(g.cbCam.Get(), 0, nullptr, &zero, 0, 0);
        g.runs = 0;
        g.histValid = false;
        Run(g, cam, c, 1, true);
        const std::vector<float> vz = ReadHist(g);
        minV = 1;
        for (float f : vz)
            minV = std::min(minV, f);
        Check(minV == 1.0f, "D3 camera cbuffer never written (valid = 0) -> V_far = 1", Fmt("(min V_far %.4f)", minV));
    }

    // ---------------- E: camera maths ----------------
    {
        const Cam prevCam = MakeCam({ eyeAbs.x - 0.18, eyeAbs.y + 0.02, eyeAbs.z - 0.35 }, 22.0, 7.0);
        lvf::CameraCb k;
        SetCamera(g, cam, &prevCam, gBox, &k);
        double maxPx = 0;
        int n = 0;
        for (int y = 4; y < kH; y += 9)
            for (int x = 4; x < kW; x += 9)
            {
                const Hit h = hits[size_t(y) * kW + x];
                if (h.kind == kSky)
                    continue;
                const V3 rel = PixelDir(cam, x + 0.5, y + 0.5) * h.t;
                // CPU analytic: the same world point through the previous camera.
                const V3 relPrev = rel + (cam.eye - prevCam.eye);
                const double zp = Dot(relPrev, prevCam.ez);
                const double px = (Dot(relPrev, prevCam.ex) / zp * prevCam.m00 * 0.5 + 0.5) * kW;
                const double py = (0.5 - Dot(relPrev, prevCam.ey) / zp * prevCam.m11 * 0.5) * kH;
                // The shader's way, with the cbuffer's floats: clip = (P + eyeDelta, 1) * prevW2C.
                const double P[3] = { rel.x + k.eyeDelta[0], rel.y + k.eyeDelta[1], rel.z + k.eyeDelta[2] };
                double c4[4];
                for (int j = 0; j < 4; ++j)
                    c4[j] = P[0] * k.prevW2C[0][j] + P[1] * k.prevW2C[1][j] + P[2] * k.prevW2C[2][j] + k.prevW2C[3][j];
                const double sx = (c4[0] / c4[3] * 0.5 + 0.5) * kW, sy = (0.5 - c4[1] / c4[3] * 0.5) * kH;
                maxPx = std::max(maxPx, std::max(std::fabs(sx - px), std::fabs(sy - py)));
                ++n;
            }
        Check(n > 100 && maxPx < 0.05 && k.basisY[3] == 1.0f, "E1 reprojection through the cbuffer's prevW2C vs the analytic previous pixel",
            Fmt("(%.0f points, max error %.4f px)", n, maxPx));
        // Cut: eye jump 3 m -> no history.
        const Cam farCam = MakeCam({ eyeAbs.x + 3.0, eyeAbs.y, eyeAbs.z }, 25.0, 8.0);
        lvf::CameraCb kc;
        SetCamera(g, cam, &farCam, gBox, &kc);
        Check(kc.basisY[3] == 0.0f && kc.basisX[3] == 1.0f, "E2 camera cut (eye jump 3 m > 2 m): previous camera invalid, current valid");
        // Invalid capture (NaN): everything off.
        float stored[16];
        StoredClipToWorld(cam, stored);
        stored[5] = std::nanf("");
        const float eyeF[3] = { float(eyeAbs.x), float(eyeAbs.y), float(eyeAbs.z) };
        const lvf::CameraState bad = lvf::MakeCameraState(stored, eyeF);
        lvf::CameraCb kb;
        lvf::BuildCameraCb(bad, nullptr, gBox, 2.0, kb);
        Check(!bad.valid && kb.basisX[3] == 0.0f && kb.eyeDelta[3] == 0.0f, "E3 non-finite capture -> invalid camera, far field off");
        // Eye in voxel coordinates: eye / size - origin, level 0 and 3.
        const double l0 = eyeAbs.x / 0.25 - gBox.origin[0][0], l3 = eyeAbs.z / 2.0 - gBox.origin[3][2];
        Check(std::fabs(k.eyeLocal[0][0] - l0) < 2e-3 && std::fabs(k.eyeLocal[3][2] - l3) < 2e-3 && l0 > 1 && l0 < 127,
            "E4 eye in each level's local voxel coordinates", Fmt("(L0 x %.4f vs %.4f, L3 z %.4f vs %.4f)", k.eyeLocal[0][0], l0, k.eyeLocal[3][2], l3));
    }

    // ---------------- F: temporal ----------------
    {
        UploadOcc(g, occBox);
        const int hwN = hw2 * hh2;
        auto noise = [&](float blend) {
            SetCamera(g, cam, &cam, gBox); // static camera, history valid
            g.runs = 0;
            g.histValid = false;
            Cfg c;
            c.rays = 2;
            c.temporal = blend;
            Run(g, cam, c, 1, true);
            std::vector<float> prev = ReadHist(g);
            double sum = 0;
            int frames = 0;
            for (int f = 2; f <= 24; ++f)
            {
                Run(g, cam, c, uint32_t(f), true);
                const std::vector<float> v = ReadHist(g);
                if (f > 12)
                {
                    double s = 0;
                    for (int i = 0; i < hwN; ++i)
                        s += std::fabs(v[size_t(i)] - prev[size_t(i)]);
                    sum += s / hwN;
                    ++frames;
                }
                prev = v;
            }
            return sum / frames;
        };
        const double n1 = noise(1.0f), n01 = noise(0.1f);
        Check(n01 < 0.5 * n1, "F1 temporal accumulation (blend 0.1) lowers frame-to-frame noise vs no accumulation",
            Fmt("(mean |dV| per frame %.4f -> %.4f)", n1, n01));
        // Moved camera: history reprojected; far field of the moved frame stays close to a fresh evaluation.
        const Cam c2 = MakeCam({ eyeAbs.x + 0.12, eyeAbs.y, eyeAbs.z + 0.2 }, 27.0, 8.0);
        SetCamera(g, cam, &cam, gBox);
        g.runs = 0;
        g.histValid = false;
        Cfg c;
        c.rays = 4;
        c.temporal = 0.1f;
        for (int f = 1; f <= 20; ++f)
            Run(g, cam, c, uint32_t(f), true);
        // Camera 2: new depth, history from camera 1 (valid flags on), then a few more frames.
        std::vector<Hit> hits2;
        UploadDepth(g, c2, sBox, &hits2);
        SetCamera(g, c2, &cam, gBox);
        Run(g, c2, c, 21, true);
        const std::vector<float> reproj = ReadHist(g);
        // Reference: fresh accumulation at camera 2 (no history), many frames.
        SetCamera(g, c2, nullptr, gBox);
        g.runs = 0;
        g.histValid = false;
        Cfg cr = c;
        cr.temporal = 1.0f;
        std::vector<float> ref(size_t(hwN), 0.0f);
        for (int f = 1; f <= 16; ++f)
        {
            Run(g, c2, cr, uint32_t(f), true);
            const std::vector<float> v = ReadHist(g);
            for (int i = 0; i < hwN; ++i)
                ref[size_t(i)] += v[size_t(i)] / 16.0f;
        }
        double err = 0;
        int n = 0;
        for (int y = 0; y < hh2; ++y)
            for (int x = 0; x < hw2; ++x)
                if (hits2[size_t(std::min(2 * y + 1, kH - 1)) * kW + std::min(2 * x + 1, kW - 1)].kind == kFloor)
                {
                    err += std::fabs(reproj[size_t(y) * hw2 + x] - ref[size_t(y) * hw2 + x]);
                    ++n;
                }
        Check(n > 1000 && err / n < 0.08, "F2 reprojected history on a moved camera matches a fresh multi-frame evaluation (floor)",
            Fmt("(mean |dV| %.4f over %.0f texels)", err / std::max(n, 1), n));
        UploadDepth(g, cam, sBox, nullptr);
    }

    // ---------------- G: Option A t8 ownership contract ----------------
    {
        UploadOcc(g, occBox);
        SetCamera(g, cam, nullptr, gBox);
        Cfg cg;
        cg.gtao = true;
        cg.steps = 6;
        g.runs = 0;
        g.histValid = false;
        Run(g, cam, cg, 5, false);
        const Img gt = ReadOut(g);
        Cfg cl;
        Run(g, cam, cl, 5, false); // LVF near only (farOn = false)
        const Img lv = ReadOut(g);
        double maxD = 0, maxA = 0, maxGB = 0;
        for (size_t i = 0; i < gt.r.size(); ++i)
        {
            maxD = std::max(maxD, double(std::fabs(gt.r[i] - lv.r[i])));
            maxGB = std::max({ maxGB, double(std::fabs(gt.g[i] - lv.g[i])), double(std::fabs(gt.b[i] - lv.b[i])) });
            maxA = std::max(maxA, double(std::fabs(lv.a[i] - 1.0f)));
        }
        Check(maxD <= 1.0 / 255.0 && maxGB <= 1.0 / 255.0 && maxA == 0.0,
            "G1 farOn = false: t8 (R, G, B, A) equals GTAO's (same radius / slices / steps)",
            Fmt("(max |dR| %.5f, max |dG,B| %.5f, max |A-1| %.1f)", maxD, maxGB, maxA));
        // The contract of the replaced game texture: G = R, B = 1, A = 1; sky 1.
        int sky = 0, skyBad = 0;
        double maxGR = 0, maxB1 = 0;
        for (int y = 0; y < kH; ++y)
            for (int x = 0; x < kW; ++x)
            {
                const size_t i = size_t(y) * kW + x;
                maxGR = std::max(maxGR, double(std::fabs(lv.g[i] - lv.r[i])));
                maxB1 = std::max(maxB1, double(std::fabs(lv.b[i] - 1.0f)));
                if (hits[i].kind == kSky)
                {
                    ++sky;
                    skyBad += lv.r[i] != 1.0f || lv.g[i] != 1.0f || lv.b[i] != 1.0f || lv.a[i] != 1.0f;
                }
            }
        Check(maxGR == 0.0 && maxB1 == 0.0 && sky > 500 && skyBad == 0, "G2 non-split contract: G = R, B = 1, A = 1, sky = (1, 1, 1, 1)",
            Fmt("(sky %.0f px, bad %.0f)", sky, skyBad));

        // G3 (Option A Non-Split Ownership): farOn = true, split = false -> t8 (R, G, B, A) equals near-only (V_near) to <= 1/255.
        g.runs = 0;
        g.histValid = false;
        Cfg cf;
        cf.rays = 4;
        Run(g, cam, cf, 5, true);
        const Img lf = ReadOut(g);
        const std::vector<float> ff = ReadFarFull(g);
        double maxRGBA = 0, sumDarkFF = 0;
        float minFloorFF = 1.0f;
        int nFloor = 0, skyBad2 = 0;
        for (size_t i = 0; i < lf.r.size(); ++i)
        {
            maxRGBA = std::max({ maxRGBA, double(std::fabs(lf.r[i] - lv.r[i])), double(std::fabs(lf.g[i] - lv.g[i])),
                double(std::fabs(lf.b[i] - lv.b[i])), double(std::fabs(lf.a[i] - lv.a[i])) });
            if (hits[i].kind == kFloor)
            {
                sumDarkFF += 1.0 - ff[i];
                minFloorFF = std::min(minFloorFF, ff[i]);
                ++nFloor;
            }
            if (hits[i].kind == kSky)
                skyBad2 += lf.r[i] != 1.0f || lf.g[i] != 1.0f || lf.b[i] != 1.0f || lf.a[i] != 1.0f;
        }
        Check(maxRGBA <= 1.0 / 255.0 && skyBad2 == 0 && nFloor > 1000 && minFloorFF < 0.9f,
            "G3 Option A non-split ownership: farOn = true leaves t8 (R, G, B, A) equal to near-only (<= 1/255), V_far in LvfFarFull only",
            Fmt("(max |dt8| %.5f, sky bad %.0f, min LvfFarFull %.3f, mean 1-V_far %.4f)", maxRGBA, double(skyBad2), double(minFloorFF),
                sumDarkFF / std::max(nFloor, 1)));
    }

    // ---------------- G7: no-split fold (ao.cpp RunLvf since 2026-12-02) ----------------
    {
        UploadOcc(g, occBox);
        SetCamera(g, cam, nullptr, gBox);
        Cfg cl;
        g.runs = 0;
        g.histValid = false;
        Run(g, cam, cl, 5, false); // near only
        const Img nr = ReadOut(g);
        Cfg cf;
        cf.rays = 4;
        cf.fold = true;
        g.runs = 0;
        g.histValid = false;
        Run(g, cam, cf, 5, true);
        const Img fo = ReadOut(g);
        const std::vector<float> ff = ReadFarFull(g);
        // Expected R: blur(V_near x V_far); compare against V_near(blurred) x LvfFarFull (Power = Strength = 1) on the
        // floor away from depth edges, mean error only (the blur mixes neighbours' V_far).
        int nFloor = 0, darker = 0, brighter = 0, skyBad = 0, nSky = 0;
        double sumErr = 0, sumDark = 0, maxGR = 0, maxB1 = 0;
        for (size_t i = 0; i < fo.r.size(); ++i)
        {
            maxGR = std::max(maxGR, double(std::fabs(fo.g[i] - fo.r[i])));
            maxB1 = std::max(maxB1, double(std::fabs(fo.b[i] - 1.0f)));
            if (hits[i].kind == kSky)
            {
                ++nSky;
                skyBad += fo.r[i] != 1.0f || fo.g[i] != 1.0f || fo.b[i] != 1.0f || fo.a[i] != 1.0f;
            }
            if (hits[i].kind != kFloor)
                continue;
            ++nFloor;
            brighter += fo.r[i] > nr.r[i] + 2.0f / 255.0f;
            darker += ff[i] < 0.9f && fo.r[i] < nr.r[i] - 0.05f;
            sumDark += nr.r[i] - fo.r[i];
            sumErr += std::fabs(fo.r[i] - nr.r[i] * ff[i]);
        }
        const double meanErr = sumErr / std::max(nFloor, 1);
        Check(nFloor > 1000 && brighter == 0 && darker > 20 && meanErr < 0.02 && maxGR == 0.0 && maxB1 == 0.0 &&
                nSky > 500 && skyBad == 0,
            "G7 no-split fold: t8.R = V_near x V_far (floor mean error < 0.02), never brighter than near-only, G = R, B = 1, sky 1",
            Fmt("(floor %.0f, darker %.0f, brighter %.0f, mean |R - Vn*Vf| %.4f, mean darkening %.4f, sky bad %.0f)",
                double(nFloor), double(darker), double(brighter), meanErr, sumDark / std::max(nFloor, 1), double(skyBad)));
    }

    // ---------------- G4-G5: Option A split ownership ----------------
    {
        UploadOcc(g, occBox);
        SetCamera(g, cam, nullptr, gBox);
        Cfg cg;
        cg.gtao = true;
        cg.split = true;
        g.runs = 0;
        g.histValid = false;
        Run(g, cam, cg, 7, false);
        const Img gt = ReadOut(g);
        Cfg cl;
        cl.split = true;
        Run(g, cam, cl, 7, false);
        const Img lv = ReadOut(g);
        double maxR = 0, maxG = 0, maxB = 0, meanGB = 0;
        for (size_t i = 0; i < gt.r.size(); ++i)
        {
            maxR = std::max(maxR, double(std::fabs(gt.r[i] - lv.r[i])));
            maxG = std::max(maxG, double(std::fabs(gt.g[i] - lv.g[i])));
            maxB = std::max(maxB, double(std::fabs(gt.b[i] - lv.b[i])));
            meanGB += std::fabs(gt.g[i] - gt.b[i]);
        }
        Check(maxR <= 1.0 / 255.0 && maxG <= 1.0 / 255.0 && maxB <= 1.0 / 255.0 && meanGB > 0.0,
            "G4 with the RC split: t8.G / B (near AO within t0 / 2 t0) equal GTAO's, R = V_near without the far field",
            Fmt("(max |dR| %.5f, |dG| %.5f, |dB| %.5f; GTAO G != B on %.0f px-units)", maxR, maxG, maxB, meanGB * 255.0));

        // G5 (Option A Split Ownership): split = true, farOn = true -> t8.R STILL equals near-only (<= 1/255),
        // t8.G/B match GTAO near split, while LvfFarFull carries darkened V_far (< 0.9 near the wall/box).
        g.runs = 0;
        g.histValid = false;
        Cfg cf;
        cf.split = true;
        cf.rays = 4;
        Run(g, cam, cf, 7, true);
        const Img lf = ReadOut(g);
        const std::vector<float> ff = ReadFarFull(g);
        double dR = 0, dRGt = 0, dGB = 0, dA = 0;
        float minNearOcc = 1.0f;
        int darkNearOcc = 0;
        for (int y = 0; y < kH; ++y)
            for (int x = 0; x < kW; ++x)
            {
                const size_t i = size_t(y) * kW + x;
                dR = std::max(dR, double(std::fabs(lf.r[i] - lv.r[i])));
                dRGt = std::max(dRGt, double(std::fabs(lf.r[i] - gt.r[i])));
                dGB = std::max({ dGB, double(std::fabs(lf.g[i] - gt.g[i])), double(std::fabs(lf.b[i] - gt.b[i])) });
                dA = std::max(dA, double(std::fabs(lf.a[i] - 1.0f)));
                if (hits[i].kind == kFloor)
                {
                    const V3 P = cam.eye + PixelDir(cam, x + 0.5, y + 0.5) * hits[i].t;
                    const double dWall = std::fabs(P.z - kWallZ);
                    const double dBox = std::max({ std::max(kBoxLo[0] - P.x, P.x - kBoxHi[0]),
                        std::max(kBoxLo[2] - P.z, P.z - kBoxHi[2]), 0.0 });
                    if (dWall < 3.0 || dBox < 3.0)
                    {
                        minNearOcc = std::min(minNearOcc, ff[i]);
                        darkNearOcc += ff[i] < 0.9f;
                    }
                }
            }
        Check(dR <= 1.0 / 255.0 && dRGt <= 1.0 / 255.0 && dGB <= 1.0 / 255.0 && dA == 0.0 && minNearOcc < 0.9f && darkNearOcc > 20,
            "G5 Option A split ownership: t8.R untouched by V_far (<= 1/255), G/B match GTAO split, LvfFarFull < 0.9 near wall/box",
            Fmt("(max |dR| %.5f, |dR_gt| %.5f, |dG,B| %.5f, min LvfFarFull %.3f, dark px %.0f)", dR, dRGt, dGB, double(minNearOcc),
                double(darkNearOcc)));

        // G6 (LVF-Owns-Split Mode, split[1] = 1.0): split = true, farOn = true, lvfOwnsSplit = true -> t8.G == t8.B == t8.R
        // == V_near(nearR) (no 5 cm t0 starvation: G/B are darkened just like R), and CSLvfFar starts at nearR rather than t0.
        g.runs = 0;
        g.histValid = false;
        Cfg cOwns;
        cOwns.split = true;
        cOwns.rays = 4;
        cOwns.lvfOwnsSplit = true;
        Run(g, cam, cOwns, 7, true);
        const Img lo = ReadOut(g);
        const std::vector<float> ffOwns = ReadFarFull(g);
        double ownsDR = 0, ownsDGR = 0, ownsDBR = 0, sumDarkG = 0, sumGtG = 0;
        float minOwnsG = 1.0f, minOwnsFF = 1.0f;
        int darkOwnsPx = 0, darkFarOwnsPx = 0;
        for (size_t i = 0; i < lo.r.size(); ++i)
        {
            ownsDR = std::max(ownsDR, double(std::fabs(lo.r[i] - lv.r[i])));
            ownsDGR = std::max(ownsDGR, double(std::fabs(lo.g[i] - lo.r[i])));
            ownsDBR = std::max(ownsDBR, double(std::fabs(lo.b[i] - lo.r[i])));
            if (lo.r[i] < 0.7f)
            {
                minOwnsG = std::min(minOwnsG, lo.g[i]);
                sumDarkG += lo.g[i];
                sumGtG += gt.g[i];
                ++darkOwnsPx;
            }
            if (hits[i].kind == kFloor)
            {
                minOwnsFF = std::min(minOwnsFF, ffOwns[i]);
                darkFarOwnsPx += ffOwns[i] < 0.9f;
            }
        }
        // Also verify CSLvfFar starts at nearR (2.0 m) rather than t0 (~0.4 m) on the wall scene:
        // with nearR = 2.0 m and dWall in (1.0, 1.8) m, split + lvfOwnsSplit=true skips the wall (matches noSplit),
        // whereas split + lvfOwnsSplit=false starts at ~0.4 m and hits the wall.
        UploadDepth(g, cam, sWall, nullptr);
        UploadOcc(g, occWall);
        SetCamera(g, cam, nullptr, gWall);
        auto wallFarMean = [&](bool split, bool lvfOwns) {
            Cfg cw;
            cw.nearR = 2.0f;
            cw.rays = 4;
            cw.temporal = 1.0f;
            cw.split = split;
            cw.cellPerZ = 0.03f;
            cw.lvfOwnsSplit = lvfOwns;
            std::vector<float> acc(size_t(kW) * kH, 0.0f);
            for (int f = 0; f < 4; ++f)
            {
                g.runs = 0;
                g.histValid = false;
                Run(g, cam, cw, uint32_t(f + 1), true);
                const std::vector<float> ff2 = ReadFarFull(g);
                for (size_t i = 0; i < ff2.size(); ++i)
                    acc[i] += ff2[i] / 4.0f;
            }
            double sum = 0;
            int n = 0;
            for (int y = 0; y < kH; ++y)
                for (int x = 0; x < kW; ++x)
                {
                    const Hit h = Cast(sWall, cam.eye, PixelDir(cam, x + 0.5, y + 0.5));
                    if (h.kind != kFloor)
                        continue;
                    const V3 P = cam.eye + PixelDir(cam, x + 0.5, y + 0.5) * h.t;
                    const double dWall = std::fabs(P.z - kWallZ);
                    if (dWall > 1.0 && dWall < 1.8 && P.x > kWallX0 + 2 && P.x < kWallX1 - 2)
                    {
                        sum += acc[size_t(y) * kW + x];
                        ++n;
                    }
                }
            return n > 0 ? sum / n : 1.0;
        };
        const double mWallNoSplit = wallFarMean(false, false);
        const double mWallRcSplit = wallFarMean(true, false);
        const double mWallLvfOwns = wallFarMean(true, true);
        UploadDepth(g, cam, sBox, nullptr);
        UploadOcc(g, occBox);
        SetCamera(g, cam, nullptr, gBox);
        const double meanDarkG = sumDarkG / std::max(darkOwnsPx, 1);
        const double meanGtG = sumGtG / std::max(darkOwnsPx, 1);
        Check(ownsDR <= 1.0 / 255.0 && ownsDGR <= 1.0 / 255.0 && ownsDBR <= 1.0 / 255.0 && darkOwnsPx > 20 &&
                minOwnsG < 0.7f && meanGtG > meanDarkG + 0.05 && minOwnsFF < 0.9f && darkFarOwnsPx > 20 &&
                std::fabs(mWallLvfOwns - mWallNoSplit) <= 0.02 && mWallLvfOwns > mWallRcSplit + 0.02,
            "G6 LVF-owns-split (split[1] = 1): t8.G/B == t8.R == V_near(nearR) (no t0 starvation) and CSLvfFar starts at nearR",
            Fmt("(max |dR| %.5f |G-R| %.5f |B-R| %.5f, min G %.3f, darkG %.3f vs gtG %.3f)",
                ownsDR, ownsDGR, ownsDBR, double(minOwnsG), meanDarkG, meanGtG) +
                Fmt(" [wall far: owns %.3f vs noSplit %.3f vs rcSplit %.3f]", mWallLvfOwns, mWallNoSplit, mWallRcSplit));
    }

    // ---------------- I: the RC GI link (docs/lvf-ao-port.md, RC GI link) ----------------
    {
        UploadOcc(g, occBox);
        SetCamera(g, cam, nullptr, gBox);
        // I1: Filtered RC Feed: LvfFarFull matches smoothed CSLvfFar (LvfHist[cur]) mean within <= 0.01, has
        // meaningfully lower neighbour gradient than unfiltered half-res LvfHist[cur] (< 0.8 * unfiltered), sky == 1.0,
        // all values in [0, 1], and darkened pixels near occluders (dark > 20).
        for (bool split : { false, true })
        {
            Cfg cf;
            cf.split = split;
            cf.rays = 4;
            g.runs = 0;
            g.histValid = false;
            Run(g, cam, cf, 9, true);
            std::vector<float> zH;
            const std::vector<float> vh = ReadHist(g, &zH);
            const std::vector<float> ff = ReadFarFull(g);
            double sumF = 0, sumH = 0, maxSky = 0;
            float minVal = 1.0f, maxVal = 0.0f;
            int nF = 0, nH = 0, sky = 0, dark = 0;
            for (size_t i = 0; i < ff.size(); ++i)
            {
                minVal = std::min(minVal, ff[i]);
                maxVal = std::max(maxVal, ff[i]);
                if (hits[i].kind == kSky)
                {
                    ++sky;
                    maxSky = std::max(maxSky, double(std::fabs(ff[i] - 1.0f)));
                    continue;
                }
                sumF += ff[i];
                dark += ff[i] < 0.95f;
                ++nF;
            }
            for (size_t i = 0; i < vh.size(); ++i)
            {
                if (zH[i] > 0.0f)
                {
                    sumH += vh[i];
                    ++nH;
                }
            }
            // Compare spatial neighbour gradient at the same 2-px physical pitch (full-res at 2x step vs half-res 1x step).
            double gF = 0, gH = 0;
            int ng = 0;
            for (int y = 0; y < hh2; ++y)
                for (int x = 0; x + 1 < hw2; ++x)
                {
                    const int fx0 = 2 * x, fx1 = 2 * (x + 1), fy = 2 * y;
                    if (fx1 >= kW || fy >= kH)
                        continue;
                    const size_t i0 = size_t(fy) * kW + fx0, i1 = size_t(fy) * kW + fx1;
                    const size_t h0 = size_t(y) * hw2 + x, h1 = size_t(y) * hw2 + x + 1;
                    if (zH[h0] <= 0.0f || zH[h1] <= 0.0f || hits[i0].kind == kSky || hits[i0].kind != hits[i1].kind)
                        continue;
                    gF += std::fabs(ff[i1] - ff[i0]);
                    gH += std::fabs(vh[h1] - vh[h0]);
                    ++ng;
                }
            const double dMean = std::fabs(sumF / std::max(nF, 1) - sumH / std::max(nH, 1));
            Check(nF > 1000 && nH > 200 && sky > 500 && ng > 500 && dMean <= 0.01 && gF < 0.8 * gH &&
                    maxSky == 0.0 && minVal >= 0.0f && maxVal <= 1.0f && dark > 20,
                (std::string("I1 filtered RC feed: LvfFarFull matches LvfHist[cur] mean (<= 0.01), lower gradient (< 0.8x), sky = 1, [0, 1], dark > 20") +
                    (split ? " (split)" : "")).c_str(),
                (Fmt("(mean diff %.4f, 2px grad %.4f vs raw %.4f,", dMean, gF / std::max(ng, 1), gH / std::max(ng, 1)) +
                    Fmt(" range [%.3f, %.3f], %.0f dark px)", double(minVal), double(maxVal), double(dark))).c_str());
        }

        // I2: Exact lerp(min(t0, nearR), min(2*t0, nearR), wUpper) far start.
        // Part 1 (full pipeline, cellPerZ = 0.03, nearR = 2.0 m): split shifts farStart inward from 2.0 m to lerp(t0, 2*t0, wUpper) (~0.4 m).
        // Part 2 (exact wUpper / lodOverlap step edge, cellPerZ = 0.125, nearR = 2.0 m -> t0 = 0.798 m, 2*t0 = 1.596 m, f ~ 0.55):
        //   - bandA (wall back at ~1.6-1.8 m): split(overlap=1, farStart ~ 1.24 m) hits wall while noSplit (farStart = 2.0 m) skips it.
        //   - bandB (wall back at ~1.05-1.25 m): split(overlap=0.25, wUpper=0 -> farStart = t0 = 0.798 m) hits wall while overlap=1 (~1.24 m) skips it.
        {
            UploadDepth(g, cam, sWall, nullptr);
            UploadOcc(g, occWall);
            SetCamera(g, cam, nullptr, gWall);
            auto farMean = [&](bool split, float cellPerZ, float overlap) {
                Cfg c;
                c.nearR = 2.0f;
                c.rays = 4;
                c.temporal = 1.0f;
                c.split = split;
                c.cellPerZ = cellPerZ;
                c.lodOverlap = overlap;
                std::vector<float> acc(size_t(kW) * kH, 0.0f);
                for (int f = 0; f < 8; ++f)
                {
                    g.runs = 0;
                    g.histValid = false;
                    Run(g, cam, c, uint32_t(f + 1), true);
                    const std::vector<float> ff = ReadFarFull(g);
                    for (size_t i = 0; i < ff.size(); ++i)
                        acc[i] += ff[i] / 8.0f;
                }
                return acc;
            };
            const std::vector<float> noSplit0 = farMean(false, 0.03f, 1.0f);
            const std::vector<float> split0 = farMean(true, 0.03f, 1.0f);
            double sumNo0 = 0, sumSp0 = 0;
            int n0 = 0;
            for (int y = 0; y < kH; ++y)
                for (int x = 0; x < kW; ++x)
                {
                    const Hit h = Cast(sWall, cam.eye, PixelDir(cam, x + 0.5, y + 0.5));
                    if (h.kind != kFloor)
                        continue;
                    const V3 P = cam.eye + PixelDir(cam, x + 0.5, y + 0.5) * h.t;
                    const double dWall = std::fabs(P.z - kWallZ);
                    if (dWall > 1.0 && dWall < 1.8 && P.x > kWallX0 + 2 && P.x < kWallX1 - 2)
                    {
                        const size_t i = size_t(y) * kW + x;
                        sumNo0 += noSplit0[i];
                        sumSp0 += split0[i];
                        ++n0;
                    }
                }
            const double mNo0 = sumNo0 / std::max(n0, 1), mSp0 = sumSp0 / std::max(n0, 1);

            // Part 2: fixed cone B toward wall so CSLvfNear's bent normal doesn't tilt away from the wall inside nearR = 2.0 m.
            std::vector<Hit> wallHits;
            UploadDepth(g, cam, sWall, &wallHits);
            Cfg cBase;
            cBase.nearR = 2.0f;
            cBase.farR = 8.0f;
            cBase.rays = 4;
            cBase.temporal = 1.0f;
            cBase.split = true;
            cBase.cellPerZ = 0.125f;
            Run(g, cam, cBase, 1, false); // populates mips and aux1
            const V3 bWall = Norm({ 0.0, 0.2, 1.0 });
            std::vector<uint16_t> aux0Wall(size_t(kW) * kH * 4, 0);
            for (size_t i = 0; i < wallHits.size(); ++i)
            {
                const Hit& h = wallHits[i];
                float bx = 0.0f, by = 0.0f, bz = 1.0f, vn = 1.0f;
                if (h.kind == kFloor)
                {
                    bx = float(bWall.x);
                    by = float(bWall.y);
                    bz = float(bWall.z);
                    vn = 0.15f;
                }
                else if (h.kind != kSky)
                {
                    bx = float(h.n.x);
                    by = float(h.n.y);
                    bz = float(h.n.z);
                    vn = 0.5f;
                }
                aux0Wall[i * 4 + 0] = DirectX::PackedVector::XMConvertFloatToHalf(bx);
                aux0Wall[i * 4 + 1] = DirectX::PackedVector::XMConvertFloatToHalf(by);
                aux0Wall[i * 4 + 2] = DirectX::PackedVector::XMConvertFloatToHalf(bz);
                aux0Wall[i * 4 + 3] = DirectX::PackedVector::XMConvertFloatToHalf(vn);
            }
            g.ctx->UpdateSubresource(g.aux0.Get(), 0, nullptr, aux0Wall.data(), UINT(kW * 8), 0);

            auto farDirect = [&](bool split, float overlap) {
                Cfg c = cBase;
                c.split = split;
                c.lodOverlap = overlap;
                g.runs = 0;
                g.histValid = false;
                FillAoCb(g, cam, c, 1);
                const UINT halfW = (kW + 1) / 2, halfH = (kH + 1) / 2;
                const UINT cur = g.runs & 1u, prev = cur ^ 1u;
                FillLvfParamsCb(g, c, 1, halfW, halfH);
                ID3D11Buffer* cbs[3] = { g.cbAo.Get(), g.cbCam.Get(), g.cbParams.Get() };
                g.ctx->CSSetConstantBuffers(0, 3, cbs);
                ID3D11ShaderResourceView* nullSrv[5] = {};
                ID3D11UnorderedAccessView* nullUav[5] = {};
                ID3D11ShaderResourceView* s[5] = { g.mipsSrv.Get(), g.aux0Srv.Get(), g.aux1Srv.Get(), g.occSrv.Get(), g.histSrv[prev].Get() };
                g.ctx->CSSetShaderResources(0, 5, s);
                g.ctx->CSSetShader(g.farCs.Get(), nullptr, 0);
                ID3D11UnorderedAccessView* hu = g.histUav[cur].Get();
                g.ctx->CSSetUnorderedAccessViews(0, 1, &hu, nullptr);
                g.ctx->Dispatch((halfW + 7) / 8, (halfH + 7) / 8, 1);
                g.ctx->CSSetUnorderedAccessViews(0, 5, nullUav, nullptr);
                g.ctx->CSSetShaderResources(0, 5, nullSrv);
                ID3D11ShaderResourceView* rs[2] = { g.histSrv[cur].Get(), g.mipsSrv.Get() };
                g.ctx->CSSetShaderResources(0, 2, rs);
                g.ctx->CSSetShader(g.resolveCs.Get(), nullptr, 0);
                ID3D11UnorderedAccessView* ru = g.farFullUav.Get();
                g.ctx->CSSetUnorderedAccessViews(0, 1, &ru, nullptr);
                g.ctx->Dispatch((kW + 7) / 8, (kH + 7) / 8, 1);
                g.ctx->CSSetUnorderedAccessViews(0, 5, nullUav, nullptr);
                g.ctx->CSSetShaderResources(0, 5, nullSrv);
                ++g.runs;
                return ReadFarFull(g);
            };
            const std::vector<float> noSplit = farDirect(false, 1.0f);
            const std::vector<float> fullOverlap = farDirect(true, 1.0f);
            const std::vector<float> tightOverlap = farDirect(true, 0.25f);
            double sumNoA = 0, sumFullA = 0, sumFullB = 0, sumTightB = 0;
            int nA = 0, nB = 0;
            for (int y = 0; y < kH; ++y)
                for (int x = 0; x < kW; ++x)
                {
                    const size_t i = size_t(y) * kW + x;
                    const Hit& h = wallHits[i];
                    if (h.kind != kFloor)
                        continue;
                    const V3 P = cam.eye + PixelDir(cam, x + 0.5, y + 0.5) * h.t;
                    const double dWall = std::fabs(P.z - kWallZ);
                    if (P.x <= kWallX0 + 2 || P.x >= kWallX1 - 2)
                        continue;
                    if (dWall > 1.35 && dWall < 1.55)
                    {
                        sumNoA += noSplit[i];
                        sumFullA += fullOverlap[i];
                        ++nA;
                    }
                    if (dWall > 0.80 && dWall < 1.00)
                    {
                        sumFullB += fullOverlap[i];
                        sumTightB += tightOverlap[i];
                        ++nB;
                    }
                }
            const double mNoA = sumNoA / std::max(nA, 1), mFullA = sumFullA / std::max(nA, 1);
            const double mFullB = sumFullB / std::max(nB, 1), mTightB = sumTightB / std::max(nB, 1);
            std::printf("INFO far start: [1.0-1.8 m, c=0.03] noSplit %.3f vs split %.3f (%d px); [1.35-1.55 m] noSplit %.3f vs overlap=1 %.3f (%d px); [0.80-1.00 m] overlap=1 %.3f vs overlap=0.25 %.3f (%d px)\n",
                mNo0, mSp0, n0, mNoA, mFullA, nA, mFullB, mTightB, nB);
            Check(n0 > 200 && nA > 200 && nB > 200 && mSp0 < mNo0 - 0.02 && mFullA < mNoA - 0.15 && mTightB < mFullB - 0.15,
                "I2 exact lerp(t0, 2*t0, wUpper) far start: shifts inward vs nearR and tracks lodOverlap wUpper",
                Fmt("(fullPipe %.3f vs %.3f, bandA %.3f vs %.3f, bandB %.3f vs %.3f)", mSp0, mNo0, mFullA, mNoA, mTightB, mFullB));
        }

        // I3: Corner Halo Regression: occluded tight-corner pixels (V_near <= 0.02, synthesized aux0 vn = 0.0)
        // still trace V_far along B and produce V_far < 0.7 (no 1.0 sky spike!) in both CSLvfFar and LvfFarFull.
        {
            std::vector<Hit> wallHits;
            UploadDepth(g, cam, sWall, &wallHits);
            UploadOcc(g, occWall);
            SetCamera(g, cam, nullptr, gWall);
            g.runs = 0;
            g.histValid = false;
            Cfg c;
            c.nearR = 1.0f;
            c.farR = 8.0f;
            c.rays = 4;
            c.temporal = 1.0f;
            Run(g, cam, c, 1, false); // populates mips and aux1 (N, viewZ)
            const V3 bCorner = Norm({ 0.0, 0.5, 1.0 }); // tilted toward the +Z wall (dot(B, N) > 0.02)
            std::vector<uint16_t> aux0Data(size_t(kW) * kH * 4, 0);
            for (int y = 0; y < kH; ++y)
                for (int x = 0; x < kW; ++x)
                {
                    const size_t i = size_t(y) * kW + x;
                    const Hit& h = wallHits[i];
                    float bx = 0.0f, by = 0.0f, bz = 1.0f, vn = 1.0f;
                    if (h.kind == kFloor)
                    {
                        bx = float(bCorner.x);
                        by = float(bCorner.y);
                        bz = float(bCorner.z);
                        vn = 0.0f;
                    }
                    else if (h.kind != kSky)
                    {
                        bx = float(h.n.x);
                        by = float(h.n.y);
                        bz = float(h.n.z);
                        vn = 0.0f;
                    }
                    aux0Data[i * 4 + 0] = DirectX::PackedVector::XMConvertFloatToHalf(bx);
                    aux0Data[i * 4 + 1] = DirectX::PackedVector::XMConvertFloatToHalf(by);
                    aux0Data[i * 4 + 2] = DirectX::PackedVector::XMConvertFloatToHalf(bz);
                    aux0Data[i * 4 + 3] = DirectX::PackedVector::XMConvertFloatToHalf(vn);
                }
            g.ctx->UpdateSubresource(g.aux0.Get(), 0, nullptr, aux0Data.data(), kW * 8, 0);
            FillAoCb(g, cam, c, 1);
            const UINT halfW = (kW + 1) / 2, halfH = (kH + 1) / 2;
            const UINT cur = g.runs & 1u, prev = cur ^ 1u;
            FillLvfParamsCb(g, c, 1, halfW, halfH);
            ID3D11Buffer* cbs[3] = { g.cbAo.Get(), g.cbCam.Get(), g.cbParams.Get() };
            g.ctx->CSSetConstantBuffers(0, 3, cbs);
            ID3D11ShaderResourceView* nullSrv[5] = {};
            ID3D11UnorderedAccessView* nullUav[5] = {};
            ID3D11ShaderResourceView* s[5] = { g.mipsSrv.Get(), g.aux0Srv.Get(), g.aux1Srv.Get(), g.occSrv.Get(), g.histSrv[prev].Get() };
            g.ctx->CSSetShaderResources(0, 5, s);
            g.ctx->CSSetShader(g.farCs.Get(), nullptr, 0);
            ID3D11UnorderedAccessView* hu = g.histUav[cur].Get();
            g.ctx->CSSetUnorderedAccessViews(0, 1, &hu, nullptr);
            g.ctx->Dispatch((halfW + 7) / 8, (halfH + 7) / 8, 1);
            g.ctx->CSSetUnorderedAccessViews(0, 5, nullUav, nullptr);
            g.ctx->CSSetShaderResources(0, 5, nullSrv);
            ID3D11ShaderResourceView* rs[2] = { g.histSrv[cur].Get(), g.mipsSrv.Get() };
            g.ctx->CSSetShaderResources(0, 2, rs);
            g.ctx->CSSetShader(g.resolveCs.Get(), nullptr, 0);
            ID3D11UnorderedAccessView* ru = g.farFullUav.Get();
            g.ctx->CSSetUnorderedAccessViews(0, 1, &ru, nullptr);
            g.ctx->Dispatch((kW + 7) / 8, (kH + 7) / 8, 1);
            g.ctx->CSSetUnorderedAccessViews(0, 5, nullUav, nullptr);
            g.ctx->CSSetShaderResources(0, 5, nullSrv);
            ++g.runs;

            const std::vector<float> vh = ReadHist(g);
            const std::vector<float> ff = ReadFarFull(g);
            double sumH = 0, sumF = 0;
            float maxH = 0.0f, maxF = 0.0f;
            int nH = 0, nF = 0, badVal = 0;
            for (float v : vh)
                badVal += !(std::isfinite(v) && v >= 0.0f && v <= 1.0f);
            for (float v : ff)
                badVal += !(std::isfinite(v) && v >= 0.0f && v <= 1.0f);
            for (int y = 0; y < hh2; ++y)
                for (int x = 0; x < hw2; ++x)
                {
                    const Hit h = Cast(sWall, cam.eye, PixelDir(cam, 2.0 * x + 1.0, 2.0 * y + 1.0));
                    if (h.kind != kFloor)
                        continue;
                    const V3 P = cam.eye + PixelDir(cam, 2.0 * x + 1.0, 2.0 * y + 1.0) * h.t;
                    const double dWall = std::fabs(P.z - kWallZ);
                    if (dWall > 1.3 && dWall < 2.1 && P.x > kWallX0 + 2 && P.x < kWallX1 - 2)
                    {
                        const float v = vh[size_t(y) * hw2 + x];
                        sumH += v;
                        maxH = std::max(maxH, v);
                        ++nH;
                    }
                }
            for (int y = 0; y < kH; ++y)
                for (int x = 0; x < kW; ++x)
                {
                    const size_t i = size_t(y) * kW + x;
                    if (wallHits[i].kind != kFloor)
                        continue;
                    const V3 P = cam.eye + PixelDir(cam, x + 0.5, y + 0.5) * wallHits[i].t;
                    const double dWall = std::fabs(P.z - kWallZ);
                    if (dWall > 1.3 && dWall < 2.1 && P.x > kWallX0 + 2 && P.x < kWallX1 - 2)
                    {
                        const float v = ff[i];
                        sumF += v;
                        maxF = std::max(maxF, v);
                        ++nF;
                    }
                }
            Check(badVal == 0 && nH > 50 && nF > 200 && sumH / nH < 0.7 && maxH < 0.7f && sumF / nF < 0.7 && maxF < 0.7f,
                "I3 corner halo regression: vn = 0.0 still traces V_far along B (< 0.7, no 1.0 spike) in CSLvfFar and LvfFarFull",
                Fmt("(half mean %.3f max %.3f [%.0f], full mean %.3f max %.3f [%.0f])",
                    sumH / std::max(nH, 1), double(maxH), double(nH), sumF / std::max(nF, 1), double(maxF), double(nF)));
        }

        // I4: Power & Strength shaping on LvfFarFull (CSLvfResolve reads AoShape.x = Power, AoShape.y = Strength).
        {
            UploadDepth(g, cam, sBox, nullptr);
            UploadOcc(g, occBox);
            SetCamera(g, cam, nullptr, gBox);
            Cfg c1;
            c1.rays = 4;
            c1.power = 1.0f;
            c1.strength = 1.0f;
            g.runs = 0;
            g.histValid = false;
            Run(g, cam, c1, 9, true);
            const std::vector<float> vPower1 = ReadFarFull(g);
            const UINT histCur = (g.runs - 1u) & 1u;
            auto runResolveOnly = [&](float power, float strength) {
                Cfg cs = c1;
                cs.power = power;
                cs.strength = strength;
                FillAoCb(g, cam, cs, 9);
                ID3D11Buffer* cbs[3] = { g.cbAo.Get(), g.cbCam.Get(), g.cbParams.Get() };
                g.ctx->CSSetConstantBuffers(0, 3, cbs);
                ID3D11ShaderResourceView* nullSrv[5] = {};
                ID3D11UnorderedAccessView* nullUav[5] = {};
                ID3D11ShaderResourceView* rs[2] = { g.histSrv[histCur].Get(), g.mipsSrv.Get() };
                g.ctx->CSSetShaderResources(0, 2, rs);
                g.ctx->CSSetShader(g.resolveCs.Get(), nullptr, 0);
                ID3D11UnorderedAccessView* ru = g.farFullUav.Get();
                g.ctx->CSSetUnorderedAccessViews(0, 1, &ru, nullptr);
                g.ctx->Dispatch((kW + 7) / 8, (kH + 7) / 8, 1);
                g.ctx->CSSetUnorderedAccessViews(0, 5, nullUav, nullptr);
                g.ctx->CSSetShaderResources(0, 5, nullSrv);
                return ReadFarFull(g);
            };
            const std::vector<float> vPower2 = runResolveOnly(2.0f, 1.0f);
            const std::vector<float> vStrength0 = runResolveOnly(2.0f, 0.0f);
            double maxPowErr = 0.0, maxStr0Err = 0.0;
            int darkPx = 0;
            for (size_t i = 0; i < vPower1.size(); ++i)
            {
                maxPowErr = std::max(maxPowErr, double(std::fabs(vPower2[i] - std::pow(vPower1[i], 2.0f))));
                maxStr0Err = std::max(maxStr0Err, double(std::fabs(vStrength0[i] - 1.0f)));
                darkPx += vPower1[i] < 0.8f;
            }
            Check(darkPx > 20 && maxPowErr <= 0.01 && maxStr0Err == 0.0,
                "I4 Power & Strength shaping on LvfFarFull: Power=2 matches pow(v_power1, 2) (<= 0.01), Strength=0 gives 1.0 everywhere",
                Fmt("(dark px %.0f, max |pow2 - p1^2| %.5f, max |str0 - 1| %.5f)", double(darkPx), maxPowErr, maxStr0Err));
        }
    }

    // ---------------- H: timing ----------------
    {
        UploadDepth(g, cam, sBox, nullptr);
        UploadOcc(g, occBox);
        SetCamera(g, cam, &cam, gBox);
        Cfg c;
        c.rays = 2;
        g.runs = 0;
        g.histValid = false;
        Run(g, cam, c, 1, true);
        Run(g, cam, c, 2, true, true);
        std::printf("INFO GPU ms (%s, %dx%d): depth %.2f, near %.2f, far %.2f (half res, 2 rays), resolve %.2f, blur %.2f\n",
            hw ? "hardware" : "WARP", kW, kH, g.ms[0], g.ms[1], g.ms[2], g.ms[3], g.ms[4]);
    }

    std::printf("%s (%d failed)\n", g_fail ? "LVF TEST FAILED" : "LVF TEST PASSED", g_fail);
    return g_fail ? 1 : 0;
}
