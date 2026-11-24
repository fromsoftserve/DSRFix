#include "fog_rig.h"
#include "mirror.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace vh
{
float HalfToFloat(uint16_t h)
{
    const uint32_t s = (h & 0x8000u) << 16, e = (h >> 10) & 0x1f, m = h & 0x3ff;
    uint32_t f;
    if (e == 0)
    {
        if (m == 0)
            f = s;
        else
        {
            float v = std::ldexp(static_cast<float>(m), -24);
            std::memcpy(&f, &v, 4);
            f |= s;
        }
    }
    else if (e == 31)
        f = s | 0x7f800000u | (m << 13);
    else
        f = s | ((e + 112) << 23) | (m << 13);
    float out;
    std::memcpy(&out, &f, 4);
    return out;
}

uint16_t FloatToHalf(float v)
{
    uint32_t x;
    std::memcpy(&x, &v, 4);
    const uint32_t s = (x >> 16) & 0x8000u;
    int e = static_cast<int>((x >> 23) & 0xff) - 127 + 15;
    uint32_t m = x & 0x7fffffu;
    if (((x >> 23) & 0xff) == 0xff)
        return static_cast<uint16_t>(s | 0x7c00u | (m ? 0x200u : 0));
    if (e <= 0)
        return static_cast<uint16_t>(s);
    if (e >= 31)
        return static_cast<uint16_t>(s | 0x7c00u);
    uint32_t r = (static_cast<uint32_t>(e) << 10) | (m >> 13);
    if ((m & 0x1fffu) > 0x1000u || ((m & 0x1fffu) == 0x1000u && (r & 1)))
        ++r;
    return static_cast<uint16_t>(s | r);
}

void SetGrid(FogCB& cb, UINT gx, UINT gy, UINT gz)
{
    cb.grid[0] = static_cast<float>(gx);
    cb.grid[1] = static_cast<float>(gy);
    cb.grid[2] = static_cast<float>(gz);
    cb.grid[3] = 1.0f / gz;
}

FogCB MakeCB(const Fixture& f, UINT screenW, UINT screenH, UINT gx, UINT gy, UINT gz)
{
    FogCB cb{};
    M4 inv;
    Inverse(FromRows(f.vc), inv);
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
        {
            cb.invRows[r][c] = static_cast<float>(inv.m[r][c]);
            cb.prevRows[r][c] = f.vc[r][c];
        }
    std::memcpy(cb.viewRow, f.vc[3].data(), 16);
    const V3 e = Eye(f);
    cb.eye[0] = static_cast<float>(e.x);
    cb.eye[1] = static_cast<float>(e.y);
    cb.eye[2] = static_cast<float>(e.z);
    for (int k = 0; k < 4; ++k)
    {
        std::memcpy(cb.mtx[k * 4 + 0], f.c[k].x.data(), 16);
        std::memcpy(cb.mtx[k * 4 + 1], f.c[k].y.data(), 16);
        std::memcpy(cb.mtx[k * 4 + 2], f.c[k].z.data(), 16);
        std::memcpy(cb.mtx[k * 4 + 3], f.c[k].w.data(), 16);
        std::memcpy(cb.clamp[k], f.c[k].clamp.data(), 16);
    }
    std::memcpy(cb.splits, f.splits.data(), 16);
    cb.shadowFade[0] = f.param[1];
    cb.shadowFade[1] = f.param[2];
    cb.shadowFade[2] = 1.0f;
    cb.shadowFade[3] = 1.0f / 4096.0f; // one atlas texel (uv): the clamp-rect inset (vol-fog.md section 5)
    cb.sunDir[0] = -f.dir[0];
    cb.sunDir[1] = -f.dir[1];
    cb.sunDir[2] = -f.dir[2];
    cb.sunDir[3] = 0.0f;
    cb.sunColor[0] = cb.sunColor[1] = cb.sunColor[2] = 1.0f;
    cb.sunColor[3] = 0.0f;
    cb.ambient[3] = 1.0f;          // density 1/m
    cb.height[0] = 0.0f;
    cb.height[1] = 0.0f;           // no falloff
    cb.height[2] = 4.0f;
    cb.height[3] = 0.0f;           // no noise
    cb.noiseP[3] = 1.0f / 12.0f;
    SetGrid(cb, gx, gy, gz);
    cb.range[0] = 0.5f;
    cb.range[1] = 150.0f;
    cb.range[2] = 1.0f;
    cb.range[3] = 0.5f;                // UncoveredSun (ini default)
    cb.jitter[0] = cb.jitter[1] = cb.jitter[2] = 0.5f;
    cb.mode[1] = 0.0f;                 // Jitter=0: froxel centre, no IGN
    cb.mode[2] = 0.1f;                 // EdgeFade (ini default)
    cb.screen[0] = static_cast<float>(screenW);
    cb.screen[1] = static_cast<float>(screenH);
    cb.screen[2] = 1.0f / screenW;
    cb.screen[3] = 1.0f / screenH;
    cb.gateColor[0] = cb.gateColor[1] = cb.gateColor[2] = 1.0f;
    cb.gateParam[0] = 1.0f;
    return cb;
}

Vol3D MakeVol(UINT x, UINT y, UINT z, const float* rgbaInit)
{
    Vol3D v;
    v.x = x;
    v.y = y;
    v.z = z;
    D3D11_TEXTURE3D_DESC d{ x, y, z, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0, 0 };
    std::vector<uint16_t> init;
    D3D11_SUBRESOURCE_DATA sd{};
    if (rgbaInit)
    {
        init.resize(static_cast<size_t>(x) * y * z * 4);
        for (size_t i = 0; i < init.size(); ++i)
            init[i] = FloatToHalf(rgbaInit[i]);
        sd = { init.data(), x * 8, x * y * 8 };
    }
    if (FAILED(Dev()->CreateTexture3D(&d, rgbaInit ? &sd : nullptr, &v.tex)))
        return v;
    Dev()->CreateShaderResourceView(v.tex.Get(), nullptr, &v.srv);
    Dev()->CreateUnorderedAccessView(v.tex.Get(), nullptr, &v.uav);
    if (!rgbaInit)
    {
        const float zero[4] = { 0, 0, 0, 0 };
        Ctx()->ClearUnorderedAccessViewFloat(v.uav.Get(), zero);
    }
    return v;
}

std::vector<float> ReadVol(const Vol3D& v)
{
    D3D11_TEXTURE3D_DESC d{};
    v.tex->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture3D> st;
    Dev()->CreateTexture3D(&d, nullptr, &st);
    Ctx()->CopyResource(st.Get(), v.tex.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    std::vector<float> out(static_cast<size_t>(v.x) * v.y * v.z * 4);
    if (FAILED(Ctx()->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m)))
        return {};
    for (UINT z = 0; z < v.z; ++z)
        for (UINT y = 0; y < v.y; ++y)
        {
            const uint16_t* row = reinterpret_cast<const uint16_t*>(static_cast<const char*>(m.pData) + z * m.DepthPitch + y * m.RowPitch);
            for (UINT x = 0; x < v.x * 4; ++x)
                out[((static_cast<size_t>(z) * v.y + y) * v.x) * 4 + x] = HalfToFloat(row[x]);
        }
    Ctx()->Unmap(st.Get(), 0);
    return out;
}

namespace
{
FogPasses g_passes;
bool g_loaded = false;

// The byte array of an fxc /Fh header (decimal values between the first '{' after "const BYTE" and '}').
std::vector<uint8_t> ParseHeader(const std::string& path)
{
    std::string t;
    if (!ReadText(path, t))
        return {};
    const size_t a = t.find("const BYTE");
    if (a == std::string::npos)
        return {};
    const size_t b = t.find('{', a), e = t.find('}', b);
    std::vector<uint8_t> out;
    for (size_t i = b + 1; i < e;)
    {
        if (std::isdigit(static_cast<unsigned char>(t[i])))
        {
            out.push_back(static_cast<uint8_t>(std::strtoul(t.c_str() + i, nullptr, 0)));
            while (i < e && std::isalnum(static_cast<unsigned char>(t[i])))
                ++i;
        }
        else
            ++i;
    }
    return out;
}

struct Blob
{
    std::vector<uint8_t> bytes;
};

Blob Load(const char* file, const char* entry, const char* profile, const char* var)
{
    std::string src;
    ReadText(g_repo + "/shaders/vol/" + file, src);
    std::vector<uint8_t> compiled;
    if (!src.empty())
    {
        std::string err;
        auto b = Compile(src, std::string("shaders/vol/") + file, entry, profile, {}, {}, &err,
            D3DCOMPILE_WARNINGS_ARE_ERRORS); // compile.py: fxc /O3 /WX
        Check(b != nullptr, "fog: compiles from source", Fmt("%s:%s %s", file, entry, err.c_str()));
        if (b)
            compiled.assign(static_cast<const uint8_t*>(b->GetBufferPointer()),
                static_cast<const uint8_t*>(b->GetBufferPointer()) + b->GetBufferSize());
    }
    std::vector<uint8_t> gen = ParseHeader(g_repo + "/shaders/vol/generated/" + var + ".h");
    if (!gen.empty() && !compiled.empty())
    {
        // fxc and D3DCompile share d3dcompiler_47; the DXBC hash covers the code, so equal bytes = up to date.
        size_t diff = 0, first = 0;
        if (gen.size() == compiled.size())
            for (size_t i = 20; i < gen.size(); ++i) // bytes 4..19 are the DXBC hash
                if (gen[i] != compiled[i] && diff++ == 0)
                    first = i;
        if (gen.size() == compiled.size() && diff == 0)
            Check(true, "fog: generated header matches the source (bytecode identical apart from the hash)", var);
        else
            Info(Fmt("%s: generated header differs from a fresh compile of the source (%zu vs %zu bytes, %zu bytes "
                     "differ from offset %zu): stale header, other flags or another compiler build; testing the "
                     "GENERATED bytecode (what the DLL embeds)",
                var, gen.size(), compiled.size(), diff, first));
    }
    Blob o;
    o.bytes = !gen.empty() ? gen : compiled;
    g_passes.source = !gen.empty() ? "generated" : "source";
    return o;
}
}

bool FogPresent() { return FileExists(g_repo + "/shaders/vol/vol_fog.hlsl"); }

void ResetPasses()
{
    g_passes = FogPasses{};
    g_loaded = false;
}

FogPasses& Passes()
{
    if (g_loaded)
        return g_passes;
    g_loaded = true;
    if (!FogPresent())
        return g_passes;
    const Blob inj = Load("vol_fog.hlsl", "CSInject", "cs_5_0", "g_volInject");
    const Blob itg = Load("vol_fog.hlsl", "CSIntegrate", "cs_5_0", "g_volIntegrate");
    const Blob vs = Load("vol_fog.hlsl", "VSFull", "vs_5_0", "g_volFullVS");
    const Blob ps = Load("vol_fog.hlsl", "PSComposite", "ps_5_0", "g_volCompositePS");
    const Blob gvs = Load("vol_gate0.hlsl", "VS", "vs_5_0", "g_volGate0VS");
    const Blob gps = Load("vol_gate0.hlsl", "PS", "ps_5_0", "g_volGate0PS");
    auto okb = [](const Blob& b) { return !b.bytes.empty(); };
    if (okb(inj)) Dev()->CreateComputeShader(inj.bytes.data(), inj.bytes.size(), nullptr, &g_passes.inject);
    if (okb(itg)) Dev()->CreateComputeShader(itg.bytes.data(), itg.bytes.size(), nullptr, &g_passes.integrate);
    if (okb(vs)) Dev()->CreateVertexShader(vs.bytes.data(), vs.bytes.size(), nullptr, &g_passes.vs);
    if (okb(ps)) Dev()->CreatePixelShader(ps.bytes.data(), ps.bytes.size(), nullptr, &g_passes.composite);
    if (okb(gvs)) Dev()->CreateVertexShader(gvs.bytes.data(), gvs.bytes.size(), nullptr, &g_passes.gate0Vs);
    if (okb(gps)) Dev()->CreatePixelShader(gps.bytes.data(), gps.bytes.size(), nullptr, &g_passes.gate0Ps);
    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    Dev()->CreateBlendState(&bd, &g_passes.blend);
    D3D11_SAMPLER_DESC s{};
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    s.MaxLOD = D3D11_FLOAT32_MAX;
    Dev()->CreateSamplerState(&s, &g_passes.linear);
    g_passes.cmp = GameShadowSampler();
    g_passes.cb = MakeCB(sizeof(FogCB));
    g_passes.ok = g_passes.inject && g_passes.integrate && g_passes.vs && g_passes.composite && g_passes.gate0Vs &&
        g_passes.gate0Ps;
    Check(g_passes.ok, "fog: all six passes created on the device", g_passes.source);
    return g_passes;
}

namespace
{
void Bind(const FogCB& cb)
{
    FogPasses& p = Passes();
    UpdateCB(p.cb.Get(), &cb, sizeof(cb));
    ID3D11Buffer* b = p.cb.Get();
    Ctx()->CSSetConstantBuffers(0, 1, &b);
    Ctx()->PSSetConstantBuffers(0, 1, &b);
    Ctx()->VSSetConstantBuffers(0, 1, &b);
}

void Unbind()
{
    ID3D11ShaderResourceView* ns[3]{};
    ID3D11UnorderedAccessView* nu = nullptr;
    Ctx()->CSSetShaderResources(0, 3, ns);
    Ctx()->PSSetShaderResources(0, 3, ns);
    Ctx()->CSSetUnorderedAccessViews(0, 1, &nu, nullptr);
}
}

void RunInject(const FogCB& cb, const Vol3D& out, ID3D11ShaderResourceView* history, ID3D11ShaderResourceView* atlas,
    ID3D11SamplerState* cmp)
{
    FogPasses& p = Passes();
    Bind(cb);
    ID3D11ShaderResourceView* srvs[2] = { history, atlas };
    ID3D11SamplerState* smp[2] = { cmp ? cmp : p.cmp.Get(), p.linear.Get() };
    ID3D11UnorderedAccessView* u = out.uav.Get();
    Ctx()->CSSetShader(p.inject.Get(), nullptr, 0);
    Ctx()->CSSetShaderResources(0, 2, srvs);
    Ctx()->CSSetSamplers(0, 2, smp);
    Ctx()->CSSetUnorderedAccessViews(0, 1, &u, nullptr);
    Ctx()->Dispatch((out.x + 7) / 8, (out.y + 7) / 8, out.z);
    Unbind();
}

void RunIntegrate(const FogCB& cb, const Vol3D& inject, const Vol3D& integrated)
{
    FogPasses& p = Passes();
    Bind(cb);
    ID3D11ShaderResourceView* srv = inject.srv.Get();
    ID3D11UnorderedAccessView* u = integrated.uav.Get();
    Ctx()->CSSetShader(p.integrate.Get(), nullptr, 0);
    Ctx()->CSSetShaderResources(0, 1, &srv);
    Ctx()->CSSetUnorderedAccessViews(0, 1, &u, nullptr);
    Ctx()->Dispatch((integrated.x + 7) / 8, (integrated.y + 7) / 8, 1);
    Unbind();
}

void RunComposite(const FogCB& cb, ID3D11ShaderResourceView* depth, const Vol3D& integrated, ID3D11ShaderResourceView* atlas,
    ID3D11RenderTargetView* rtv, UINT w, UINT h, bool blend)
{
    FogPasses& p = Passes();
    Bind(cb);
    ID3D11ShaderResourceView* srvs[3] = { depth, integrated.srv.Get(), atlas };
    ID3D11SamplerState* smp[2] = { p.cmp.Get(), p.linear.Get() };
    Ctx()->PSSetShaderResources(0, 3, srvs);
    Ctx()->PSSetSamplers(0, 2, smp);
    DrawFullscreen(p.vs.Get(), p.composite.Get(), rtv, w, h, blend ? p.blend.Get() : nullptr);
    Unbind();
}

void RunGate0(const FogCB& cb, ID3D11ShaderResourceView* depth, ID3D11ShaderResourceView* atlas, ID3D11RenderTargetView* rtv,
    UINT w, UINT h)
{
    FogPasses& p = Passes();
    Bind(cb);
    ID3D11ShaderResourceView* srvs[2] = { depth, atlas };
    ID3D11SamplerState* smp = p.cmp.Get();
    Ctx()->PSSetShaderResources(0, 2, srvs);
    Ctx()->PSSetSamplers(0, 1, &smp);
    DrawFullscreen(p.gate0Vs.Get(), p.gate0Ps.Get(), rtv, w, h, nullptr);
    Unbind();
}

float Ign(UINT x, UINT y)
{
    auto frac = [](float v) { return v - std::floor(v); };
    const float d = static_cast<float>(x) * 0.06711056f + static_cast<float>(y) * 0.00583715f;
    return frac(52.9829189f * frac(d));
}

V3 FroxelRayCpu(const FogCB& cb, double cx, double cy)
{
    const double nx = cx / cb.grid[0] * 2 - 1, ny = 1 - cy / cb.grid[1] * 2;
    double h[4];
    for (int r = 0; r < 4; ++r)
        h[r] = cb.invRows[r][0] * nx + cb.invRows[r][1] * ny + cb.invRows[r][2] * 0.5 + cb.invRows[r][3];
    return { h[0] / h[3] - cb.eye[0], h[1] / h[3] - cb.eye[1], h[2] / h[3] - cb.eye[2] };
}

double SliceToViewZ(double s, const FogCB& cb)
{
    return cb.range[0] * std::pow(static_cast<double>(cb.range[1]) / cb.range[0], s / cb.grid[2]);
}

V3 RayPointCpu(const FogCB& cb, V3 dir, double viewZ)
{
    const V3 e{ cb.eye[0], cb.eye[1], cb.eye[2] };
    const V3 vr{ cb.viewRow[0], cb.viewRow[1], cb.viewRow[2] };
    const double vzEye = Dot(vr, e) + cb.viewRow[3];
    const double t = (viewZ - vzEye) / Dot(vr, dir);
    return e + dir * t;
}

V3 FroxelCentreCpu(const FogCB& cb, UINT x, UINT y, UINT z)
{
    return RayPointCpu(cb, FroxelRayCpu(cb, x + 0.5, y + 0.5), SliceToViewZ(z + 0.5, cb));
}

namespace
{
double RowDot(const float* r, V3 p) { return r[0] * p.x + r[1] * p.y + r[2] * p.z + r[3]; }
double Sat(double x) { return std::clamp(x, 0.0, 1.0); }
}

SunLookup MirrorCascade(const FogCB& cb, V3 p, double inset)
{
    SunLookup l;
    l.viewZ = RowDot(cb.viewRow, p);
    int n = 0;
    for (int i = 0; i < 4; ++i)
        n += cb.splits[i] < l.viewZ ? 1 : 0;
    l.c0 = n - 1;
    if (l.c0 < 0)
        return l;
    for (int c = l.c0; c < 4; ++c)
    {
        const double w = RowDot(cb.mtx[c * 4 + 3], p);
        if (!(w > 1e-6))
            continue;
        const double u = RowDot(cb.mtx[c * 4 + 0], p) / w, v = RowDot(cb.mtx[c * 4 + 1], p) / w;
        const float* cl = cb.clamp[c];
        const double dx = std::min(u - cl[0], cl[2] - u) - inset, dy = std::min(v - cl[1], cl[3] - v) - inset;
        if (dx >= 0 && dy >= 0)
        {
            l.used = c;
            l.u = u;
            l.v = v;
            l.z = RowDot(cb.mtx[c * 4 + 2], p) / w;
            l.margin = std::min(dx, dy);
            const double side = std::min(static_cast<double>(cl[2]) - cl[0], static_cast<double>(cl[3]) - cl[1]);
            l.edge = Sat(std::min(dx, dy) / std::max(side, 1e-6));
            // R4: the depth edge (distance to the cascade's far split / its depth range) joins the rect edge
            if (c < 3)
                l.edge = std::min(l.edge,
                    Sat((cb.splits[c + 1] - l.viewZ) / std::max(static_cast<double>(cb.splits[c + 1]) - cb.splits[c], 1e-6)));
            // R1: is the point also inside a coarser cascade's inset rect? (then leaving this rect is not uncovered air)
            for (int k = c + 1; k < 4 && !l.behind; ++k)
            {
                const double wk = RowDot(cb.mtx[k * 4 + 3], p);
                if (!(wk > 1e-6))
                    continue;
                const double uk = RowDot(cb.mtx[k * 4 + 0], p) / wk, vk = RowDot(cb.mtx[k * 4 + 1], p) / wk;
                const float* ck = cb.clamp[k];
                l.behind = std::min(uk - ck[0], ck[2] - uk) - inset >= 0 && std::min(vk - ck[1], ck[3] - vk) - inset >= 0;
            }
            return l;
        }
    }
    return l;
}

double SunLookup::FadeWeight(double edgeFade) const
{
    if (used < 0 || behind)
        return 1.0;
    return Sat(edge / std::max(edgeFade, 1e-6));
}

double MirrorSunVis(const FogCB& cb, V3 p, const CmpFn& cmp, SunLookup* out)
{
    const SunLookup l = MirrorCascade(cb, p, cb.shadowFade[3]);
    if (out)
        *out = l;
    if (cb.shadowFade[2] < 0.5f || l.c0 < 0)
        return 1.0;
    if (l.used < 0)
        return cb.range[3];
    const V3 eye{ cb.eye[0], cb.eye[1], cb.eye[2] };
    const double fade = Sat((cb.shadowFade[0] - Len(p - eye)) * cb.shadowFade[1]);
    const double vis = 1.0 - fade * Sat(cmp(l.u, l.v, l.z));
    const double t = l.FadeWeight(cb.mode[2]);
    return cb.range[3] + (vis - cb.range[3]) * t;
}

double MirrorFarAmount(double viewZ, double zFar, double farAmount)
{
    double t = Sat((viewZ - 0.75 * zFar) / (0.25 * zFar));
    t = t * t * (3 - 2 * t);
    return 1.0 + (farAmount - 1.0) * t;
}

std::vector<FroxelVis> InjectVis(const FogCB& cb, const std::vector<float>& vol, const CmpFn& cmp, double ambient,
    bool probeStability)
{
    const UINT gx = static_cast<UINT>(cb.grid[0]), gy = static_cast<UINT>(cb.grid[1]), gz = static_cast<UINT>(cb.grid[2]);
    std::vector<FroxelVis> out(static_cast<size_t>(gx) * gy * gz);
    if (vol.size() < out.size() * 4)
        return {};
    for (UINT z = 0; z < gz; ++z)
        for (UINT y = 0; y < gy; ++y)
            for (UINT x = 0; x < gx; ++x)
            {
                const size_t i = (static_cast<size_t>(z) * gy + y) * gx + x;
                FroxelVis& fv = out[i];
                const float r = vol[i * 4], a = vol[i * 4 + 3];
                fv.finite = std::isfinite(r) && std::isfinite(a) && a > 0;
                fv.gpu = fv.finite ? r / a - ambient : 0.0;
                fv.p = FroxelCentreCpu(cb, x, y, z);
                fv.mirror = MirrorSunVis(cb, fv.p, cmp, &fv.l);
                fv.stable = true;
                if (probeStability)
                {
                    const double rr = 0.005 + 2e-4 * std::fabs(fv.l.viewZ);
                    for (const V3& o : { V3{ rr, 0, 0 }, V3{ -rr, 0, 0 }, V3{ 0, rr, 0 }, V3{ 0, -rr, 0 }, V3{ 0, 0, rr },
                             V3{ 0, 0, -rr } })
                        fv.stable = fv.stable && std::fabs(MirrorSunVis(cb, fv.p + o, cmp) - fv.mirror) < 1e-3;
                }
            }
    return out;
}
}
