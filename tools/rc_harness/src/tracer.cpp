// Shared tracer-suite helpers (tracer.h).
#include "tracer.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>

namespace rch::tracer {

Clipmap clipmapFor(const D3& camAbs, uint32_t levels, double voxelSize)
{
    // rcv::BeginFrame: cell = floor(cam / size); origin = floor(cell / 8) * 8 - 64; originRel = origin * size - cam.
    Clipmap c;
    c.levels = levels;
    c.voxelSize = voxelSize;
    c.cam = camAbs;
    for (uint32_t level = 0; level < levels; ++level) {
        const double size = voxelSize * double(1u << level);
        for (int i = 0; i < 3; ++i) {
            const double cell = std::floor(camAbs[i] / size);
            c.origin[level][i] = int32_t(std::floor(cell / rcv::kSnap) * rcv::kSnap) - int32_t(rcv::kRes / 2);
            c.originRel[level][i] = float(double(c.origin[level][i]) * size - camAbs[i]);
        }
    }
    return c;
}

uint32_t defaultFlags()
{
    const rcv::Settings s{};
    uint32_t flags = 0;
    if (s.voxels) flags |= rcv::kFlagVoxels;
    if (s.charactersPass) flags |= rcv::kFlagCharsPass;
    if (s.outsideIsExit) flags |= rcv::kFlagOutsideExit;
    if (s.injectOccupancy) flags |= rcv::kFlagInjectOcc;
    if (s.carve) flags |= rcv::kFlagCarve;
    if (s.sun) flags |= rcv::kFlagSun;
    if (s.verifyScreenMiss) flags |= rcv::kFlagVerifyMiss;
    return flags; // no game lights: kFlagPoint / kFlagLights stay off, as in RecordTrace
}

rcv::VoxelConstants voxelConstants(const Clipmap& now, const Clipmap* old, bool conservative, uint32_t hizMips,
    uint32_t frame, uint32_t flags)
{
    const rcv::Settings s{};
    rcv::VoxelConstants k{};
    for (uint32_t level = 0; level < now.levels; ++level) {
        for (int i = 0; i < 3; ++i) {
            k.origin[level][i] = now.origin[level][i];
            k.oldOrigin[level][i] = old ? old->origin[level][i] : now.origin[level][i];
            k.originRel[level][i] = now.originRel[level][i];
        }
        k.origin[level][3] = int32_t(rcv::kRes);
        k.oldOrigin[level][3] = int32_t(rcv::kRes);
        k.originRel[level][3] = float(now.size(level));
    }
    k.size[0] = float(now.voxelSize);
    k.size[1] = float(now.levels);
    k.size[2] = old ? 0.0f : 1.0f;
    k.size[3] = conservative ? 1.0f : 0.0f;
    for (int i = 0; i < 3; ++i) {
        k.sunColor[i] = s.sunColor[i] * s.sunIntensity;
        k.sky[i] = s.sky[i];
    }
    k.reserved[0][0] = s.normalOffset;
    k.reserved[0][1] = s.lightClearRadius;
    k.reserved[0][2] = s.shadowCone;
    k.reserved[0][3] = s.injectOccMinDistance;
    k.reserved[1][0] = float(s.sunCacheSteps);
    k.reserved[1][1] = s.sunCacheCone;
    k.reserved[1][2] = float(s.leadSkip);
    k.reserved[1][3] = float(s.litShadowSteps);
    k.reserved[2][0] = s.depositUpper ? 1.0f : 0.0f; // two-LOD deposit (d60fbe9), host default on
    k.reserved[2][1] = s.lodOverlap;
    k.screen[0] = s.thicknessMin;
    k.screen[1] = s.thicknessScale;
    k.screen[2] = s.minTMin;
    k.screen[3] = s.backoffExtra;
    k.voxel[0] = s.coneRatio;
    k.voxel[1] = s.selfSkip;
    k.voxel[2] = s.carveMargin;
    k.voxel[3] = s.carveMarginScale;
    k.shade[0] = s.unseenAlbedo;
    k.shade[1] = s.ambient;
    k.shade[2] = s.exposure;
    k.shade[3] = s.gamma;
    k.sky[3] = s.injectAlpha;
    k.steps[0] = s.hizIterations;
    k.steps[1] = s.voxelSteps;
    k.steps[2] = s.shadowSteps;
    k.steps[3] = s.maxLightsPerHit;
    const uint32_t totalWords = now.levels * rcv::kLevelWords;
    const uint32_t updateCount = std::max(totalWords / s.updateFrames, 64u);
    k.frame[0] = frame;
    k.frame[1] = uint32_t((uint64_t(frame) * updateCount) % totalWords);
    k.frame[2] = updateCount;
    k.frame[3] = flags;
    k.debug[2] = hizMips;
    k.debug[3] = s.litShadowSteps;
    return k;
}

// --- Grid ---

bool Grid::getAbs(uint32_t level, const I3& a) const
{
    const uint32_t tx = texelOf(a[0]), ty = texelOf(a[1]), tz = texelOf(a[2]);
    return (words[wordOf(level, tx, ty, tz)] >> bitOf(tx, ty, tz)) & 1u;
}

void Grid::setAbs(uint32_t level, const I3& a, bool on)
{
    const uint32_t tx = texelOf(a[0]), ty = texelOf(a[1]), tz = texelOf(a[2]);
    uint32_t& w = words[wordOf(level, tx, ty, tz)];
    const uint32_t bit = 1u << bitOf(tx, ty, tz);
    w = on ? (w | bit) : (w & ~bit);
}

bool Grid::getLocal(uint32_t level, const I3& local) const
{
    if (!inside(local))
        return false;
    const I3& o = cm.origin[level];
    return getAbs(level, { o[0] + local[0], o[1] + local[1], o[2] + local[2] });
}

D3 Grid::local(uint32_t level, const D3& rel) const
{
    const double size = cm.size(level);
    D3 l;
    for (int i = 0; i < 3; ++i)
        l[i] = (rel[i] - (double(cm.origin[level][i]) * size - cm.cam[i])) / size;
    return l;
}

void Grid::voxelize(const std::vector<Aabb>& solids)
{
    for (uint32_t level = 0; level < cm.levels; ++level) {
        const double size = cm.size(level);
        for (const Aabb& b : solids) {
            I3 lo, hi;
            const D3 l0 = local(level, b.lo), l1 = local(level, b.hi);
            for (int i = 0; i < 3; ++i) {
                // Voxel cube [c, c + 1) overlaps (l0, l1) with positive volume.
                lo[i] = std::max(int32_t(std::floor(l0[i])), 0);
                hi[i] = std::min(int32_t(std::ceil(l1[i])) - 1, 127);
            }
            (void)size;
            for (int32_t z = lo[2]; z <= hi[2]; ++z)
                for (int32_t y = lo[1]; y <= hi[1]; ++y)
                    for (int32_t x = lo[0]; x <= hi[0]; ++x)
                        setAbs(level, { cm.origin[level][0] + x, cm.origin[level][1] + y, cm.origin[level][2] + z });
        }
    }
}

uint64_t Grid::population(uint32_t level) const
{
    uint64_t n = 0;
    for (uint32_t w = 0; w < rcv::kLevelWords; ++w)
        n += uint64_t(__popcnt(words[size_t(level) * rcv::kLevelWords + w]));
    return n;
}

bool rayEnter(const D3& o, const D3& d, const Aabb& b, double t0, double t1, double& tEnter)
{
    double lo = t0, hi = t1;
    for (int i = 0; i < 3; ++i) {
        if (std::abs(d[i]) < 1e-300) {
            if (o[i] < b.lo[i] || o[i] > b.hi[i])
                return false;
            continue;
        }
        double a = (b.lo[i] - o[i]) / d[i], c = (b.hi[i] - o[i]) / d[i];
        if (a > c)
            std::swap(a, c);
        lo = std::max(lo, a);
        hi = std::min(hi, c);
    }
    if (lo > hi)
        return false;
    tEnter = lo;
    return true;
}

std::vector<Span> traverse(const Grid& grid, uint32_t level, const D3& o, const D3& d, double t0, double t1)
{
    std::vector<Span> out;
    const double size = grid.cm.size(level);
    const D3 g0 = grid.local(level, add(o, mul(d, t0)));
    I3 cell;
    D3 tNext, tDelta;
    I3 step;
    for (int i = 0; i < 3; ++i) {
        cell[i] = int32_t(std::floor(g0[i]));
        if (d[i] > 0) {
            step[i] = 1;
            tNext[i] = t0 + (double(cell[i] + 1) - g0[i]) * size / d[i];
            tDelta[i] = size / d[i];
        } else if (d[i] < 0) {
            step[i] = -1;
            tNext[i] = t0 + (double(cell[i]) - g0[i]) * size / d[i];
            tDelta[i] = -size / d[i];
        } else {
            step[i] = 0;
            tNext[i] = std::numeric_limits<double>::infinity();
            tDelta[i] = std::numeric_limits<double>::infinity();
        }
    }
    double t = t0;
    for (int guard = 0; guard < 100000 && t < t1; ++guard) {
        const int axis = tNext[0] <= tNext[1] && tNext[0] <= tNext[2] ? 0 : (tNext[1] <= tNext[2] ? 1 : 2);
        const double tOut = std::min(tNext[axis], t1);
        out.push_back({ cell, t, tOut });
        t = tNext[axis];
        cell[axis] += step[axis];
        tNext[axis] += tDelta[axis];
    }
    return out;
}

D3 Rng::direction()
{
    for (;;) {
        D3 v = { range(-1, 1), range(-1, 1), range(-1, 1) };
        const double l = dot(v, v);
        if (l > 1e-4 && l <= 1.0)
            return mul(v, 1.0 / std::sqrt(l));
    }
}

// --- GPU ---

HiZ createHiZ(const Gpu& gpu, uint32_t width, uint32_t height)
{
    HiZ h;
    uint32_t mips = 1;
    while ((std::max(width, height) >> mips) > 0)
        ++mips;
    D3D11_TEXTURE2D_DESC t{};
    t.Width = width;
    t.Height = height;
    t.MipLevels = mips;
    t.ArraySize = 1;
    t.Format = DXGI_FORMAT_R32_FLOAT;
    t.SampleDesc.Count = 1;
    t.Usage = D3D11_USAGE_DEFAULT;
    t.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(gpu.device()->CreateTexture2D(&t, nullptr, &h.texture)) ||
        FAILED(gpu.device()->CreateShaderResourceView(h.texture.Get(), nullptr, &h.all)))
        return {};
    for (uint32_t m = 0; m < mips; ++m) {
        D3D11_SHADER_RESOURCE_VIEW_DESC s{};
        s.Format = t.Format;
        s.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        s.Texture2D.MostDetailedMip = m;
        s.Texture2D.MipLevels = 1;
        D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = t.Format;
        u.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        u.Texture2D.MipSlice = m;
        ComPtr<ID3D11ShaderResourceView> srv;
        ComPtr<ID3D11UnorderedAccessView> uav;
        gpu.device()->CreateShaderResourceView(h.texture.Get(), &s, &srv);
        gpu.device()->CreateUnorderedAccessView(h.texture.Get(), &u, &uav);
        h.mipSrv.push_back(srv);
        h.mipUav.push_back(uav);
        h.mipSize.push_back({ std::max(width >> m, 1u), std::max(height >> m, 1u) });
    }
    return h;
}

std::vector<float> readMip(const Gpu& gpu, const HiZ& hiz, uint32_t m)
{
    D3D11_TEXTURE2D_DESC d{};
    d.Width = hiz.mipSize[m][0];
    d.Height = hiz.mipSize[m][1];
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R32_FLOAT;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    ComPtr<ID3D11Texture2D> single;
    gpu.device()->CreateTexture2D(&d, nullptr, &single);
    gpu.context()->CopySubresourceRegion(single.Get(), 0, 0, 0, 0, hiz.texture.Get(), m, nullptr);
    const auto bytes = gpu.readTexture(single.Get(), 4);
    std::vector<float> out(bytes.size() / 4);
    std::memcpy(out.data(), bytes.data(), out.size() * 4);
    return out;
}

bool Passes::compile(Context& ctx)
{
    const auto& o = ctx.options;
    struct Entry {
        const char* file;
        const char* entry;
        const char* define;
        ComPtr<ID3D11ComputeShader>* out;
        bool harness;
    } entries[] = {
        { "rc_trace_passes.hlsl", "CSHiZCopy", "RC_PASS_HIZ", &hizCopy, false },
        { "rc_trace_passes.hlsl", "CSHiZReduce", "RC_PASS_HIZ", &hizReduce, false },
        { "rc_voxel.hlsl", "CSVoxelClear", "RC_PASS_VOXEL_CLEAR", &clear, false },
        { "rc_voxel.hlsl", "CSLightList", "RC_PASS_LIGHT_LIST", &lightList, false },
        { "rc_trace_passes.hlsl", "CSDeposit", nullptr, &deposit, false },
        { "rc_trace_test.hlsl", "CSMarch", nullptr, &march, true },
        { "rc_trace_test.hlsl", "CSScreen", nullptr, &screen, true },
        { "rc_trace_test.hlsl", "CSTrace", nullptr, &trace, true },
        { "rc_trace_test.hlsl", "CSProject", nullptr, &project, true },
    };
    bool ok = true;
    for (auto& e : entries) {
        std::string error;
        std::vector<Define> defines;
        if (e.define)
            defines.push_back({ e.define, "1" });
        const std::vector<fs::path> dirs = e.harness ? shaderDirs(o) : std::vector<fs::path>{ o.rcShaderDir };
        *e.out = ctx.gpu->compileCs(e.file, e.entry, defines, dirs, error);
        ok &= ctx.check(*e.out != nullptr, std::string(e.file) + " " + e.entry + " compiles (cs_5_0, O3, WX)");
        if (!*e.out)
            std::cout << error << "\n";
    }
    return ok;
}

void buildHiZ(const Gpu& gpu, const Passes& p, ID3D11Buffer* frameCb, ID3D11Buffer* voxelCb,
    ID3D11ShaderResourceView* depth, ID3D11ShaderResourceView* motion, const HiZ& hiz)
{
    const std::vector<ID3D11Buffer*> cbs = { frameCb, nullptr, voxelCb };
    gpu.dispatch(p.hizCopy.Get(), cbs, { depth, nullptr, motion }, { hiz.mipUav[0].Get() },
        (hiz.mipSize[0][0] + 7) / 8, (hiz.mipSize[0][1] + 7) / 8);
    for (size_t m = 1; m < hiz.mipUav.size(); ++m)
        gpu.dispatch(p.hizReduce.Get(), cbs, { hiz.mipSrv[m - 1].Get() }, { hiz.mipUav[m].Get() },
            (hiz.mipSize[m][0] + 7) / 8, (hiz.mipSize[m][1] + 7) / 8);
}

VoxelBuffers createVoxelBuffers(const Gpu& gpu, uint32_t levels, const std::vector<uint32_t>* occ,
    const std::vector<uint32_t>* rad)
{
    VoxelBuffers v;
    v.occ = gpu.rawBuffer(levels * rcv::kLevelWords * 4, occ ? occ->data() : nullptr);
    v.rad = gpu.rawBuffer(levels * rcv::kLevelVoxels * 8, rad ? rad->data() : nullptr);
    if (!v.occ || !v.rad)
        return {};
    v.occSrv = gpu.rawSrv(v.occ.Get());
    v.radSrv = gpu.rawSrv(v.rad.Get());
    v.occUav = gpu.rawUav(v.occ.Get());
    v.radUav = gpu.rawUav(v.rad.Get());
    if (!occ)
        gpu.clearUav(v.occUav.Get(), 0);
    if (!rad)
        gpu.clearUav(v.radUav.Get(), 0);
    return v;
}

std::vector<GpuOut> runRays(const Gpu& gpu, ID3D11ComputeShader* shader, ID3D11Buffer* frameCb, ID3D11Buffer* voxelCb,
    const std::vector<GpuRay>& rays, ID3D11ShaderResourceView* color, ID3D11ShaderResourceView* occ,
    ID3D11ShaderResourceView* rad, ID3D11ShaderResourceView* hiz, ID3D11ShaderResourceView* lights)
{
    if (rays.empty())
        return {};
    auto in = gpu.structuredBuffer(sizeof(GpuRay), uint32_t(rays.size()), rays.data(), false);
    auto inSrv = gpu.structuredSrv(in.Get());
    auto out = gpu.rawBuffer(uint32_t(rays.size()) * 32);
    auto outUav = gpu.rawUav(out.Get());
    const uint32_t info[4] = { uint32_t(rays.size()), 0, 0, 0 };
    auto infoCb = gpu.constantBuffer(16, info);
    std::vector<ID3D11ShaderResourceView*> srvs(15, nullptr);
    srvs[0] = inSrv.Get();
    srvs[3] = color;
    srvs[8] = occ;
    srvs[9] = rad;
    srvs[12] = hiz;
    srvs[14] = lights;
    gpu.dispatch(shader, { frameCb, nullptr, voxelCb, infoCb.Get() }, srvs, { outUav.Get() },
        (uint32_t(rays.size()) + 63) / 64);
    const auto bytes = gpu.readBuffer(out.Get());
    std::vector<GpuOut> r(rays.size());
    std::memcpy(r.data(), bytes.data(), r.size() * 32);
    return r;
}

} // namespace rch::tracer
