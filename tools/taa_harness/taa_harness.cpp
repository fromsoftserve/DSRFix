// Offline harness for the TAA resolve lane (docs/taa-contract.md section 4.5). Standalone, not part of the DLL.
//
//   taa_harness            hardware device: all checks + the metric table (1920x1080) + timing (1080p, 1440p)
//   taa_harness warp       WARP: the correctness checks only, at a small size
//   taa_harness table      hardware: metric table only (faster iteration); `sweep` adds the tuning variants
//
// Checks (exit code 0 = every check passed):
//   1. vanilla port (tools/taa_harness/vanilla_port.hlsl) byte-exact against the shipped FRPG_Fil_ResolveTAA.fpo
//      on o0 and o1; shaders/taa/taa_resolve.hlsl o1 byte-exact against the shipped o1 (R16G16F as the game and
//      R32G32F), random t0/t2/t3/t4/history with the cb0 rows from dsr_dlaa.log
//   2. NaN / inf / huge inputs: outputs finite and >= 0
//   3. convergence: static jittered edge error falls
//   4. ghosting: moving object trail no worse than vanilla
//   5. timing at 2560x1440 within the contract budget (0.45 ms) on hardware
// Scenes are ray traced analytically (scene.hlsl) so every frame has an exact 8x8-supersampled ground truth.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace
{
const fs::path kHere = fs::path(__FILE__).parent_path();
const fs::path kRepo = kHere.parent_path().parent_path();
fs::path kHereDump() { return kHere / "build" / "dump"; }
int g_pass = 0, g_fail = 0;
bool g_dump = false;
std::string g_only; // only=<scene name>
fs::path g_resolveSrc; // src=<path>: alternative resolve source (experiments)
std::vector<std::pair<std::string, std::string>> g_defs; // D=<name>=<value>

void DumpPpm(const std::string& name, const std::vector<float>& rgb, UINT w, UINT h)
{
    fs::create_directories(kHereDump());
    std::ofstream f(kHereDump() / (name + ".ppm"), std::ios::binary);
    f << "P6\n" << w << " " << h << "\n255\n";
    for (float v : rgb)
        f.put(char(std::clamp(int(v * 255.0f + 0.5f), 0, 255)));
}
void Check(bool ok, const std::string& what)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
    std::fflush(stdout);
    (ok ? g_pass : g_fail)++;
}


std::vector<char> ReadBytes(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::vector<char>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// analysis/ is gitignored and lives in the main checkout: walk up from the repo (worktrees sit inside it)
fs::path FindShipped(const char* name)
{
    for (fs::path d = kRepo; !d.empty(); d = d.parent_path())
    {
        fs::path p = d / "analysis" / "shaders" / name;
        if (fs::exists(p))
            return p;
        if (d == d.parent_path())
            break;
    }
    return {};
}

struct Gpu
{
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11SamplerState> linear, point;
    bool warp = false;
};

bool MakeGpu(Gpu& g, bool warp)
{
    g.warp = warp;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    if (FAILED(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &fl, 1,
            D3D11_SDK_VERSION, &g.dev, nullptr, &g.ctx)))
        return false;
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = 0.0f;
    g.dev->CreateSamplerState(&sd, &g.linear);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    g.dev->CreateSamplerState(&sd, &g.point);
    return true;
}

ComPtr<ID3DBlob> Compile(const fs::path& file, const char* entry, const char* profile,
    const std::vector<std::pair<std::string, std::string>>& defs = {})
{
    std::vector<D3D_SHADER_MACRO> m;
    for (auto& d : defs)
        m.push_back({ d.first.c_str(), d.second.c_str() });
    m.push_back({ nullptr, nullptr });
    ComPtr<ID3DBlob> code, err;
    HRESULT hr = D3DCompileFromFile(file.wstring().c_str(), m.data(), D3D_COMPILE_STANDARD_FILE_INCLUDE, entry,
        profile, D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_WARNINGS_ARE_ERRORS, 0, &code, &err);
    if (FAILED(hr))
    {
        std::printf("compile %s %s failed: %s\n", file.string().c_str(), entry,
            err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
        return nullptr;
    }
    return code;
}

struct Tex
{
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11DepthStencilView> dsv;
    UINT w = 0, h = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
};

Tex MakeTex(Gpu& g, UINT w, UINT h, DXGI_FORMAT fmt, const void* init = nullptr, UINT pitch = 0)
{
    Tex t;
    t.w = w;
    t.h = h;
    t.fmt = fmt;
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = w;
    d.Height = h;
    d.MipLevels = d.ArraySize = 1;
    d.SampleDesc.Count = 1;
    if (fmt == DXGI_FORMAT_R24G8_TYPELESS)
    {
        d.Format = fmt;
        d.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        g.dev->CreateTexture2D(&d, nullptr, &t.tex);
        D3D11_DEPTH_STENCIL_VIEW_DESC dv = {};
        dv.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
        dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        g.dev->CreateDepthStencilView(t.tex.Get(), &dv, &t.dsv);
        D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
        sv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sv.Texture2D.MipLevels = 1;
        g.dev->CreateShaderResourceView(t.tex.Get(), &sv, &t.srv);
        return t;
    }
    d.Format = fmt;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    D3D11_SUBRESOURCE_DATA sd = { init, pitch, 0 };
    g.dev->CreateTexture2D(&d, init ? &sd : nullptr, &t.tex);
    g.dev->CreateShaderResourceView(t.tex.Get(), nullptr, &t.srv);
    g.dev->CreateRenderTargetView(t.tex.Get(), nullptr, &t.rtv);
    return t;
}

ComPtr<ID3D11Buffer> MakeCb(Gpu& g, UINT bytes)
{
    D3D11_BUFFER_DESC d = {};
    d.ByteWidth = (bytes + 15) & ~15u;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    ComPtr<ID3D11Buffer> b;
    g.dev->CreateBuffer(&d, nullptr, &b);
    return b;
}

// raw bytes of a texture (any format) through a staging copy
std::vector<uint8_t> ReadRaw(Gpu& g, const Tex& t, UINT bpp)
{
    D3D11_TEXTURE2D_DESC d;
    t.tex->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> st;
    g.dev->CreateTexture2D(&d, nullptr, &st);
    g.ctx->CopyResource(st.Get(), t.tex.Get());
    D3D11_MAPPED_SUBRESOURCE m;
    std::vector<uint8_t> out(size_t(t.w) * t.h * bpp);
    if (SUCCEEDED(g.ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m)))
    {
        for (UINT y = 0; y < t.h; ++y)
            std::memcpy(out.data() + size_t(y) * t.w * bpp, static_cast<uint8_t*>(m.pData) + size_t(y) * m.RowPitch,
                size_t(t.w) * bpp);
        g.ctx->Unmap(st.Get(), 0);
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------------------
// small math

struct V3
{
    double x, y, z;
};
V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
double Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

using M4 = std::array<double, 16>; // row major, out_i = row_i . v

M4 Inverse(const M4& m)
{
    M4 inv;
    double a[4][8];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 8; ++c)
            a[r][c] = c < 4 ? m[r * 4 + c] : (c - 4 == r ? 1.0 : 0.0);
    for (int c = 0; c < 4; ++c)
    {
        int piv = c;
        for (int r = c + 1; r < 4; ++r)
            if (std::fabs(a[r][c]) > std::fabs(a[piv][c]))
                piv = r;
        for (int k = 0; k < 8; ++k)
            std::swap(a[c][k], a[piv][k]);
        double d = a[c][c];
        for (int k = 0; k < 8; ++k)
            a[c][k] /= d;
        for (int r = 0; r < 4; ++r)
            if (r != c)
            {
                double f = a[r][c];
                for (int k = 0; k < 8; ++k)
                    a[r][k] -= f * a[c][k];
            }
    }
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            inv[r * 4 + c] = a[r][c + 4];
    return inv;
}

double Halton(uint32_t i, uint32_t b)
{
    double f = 1.0, r = 0.0;
    while (i > 0)
    {
        f /= b;
        r += f * (i % b);
        i /= b;
    }
    return r;
}

struct Camera
{
    V3 pos, right, up, fwd;
};

Camera CameraAt(V3 pos, double yawDeg, double pitchDeg)
{
    double y = yawDeg * 3.14159265358979 / 180.0, p = pitchDeg * 3.14159265358979 / 180.0;
    Camera c;
    c.pos = pos;
    c.fwd = { std::sin(y) * std::cos(p), std::sin(p), std::cos(y) * std::cos(p) };
    c.right = { std::cos(y), 0.0, -std::sin(y) };
    c.up = { -std::sin(y) * std::sin(p), std::cos(p), -std::cos(y) * std::sin(p) };
    return c;
}

const double kNear = 0.0500670671, kFar = 3100.0; // the game's (dsr_dlaa.log cb0[8])
const double kTanY = 0.5773502692;                 // 60 degree vertical fov

// camera-relative world -> clip
M4 ViewProj(const Camera& c, double aspect)
{
    double tx = kTanY * aspect, A = kFar / (kFar - kNear), B = -kFar * kNear / (kFar - kNear);
    return { c.right.x / tx, c.right.y / tx, c.right.z / tx, 0.0, c.up.x / kTanY, c.up.y / kTanY, c.up.z / kTanY,
        0.0, A * c.fwd.x, A * c.fwd.y, A * c.fwd.z, B, c.fwd.x, c.fwd.y, c.fwd.z, 0.0 };
}

// ---------------------------------------------------------------------------------------------------------------
// the game's $Globals (cb0) and our TaaParams (cb1)

struct GameCb
{
    float f[80][4] = {};
};

void FillGameCb(GameCb& cb, UINT w, UINT h, const Camera& cur, const Camera& prev, float velGain)
{
    double aspect = double(w) / h;
    float c8[4] = { float(kNear), float(kFar), float(-(kFar - kNear)), float(kFar * kNear) };
    std::memcpy(cb.f[8], c8, 16);
    float c12[4] = { float(w), float(h), 1.0f / w, 1.0f / h };
    std::memcpy(cb.f[12], c12, 16);
    cb.f[56][0] = velGain;
    cb.f[57][0] = float(w) / 32.0f;
    cb.f[57][1] = float(h) / 32.0f;
    cb.f[57][2] = 0.02f;
    M4 inv = Inverse(ViewProj(cur, aspect));
    M4 pv = ViewProj(prev, aspect);
    for (int i = 0; i < 16; ++i)
    {
        cb.f[58 + i / 4][i % 4] = float(inv[i]);
        cb.f[74 + i / 4][i % 4] = float(pv[i]);
    }
    V3 d = cur.pos - prev.pos;
    cb.f[78][0] = float(d.x);
    cb.f[78][1] = float(d.y);
    cb.f[78][2] = float(d.z);
    cb.f[78][3] = 1.0f;
}

struct TaaParams
{
    float Size[4];
    float Jitter[4];
    float ObjMotionJitterUv[4];
    float P0[4]; // CurrentWeightMin, CurrentWeightMax, ClipGamma, HistorySharpness
    float P1[4]; // Reset, AntiFlicker, t4IsPrevO1, Debug
    float P2[4]; // frame, phases
    float P3[4]; // VelRefPx, LockStrength, Reactive, JitterWeight (0 = default, < 0 = off)
    float P4[4]; // SpatialFallback, KernelSharp, ClipGammaMotion, DisoccTol
    float P5[4]; // LockFrames, LockMaxVelPx, FrameScale
};

struct SceneCb
{
    float CamPos[4], CamRight[4], CamUp[4], CamFwd[4];
    float PrevPos[4], PrevRight[4], PrevUp[4], PrevFwd[4];
    float Size[4], Jitter[4], ObjCur[4], ObjPrev[4];
    float BakedJitterUv[4];
};

void Put(float* d, V3 v, double w)
{
    d[0] = float(v.x);
    d[1] = float(v.y);
    d[2] = float(v.z);
    d[3] = float(w);
}

// ---------------------------------------------------------------------------------------------------------------
// programs

struct Programs
{
    ComPtr<ID3D11VertexShader> vs;          // shipped FRPG_Fil_ResolveTAA.vpo
    ComPtr<ID3D11PixelShader> shipped, port, resolve;
    ComPtr<ID3D11VertexShader> sceneVs;
    ComPtr<ID3D11PixelShader> sceneFrame, sceneRef, toFloat;
    bool ok = false;
};

const char kToFloat[] = R"(
Texture2D<float4> T : register(t0);
float4 main(float4 p : SV_Position) : SV_Target { return T.Load(int3(p.xy, 0)); }
)";

bool LoadPrograms(Gpu& g, Programs& pr)
{
    fs::path fpo = FindShipped("FRPG_Fil_ResolveTAA.fpo"), vpo = FindShipped("FRPG_Fil_ResolveTAA.vpo");
    if (fpo.empty() || vpo.empty())
    {
        std::printf("shipped FRPG_Fil_ResolveTAA.fpo/.vpo not found above %s\n", kRepo.string().c_str());
        return false;
    }
    auto f = ReadBytes(fpo), v = ReadBytes(vpo);
    g.dev->CreatePixelShader(f.data(), f.size(), nullptr, &pr.shipped);
    g.dev->CreateVertexShader(v.data(), v.size(), nullptr, &pr.vs);
    auto port = Compile(kHere / "vanilla_port.hlsl", "main", "ps_5_0");
    auto res = Compile(g_resolveSrc.empty() ? kRepo / "shaders" / "taa" / "taa_resolve.hlsl" : g_resolveSrc, "main",
        "ps_5_0", g_defs);
    auto svs = Compile(kHere / "scene.hlsl", "FullscreenVS", "vs_5_0");
    auto sf = Compile(kHere / "scene.hlsl", "FrameMain", "ps_5_0");
    auto sr = Compile(kHere / "scene.hlsl", "RefMain", "ps_5_0");
    ComPtr<ID3DBlob> tf, err;
    D3DCompile(kToFloat, sizeof(kToFloat) - 1, "tofloat", nullptr, nullptr, "main", "ps_5_0", 0, 0, &tf, &err);
    if (!port || !res || !svs || !sf || !sr || !tf || !pr.shipped || !pr.vs)
        return false;
    g.dev->CreatePixelShader(port->GetBufferPointer(), port->GetBufferSize(), nullptr, &pr.port);
    g.dev->CreatePixelShader(res->GetBufferPointer(), res->GetBufferSize(), nullptr, &pr.resolve);
    g.dev->CreateVertexShader(svs->GetBufferPointer(), svs->GetBufferSize(), nullptr, &pr.sceneVs);
    g.dev->CreatePixelShader(sf->GetBufferPointer(), sf->GetBufferSize(), nullptr, &pr.sceneFrame);
    g.dev->CreatePixelShader(sr->GetBufferPointer(), sr->GetBufferSize(), nullptr, &pr.sceneRef);
    g.dev->CreatePixelShader(tf->GetBufferPointer(), tf->GetBufferSize(), nullptr, &pr.toFloat);
    pr.ok = true;
    return true;
}

void Viewport(Gpu& g, UINT w, UINT h)
{
    D3D11_VIEWPORT vp = { 0, 0, float(w), float(h), 0, 1 };
    g.ctx->RSSetViewports(1, &vp);
}

// The TAA draw as the game issues it: shipped VS, Draw(4,0) strip, t0..t5, s0..s4, b0, b1, two or three RTVs.
struct ResolveInputs
{
    ID3D11ShaderResourceView* t[6] = {};
    ID3D11Buffer* cb0 = nullptr;
    ID3D11Buffer* cb1 = nullptr;
};

void DrawResolve(Gpu& g, Programs& pr, ID3D11PixelShader* ps, const ResolveInputs& in, ID3D11RenderTargetView* o0,
    ID3D11RenderTargetView* o1, ID3D11RenderTargetView* o2, UINT w, UINT h)
{
    ID3D11ShaderResourceView* nulls[6] = {};
    g.ctx->PSSetShaderResources(0, 6, nulls);
    ID3D11RenderTargetView* rtv[3] = { o0, o1, o2 };
    g.ctx->OMSetRenderTargets(o2 ? 3 : 2, rtv, nullptr);
    Viewport(g, w, h);
    g.ctx->IASetInputLayout(nullptr);
    g.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g.ctx->VSSetShader(pr.vs.Get(), nullptr, 0);
    g.ctx->PSSetShader(ps, nullptr, 0);
    ID3D11SamplerState* s[5] = { g.linear.Get(), g.linear.Get(), g.point.Get(), g.point.Get(), g.point.Get() };
    g.ctx->PSSetSamplers(0, 5, s);
    g.ctx->PSSetShaderResources(0, 6, in.t);
    ID3D11Buffer* cbs[2] = { in.cb0, in.cb1 };
    g.ctx->PSSetConstantBuffers(0, 2, cbs);
    g.ctx->Draw(4, 0);
    g.ctx->PSSetShaderResources(0, 6, nulls);
    g.ctx->OMSetRenderTargets(0, nullptr, nullptr);
}

std::vector<float> ToFloat(Gpu& g, Programs& pr, const Tex& src, Tex& scratch)
{
    if (!scratch.tex || scratch.w != src.w || scratch.h != src.h)
        scratch = MakeTex(g, src.w, src.h, DXGI_FORMAT_R32G32B32A32_FLOAT);
    ID3D11RenderTargetView* rtv = scratch.rtv.Get();
    g.ctx->OMSetRenderTargets(1, &rtv, nullptr);
    Viewport(g, src.w, src.h);
    g.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g.ctx->VSSetShader(pr.sceneVs.Get(), nullptr, 0);
    g.ctx->PSSetShader(pr.toFloat.Get(), nullptr, 0);
    ID3D11ShaderResourceView* srv = src.srv.Get();
    g.ctx->PSSetShaderResources(0, 1, &srv);
    g.ctx->Draw(4, 0);
    ID3D11ShaderResourceView* nul = nullptr;
    g.ctx->PSSetShaderResources(0, 1, &nul);
    g.ctx->OMSetRenderTargets(0, nullptr, nullptr);
    auto raw = ReadRaw(g, scratch, 16);
    std::vector<float> out(raw.size() / 4);
    std::memcpy(out.data(), raw.data(), raw.size());
    return out;
}

uint16_t ToHalf(float f)
{
    uint32_t x;
    std::memcpy(&x, &f, 4);
    uint32_t s = (x >> 16) & 0x8000, e = (x >> 23) & 0xff, m = x & 0x7fffff;
    if (e == 255)
        return uint16_t(s | 0x7c00 | (m ? 0x200 : 0));
    int ne = int(e) - 127 + 15;
    if (ne >= 31)
        return uint16_t(s | 0x7c00);
    if (ne <= 0)
        return uint16_t(s | (ne < -10 ? 0 : ((m | 0x800000) >> (1 - ne + 13))));
    return uint16_t(s | (ne << 10) | (m >> 13));
}

// R11G11B10: 6/6/5-bit mantissa, 5-bit exponent, no sign
uint32_t PackFloat11(float f, int mbits)
{
    if (!(f > 0.0f))
        return 0;
    if (std::isinf(f))
        return 0x1fu << mbits;
    int e;
    float m = std::frexp(f, &e); // f = m * 2^e, m in [0.5, 1)
    int be = e - 1 + 15;
    if (be >= 31)
        return (0x1eu << mbits) | ((1u << mbits) - 1);
    if (be <= 0)
        return uint32_t(std::ldexp(f, 14 + mbits)) & ((1u << mbits) - 1);
    uint32_t mant = uint32_t((m * 2.0f - 1.0f) * (1 << mbits));
    return (uint32_t(be) << mbits) | mant;
}
uint32_t PackR11G11B10(float r, float g, float b)
{
    return PackFloat11(r, 6) | (PackFloat11(g, 6) << 11) | (PackFloat11(b, 5) << 22);
}

// ---------------------------------------------------------------------------------------------------------------
// check 1: byte exactness against the shipped program

bool ExactTest(Gpu& g, Programs& pr, UINT w, UINT h, uint32_t seed, DXGI_FORMAT o1Fmt, bool& o1Resolve,
    bool staticCam = false)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> u(0.0f, 1.0f);
    std::vector<uint32_t> col(size_t(w) * h), hist(size_t(w) * h);
    std::vector<uint16_t> mot(size_t(w) * h * 2), prevO1(size_t(w) * h * 2), hist16(size_t(w) * h * 4);
    std::vector<uint32_t> depth(size_t(w) * h);
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x)
        {
            size_t i = size_t(y) * w + x;
            auto hdr = [&]() { float v = u(rng); return v < 0.02f ? v * 2000.0f : v * v * 3.0f; };
            col[i] = PackR11G11B10(hdr(), hdr(), hdr());
            hist[i] = PackR11G11B10(hdr(), hdr(), hdr());
            for (int c = 0; c < 4; ++c)
                hist16[i * 4 + c] = ToHalf(c < 3 ? hdr() : u(rng));
            // 4x4 blocks share the object flag so the uniform-flag rule fires
            std::mt19937 blk(seed * 7919u + (y / 4) * 4099u + (x / 4));
            bool obj = (blk() % 3) == 0;
            mot[i * 2] = ToHalf(obj && !staticCam ? (u(rng) - 0.5f) * 0.05f : 1.0f + u(rng));
            mot[i * 2 + 1] = ToHalf((u(rng) - 0.5f) * 0.05f);
            prevO1[i * 2] = ToHalf(u(rng) * 50.0f);
            prevO1[i * 2 + 1] = ToHalf((u(rng) < 0.3f ? -1.0f : 1.0f) * (0.1f + u(rng) * 200.0f));
            depth[i] = uint32_t((0.9f + 0.1f * std::pow(u(rng), 0.2f)) * 16777215.0f) & 0xffffff;
        }
    Tex t0 = MakeTex(g, w, h, DXGI_FORMAT_R11G11B10_FLOAT, col.data(), w * 4);
    Tex t1 = MakeTex(g, w, h, DXGI_FORMAT_R11G11B10_FLOAT, hist.data(), w * 4);
    Tex t3 = MakeTex(g, w, h, DXGI_FORMAT_R16G16_FLOAT, mot.data(), w * 4);
    Tex t4 = MakeTex(g, w, h, DXGI_FORMAT_R16G16_FLOAT, prevO1.data(), w * 4);
    Tex t5 = MakeTex(g, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, hist16.data(), w * 8);
    // depth: R24G8 typeless cannot take initial data with DS binding on every driver; upload through UpdateSubresource
    Tex t2 = MakeTex(g, w, h, DXGI_FORMAT_R24G8_TYPELESS);
    {
        // a depth texture cannot be UpdateSubresource'd either; write it with a full-screen SV_Depth pass from R32F
        std::vector<float> df(depth.size());
        for (size_t i = 0; i < depth.size(); ++i)
            df[i] = float(depth[i]) / 16777215.0f;
        D3D11_TEXTURE2D_DESC d = {};
        d.Width = w;
        d.Height = h;
        d.MipLevels = d.ArraySize = 1;
        d.SampleDesc.Count = 1;
        d.Format = DXGI_FORMAT_R32_FLOAT;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA sd = { df.data(), w * 4, 0 };
        ComPtr<ID3D11Texture2D> src;
        ComPtr<ID3D11ShaderResourceView> srcv;
        g.dev->CreateTexture2D(&d, &sd, &src);
        g.dev->CreateShaderResourceView(src.Get(), nullptr, &srcv);
        static const char kDepthCopy[] = R"(
Texture2D<float> T : register(t0);
float main(float4 p : SV_Position) : SV_Depth { return T.Load(int3(p.xy, 0)); })";
        ComPtr<ID3DBlob> b, e;
        D3DCompile(kDepthCopy, sizeof(kDepthCopy) - 1, "dc", nullptr, nullptr, "main", "ps_5_0", 0, 0, &b, &e);
        ComPtr<ID3D11PixelShader> ps;
        g.dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &ps);
        D3D11_DEPTH_STENCIL_DESC dd = {};
        dd.DepthEnable = TRUE;
        dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
        ComPtr<ID3D11DepthStencilState> ds;
        g.dev->CreateDepthStencilState(&dd, &ds);
        g.ctx->OMSetDepthStencilState(ds.Get(), 0);
        g.ctx->OMSetRenderTargets(0, nullptr, t2.dsv.Get());
        Viewport(g, w, h);
        g.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        g.ctx->VSSetShader(pr.sceneVs.Get(), nullptr, 0);
        g.ctx->PSSetShader(ps.Get(), nullptr, 0);
        g.ctx->PSSetShaderResources(0, 1, srcv.GetAddressOf());
        g.ctx->Draw(4, 0);
        ID3D11ShaderResourceView* nul = nullptr;
        g.ctx->PSSetShaderResources(0, 1, &nul);
        g.ctx->OMSetRenderTargets(0, nullptr, nullptr);
        g.ctx->OMSetDepthStencilState(nullptr, 0);
    }

    // cb0: the log's real rows ([8], [58..61], [78]); [74..77] logged as NaN, so a camera built here
    GameCb cb;
    Camera cur = CameraAt({ 0, 0, 0 }, 10.0, -5.0), prev = CameraAt({ 0.05, 0.01, -0.03 }, 9.2, -5.3);
    FillGameCb(cb, w, h, cur, prev, 1.0f + 3.0f * u(rng));
    static const float k928[16] = { -0.0574468672f, 8.70495205e-06f, 0.0f, 0.996629536f, 0.0f, 0.393910497f, 0.0f,
        -2.2173539e-05f, -0.697925031f, -7.16512773e-07f, -0.0f, -0.082033515f, 0.0f, 0.0f, -19.9728889f,
        19.9732113f };
    std::memcpy(cb.f[58], k928, 64);
    float c8[4] = { 0.0500670671f, 3100.0f, -3099.94995f, 155.207901f };
    std::memcpy(cb.f[8], c8, 16);
    float c78[4] = { -31.9435158f, 14.866334f, -95.5957718f, 1.0f };
    std::memcpy(cb.f[78], c78, 16);
    if (staticCam)
    {
        // zero-velocity regime (static camera, no object motion): previous view-projection = inverse of the
        // logged clip->world rows, no camera delta. o1.x then sits near the R16F overflow (65504 vs +inf), where
        // the last bit of the velocity decides the result.
        M4 m;
        for (int i = 0; i < 16; ++i)
            m[i] = k928[i];
        M4 pv = Inverse(m);
        for (int i = 0; i < 16; ++i)
            cb.f[74 + i / 4][i % 4] = float(pv[i]);
        cb.f[78][0] = cb.f[78][1] = cb.f[78][2] = 0.0f;
    }
    auto cb0 = MakeCb(g, sizeof(GameCb));
    g.ctx->UpdateSubresource(cb0.Get(), 0, nullptr, &cb, 0, 0);
    TaaParams tp = {};
    tp.Size[0] = float(w);
    tp.Size[1] = float(h);
    tp.Size[2] = 1.0f / w;
    tp.Size[3] = 1.0f / h;
    tp.Jitter[0] = 0.25f;
    tp.Jitter[1] = -0.17f;
    tp.ObjMotionJitterUv[0] = -0.25f / w;
    tp.ObjMotionJitterUv[1] = 0.17f / h;
    float p0[4] = { 0.06f, 0.25f, 1.0f, 0.5f }, p1[4] = { 0, 0.5f, 1, 0 };
    std::memcpy(tp.P0, p0, 16);
    std::memcpy(tp.P1, p1, 16);
    auto cb1 = MakeCb(g, sizeof(TaaParams));
    g.ctx->UpdateSubresource(cb1.Get(), 0, nullptr, &tp, 0, 0);

    Tex a0 = MakeTex(g, w, h, DXGI_FORMAT_R11G11B10_FLOAT), a1 = MakeTex(g, w, h, o1Fmt);
    Tex b0 = MakeTex(g, w, h, DXGI_FORMAT_R11G11B10_FLOAT), b1 = MakeTex(g, w, h, o1Fmt);
    Tex c0 = MakeTex(g, w, h, DXGI_FORMAT_R11G11B10_FLOAT), c1 = MakeTex(g, w, h, o1Fmt);
    Tex c2 = MakeTex(g, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT);
    ResolveInputs in;
    in.t[0] = t0.srv.Get();
    in.t[1] = t1.srv.Get();
    in.t[2] = t2.srv.Get();
    in.t[3] = t3.srv.Get();
    in.t[4] = t4.srv.Get();
    in.t[5] = t5.srv.Get();
    in.cb0 = cb0.Get();
    in.cb1 = cb1.Get();
    DrawResolve(g, pr, pr.shipped.Get(), in, a0.rtv.Get(), a1.rtv.Get(), nullptr, w, h);
    DrawResolve(g, pr, pr.port.Get(), in, b0.rtv.Get(), b1.rtv.Get(), nullptr, w, h);
    DrawResolve(g, pr, pr.resolve.Get(), in, c0.rtv.Get(), c1.rtv.Get(), c2.rtv.Get(), w, h);
    UINT o1b = o1Fmt == DXGI_FORMAT_R16G16_FLOAT ? 4 : 8;
    auto ra0 = ReadRaw(g, a0, 4), rb0 = ReadRaw(g, b0, 4), ra1 = ReadRaw(g, a1, o1b), rb1 = ReadRaw(g, b1, o1b),
         rc1 = ReadRaw(g, c1, o1b);
    size_t d0 = 0, d1 = 0, dc = 0;
    for (size_t i = 0; i < ra0.size(); i += 4)
        d0 += std::memcmp(&ra0[i], &rb0[i], 4) != 0;
    for (size_t i = 0; i < ra1.size(); i += o1b)
    {
        d1 += std::memcmp(&ra1[i], &rb1[i], o1b) != 0;
        dc += std::memcmp(&ra1[i], &rc1[i], o1b) != 0;
    }
    if (o1b == 4)
    {
        size_t nMax = 0, nInf = 0;
        for (size_t i = 0; i < ra1.size(); i += 4)
        {
            uint16_t x;
            std::memcpy(&x, &ra1[i], 2);
            nMax += x == 0x7bff;
            nInf += x == 0x7c00;
        }
        std::printf("    o1.x shipped: %zu at 65504, %zu at +inf\n", nMax, nInf);
    }
    std::printf("    %ux%u seed %u%s o1 %s: port o0 diff %zu px, port o1 diff %zu px, resolve o1 diff %zu px\n", w, h,
        seed, staticCam ? " static" : "", o1b == 4 ? "R16G16F" : "R32G32F", d0, d1, dc);
    o1Resolve = dc == 0;
    return d0 == 0 && d1 == 0;
}

// ---------------------------------------------------------------------------------------------------------------
// scenes

enum Scene { kEdge, kWirePan, kMoire, kMoving, kDisocclusion, kTurn, kParticles, kSparkles, kEmbers, kEmbersPan,
    kSceneCount };
const char* kSceneNames[] = { "edge", "wire-pan", "moire", "moving", "disocc", "turn", "particles", "sparkles", "embers",
    "embers-pan" };

struct SceneState
{
    Camera cam;
    V3 obj{ 0, 0, 0 };
};

SceneState SceneAt(int scene, int t)
{
    SceneState s;
    switch (scene)
    {
    case kWirePan: s.cam = CameraAt({ 0.0024 * t, 0, 0 }, 0, 0); break;
    case kMoire: s.cam = CameraAt({ 0, 0, 0.02 * t }, 0, -8); break;
    case kMoving:
        s.cam = CameraAt({ 0.02 * t, 0, 0 }, 0, 0);
        s.obj = { 2.0 - 0.06 * t, 0, 0 };
        break;
    case kDisocclusion: s.cam = CameraAt({ -1.0 + 0.03 * t, 0, 0 }, 0, 0); break;
    case kTurn: s.cam = CameraAt({ 0, 0, 0 }, 1.5 * t, 0); break;
    case kSparkles: s.cam = CameraAt({ 0, 0, 0 }, 0, -12); break;
    case kEmbersPan: s.cam = CameraAt({ 0.006 * t, 0, 0 }, 0, 0); break; // ~0.4 px/frame on the wall
    default: s.cam = CameraAt({ 0, 0, 0 }, 0, 0); break;
    }
    return s;
}

struct SceneTargets
{
    Tex colour, depth, motion, ref;
};

ComPtr<ID3D11DepthStencilState> g_depthAlways;

void RenderScene(Gpu& g, Programs& pr, SceneTargets& st, ID3D11Buffer* scb, int scene, int t, double jx, double jy,
    bool reference, int refN)
{
    UINT w = st.colour.w, h = st.colour.h;
    SceneState cur = SceneAt(scene, t), prev = SceneAt(scene, t - 1);
    double tx = kTanY * double(w) / h;
    SceneCb c = {};
    Put(c.CamPos, cur.cam.pos, scene);
    Put(c.CamRight, cur.cam.right, tx);
    Put(c.CamUp, cur.cam.up, kTanY);
    Put(c.CamFwd, cur.cam.fwd, t);
    Put(c.PrevPos, prev.cam.pos, 0);
    Put(c.PrevRight, prev.cam.right, tx);
    Put(c.PrevUp, prev.cam.up, kTanY);
    Put(c.PrevFwd, prev.cam.fwd, 0);
    c.Size[0] = float(w);
    c.Size[1] = float(h);
    c.Size[2] = 1.0f / w;
    c.Size[3] = 1.0f / h;
    // the patch moves geometry by +J px, so the sample at the pixel centre shows the scene at centre - J
    c.Jitter[0] = float(-jx);
    c.Jitter[1] = float(-jy);
    c.Jitter[2] = float(kNear);
    c.Jitter[3] = float(kFar);
    Put(c.ObjCur, cur.obj, reference ? refN : 0);
    Put(c.ObjPrev, prev.obj, 0);
    // object vectors carry the current jitter (contract 1.1, assumed): curr_jittered - prev
    c.BakedJitterUv[0] = float(jx / w);
    c.BakedJitterUv[1] = float(jy / h);
    g.ctx->UpdateSubresource(scb, 0, nullptr, &c, 0, 0);
    Viewport(g, w, h);
    g.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g.ctx->VSSetShader(pr.sceneVs.Get(), nullptr, 0);
    g.ctx->PSSetConstantBuffers(0, 1, &scb);
    if (reference)
    {
        ID3D11RenderTargetView* r = st.ref.rtv.Get();
        g.ctx->OMSetRenderTargets(1, &r, nullptr);
        g.ctx->PSSetShader(pr.sceneRef.Get(), nullptr, 0);
    }
    else
    {
        ID3D11RenderTargetView* r[2] = { st.colour.rtv.Get(), st.motion.rtv.Get() };
        g.ctx->OMSetRenderTargets(2, r, st.depth.dsv.Get());
        g.ctx->OMSetDepthStencilState(g_depthAlways.Get(), 0);
        g.ctx->PSSetShader(pr.sceneFrame.Get(), nullptr, 0);
    }
    g.ctx->Draw(4, 0);
    g.ctx->OMSetRenderTargets(0, nullptr, nullptr);
    g.ctx->OMSetDepthStencilState(nullptr, 0);
}

// ---------------------------------------------------------------------------------------------------------------
// candidates

enum Kind { kShipped, kPort, kResolve };

struct Candidate
{
    std::string name;
    Kind kind;
    bool jitter;
    float p0[4], p1[4], p3[4], p4[4], p5[4];
};

Candidate NewDefault(const std::string& name)
{
    // recommended set: contract defaults with HistorySharpness 1 (sweep: full Catmull-Rom wins everywhere)
    return { name, kResolve, true, { 0.06f, 0.25f, 1.0f, 1.0f }, { 0, 0.5f, 1, 0 }, {}, {}, {} };
}

struct CandState
{
    Tex o0, o1, hist[2]; // vanilla: hist = R11G11B10 previous o0; new: RGBA16F
    int parity = 0;
};

struct Metrics
{
    double se = 0, n = 0;               // display-space squared error
    double ssim = 0, ssimN = 0;
    double flick = 0, flickN = 0;       // temporal derivative error
    double ghost = 0, ghostN = 0;       // trail behind dynamic content
    double rise = 0, riseN = 0;         // edge 10-90 rise (px)
    double refRise = 0;
    double edgeErrFirst = -1, edgeErrLast = 0;
    // ember trail: positive display-luma excess over the reference on pixels the reference left 1..32 frames ago,
    // more than 2 px away from any current dynamic coverage (so the AA of the ember itself is not counted)
    double trailAge[33] = {}, trailAgeN[33] = {};
    double trailPx = 0, trailE = 0, trailFrames = 0; // pixels with excess > 0.02, summed excess, per frame
    double dynErr = 0, dynN = 0;                     // signed error on fully covered dynamic pixels (dimming < 0)
    size_t bad = 0;                     // NaN / inf / negative
    double psnr() const { return n > 0 ? 10.0 * std::log10(1.0 / std::max(se / n, 1e-12)) : 0.0; }
};

inline float Disp(float x) { return std::pow(std::max(x, 0.0f) / (1.0f + std::max(x, 0.0f)), 1.0f / 2.2f); }

void DisplayLuma(const std::vector<float>& rgba, std::vector<float>& outRgb, std::vector<float>& outY)
{
    size_t n = rgba.size() / 4;
    outRgb.resize(n * 3);
    outY.resize(n);
    for (size_t i = 0; i < n; ++i)
    {
        float r = Disp(rgba[i * 4]), gg = Disp(rgba[i * 4 + 1]), b = Disp(rgba[i * 4 + 2]);
        outRgb[i * 3] = r;
        outRgb[i * 3 + 1] = gg;
        outRgb[i * 3 + 2] = b;
        outY[i] = 0.2126f * r + 0.7152f * gg + 0.0722f * b;
    }
}

double Ssim(const std::vector<float>& a, const std::vector<float>& b, UINT w, UINT h)
{
    const double c1 = 0.0001, c2 = 0.0009;
    double s = 0;
    int n = 0;
    for (UINT by = 0; by + 8 <= h; by += 8)
        for (UINT bx = 0; bx + 8 <= w; bx += 8)
        {
            double ma = 0, mb = 0, va = 0, vb = 0, cv = 0;
            for (UINT y = 0; y < 8; ++y)
                for (UINT x = 0; x < 8; ++x)
                {
                    size_t i = size_t(by + y) * w + bx + x;
                    ma += a[i];
                    mb += b[i];
                }
            ma /= 64;
            mb /= 64;
            for (UINT y = 0; y < 8; ++y)
                for (UINT x = 0; x < 8; ++x)
                {
                    size_t i = size_t(by + y) * w + bx + x;
                    va += (a[i] - ma) * (a[i] - ma);
                    vb += (b[i] - mb) * (b[i] - mb);
                    cv += (a[i] - ma) * (b[i] - mb);
                }
            va /= 63;
            vb /= 63;
            cv /= 63;
            s += ((2 * ma * mb + c1) * (2 * cv + c2)) / ((ma * ma + mb * mb + c1) * (va + vb + c2));
            ++n;
        }
    return n ? s / n : 0;
}

// slanted edge (scene kEdge, static camera at the origin): x_edge(y) = W/2 + 0.0875 (H/2 - y), rows 10..40 %
double EdgeRise(const std::vector<float>& y, UINT w, UINT h)
{
    const int bins = 80; // 0.1 px over +-4 px
    std::vector<double> sum(bins, 0), cnt(bins, 0);
    double cosA = 1.0 / std::sqrt(1.0 + 0.0875 * 0.0875);
    for (UINT py = UINT(h * 0.1); py < UINT(h * 0.4); ++py)
    {
        double xe = w * 0.5 + 0.0875 * (h * 0.5 - (py + 0.5));
        for (int px = int(xe) - 6; px <= int(xe) + 6; ++px)
        {
            double d = ((px + 0.5) - xe) * cosA;
            int b = int(std::floor((d + 4.0) * 10.0));
            if (b >= 0 && b < bins && px >= 0 && px < int(w))
            {
                sum[b] += y[size_t(py) * w + px];
                cnt[b] += 1;
            }
        }
    }
    std::vector<double> esf(bins);
    for (int b = 0; b < bins; ++b)
        esf[b] = cnt[b] > 0 ? sum[b] / cnt[b] : (b ? esf[b - 1] : 0);
    double lo = esf[2], hi = esf[bins - 3];
    auto cross = [&](double f) {
        double target = lo + f * (hi - lo);
        for (int b = 1; b < bins; ++b)
            if ((esf[b - 1] - target) * (esf[b] - target) <= 0 && esf[b] != esf[b - 1])
                return (b - 1 + (target - esf[b - 1]) / (esf[b] - esf[b - 1])) * 0.1 - 4.0;
        return 0.0;
    };
    return std::fabs(cross(0.9) - cross(0.1));
}

struct RunConfig
{
    UINT w = 1920, h = 1080;
    int frames = 64, warm = 24, refN = 8;
    int jitterPhases = 8;
    float velGain = 1.0f;
};

// Runs every candidate in lockstep over one scene (same inputs every frame), accumulates the metrics.
void RunScene(Gpu& g, Programs& pr, const RunConfig& rc, int scene, std::vector<Candidate>& cands,
    std::vector<Metrics>& out)
{
    UINT w = rc.w, h = rc.h;
    SceneTargets st;
    st.colour = MakeTex(g, w, h, DXGI_FORMAT_R11G11B10_FLOAT);
    st.depth = MakeTex(g, w, h, DXGI_FORMAT_R24G8_TYPELESS);
    st.motion = MakeTex(g, w, h, DXGI_FORMAT_R16G16_FLOAT);
    st.ref = MakeTex(g, w, h, DXGI_FORMAT_R32G32B32A32_FLOAT);
    Tex prevO1[2] = { MakeTex(g, w, h, DXGI_FORMAT_R16G16_FLOAT), MakeTex(g, w, h, DXGI_FORMAT_R16G16_FLOAT) };
    Tex scratch;
    auto scb = MakeCb(g, sizeof(SceneCb));
    auto cb0 = MakeCb(g, sizeof(GameCb));
    auto cb1 = MakeCb(g, sizeof(TaaParams));
    std::vector<CandState> cs(cands.size());
    for (size_t c = 0; c < cands.size(); ++c)
    {
        bool ours = cands[c].kind == kResolve;
        DXGI_FORMAT hf = ours ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R11G11B10_FLOAT;
        cs[c].o0 = MakeTex(g, w, h, DXGI_FORMAT_R11G11B10_FLOAT);
        cs[c].o1 = MakeTex(g, w, h, DXGI_FORMAT_R16G16_FLOAT);
        cs[c].hist[0] = MakeTex(g, w, h, hf);
        cs[c].hist[1] = MakeTex(g, w, h, hf);
    }
    out.assign(cands.size(), Metrics{});
    std::vector<std::vector<float>> prevOutY(cands.size());
    std::vector<float> refRgb, refY, prevRefY, oRgb, oY;
    std::vector<int> lastDyn(size_t(w) * h, -1000);
    std::vector<uint8_t> near2;
    std::vector<double> riseAcc(cands.size(), 0.0);
    double refRiseAcc = 0;
    int riseFrames = 0;

    for (int t = 0; t < rc.frames; ++t)
    {
        SceneState cur = SceneAt(scene, t), prev = SceneAt(scene, t - 1);
        uint32_t phase = uint32_t(t % rc.jitterPhases) + 1;
        double jx = Halton(phase, 2) - 0.5, jy = Halton(phase, 3) - 0.5;
        GameCb gcb;
        FillGameCb(gcb, w, h, cur.cam, prev.cam, rc.velGain);
        g.ctx->UpdateSubresource(cb0.Get(), 0, nullptr, &gcb, 0, 0);
        RenderScene(g, pr, st, scb.Get(), scene, t, 0, 0, true, rc.refN);
        auto ref = ToFloat(g, pr, st.ref, scratch);
        DisplayLuma(ref, refRgb, refY);
        for (size_t i = 0; i < lastDyn.size(); ++i)
            if (ref[i * 4 + 3] > 0.05f)
                lastDyn[i] = t;
        // current dynamic coverage dilated by 2 px (separable max)
        {
            std::vector<uint8_t> row(size_t(w) * h, 0);
            for (UINT y = 0; y < h; ++y)
                for (UINT x = 0; x < w; ++x)
                {
                    uint8_t m = 0;
                    for (int dx = -2; dx <= 2 && !m; ++dx)
                    {
                        int xx = int(x) + dx;
                        if (xx >= 0 && xx < int(w) && ref[(size_t(y) * w + xx) * 4 + 3] > 0.01f)
                            m = 1;
                    }
                    row[size_t(y) * w + x] = m;
                }
            near2.assign(size_t(w) * h, 0);
            for (UINT y = 0; y < h; ++y)
                for (UINT x = 0; x < w; ++x)
                {
                    uint8_t m = 0;
                    for (int dy = -2; dy <= 2 && !m; ++dy)
                    {
                        int yy = int(y) + dy;
                        if (yy >= 0 && yy < int(h) && row[size_t(yy) * w + x])
                            m = 1;
                    }
                    near2[size_t(y) * w + x] = m;
                }
        }

        // inputs: jittered and unjittered sets (vanilla today runs without jitter)
        for (int pass = 0; pass < 2; ++pass)
        {
            bool jit = pass == 1;
            bool any = false;
            for (auto& c : cands)
                any |= c.jitter == jit;
            if (!any)
                continue;
            RenderScene(g, pr, st, scb.Get(), scene, t, jit ? jx : 0, jit ? jy : 0, false, 0);
            for (size_t c = 0; c < cands.size(); ++c)
            {
                if (cands[c].jitter != jit)
                    continue;
                auto& s = cs[c];
                TaaParams tp = {};
                tp.Size[0] = float(w);
                tp.Size[1] = float(h);
                tp.Size[2] = 1.0f / w;
                tp.Size[3] = 1.0f / h;
                if (jit)
                {
                    uint32_t pp = uint32_t((t + rc.jitterPhases - 1) % rc.jitterPhases) + 1;
                    tp.Jitter[0] = float(jx);
                    tp.Jitter[1] = float(jy);
                    tp.Jitter[2] = float(Halton(pp, 2) - 0.5);
                    tp.Jitter[3] = float(Halton(pp, 3) - 0.5);
                    tp.ObjMotionJitterUv[0] = float(-jx / w);
                    tp.ObjMotionJitterUv[1] = float(-jy / h);
                }
                std::memcpy(tp.P0, cands[c].p0, 16);
                std::memcpy(tp.P1, cands[c].p1, 16);
                std::memcpy(tp.P3, cands[c].p3, 16);
                std::memcpy(tp.P4, cands[c].p4, 16);
                std::memcpy(tp.P5, cands[c].p5, 16);
                tp.P1[0] = t == 0 ? 1.0f : 0.0f;
                tp.P2[0] = float(t);
                tp.P2[1] = float(rc.jitterPhases);
                g.ctx->UpdateSubresource(cb1.Get(), 0, nullptr, &tp, 0, 0);
                ResolveInputs in;
                in.t[0] = st.colour.srv.Get();
                in.t[2] = st.depth.srv.Get();
                in.t[3] = st.motion.srv.Get();
                in.t[4] = prevO1[t & 1].srv.Get();
                in.cb0 = cb0.Get();
                in.cb1 = cb1.Get();
                if (cands[c].kind == kResolve)
                {
                    in.t[1] = s.hist[s.parity].srv.Get(); // game history: not used by ours
                    in.t[5] = s.hist[s.parity].srv.Get();
                    DrawResolve(g, pr, pr.resolve.Get(), in, s.o0.rtv.Get(), s.o1.rtv.Get(),
                        s.hist[s.parity ^ 1].rtv.Get(), w, h);
                }
                else
                {
                    // the game's history always holds earlier frames: seed it with the first one (a black history
                    // would stay black at the border, where out-of-bounds loads keep 0 inside the clamp box)
                    if (t == 0)
                        g.ctx->CopyResource(s.hist[s.parity].tex.Get(), st.colour.tex.Get());
                    in.t[1] = s.hist[s.parity].srv.Get();
                    DrawResolve(g, pr, cands[c].kind == kShipped ? pr.shipped.Get() : pr.port.Get(), in,
                        s.hist[s.parity ^ 1].rtv.Get(), s.o1.rtv.Get(), nullptr, w, h);
                    g.ctx->CopyResource(s.o0.tex.Get(), s.hist[s.parity ^ 1].tex.Get());
                }
                s.parity ^= 1;
                if (c == 0 || cands[c].jitter != cands[0].jitter)
                {
                    // previous o1 for the next frame (identical for all candidates with the same inputs)
                }
                auto o = ToFloat(g, pr, s.o0, scratch);
                DisplayLuma(o, oRgb, oY);
                Metrics& m = out[c];
                for (size_t i = 0; i < o.size() / 4; ++i)
                    for (int k = 0; k < 3; ++k)
                        if (!std::isfinite(o[i * 4 + k]) || o[i * 4 + k] < 0)
                            ++m.bad;
                // edge convergence (scene edge): error in the band around the slanted edge
                if (scene == kEdge)
                {
                    double e = 0;
                    int n = 0;
                    for (UINT py = UINT(h * 0.1); py < UINT(h * 0.4); ++py)
                    {
                        double xe = w * 0.5 + 0.0875 * (h * 0.5 - (py + 0.5));
                        for (int px = int(xe) - 3; px <= int(xe) + 3; ++px)
                        {
                            size_t i = size_t(py) * w + px;
                            e += std::fabs(oY[i] - refY[i]);
                            ++n;
                        }
                    }
                    e /= n;
                    if (t == 1)
                        m.edgeErrFirst = e;
                    m.edgeErrLast = e;
                }
                if (t >= rc.warm)
                {
                    for (size_t i = 0; i < oRgb.size(); ++i)
                        m.se += double(oRgb[i] - refRgb[i]) * (oRgb[i] - refRgb[i]);
                    m.n += double(oRgb.size());
                    m.ssim += Ssim(oY, refY, w, h);
                    m.ssimN += 1;
                    if (!prevOutY[c].empty())
                    {
                        double f = 0;
                        for (size_t i = 0; i < oY.size(); ++i)
                            f += std::fabs((oY[i] - prevOutY[c][i]) - (refY[i] - prevRefY[i]));
                        m.flick += f / oY.size();
                        m.flickN += 1;
                    }
                    double gsum = 0, gn = 0;
                    for (size_t i = 0; i < oY.size(); ++i)
                    {
                        int age = t - lastDyn[i];
                        if (ref[i * 4 + 3] < 0.01f && age >= 1 && age <= 8)
                        {
                            gsum += std::fabs(oY[i] - refY[i]);
                            gn += 1;
                        }
                    }
                    m.ghost += gsum;
                    m.ghostN += gn;
                    double trPx = 0, te = 0;
                    for (size_t i = 0; i < oY.size(); ++i)
                    {
                        int age = t - lastDyn[i];
                        if (!near2[i] && age >= 1 && age <= 32)
                        {
                            double ex = std::max(0.0, double(oY[i]) - refY[i]);
                            m.trailAge[age] += ex;
                            m.trailAgeN[age] += 1;
                            te += ex;
                            trPx += ex > 0.02 ? 1.0 : 0.0;
                        }
                        if (ref[i * 4 + 3] > 0.99f)
                        {
                            m.dynErr += double(oY[i]) - refY[i];
                            m.dynN += 1;
                        }
                    }
                    m.trailPx += trPx;
                    m.trailE += te;
                    m.trailFrames += 1;
                    if (scene == kEdge)
                        riseAcc[c] += EdgeRise(oY, w, h);
                }
                if (g_dump && t == rc.frames * 5 / 8)
                    DumpPpm(std::string(kSceneNames[scene]) + "_" + cands[c].name, oRgb, w, h);
                prevOutY[c] = oY;
            }
            // previous o1 from the first candidate of this input set (o1 is input-only, byte-identical)
            for (size_t c = 0; c < cands.size(); ++c)
                if (cands[c].jitter == jit)
                {
                    g.ctx->CopyResource(prevO1[(t + 1) & 1].tex.Get(), cs[c].o1.tex.Get());
                    break;
                }
        }
        if (t >= rc.warm && scene == kEdge)
        {
            refRiseAcc += EdgeRise(refY, w, h);
            ++riseFrames;
        }
        if (g_dump && t == rc.frames * 5 / 8)
            DumpPpm(std::string(kSceneNames[scene]) + "_ref", refRgb, w, h);
        prevRefY = refY;
    }
    for (size_t c = 0; c < cands.size(); ++c)
        if (riseFrames)
        {
            out[c].rise = riseAcc[c] / riseFrames;
            out[c].riseN = 1;
            out[c].refRise = refRiseAcc / riseFrames;
        }
}

// ---------------------------------------------------------------------------------------------------------------
// timing: one fullscreen resolve, 100 draws per disjoint query, median of 7 rounds

double TimeResolve(Gpu& g, Programs& pr, ID3D11PixelShader* ps, bool ours, UINT w, UINT h)
{
    SceneTargets st;
    st.colour = MakeTex(g, w, h, DXGI_FORMAT_R11G11B10_FLOAT);
    st.depth = MakeTex(g, w, h, DXGI_FORMAT_R24G8_TYPELESS);
    st.motion = MakeTex(g, w, h, DXGI_FORMAT_R16G16_FLOAT);
    st.ref = MakeTex(g, w, h, DXGI_FORMAT_R32G32B32A32_FLOAT);
    auto scb = MakeCb(g, sizeof(SceneCb));
    RenderScene(g, pr, st, scb.Get(), kMoving, 20, 0.25, -0.17, false, 0);
    Tex o0 = MakeTex(g, w, h, DXGI_FORMAT_R11G11B10_FLOAT), o1 = MakeTex(g, w, h, DXGI_FORMAT_R16G16_FLOAT);
    Tex prevO1 = MakeTex(g, w, h, DXGI_FORMAT_R16G16_FLOAT);
    DXGI_FORMAT hf = ours ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R11G11B10_FLOAT;
    Tex hist[2] = { MakeTex(g, w, h, hf), MakeTex(g, w, h, hf) };
    GameCb gcb;
    SceneState cur = SceneAt(kMoving, 20), prev = SceneAt(kMoving, 19);
    FillGameCb(gcb, w, h, cur.cam, prev.cam, 1.0f);
    auto cb0 = MakeCb(g, sizeof(GameCb));
    g.ctx->UpdateSubresource(cb0.Get(), 0, nullptr, &gcb, 0, 0);
    TaaParams tp = {};
    tp.Size[0] = float(w);
    tp.Size[1] = float(h);
    tp.Size[2] = 1.0f / w;
    tp.Size[3] = 1.0f / h;
    float p0[4] = { 0.06f, 0.25f, 1.0f, 1.0f }, p1[4] = { 0, 0.5f, 1, 0 };
    std::memcpy(tp.P0, p0, 16);
    std::memcpy(tp.P1, p1, 16);
    auto cb1 = MakeCb(g, sizeof(TaaParams));
    g.ctx->UpdateSubresource(cb1.Get(), 0, nullptr, &tp, 0, 0);
    ResolveInputs in;
    in.t[0] = st.colour.srv.Get();
    in.t[2] = st.depth.srv.Get();
    in.t[3] = st.motion.srv.Get();
    in.t[4] = prevO1.srv.Get();
    in.cb0 = cb0.Get();
    in.cb1 = cb1.Get();

    D3D11_QUERY_DESC qd = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
    ComPtr<ID3D11Query> dis, q0, q1;
    g.dev->CreateQuery(&qd, &dis);
    qd.Query = D3D11_QUERY_TIMESTAMP;
    g.dev->CreateQuery(&qd, &q0);
    g.dev->CreateQuery(&qd, &q1);
    const int kDraws = 100;
    std::vector<double> rounds;
    for (int r = 0; r < 8; ++r)
    {
        g.ctx->Begin(dis.Get());
        g.ctx->End(q0.Get());
        for (int i = 0; i < kDraws; ++i)
        {
            int p = i & 1;
            in.t[1] = hist[p].srv.Get();
            in.t[5] = hist[p].srv.Get();
            if (ours)
                DrawResolve(g, pr, ps, in, o0.rtv.Get(), o1.rtv.Get(), hist[p ^ 1].rtv.Get(), w, h);
            else
                DrawResolve(g, pr, ps, in, hist[p ^ 1].rtv.Get(), o1.rtv.Get(), nullptr, w, h);
        }
        g.ctx->End(q1.Get());
        g.ctx->End(dis.Get());
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
        while (g.ctx->GetData(dis.Get(), &dj, sizeof(dj), 0) != S_OK)
            ;
        UINT64 a = 0, b = 0;
        while (g.ctx->GetData(q0.Get(), &a, sizeof(a), 0) != S_OK)
            ;
        while (g.ctx->GetData(q1.Get(), &b, sizeof(b), 0) != S_OK)
            ;
        if (r > 0 && !dj.Disjoint)
            rounds.push_back(double(b - a) / double(dj.Frequency) * 1000.0 / kDraws);
    }
    std::sort(rounds.begin(), rounds.end());
    return rounds.empty() ? -1.0 : rounds[rounds.size() / 2];
}

// NaN / inf / huge inputs: every output finite and >= 0
bool BadInputTest(Gpu& g, Programs& pr, UINT w, UINT h)
{
    std::vector<uint32_t> col(size_t(w) * h);
    std::vector<uint16_t> hist(size_t(w) * h * 4, 0);
    std::mt19937 rng(5);
    for (size_t i = 0; i < col.size(); ++i)
    {
        uint32_t k = rng() % 8;
        float v = k == 0 ? INFINITY : k == 1 ? 60000.0f : k == 2 ? 0.0f : float(rng() % 1000) * 0.01f;
        col[i] = PackR11G11B10(v, k == 3 ? INFINITY : v * 0.5f, v);
        for (int c = 0; c < 3; ++c)
            hist[i * 4 + c] = ToHalf((rng() % 5) == 0 ? 65504.0f : 0.5f);
    }
    SceneTargets st;
    st.colour = MakeTex(g, w, h, DXGI_FORMAT_R11G11B10_FLOAT, col.data(), w * 4);
    st.depth = MakeTex(g, w, h, DXGI_FORMAT_R24G8_TYPELESS);
    st.motion = MakeTex(g, w, h, DXGI_FORMAT_R16G16_FLOAT);
    st.ref = MakeTex(g, w, h, DXGI_FORMAT_R32G32B32A32_FLOAT);
    {
        // depth / motion from a scene so the reprojection is sane
        SceneTargets tmp = st;
        tmp.colour = MakeTex(g, w, h, DXGI_FORMAT_R11G11B10_FLOAT);
        auto scb = MakeCb(g, sizeof(SceneCb));
        RenderScene(g, pr, tmp, scb.Get(), kMoving, 20, 0.3, 0.2, false, 0);
    }
    Tex h0 = MakeTex(g, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, hist.data(), w * 8);
    Tex o0 = MakeTex(g, w, h, DXGI_FORMAT_R11G11B10_FLOAT), o1 = MakeTex(g, w, h, DXGI_FORMAT_R16G16_FLOAT);
    Tex o2 = MakeTex(g, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT), prevO1 = MakeTex(g, w, h, DXGI_FORMAT_R16G16_FLOAT);
    GameCb gcb;
    SceneState cur = SceneAt(kMoving, 20), prev = SceneAt(kMoving, 19);
    FillGameCb(gcb, w, h, cur.cam, prev.cam, 1.0f);
    auto cb0 = MakeCb(g, sizeof(GameCb));
    g.ctx->UpdateSubresource(cb0.Get(), 0, nullptr, &gcb, 0, 0);
    TaaParams tp = {};
    tp.Size[0] = float(w);
    tp.Size[1] = float(h);
    tp.Size[2] = 1.0f / w;
    tp.Size[3] = 1.0f / h;
    float p0[4] = { 0.06f, 0.25f, 1.0f, 1.0f }, p1[4] = { 0, 1.0f, 1, 0 };
    std::memcpy(tp.P0, p0, 16);
    std::memcpy(tp.P1, p1, 16);
    auto cb1 = MakeCb(g, sizeof(TaaParams));
    g.ctx->UpdateSubresource(cb1.Get(), 0, nullptr, &tp, 0, 0);
    ResolveInputs in;
    in.t[0] = st.colour.srv.Get();
    in.t[1] = h0.srv.Get();
    in.t[2] = st.depth.srv.Get();
    in.t[3] = st.motion.srv.Get();
    in.t[4] = prevO1.srv.Get();
    in.t[5] = h0.srv.Get();
    in.cb0 = cb0.Get();
    in.cb1 = cb1.Get();
    DrawResolve(g, pr, pr.resolve.Get(), in, o0.rtv.Get(), o1.rtv.Get(), o2.rtv.Get(), w, h);
    Tex scratch;
    auto a = ToFloat(g, pr, o0, scratch);
    auto b = ToFloat(g, pr, o2, scratch);
    size_t bad = 0;
    for (size_t i = 0; i < a.size(); ++i)
        bad += !std::isfinite(a[i]) || a[i] < 0 || !std::isfinite(b[i]) || b[i] < 0;
    std::printf("    bad-input outputs: %zu non-finite or negative values\n", bad);
    return bad == 0;
}

void PrintTable(const std::vector<Candidate>& cands, const std::vector<std::vector<Metrics>>& m)
{
    std::printf("\n%-10s %-16s %7s %6s %7s %7s %6s %6s %8s %7s %7s\n", "scene", "candidate", "PSNR", "SSIM", "flicker", "ghost",
        "rise", "bad", "trailPx", "trailE", "dynErr");
    for (int s = 0; s < kSceneCount; ++s)
    {
        if (m[s].empty())
            continue;
        for (size_t c = 0; c < cands.size(); ++c)
        {
            const Metrics& x = m[s][c];
            std::printf("%-10s %-16s %7.2f %6.4f %7.3f %7.3f ", kSceneNames[s], cands[c].name.c_str(), x.psnr(),
                x.ssimN ? x.ssim / x.ssimN : 0, x.flickN ? 100.0 * x.flick / x.flickN : 0,
                x.ghostN ? 100.0 * x.ghost / x.ghostN : 0.0);
            if (x.riseN)
                std::printf("%6.2f ", x.rise);
            else
                std::printf("%6s ", "-");
            std::printf("%6zu ", x.bad);
            if (x.trailFrames)
                std::printf("%8.1f %7.2f %+7.3f\n", x.trailPx / x.trailFrames, x.trailE / x.trailFrames,
                    x.dynN ? x.dynErr / x.dynN : 0.0);
            else
                std::printf("\n");
            if (std::getenv("TAA_AGES") && x.trailFrames)
            {
                std::printf("%-27s excess by age:", "");
                for (int a : { 1, 2, 3, 4, 6, 8, 12, 16, 24, 32 })
                    std::printf(" %d:%.4f", a, x.trailAgeN[a] ? x.trailAge[a] / x.trailAgeN[a] : 0.0);
                std::printf("\n");
            }
        }
        if (s == kEdge && !m[s].empty())
            std::printf("%-10s %-16s %7s %6s %7s %7s %6.2f\n", "", "(reference)", "", "", "", "", m[s][0].refRise);
    }
    std::fflush(stdout);
}
} // namespace

int main(int argc, char** argv)
{
    bool warp = false, tableOnly = false, sweep = false, bench = false;
    for (int i = 1; i < argc; ++i)
    {
        warp |= std::strcmp(argv[i], "warp") == 0;
        tableOnly |= std::strcmp(argv[i], "table") == 0;
        sweep |= std::strcmp(argv[i], "sweep") == 0;
        g_dump |= std::strcmp(argv[i], "dump") == 0;
        bench |= std::strcmp(argv[i], "bench") == 0;
        if (std::strncmp(argv[i], "src=", 4) == 0)
            g_resolveSrc = argv[i] + 4;
        if (std::strncmp(argv[i], "D=", 2) == 0)
        {
            std::string d = argv[i] + 2;
            size_t e = d.find('=');
            g_defs.push_back({ d.substr(0, e), e == std::string::npos ? "1" : d.substr(e + 1) });
        }
        if (std::strncmp(argv[i], "only=", 5) == 0)
            g_only = argv[i] + 5;
    }
    Gpu g;
    if (!MakeGpu(g, warp))
    {
        Check(false, warp ? "WARP device" : "hardware device");
        return 1;
    }
    Programs pr;
    if (!LoadPrograms(g, pr))
    {
        Check(false, "programs load / compile");
        return 1;
    }
    D3D11_DEPTH_STENCIL_DESC dd = {};
    dd.DepthEnable = TRUE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
    g.dev->CreateDepthStencilState(&dd, &g_depthAlways);
    std::printf("taa_harness on %s; shipped program %s\n", warp ? "WARP" : "hardware",
        FindShipped("FRPG_Fil_ResolveTAA.fpo").string().c_str());

    if (bench)
    {
        for (int i = 0; i < 2; ++i)
        {
            double tv = TimeResolve(g, pr, pr.shipped.Get(), false, 2560, 1440);
            double tn = TimeResolve(g, pr, pr.resolve.Get(), true, 2560, 1440);
            std::printf("    timing 2560x1440: vanilla %.3f ms, new %.3f ms (delta %+.3f)\n", tv, tn, tn - tv);
        }
        return 0;
    }
    if (!tableOnly)
    {
        // 1. byte exactness
        UINT ew = warp ? 320 : 2560, eh = warp ? 180 : 1440;
        bool portOk = true, resOk = true;
        for (uint32_t seed = 1; seed <= 3; ++seed)
            for (DXGI_FORMAT f : { DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R32G32_FLOAT })
            {
                bool r = false;
                portOk &= ExactTest(g, pr, ew, eh, seed, f, r);
                resOk &= r;
                portOk &= ExactTest(g, pr, ew, eh, seed, f, r, true);
                resOk &= r;
            }
        Check(portOk, "vanilla port o0 + o1 byte-exact vs shipped FRPG_Fil_ResolveTAA.fpo (3 seeds, R16G16F + R32G32F)");
        Check(resOk, "taa_resolve o1 byte-exact vs shipped (3 seeds, R16G16F + R32G32F)");
        // 2. bad inputs
        Check(BadInputTest(g, pr, warp ? 320 : 1280, warp ? 180 : 720), "NaN / inf / 65504 inputs give finite, >= 0 output");
    }

    // 3 + 4 + table
    RunConfig rc;
    if (warp)
    {
        rc.w = 320;
        rc.h = 180;
        rc.frames = 20;
        rc.warm = 8;
        rc.refN = 4;
    }
    std::vector<Candidate> cands;
    cands.push_back({ "vanilla-nojit", kShipped, false, {}, {}, {}, {}, {} });
    cands.push_back({ "vanilla-jit", kShipped, true, {}, {}, {}, {}, {} });
    cands.push_back(NewDefault("new"));
    if (sweep)
    {
        auto add = [&](const char* n, auto f) { Candidate c = NewDefault(n); f(c); cands.push_back(c); };
        add("new-nolock", [](Candidate& c) { c.p3[1] = -1; });
        add("new-nojw", [](Candidate& c) { c.p3[3] = -1; });
        add("new-noreact", [](Candidate& c) { c.p3[2] = -1; });
        add("new-cr1", [](Candidate& c) { c.p0[3] = 1.0f; });
        add("new-cr0", [](Candidate& c) { c.p0[3] = 0.0f; });
        add("new-clip1.5", [](Candidate& c) { c.p0[2] = 1.5f; });
        add("new-af0", [](Candidate& c) { c.p1[1] = 0.0f; });
        add("new-af1", [](Candidate& c) { c.p1[1] = 1.0f; });
        add("new-min.04", [](Candidate& c) { c.p0[0] = 0.04f; });
        add("new-min.1", [](Candidate& c) { c.p0[0] = 0.1f; });
    }
    std::vector<std::vector<Metrics>> table(kSceneCount);
    for (int s = 0; s < kSceneCount; ++s)
    {
        if (warp && s != kEdge && s != kMoving)
            continue;
        if (!g_only.empty() && g_only.find(kSceneNames[s]) == std::string::npos && s != kEdge && s != kMoving)
            continue;
        RunScene(g, pr, rc, s, cands, table[s]);
        std::printf("    scene %s done\n", kSceneNames[s]);
        std::fflush(stdout);
    }
    PrintTable(cands, table);
    const int vj = 1, nw = 2;
    {
        const Metrics& e = table[kEdge][nw];
        char buf[160];
        std::snprintf(buf, sizeof(buf), "convergence: static jittered edge error falls (frame 1 %.4f -> last %.4f)",
            e.edgeErrFirst, e.edgeErrLast);
        Check(e.edgeErrLast < e.edgeErrFirst * 0.8, buf);
        const Metrics& a = table[kMoving][nw];
        const Metrics& b = table[kMoving][vj];
        double ga = a.ghostN ? a.ghost / a.ghostN : 0, gb = b.ghostN ? b.ghost / b.ghostN : 0;
        std::snprintf(buf, sizeof(buf), "ghosting: moving-object trail new %.4f <= vanilla-jit %.4f", ga, gb);
        Check(ga <= gb * 1.05, buf);
        size_t bad = 0;
        for (auto& sc : table)
            for (auto& m : sc)
                bad += m.bad;
        Check(bad == 0, "no NaN / inf / negative output in any scene");
        // 6. ember trails (in-game report 2026-11-23: the thin-feature lock held stale embers): small HDR sprites
        // without motion vectors or depth must leave no more trail than the shipped resolve without jitter
        for (int s : { kEmbers, kEmbersPan })
        {
            if (table[s].empty())
                continue;
            const Metrics& n = table[s][nw];
            const Metrics& v = table[s][0];
            double en = n.trailE / std::max(n.trailFrames, 1.0), ev = v.trailE / std::max(v.trailFrames, 1.0);
            double pn = n.trailPx / std::max(n.trailFrames, 1.0), pv = v.trailPx / std::max(v.trailFrames, 1.0);
            std::snprintf(buf, sizeof(buf), "%s trail: new %.1f px / %.2f excess <= vanilla-nojit %.1f px / %.2f",
                kSceneNames[s], pn, en, pv, ev);
            Check(en <= ev && pn <= pv, buf);
        }
    }

    if (!warp && !tableOnly)
    {
        // 5. timing
        for (auto [w, h] : { std::pair<UINT, UINT>{ 1920, 1080 }, std::pair<UINT, UINT>{ 2560, 1440 } })
        {
            double tv = TimeResolve(g, pr, pr.shipped.Get(), false, w, h);
            double tn = TimeResolve(g, pr, pr.resolve.Get(), true, w, h);
            std::printf("    timing %ux%u: vanilla %.3f ms, new %.3f ms (delta %+.3f)\n", w, h, tv, tn, tn - tv);
            if (h == 1440)
            {
                char buf[128];
                std::snprintf(buf, sizeof(buf), "timing 2560x1440 new resolve %.3f ms <= 0.45 ms budget", tn);
                Check(tn > 0 && tn <= 0.45, buf);
            }
        }
    }
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
