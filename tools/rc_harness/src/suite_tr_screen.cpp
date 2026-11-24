// Suite "tracer-screen": the screen-space tracer (shaders/rc/rc_trace.hlsl rcScreenMarch, rcTraceRay; Hi-Z passes in
// rc_trace_passes.hlsl; docs/rc-tracer.md §5).
//  1. RcWorldToClip / rcWorldFromDepth of the RcFrame the harness builds (both directions).
//  2. Hi-Z: the real CSHiZCopy + CSHiZReduce at an odd size, with the character mask: each texel is the exact min of
//     the shader's footprint and never larger than any mip-0 texel it nominally covers (conservative).
//  3. rcScreenMarch over the analytic plane + box (D24 depth, camera at 1e4 m) against a brute-force fine-step march
//     over the same depth image, with the same rules (start pixel skipped, thickness, sky dome, screen / near clip).
//     Kinds must match where the reference is unanimous under small jitters; HIT pixels and t must agree; analytic
//     consistency: a MISS has no scene hit before tMax, a HIT is near the analytic intersection.
//     Targeted families: rays aimed at the box front (HIT) and rays passing behind the box (HANDOFF: thickness).
//  4. rcTraceRay: screen hits return the t3 colour of the hit pixel; off-screen and near-plane exits hand over to the
//     voxel march and hit voxelized geometry outside the view; rays leaving into empty space return the sky.
#include "tracer.h"
#include "scene.h"

#include <iostream>
#include <set>
#include <sstream>

namespace rch {
namespace {

using namespace tracer;

constexpr uint32_t W = 192, H = 144;
constexpr float MaxDistance = 400.0f;

enum Kind : uint32_t { Hit = 0, Handoff = 1, Miss = 2 };
const char* kindName(uint32_t k) { return k == Hit ? "HIT" : k == Handoff ? "HANDOFF" : k == Miss ? "MISS" : "?"; }

struct Setup {
    scene::Camera cam;
    scene::Scene scn;
    scene::Images img;
    std::vector<float> depth; // as the GPU reads D24
    FrameConstants frame{};
    std::array<double, 3> camAbs = { 10000.3, 12.7, -10000.6 };
    std::array<float, 16> vp{};
};

struct Ref {
    uint32_t kind;
    double t;
    int px, py;
};

// Brute-force mirror of the rcScreenMarch rules over the CPU depth image (double precision), sampling the screen
// segment every `step` pixels. jx / jy shift the screen positions, jz the ray's device depth.
class Reference {
public:
    explicit Reference(const Setup& s) : m_s(s)
    {
        const rcv::Settings st{};
        m_thickMin = st.thicknessMin;
        m_thickScale = st.thicknessScale;
    }
    std::array<double, 4> clip(const D3& p) const
    {
        std::array<double, 4> c{};
        for (int r = 0; r < 4; ++r)
            c[r] = double(m_s.vp[r * 4 + 0]) * p[0] + double(m_s.vp[r * 4 + 1]) * p[1] + double(m_s.vp[r * 4 + 2]) * p[2] +
                double(m_s.vp[r * 4 + 3]);
        return c;
    }
    std::array<double, 4> clipDir(const D3& d) const
    {
        std::array<double, 4> c{};
        for (int r = 0; r < 4; ++r)
            c[r] = double(m_s.vp[r * 4 + 0]) * d[0] + double(m_s.vp[r * 4 + 1]) * d[1] + double(m_s.vp[r * 4 + 2]) * d[2];
        return c;
    }
    double viewZ(double d) const { return double(m_s.frame.proj[3]) / (d - double(m_s.frame.proj[2])); }

    Ref march(const D3& o, const D3& d, double tMin, double tMax, double jx = 0, double jy = 0, double jz = 0,
        double step = 0.1) const
    {
        const double nearW = std::max(1.5 * m_s.cam.nearZ, 0.02);
        const auto c0 = clip(add(o, mul(d, tMin)));
        const auto cd = clipDir(d);
        if (!(c0[3] > nearW))
            return { Handoff, tMin, -1, -1 };
        double tLen = tMax - tMin;
        if (!(tLen > 0))
            return { Miss, tMin, -1, -1 };
        bool clipped = false;
        if (cd[3] < 0) {
            const double tn = (nearW - c0[3]) / cd[3];
            if (tn < tLen) {
                tLen = std::max(tn, 0.0);
                clipped = true;
            }
        }
        std::array<double, 4> c1;
        for (int i = 0; i < 4; ++i)
            c1[i] = c0[i] + cd[i] * tLen;
        const double s0[3] = { c0[0] / c0[3] * 0.5 + 0.5, -c0[1] / c0[3] * 0.5 + 0.5, c0[2] / c0[3] };
        const double s1[3] = { c1[0] / c1[3] * 0.5 + 0.5, -c1[1] / c1[3] * 0.5 + 0.5, c1[2] / c1[3] };
        if (s0[0] < 0 || s0[1] < 0 || s0[0] >= 1 || s0[1] >= 1)
            return { Handoff, tMin, -1, -1 };
        const double D[3] = { s1[0] - s0[0], s1[1] - s0[1], s1[2] - s0[2] };
        double uLimit = 1.0;
        if (D[0] > 1e-9) uLimit = std::min(uLimit, (1.0 - s0[0]) / D[0]);
        if (D[0] < -1e-9) uLimit = std::min(uLimit, -s0[0] / D[0]);
        if (D[1] > 1e-9) uLimit = std::min(uLimit, (1.0 - s0[1]) / D[1]);
        if (D[1] < -1e-9) uLimit = std::min(uLimit, -s0[1] / D[1]);
        const bool offScreen = uLimit < 1.0;
        auto tAt = [&](double u) {
            const double denom = (1.0 - u) * c1[3] + u * c0[3];
            const double sv = denom > 1e-8 ? u * c0[3] / denom : u;
            return tMin + std::clamp(sv, 0.0, 1.0) * tLen;
        };
        const double lenPx = std::hypot(D[0] * W, D[1] * H) * uLimit;
        const int n = std::max(1, int(std::ceil(lenPx / step)));
        const int sx = int(std::floor((s0[0]) * W + jx)), sy = int(std::floor((s0[1]) * H + jy));
        bool left = false;
        for (int i = 1; i <= n; ++i) {
            const double u = uLimit * double(i) / n;
            const double x = (s0[0] + u * D[0]) * W + jx, y = (s0[1] + u * D[1]) * H + jy, z = s0[2] + u * D[2] + jz;
            const int px = std::clamp(int(std::floor(x)), 0, int(W) - 1), py = std::clamp(int(std::floor(y)), 0, int(H) - 1);
            if (!left) {
                if (px == sx && py == sy)
                    continue;
                left = true;
            }
            const double surface = m_s.depth[size_t(py) * W + px];
            if (surface > z)
                continue; // in front
            if (surface >= 1.0)
                return { Handoff, tAt(u), px, py };
            const double zSurf = viewZ(surface), zRay = viewZ(z);
            if (zSurf > MaxDistance)
                return { Miss, tAt(u), px, py };
            if (zRay - zSurf <= m_thickMin + m_thickScale * zSurf)
                return { Hit, tAt(u), px, py };
            return { Handoff, tAt(u), px, py };
        }
        return { (offScreen || clipped) ? Handoff : Miss, tAt(uLimit), -1, -1 };
    }

    // Kinds seen under jitter (screen +-0.15 px, depth +-2e-6, finer step).
    std::set<uint32_t> kinds(const D3& o, const D3& d, double tMin, double tMax, Ref& nominal) const
    {
        nominal = march(o, d, tMin, tMax);
        std::set<uint32_t> k = { nominal.kind };
        const double j[][4] = { { 0.15, 0, 0, 0.1 }, { -0.15, 0, 0, 0.1 }, { 0, 0.15, 0, 0.1 }, { 0, -0.15, 0, 0.1 },
            { 0, 0, 2e-6, 0.1 }, { 0, 0, -2e-6, 0.1 }, { 0, 0, 0, 0.03 } };
        for (const auto& v : j)
            k.insert(march(o, d, tMin, tMax, v[0], v[1], v[2], v[3]).kind);
        return k;
    }
    // Screen position (pixels) of a world point.
    std::array<double, 2> screen(const D3& p) const
    {
        const auto c = clip(p);
        return { (c[0] / c[3] * 0.5 + 0.5) * W, (-c[1] / c[3] * 0.5 + 0.5) * H };
    }
    double thickness(double z) const { return m_thickMin + m_thickScale * z; }

private:
    const Setup& m_s;
    double m_thickMin, m_thickScale;
};

Setup makeSetup()
{
    Setup s;
    s.cam.position = { 0.0f, 0.0f, 0.0f };
    s.cam.target = { 0.15f, -0.45f, 1.0f };
    s.cam.width = W;
    s.cam.height = H;
    s.scn.planeY = -2.95f;
    s.scn.box.lo = { -1.6f, -2.95f, 5.0f };
    s.scn.box.hi = { 1.9f, -0.8f, 8.0f };
    s.img = scene::render(s.scn, s.cam);
    s.depth.resize(s.img.depth.size());
    for (size_t i = 0; i < s.depth.size(); ++i)
        s.depth[i] = float(uint32_t(std::lround(double(std::clamp(s.img.depth[i], 0.0f, 1.0f)) * 16777215.0))) /
            16777215.0f;
    s.frame = makeFrameConstants(s.cam, s.camAbs, MaxDistance, 4.0f, 3);
    s.vp = s.cam.viewProjection();
    return s;
}

std::vector<uint32_t> packD24(const std::vector<float>& d)
{
    std::vector<uint32_t> w(d.size());
    for (size_t i = 0; i < d.size(); ++i)
        w[i] = uint32_t(std::lround(double(std::clamp(d[i], 0.0f, 1.0f)) * 16777215.0)) & 0xffffffu;
    return w;
}

void checkProjection(Context& ctx, const Passes& p, const Setup& s, ID3D11Buffer* frameCb, ID3D11Buffer* voxelCb)
{
    Rng rng(0x9e0);
    std::vector<GpuRay> rays;
    std::vector<D3> pts;
    for (int i = 0; i < 2000; ++i) {
        const D3 q = { rng.range(-20, 20), rng.range(-3, 5), rng.range(0.5, 60) };
        GpuRay r{};
        for (int k = 0; k < 3; ++k)
            r.o[k] = float(q[k]);
        r.d[0] = float(rng.next() % W);
        r.d[1] = float(rng.next() % H);
        r.tStart = float(rng.range(0.9, 0.9999));
        rays.push_back(r);
        pts.push_back(q);
    }
    const auto out = runRays(*ctx.gpu, p.project.Get(), frameCb, voxelCb, rays, nullptr, nullptr, nullptr, nullptr, nullptr);
    Reference ref(s);
    uint32_t clipBad = 0, recBad = 0;
    for (size_t i = 0; i < rays.size(); ++i) {
        const auto c = ref.clip(asFloat(pts[i]));
        for (int k = 0; k < 4; ++k)
            clipBad += std::abs(out[i].f(k) - c[k]) > 1e-5 * (std::abs(c[3]) + 1.0);
        const auto want = s.cam.reconstruct(uint32_t(rays[i].d[0]), uint32_t(rays[i].d[1]), rays[i].tStart);
        const double z = s.cam.viewZ(rays[i].tStart);
        for (int k = 0; k < 3; ++k)
            recBad += std::abs(out[i].f(4 + k) - want[k]) > 2e-4 * z + 1e-5;
    }
    ctx.checkMany(8000, clipBad, "RcWorldToClip (row_major, mul(v, M)) projects like the scene camera");
    ctx.checkMany(6000, recBad, "rcWorldFromDepth (RcClipToWorld) reconstructs the camera's pixel ray at the depth");
}

void checkHiZ(Context& ctx, const Passes& p)
{
    auto& gpu = *ctx.gpu;
    constexpr uint32_t w = 125, h = 93; // odd at every level
    Rng rng(0x412);
    std::vector<float> d(size_t(w) * h);
    for (auto& v : d)
        v = rng.uniform() < 0.05 ? 1.0f : float(rng.range(0.3, 0.999));
    std::vector<uint16_t> motion(size_t(w) * h * 2, scene::floatToHalf(2.0f));
    std::vector<bool> character(d.size(), false);
    for (uint32_t y = 20; y < 50; ++y)
        for (uint32_t x = 30; x < 41; ++x) {
            motion[(size_t(y) * w + x) * 2] = scene::floatToHalf(0.0f);
            character[size_t(y) * w + x] = true;
        }
    auto depth = gpu.depthTexture24(w, h, packD24(d).data());
    auto mot = gpu.texture2d(DXGI_FORMAT_R16G16_FLOAT, w, h, w * 4, motion.data());
    std::vector<float> dq(d.size());
    for (size_t i = 0; i < d.size(); ++i)
        dq[i] = float(uint32_t(std::lround(double(d[i]) * 16777215.0))) / 16777215.0f;

    scene::Camera cam;
    cam.width = w;
    cam.height = h;
    for (int masked = 0; masked < 2; ++masked) {
        FrameConstants f = makeFrameConstants(cam, { 0, 0, 0 }, MaxDistance, 4.0f, 3);
        f.frameInfo[2] = masked ? 4u : 0u; // RcFlagObjectMotion
        auto frameCb = gpu.constantBuffer(sizeof(f), &f);
        const auto k = voxelConstants(clipmapFor({ 0, 0, 0 }), nullptr, false, 1, 0, defaultFlags());
        auto voxelCb = gpu.constantBuffer(sizeof(k), &k);
        const HiZ hiz = createHiZ(gpu, w, h);
        buildHiZ(gpu, p, frameCb.Get(), voxelCb.Get(), depth.srv.Get(), mot.srv.Get(), hiz);
        // CPU mirror of the reduction (min of the 2x2 footprint, odd edges fold the extra row / column in).
        std::vector<std::vector<float>> cpu(hiz.mipSize.size());
        cpu[0] = dq;
        if (masked)
            for (size_t i = 0; i < d.size(); ++i)
                if (character[i])
                    cpu[0][i] = 1.0f;
        for (size_t m = 1; m < cpu.size(); ++m) {
            const uint32_t sw = hiz.mipSize[m - 1][0], sh = hiz.mipSize[m - 1][1];
            const uint32_t dw = hiz.mipSize[m][0], dh = hiz.mipSize[m][1];
            cpu[m].assign(size_t(dw) * dh, 1.0f);
            for (uint32_t y = 0; y < dh; ++y)
                for (uint32_t x = 0; x < dw; ++x) {
                    const uint32_t x1 = (x == dw - 1 && (sw & 1)) ? 2 : 1, y1 = (y == dh - 1 && (sh & 1)) ? 2 : 1;
                    float v = 1e30f;
                    for (uint32_t yy = 0; yy <= y1; ++yy)
                        for (uint32_t xx = 0; xx <= x1; ++xx)
                            v = std::min(v, cpu[m - 1][size_t(std::min(2 * y + yy, sh - 1)) * sw + std::min(2 * x + xx, sw - 1)]);
                    cpu[m][size_t(y) * dw + x] = v;
                }
        }
        uint32_t bad = 0, total = 0, notConservative = 0;
        for (size_t m = 0; m < cpu.size(); ++m) {
            const auto g = readMip(gpu, hiz, uint32_t(m));
            const uint32_t dw = hiz.mipSize[m][0], dh = hiz.mipSize[m][1];
            for (uint32_t y = 0; y < dh; ++y)
                for (uint32_t x = 0; x < dw; ++x) {
                    ++total;
                    const float v = g[size_t(y) * dw + x];
                    bad += v != cpu[m][size_t(y) * dw + x];
                    // Conservative: never above any mip-0 texel of the nominal footprint [x << m, (x + 1) << m).
                    for (uint32_t yy = y << m; yy < std::min((y + 1) << m, h); ++yy)
                        for (uint32_t xx = x << m; xx < std::min((x + 1) << m, w); ++xx)
                            notConservative += v > cpu[0][size_t(yy) * w + xx];
                }
        }
        const std::string tag = masked ? "Hi-Z (characters masked): " : "Hi-Z: ";
        ctx.checkMany(total, bad, tag + "every mip of the 125x93 chain is the exact min of its footprint (odd folds)");
        ctx.check(notConservative == 0, tag + "no texel is above any mip-0 texel it covers (" +
            std::to_string(hiz.mipSize.size()) + " mips)");
        ctx.check(hiz.mipSize.back()[0] == 1 && hiz.mipSize.back()[1] == 1, tag + "chain ends at 1x1 (as EnsureHiZ)");
    }
}

// Origins on visible surfaces, as CSDeposit computes them.
struct Origin {
    D3 o;
    D3 n;
    double z;
    uint32_t px, py;
};
std::vector<Origin> origins(const Setup& s, Rng& rng, size_t count)
{
    std::vector<Origin> out;
    while (out.size() < count) {
        const uint32_t x = uint32_t(rng.next() % W), y = uint32_t(rng.next() % H);
        const size_t i = size_t(y) * W + x;
        if (s.img.surface[i] == 0)
            continue;
        const float d = s.depth[i];
        const double z = s.cam.viewZ(d);
        const auto p = s.cam.reconstruct(x, y, d);
        D3 n = { scene::halfToFloat(s.img.normals[i * 4]), scene::halfToFloat(s.img.normals[i * 4 + 1]),
            scene::halfToFloat(s.img.normals[i * 4 + 2]) };
        const double pw = double(s.frame.params[2]) * z;
        out.push_back({ add({ p[0], p[1], p[2] }, mul(n, 2.0 * pw + 0.002 * z)), n, z, x, y });
    }
    return out;
}

double tMinFor(const Setup& s, const Reference& ref, const D3& o, double tMax)
{
    const rcv::Settings st{};
    const double z0 = std::max(ref.clip(o)[3], 0.05);
    return std::min(std::max(2.0 * double(s.frame.params[2]) * z0, double(st.minTMin)), 0.5 * tMax);
}

void checkScreenMarch(Context& ctx, const Passes& p, const Setup& s, ID3D11Buffer* frameCb, ID3D11Buffer* voxelCb,
    ID3D11Buffer* defaultVoxelCb,
    ID3D11ShaderResourceView* hiz)
{
    Reference ref(s);
    Rng rng(0x5c4e);
    struct Case {
        GpuRay ray;
        int family; // 0 random hemisphere, 1 aimed at the box front, 2 passing behind the box
    };
    std::vector<Case> cases;
    const double tMax = 30.0;
    auto add = [&](const D3& o, const D3& d, int family) {
        GpuRay r{};
        const D3 of = asFloat(o), df = asFloat(d);
        for (int k = 0; k < 3; ++k) {
            r.o[k] = float(of[k]);
            r.d[k] = float(df[k]);
        }
        r.tStart = float(tMinFor(s, ref, of, tMax));
        r.tEnd = float(tMax);
        cases.push_back({ r, family });
    };
    for (const Origin& o : origins(s, rng, 6000)) {
        D3 d = rng.direction();
        if (dot(d, o.n) < 0)
            d = mul(d, -1.0);
        add(o.o, d, 0);
    }
    const auto& b = s.scn.box;
    // 1: from the ground in front of the box (camera side) to points on its front face (z = lo.z, visible).
    for (int i = 0; i < 1500; ++i) {
        const D3 o = { rng.range(-3, 3), double(s.scn.planeY) + 0.01, rng.range(2.0, 4.0) };
        const D3 t = { rng.range(b.lo[0] + 0.2, b.hi[0] - 0.2), rng.range(b.lo[1] + 0.2, b.hi[1] - 0.2), double(b.lo[2]) };
        add(o, normalize(tracer::sub(t, o)), 1);
    }
    // 2: from the ground beside the box to ground points behind it (hidden from the camera): passes behind the box.
    for (int i = 0; i < 1500; ++i) {
        const double side = i % 2 ? 1.0 : -1.0;
        const D3 o = { side * rng.range(2.6, 3.6), double(s.scn.planeY) + 0.01, rng.range(4.0, 6.0) };
        const D3 t = { -side * rng.range(0.0, 1.0), double(s.scn.planeY) + rng.range(0.3, 1.0), rng.range(8.5, 10.0) };
        add(o, normalize(tracer::sub(t, o)), 2);
    }
    std::vector<GpuRay> rays;
    for (const auto& c : cases)
        rays.push_back(c.ray);
    const auto out = runRays(*ctx.gpu, p.screen.Get(), frameCb, voxelCb, rays, nullptr, nullptr, nullptr, hiz, nullptr);

    uint32_t unanimous = 0, kindBad = 0, ambiguousBad = 0, hitBad = 0, missBad = 0, analyticBad = 0, offBad = 0;
    std::array<std::array<uint32_t, 3>, 3> famKinds{};
    uint32_t analyticHits = 0, handoffBeforeHit = 0;
    std::string firstKind, firstHit, firstMiss, firstAnalytic;
    for (size_t i = 0; i < cases.size(); ++i) {
        const GpuRay& r = cases[i].ray;
        const D3 o = { r.o[0], r.o[1], r.o[2] }, d = { r.d[0], r.d[1], r.d[2] };
        const uint32_t gk = out[i].w[0];
        const double gt = out[i].f(1);
        Ref nominal;
        const auto ks = ref.kinds(o, d, r.tStart, r.tEnd, nominal);
        if (gk < 3)
            famKinds[cases[i].family][gk]++;
        if (ks.size() == 1) {
            ++unanimous;
            if (gk != nominal.kind) {
                ++kindBad;
                if (firstKind.empty()) {
                    std::ostringstream m;
                    m << "ray " << i << " (family " << cases[i].family << "): gpu " << kindName(gk) << " t " << gt << ", reference "
                      << kindName(nominal.kind) << " t " << nominal.t << " px " << nominal.px << "," << nominal.py;
                    firstKind = m.str();
                }
                continue;
            }
        } else if (!ks.count(gk)) {
            ++ambiguousBad;
            continue;
        }
        const scene::Vec3 of = { float(o[0]), float(o[1]), float(o[2]) }, dfv = { float(d[0]), float(d[1]), float(d[2]) };
        const auto analytic = s.scn.raycast(of, dfv, float(r.tEnd));
        if (gk == Hit && ks.size() == 1) {
            // Same pixel (within one) and the same place along the ray; a mismatch is re-checked with a 0.005 px
            // reference step (a pixel crossed only at a corner can hold the first hit).
            const int gx = int(out[i].w[2]), gy = int(out[i].w[3]);
            const auto ps = ref.screen(tracer::add(o, mul(d, gt)));
            auto same = [&](const Ref& rr) {
                const auto pr = ref.screen(tracer::add(o, mul(d, rr.t)));
                return rr.kind == Hit && std::abs(gx - rr.px) <= 1 && std::abs(gy - rr.py) <= 1 &&
                    std::hypot(ps[0] - pr[0], ps[1] - pr[1]) <= 1.5;
            };
            Ref fine = nominal;
            if (!same(nominal))
                fine = ref.march(o, d, r.tStart, r.tEnd, 0, 0, 0, 0.005);
            if (!same(fine)) {
                ++hitBad;
                if (firstHit.empty()) {
                    std::ostringstream m;
                    m << "ray " << i << ": gpu px " << gx << "," << gy << " t " << gt << "; reference px " << nominal.px << ","
                      << nominal.py << " t " << nominal.t;
                    firstHit = m.str();
                }
            }
            // Analytic: a true intersection lies within the thickness (view z) and 2 px of the hit.
            if (analytic) {
                ++analyticHits;
                const auto pa = ref.screen(tracer::add(o, mul(d, analytic->t)));
                const double za = ref.clip(tracer::add(o, mul(d, analytic->t)))[3], zg = ref.clip(tracer::add(o, mul(d, gt)))[3];
                if (std::hypot(ps[0] - pa[0], ps[1] - pa[1]) > 2.0 && std::abs(za - zg) > ref.thickness(za)) {
                    ++analyticBad;
                    if (firstAnalytic.empty()) {
                        std::ostringstream m;
                        m << "ray " << i << ": gpu t " << gt << " analytic t " << analytic->t;
                        firstAnalytic = m.str();
                    }
                }
            }
        }
        if (gk == Miss && ks.size() == 1 && analytic && analytic->t < 0.99 * r.tEnd) {
            ++missBad;
            if (firstMiss.empty()) {
                std::ostringstream m;
                m << "ray " << i << ": MISS but the scene is hit at t " << analytic->t;
                firstMiss = m.str();
            }
        }
        if (gk == Handoff && analytic && analytic->t < gt)
            ++handoffBeforeHit;
        if (gk == Handoff && nominal.px < 0 && ks.size() == 1) {
            // Screen / near exit: the returned t is where the segment leaves the screen or reaches the near clip.
            const auto c = ref.clip(tracer::add(o, mul(d, gt)));
            const auto sc = ref.screen(tracer::add(o, mul(d, gt)));
            const bool atBorder = sc[0] < 1.0 || sc[1] < 1.0 || sc[0] > W - 1.0 || sc[1] > H - 1.0;
            const bool atNear = c[3] < std::max(1.5 * s.cam.nearZ, 0.02) * 1.01 + 1e-3;
            const bool atStart = std::abs(gt - r.tStart) < 1e-4;
            offBad += !(atBorder || atNear || atStart);
        }
    }
    const uint32_t n = uint32_t(cases.size());
    ctx.checkMany(unanimous, kindBad, "rcScreenMarch kind = brute-force reference (unanimous under jitter)", firstKind);
    ctx.checkMany(n - unanimous, ambiguousBad, "rcScreenMarch kind is one of the reference's kinds near thresholds");
    ctx.checkMany(n, hitBad, "HIT: same pixel (+-1) and same place on the ray as the reference", firstHit);
    // Thickness heuristic false hits (the ray passes behind a surface by less than the thickness without touching it)
    // are by design; they must stay rare.
    ctx.check(analyticBad * 100 <= analyticHits, "HIT: at most 1 % of hits are thickness false hits away from the "
        "analytic intersection (" + std::to_string(analyticBad) + " / " + std::to_string(analyticHits) + "; " +
        (firstAnalytic.empty() ? std::string("none") : firstAnalytic) + ")");
    ctx.checkMany(n, missBad, "MISS: the analytic scene has no intersection before tMax", firstMiss);
    ctx.checkMany(n, offBad, "screen-exit / near-clip HANDOFF returns t at the screen border or near plane");
    ctx.check(famKinds[1][Hit] > famKinds[1][Handoff] + famKinds[1][Miss],
        "family 'aimed at the box front': mostly HIT (" + std::to_string(famKinds[1][Hit]) + " HIT, " +
            std::to_string(famKinds[1][Handoff]) + " HANDOFF, " + std::to_string(famKinds[1][Miss]) + " MISS)");
    ctx.check(famKinds[2][Handoff] > 0,
        "family 'passing behind the box': thickness exceeded gives HANDOFF (" + std::to_string(famKinds[2][Handoff]) +
            " HANDOFF, " + std::to_string(famKinds[2][Hit]) + " HIT, " + std::to_string(famKinds[2][Miss]) + " MISS)");
    std::ostringstream note;
    note << "screen march: " << unanimous << " / " << n << " rays unanimous; random family HIT " << famKinds[0][Hit]
         << " HANDOFF " << famKinds[0][Handoff] << " MISS " << famKinds[0][Miss] << "; " << handoffBeforeHit
         << " HANDOFFs had an analytic intersection before the hand-off t (left to the voxels)";
    ctx.note(note.str());

    // Default HiZIterations (64): results equal the unlimited ones, except rays that run out, which must HANDOFF.
    const auto def = runRays(*ctx.gpu, p.screen.Get(), frameCb, defaultVoxelCb, rays, nullptr, nullptr, nullptr, hiz,
        nullptr);
    uint32_t ranOut = 0, wrongOut = 0;
    for (size_t i = 0; i < rays.size(); ++i) {
        if (def[i].w[0] == out[i].w[0] && def[i].w[1] == out[i].w[1])
            continue;
        ++ranOut;
        wrongOut += def[i].w[0] != Handoff;
    }
    ctx.checkMany(n, wrongOut, "default 64 Hi-Z iterations: a ray that runs out returns HANDOFF (voxels continue)");
    const rcv::Settings st{};
    std::ostringstream budget;
    budget << "default HiZIterations " << st.hizIterations << " at " << W << "x" << H << ": " << ranOut << " / " << n
           << " rays run out (" << 100.0 * ranOut / n << " %)";
    ctx.note(budget.str());
}

void checkTraceRay(Context& ctx, const Passes& p, const Setup& s, ID3D11Buffer* frameCb, ID3D11ShaderResourceView* hiz)
{
    auto& gpu = *ctx.gpu;
    Reference ref(s);
    // Voxelized scene: ground slab, the visible box, a box behind the camera and one outside the view on the right.
    const Aabb behind = { { -2, -2.95, -9 }, { 2, 0.5, -6 } };
    const Aabb right = { { 12, -2.95, 4 }, { 14, 1.5, 9 } };
    const std::vector<Aabb> solids = { { { -40, -3.5, -40 }, { 40, -2.95, 40 } },
        { { s.scn.box.lo[0], s.scn.box.lo[1], s.scn.box.lo[2] }, { s.scn.box.hi[0], s.scn.box.hi[1], s.scn.box.hi[2] } },
        behind, right };
    const Clipmap cm = clipmapFor({ s.camAbs[0], s.camAbs[1], s.camAbs[2] });
    Grid g(cm);
    g.voxelize(solids);
    auto vox = createVoxelBuffers(gpu, 4, &g.words);
    auto k = voxelConstants(cm, nullptr, false, uint32_t(createHiZ(gpu, W, H).mipSize.size()), 0, defaultFlags());
    k.sky[0] = 0.5f;
    k.sky[1] = 0.25f;
    k.sky[2] = 0.125f;
    auto voxelCb = gpu.constantBuffer(sizeof(k), &k);
    // Scene colour encodes the pixel: (x + 1, y + 1, 7).
    std::vector<float> color(size_t(W) * H * 4);
    for (uint32_t y = 0; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x) {
            float* c = &color[(size_t(y) * W + x) * 4];
            c[0] = float(x + 1);
            c[1] = float(y + 1);
            c[2] = 7.0f;
            c[3] = 1.0f;
        }
    auto colorTex = gpu.texture2d(DXGI_FORMAT_R32G32B32A32_FLOAT, W, H, W * 16, color.data());

    Rng rng(0x7ace);
    const double tMax = 40.0;
    struct Case {
        GpuRay ray;
        int family; // 0 random, 1 to the box behind the camera, 2 to the box right of the view, 3 up into the sky
        double tTrue;
    };
    std::vector<Case> cases;
    auto firstSolid = [&](const D3& o, const D3& d, double t0, int& which) {
        double best = 1e30;
        which = -1;
        for (size_t i = 0; i < solids.size(); ++i) {
            double te;
            if (rayEnter(o, d, solids[i], t0, tMax, te) && te < best) {
                best = te;
                which = int(i);
            }
        }
        return best;
    };
    auto add = [&](const D3& o, const D3& d, int family, int wantSolid) {
        GpuRay r{};
        const D3 of = asFloat(o), df = asFloat(d);
        for (int c = 0; c < 3; ++c) {
            r.o[c] = float(of[c]);
            r.d[c] = float(df[c]);
        }
        r.tEnd = float(tMax);
        int which;
        const double tt = firstSolid(of, df, 0.05, which);
        if (wantSolid >= 0 && which != wantSolid)
            return;
        cases.push_back({ r, family, tt });
    };
    const auto os = origins(s, rng, 30000);
    size_t oi = 0;
    for (int i = 0; i < 3000; ++i, ++oi) {
        D3 d = rng.direction();
        if (dot(d, os[oi].n) < 0)
            d = mul(d, -1.0);
        add(os[oi].o, d, 0, -2);
    }
    auto aimAt = [&](const Aabb& b, int family, int solid, size_t count) {
        size_t made = 0;
        for (int guard = 0; guard < 40000 && made < count; ++guard, ++oi) {
            const Origin& o = os[oi % os.size()];
            const D3 t = { rng.range(b.lo[0], b.hi[0]), rng.range(b.lo[1] + 0.3, b.hi[1]), rng.range(b.lo[2], b.hi[2]) };
            const D3 d = normalize(tracer::sub(t, o.o));
            if (dot(d, o.n) <= 0.05)
                continue;
            const size_t before = cases.size();
            add(o.o, d, family, solid);
            made += cases.size() > before;
        }
    };
    aimAt(behind, 1, 2, 800);
    aimAt(right, 2, 3, 800);
    for (int i = 0; i < 500; ++i, ++oi) {
        const Origin& o = os[oi];
        if (o.n[1] < 0.5)
            continue;
        add(o.o, normalize({ rng.range(-0.3, 0.3), 1.0, rng.range(-0.3, 0.3) }), 3, -1);
    }
    std::vector<GpuRay> rays;
    for (const auto& c : cases)
        rays.push_back(c.ray);
    const auto tr = runRays(gpu, p.trace.Get(), frameCb, voxelCb.Get(), rays, colorTex.srv.Get(), vox.occSrv.Get(),
        vox.radSrv.Get(), hiz, nullptr);
    // Same rays through rcScreenMarch alone, with rcTraceRay's tMin.
    std::vector<GpuRay> sr = rays;
    for (auto& r : sr)
        r.tStart = float(tMinFor(s, ref, { r.o[0], r.o[1], r.o[2] }, r.tEnd));
    const auto sm = runRays(gpu, p.screen.Get(), frameCb, voxelCb.Get(), sr, nullptr, nullptr, nullptr, hiz, nullptr);

    uint32_t colorBad = 0, screenHits = 0, voxelBad = 0, skyBad = 0, kindBad = 0;
    std::array<std::array<uint32_t, 4>, 4> famKinds{};
    std::string firstVoxel, firstKind;
    for (size_t i = 0; i < cases.size(); ++i) {
        const uint32_t kind = tr[i].w[0];
        const double t = tr[i].f(1);
        const float rad[3] = { tr[i].f(3), tr[i].f(4), tr[i].f(5) };
        if (kind < 4)
            famKinds[cases[i].family][kind]++;
        const uint32_t s0 = sm[i].w[0];
        // rcTraceRay follows its screen march: HIT -> RC_HIT_SCREEN, MISS -> MISS with the sky (VerifyMiss off),
        // HANDOFF -> the voxel continuation (VOXEL / MISS / EXIT).
        const bool consistent = (s0 == Hit && kind == 0) || (s0 == Miss && kind == 2) || (s0 == Handoff && kind != 0);
        if (!consistent) {
            ++kindBad;
            if (firstKind.empty())
                firstKind = "ray " + std::to_string(i) + ": screen " + kindName(s0) + " -> trace kind " + std::to_string(kind);
        }
        if (kind == 0) {
            ++screenHits;
            // The colour is t3 of the hit pixel: decode it and check the ray is over that pixel at t.
            const D3 o = { cases[i].ray.o[0], cases[i].ray.o[1], cases[i].ray.o[2] };
            const D3 d = { cases[i].ray.d[0], cases[i].ray.d[1], cases[i].ray.d[2] };
            const auto sc = ref.screen(tracer::add(o, mul(d, t)));
            const double cx = double(rad[0]) - 0.5, cy = double(rad[1]) - 0.5; // pixel centre (x + 1) - 0.5
            colorBad += !(rad[2] == 7.0f && tr[i].w[2] == 1u && rad[0] == std::floor(rad[0]) &&
                rad[1] == std::floor(rad[1]) && std::abs(sc[0] - cx) <= 1.5 && std::abs(sc[1] - cy) <= 1.5);
        }
        if (kind == 2)
            skyBad += !(rad[0] == 0.5f && rad[1] == 0.25f && rad[2] == 0.125f);
        if (cases[i].family == 1 || cases[i].family == 2) {
            // Must be found in the voxels: hit no later than the solid's entry, and within the cone level's voxel
            // diagonal of it.
            const D3 o = { cases[i].ray.o[0], cases[i].ray.o[1], cases[i].ray.o[2] };
            const D3 d = { cases[i].ray.d[0], cases[i].ray.d[1], cases[i].ray.d[2] };
            const double tt = cases[i].tTrue;
            const rcv::Settings st{};
            const double want = std::max(tt * st.coneRatio / cm.voxelSize, 1.0);
            const uint32_t level = std::min(uint32_t(std::max(std::ceil(std::log2(want)), 0.0)) + 1u, 3u);
            // Lower bound: occupied voxels of level L lie inside the solids grown by one level-L voxel.
            double tLow = 1e30;
            const double grow = cm.size(level);
            for (const Aabb& b : solids) {
                Aabb gb = b;
                for (int a = 0; a < 3; ++a) {
                    gb.lo[a] -= grow;
                    gb.hi[a] += grow;
                }
                double te;
                if (rayEnter(o, d, gb, 0.0, tMax, te))
                    tLow = std::min(tLow, te);
            }
            const bool ok = kind == 1 && t <= tt + 1e-3 && t >= tLow - 1e-3;
            if (!ok) {
                ++voxelBad;
                if (firstVoxel.empty()) {
                    std::ostringstream m;
                    m << "ray " << i << " (family " << cases[i].family << "): kind " << kind << " t " << t << ", solid entry "
                      << tt << ", screen " << kindName(s0) << " t " << sm[i].f(1);
                    (void)o;
                    (void)d;
                    firstVoxel = m.str();
                }
            }
        }
    }
    const uint32_t n = uint32_t(cases.size());
    ctx.checkMany(n, kindBad, "rcTraceRay follows rcScreenMarch: HIT -> SCREEN, MISS -> MISS, HANDOFF -> voxels",
        firstKind);
    ctx.checkMany(screenHits, colorBad, "SCREEN hits return t3 of the pixel the ray is over at t (RC_RADIANCE_LIT)");
    ctx.checkMany(n, skyBad, "MISS returns RcTrSky");
    const uint32_t handed = famKinds[1][0] + famKinds[1][1] + famKinds[1][2] + famKinds[1][3] + famKinds[2][0] +
        famKinds[2][1] + famKinds[2][2] + famKinds[2][3];
    ctx.checkMany(handed, voxelBad,
        "near-plane / off-screen exits hand over to the voxels: VOXEL hit no later than the hidden box entry, inside the grown solids", firstVoxel);
    ctx.check(famKinds[1][1] + famKinds[2][1] > 100, "(setup) enough hidden-box rays (" + std::to_string(handed) + ")");
    std::ostringstream note;
    note << "rcTraceRay kinds (SCREEN/VOXEL/MISS/EXIT): random " << famKinds[0][0] << "/" << famKinds[0][1] << "/"
         << famKinds[0][2] << "/" << famKinds[0][3] << ", behind camera " << famKinds[1][0] << "/" << famKinds[1][1] << "/"
         << famKinds[1][2] << "/" << famKinds[1][3] << ", right of view " << famKinds[2][0] << "/" << famKinds[2][1] << "/"
         << famKinds[2][2] << "/" << famKinds[2][3] << ", sky " << famKinds[3][0] << "/" << famKinds[3][1] << "/"
         << famKinds[3][2] << "/" << famKinds[3][3];
    ctx.note(note.str());
}

void run(Context& ctx)
{
    if (!rcFileExists(ctx.options, "rc_trace.hlsl") || !rcFileExists(ctx.options, "rc_trace_passes.hlsl")) {
        ctx.skip("shaders/rc/rc_trace*.hlsl missing");
        return;
    }
    auto& gpu = *ctx.gpu;
    Passes p;
    std::string error;
    p.hizCopy = gpu.compileCs("rc_trace_passes.hlsl", "CSHiZCopy", { { "RC_PASS_HIZ", "1" } }, { ctx.options.rcShaderDir }, error);
    p.hizReduce = gpu.compileCs("rc_trace_passes.hlsl", "CSHiZReduce", { { "RC_PASS_HIZ", "1" } }, { ctx.options.rcShaderDir }, error);
    p.screen = gpu.compileCs("rc_trace_test.hlsl", "CSScreen", {}, shaderDirs(ctx.options), error);
    p.trace = gpu.compileCs("rc_trace_test.hlsl", "CSTrace", {}, shaderDirs(ctx.options), error);
    p.project = gpu.compileCs("rc_trace_test.hlsl", "CSProject", {}, shaderDirs(ctx.options), error);
    if (!ctx.check(p.hizCopy && p.hizReduce && p.screen && p.trace && p.project,
            "CSHiZCopy / CSHiZReduce and the rc_trace_test.hlsl entries compile")) {
        std::cout << error << "\n";
        return;
    }
    checkHiZ(ctx, p);

    const Setup s = makeSetup();
    auto depth = gpu.depthTexture24(W, H, packD24(s.img.depth).data());
    std::vector<uint16_t> motion(size_t(W) * H * 2, scene::floatToHalf(2.0f));
    auto mot = gpu.texture2d(DXGI_FORMAT_R16G16_FLOAT, W, H, W * 4, motion.data());
    auto frameCb = gpu.constantBuffer(sizeof(s.frame), &s.frame);
    const HiZ hiz = createHiZ(gpu, W, H);
    const Clipmap cm = clipmapFor({ s.camAbs[0], s.camAbs[1], s.camAbs[2] });
    const auto k = voxelConstants(cm, nullptr, false, uint32_t(hiz.mipSize.size()), 0, defaultFlags());
    auto voxelCb = gpu.constantBuffer(sizeof(k), &k);
    buildHiZ(gpu, p, frameCb.Get(), voxelCb.Get(), depth.srv.Get(), mot.srv.Get(), hiz);
    const auto mip0 = readMip(gpu, hiz, 0);
    uint32_t mip0Bad = 0;
    for (size_t i = 0; i < mip0.size(); ++i)
        mip0Bad += mip0[i] != s.depth[i];
    ctx.checkMany(uint32_t(mip0.size()), mip0Bad, "Hi-Z mip 0 of the scene = D24 depth as the GPU reads it");

    checkProjection(ctx, p, s, frameCb.Get(), voxelCb.Get());
    auto big = k;
    big.steps[0] = 4096; // the reference has no iteration budget; the default 64 is measured below
    auto bigCb = gpu.constantBuffer(sizeof(big), &big);
    checkScreenMarch(ctx, p, s, frameCb.Get(), bigCb.Get(), voxelCb.Get(), hiz.all.Get());
    checkTraceRay(ctx, p, s, frameCb.Get(), hiz.all.Get());
}

Register reg({ "tracer-screen", "Hi-Z, rcScreenMarch vs brute-force reference on plane+box, rcTraceRay hand-off", true,
    true, run });

} // namespace
} // namespace rch
