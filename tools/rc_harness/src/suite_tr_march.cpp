// Suite "tracer-march": rcVoxelMarch (shaders/rc/rc_trace.hlsl, docs/rc-tracer.md §6) through a synthetic clipmap at
// +-1e4 m (toroidal wrap), called by the harness shader rc_trace_test.hlsl CSMarch.
//  A. Exact: one level (cone 0 keeps the march at level 0), random sparse bricks (brick skip), rays inside the window.
//     The hit must be the first occupied voxel of an exact double DDA over the same grid.
//  B. Invariants over analytic solids voxelized consistently into all 4 levels, default cone rule (level changes):
//     a hit is an occupied voxel the ray is inside of at t; no ray passes the entry point of a solid inside the clipmap
//     without a hit; t >= tSelf; "left" happens outside the top level's interior. Plus the step budget at the default
//     VoxelSteps = 96 (reported) and a negative control.
#include "tracer.h"

#include <iostream>
#include <sstream>

namespace rch {
namespace {

using namespace tracer;

const D3 CamAbs = { 10000.3, 12.7, -10000.6 };

struct Result {
    bool hit, left, exhausted;
    float t;
    uint32_t level;
    I3 cell;
};

std::vector<Result> march(Context& ctx, const Passes& p, ID3D11Buffer* frameCb, ID3D11Buffer* voxelCb,
    const VoxelBuffers& v, const std::vector<GpuRay>& rays)
{
    const auto out = runRays(*ctx.gpu, p.march.Get(), frameCb, voxelCb, rays, nullptr, v.occSrv.Get(), v.radSrv.Get(),
        nullptr, nullptr);
    std::vector<Result> r(out.size());
    for (size_t i = 0; i < out.size(); ++i) {
        const auto& o = out[i];
        r[i] = { (o.w[0] & 1u) != 0, (o.w[0] & 2u) != 0, (o.w[0] & 4u) != 0, o.f(1), o.w[2],
            { int32_t(o.w[3]), int32_t(o.w[4]), int32_t(o.w[5]) } };
    }
    return r;
}

GpuRay makeRay(const D3& o, const D3& d, double t0, double t1, double tSelf, double cone, uint32_t steps)
{
    GpuRay r{};
    for (int i = 0; i < 3; ++i) {
        r.o[i] = float(o[i]);
        r.d[i] = float(d[i]);
    }
    r.tStart = float(t0);
    r.tEnd = float(t1);
    r.tSelf = float(tSelf);
    r.cone = float(cone);
    r.steps = steps;
    return r;
}
D3 rayO(const GpuRay& r) { return { r.o[0], r.o[1], r.o[2] }; }
D3 rayD(const GpuRay& r) { return { r.d[0], r.d[1], r.d[2] }; }

// Is P(t) inside the level cell (tolerance in voxels)?
bool insideCell(const Grid& g, uint32_t level, const D3& o, const D3& d, double t, const I3& cell, double tol)
{
    const D3 l = g.local(level, add(o, mul(d, t)));
    for (int i = 0; i < 3; ++i)
        if (l[i] < cell[i] - tol || l[i] > cell[i] + 1 + tol)
            return false;
    return true;
}

void exactSingleLevel(Context& ctx, const Passes& p, ID3D11Buffer* frameCb)
{
    auto& gpu = *ctx.gpu;
    const Clipmap cm = clipmapFor(CamAbs);
    Grid g(cm);
    Rng rng(0xdda0);
    // Level 0: ~20 % of bricks occupied, ~15 % of their voxels.
    for (uint32_t w = 0; w < rcv::kLevelWords; ++w)
        if (rng.uniform() < 0.2)
            for (uint32_t b = 0; b < 32; ++b)
                if (rng.uniform() < 0.15)
                    g.words[w] |= 1u << b;
    auto vox = createVoxelBuffers(gpu, 4, &g.words);
    const auto k = voxelConstants(cm, nullptr, false, 1, 0, defaultFlags());
    auto voxelCb = gpu.constantBuffer(sizeof(k), &k);

    const double v0 = cm.size(0);
    std::vector<GpuRay> rays;
    while (rays.size() < 20000) {
        // Segment strictly inside local [4, 124] of level 0 (no level change: rcVoxLevelAt needs [1, 127)).
        D3 a, b;
        for (int i = 0; i < 3; ++i) {
            a[i] = rng.range(4.0, 124.0);
            b[i] = rng.range(4.0, 124.0);
        }
        auto rel = [&](const D3& l) {
            D3 r;
            for (int i = 0; i < 3; ++i)
                r[i] = double(cm.originRel[0][i]) + l[i] * v0;
            return r;
        };
        const D3 o = rel(a), e = rel(b);
        const D3 d = normalize(sub(e, o));
        const double len = std::sqrt(dot(sub(e, o), sub(e, o)));
        if (len < 1.0)
            continue;
        rays.push_back(makeRay(o, d, rng.range(0.0, 0.5), len, 0.0, 0.0, 4096));
    }
    const auto res = march(ctx, p, frameCb, voxelCb.Get(), vox, rays);
    uint32_t bad = 0, ambiguous = 0, hits = 0;
    std::string first;
    const double eps = 1e-3 * v0;
    for (size_t i = 0; i < rays.size(); ++i) {
        const D3 o = rayO(rays[i]), d = normalize(rayD(rays[i]));
        const double t0 = rays[i].tStart, t1 = rays[i].tEnd;
        const auto spans = traverse(g, 0, o, d, t0, t1);
        const Span* firstHit = nullptr;
        bool tie = false;
        for (const Span& s : spans) {
            if (!g.getLocal(0, s.cell))
                continue;
            if (s.tOut - s.tIn < eps) {
                tie = true; // corner / edge graze: GPU may or may not take it
                continue;
            }
            firstHit = &s;
            break;
        }
        if (firstHit)
            for (const Span& s : spans)
                tie |= std::abs(s.tIn - firstHit->tIn) < eps && s.cell != firstHit->cell;
        const Result& r = res[i];
        bool ok;
        if (firstHit) {
            ++hits;
            const bool exact = r.hit && r.level == 0 && r.cell == firstHit->cell && std::abs(r.t - firstHit->tIn) <= eps;
            ok = exact || (tie && r.hit && r.level == 0 && g.getLocal(0, r.cell) &&
                              insideCell(g, 0, o, d, r.t, r.cell, 1e-3) && r.t <= firstHit->tIn + eps);
            ambiguous += !exact && ok;
        } else {
            ok = (!r.hit && !r.exhausted && !r.left) ||
                (tie && r.hit && g.getLocal(0, r.cell) && insideCell(g, 0, o, d, r.t, r.cell, 1e-3));
        }
        if (!ok) {
            ++bad;
            if (first.empty()) {
                std::ostringstream s;
                s << "ray " << i << ": gpu hit " << r.hit << " L" << r.level << " cell (" << r.cell[0] << "," << r.cell[1]
                  << "," << r.cell[2] << ") t " << r.t << " flags left " << r.left << " exh " << r.exhausted << "; cpu ";
                if (firstHit)
                    s << "(" << firstHit->cell[0] << "," << firstHit->cell[1] << "," << firstHit->cell[2] << ") t " << firstHit->tIn;
                else
                    s << "no hit";
                first = s.str();
            }
        }
    }
    ctx.checkMany(uint32_t(rays.size()), bad,
        "A: single level (cone 0), random bricks at 1e4 m: the hit is the first occupied voxel of an exact DDA", first);
    std::ostringstream n;
    n << "A: " << hits << " / " << rays.size() << " rays hit; " << ambiguous << " accepted as edge/corner ties";
    ctx.note(n.str());
}

void analyticLevels(Context& ctx, const Passes& p, ID3D11Buffer* frameCb)
{
    auto& gpu = *ctx.gpu;
    const Clipmap cm = clipmapFor(CamAbs);
    Grid g(cm);
    std::vector<Aabb> solids = {
        { { -90, -3.0, -90 }, { 90, -2.6, 90 } },        // ground slab
        { { 3, -2.6, 4 }, { 5, 1.0, 9 } },               // box
        { { -8.0, -2.6, -6.0 }, { -7.9, 3.0, 6.0 } },    // 10 cm wall
        { { 20, -2.6, -30 }, { 26, 15, -24 } },          // tower
        { { -60, -2.6, 40 }, { -40, 8, 41 } },           // far wall (level 2/3 range)
        { { 70, 0, 70 }, { 95, 30, 100 } },              // block at ~110 m (top level)
        { { -1.0, 4.0, -1.0 }, { 1.0, 4.3, 1.0 } },      // ceiling slab above the camera
    };
    g.voxelize(solids);
    auto vox = createVoxelBuffers(gpu, 4, &g.words);
    const auto k = voxelConstants(cm, nullptr, false, 1, 0, defaultFlags());
    auto voxelCb = gpu.constantBuffer(sizeof(k), &k);
    const rcv::Settings s{};
    const double v0 = cm.size(0), selfSkip = s.selfSkip * v0;

    auto insideSolid = [&](const D3& q, double margin) {
        for (const Aabb& b : solids) {
            bool in = true;
            for (int i = 0; i < 3; ++i)
                in &= q[i] > b.lo[i] - margin && q[i] < b.hi[i] + margin;
            if (in)
                return true;
        }
        return false;
    };
    Rng rng(0x5011d);
    std::vector<GpuRay> rays;
    std::vector<bool> fromSurface;
    while (rays.size() < 30000) {
        const bool surface = rays.size() % 5 == 0;
        D3 o;
        if (surface) {
            // On top of the ground slab or a box face: starts inside its own (occupied) voxel; tSelf must skip it.
            o = { rng.range(-40, 40), -2.6 + 0.01, rng.range(-40, 40) };
        } else {
            o = { rng.range(-60, 60), rng.range(-2.4, 25), rng.range(-60, 60) };
            if (insideSolid(o, 1.0))
                continue;
        }
        D3 d = rng.direction();
        if (surface && d[1] < 0)
            d[1] = -d[1];
        rays.push_back(makeRay(o, d, rng.range(0.0, 1.0), rng.range(20.0, 200.0), surface ? selfSkip : 0.0,
            s.coneRatio, 4096));
        fromSurface.push_back(surface);
    }
    const auto res = march(ctx, p, frameCb, voxelCb.Get(), vox, rays);

    uint32_t occBad = 0, insideBad = 0, passBad = 0, selfBad = 0, leftBad = 0, exhausted = 0, hits = 0, lefts = 0;
    std::string firstPass, firstInside;
    std::array<uint32_t, 4> hitLevels{};
    for (size_t i = 0; i < rays.size(); ++i) {
        const D3 o = rayO(rays[i]), d = normalize(rayD(rays[i]));
        const Result& r = res[i];
        const double t0 = rays[i].tStart, t1 = rays[i].tEnd;
        exhausted += r.exhausted;
        if (r.hit) {
            ++hits;
            hitLevels[std::min(r.level, 3u)]++;
            occBad += !(r.level < 4 && g.getLocal(r.level, r.cell));
            if (!(r.level < 4 && insideCell(g, r.level, o, d, r.t, r.cell, 2e-3))) {
                ++insideBad;
                if (firstInside.empty()) {
                    std::ostringstream m;
                    m << "ray " << i << " L" << r.level << " t " << r.t;
                    firstInside = m.str();
                }
            }
            selfBad += r.t < rays[i].tSelf - 1e-6 || r.t < t0 - 1e-6;
        }
        if (r.left) {
            ++lefts;
            const D3 l = g.local(3, add(o, mul(d, r.t)));
            bool outside = false;
            for (int a = 0; a < 3; ++a)
                outside |= l[a] < 1.0 + 1e-3 || l[a] > 127.0 - 1e-3;
            leftBad += !outside;
        }
        if (fromSurface[i])
            continue;
        // No pass-through: first solid entry inside the top level's interior must be hit no later than it.
        double tTrue = 1e30;
        for (const Aabb& b : solids) {
            double te;
            if (rayEnter(o, d, b, t0, t1, te))
                tTrue = std::min(tTrue, te);
        }
        if (tTrue < t1) {
            const D3 l = g.local(3, add(o, mul(d, tTrue)));
            bool interior = true;
            for (int a = 0; a < 3; ++a)
                interior &= l[a] > 1.01 && l[a] < 126.99;
            if (interior && !(r.hit && r.t <= tTrue + 2e-4 * cm.size(3))) {
                ++passBad;
                if (firstPass.empty()) {
                    std::ostringstream m;
                    m << "ray " << i << ": solid entry t " << tTrue << ", gpu hit " << r.hit << " t " << r.t << " left "
                      << r.left << " exhausted " << r.exhausted;
                    firstPass = m.str();
                }
            }
        }
    }
    const uint32_t n = uint32_t(rays.size());
    ctx.checkMany(n, occBad, "B: every hit is an occupied voxel of the reported level");
    ctx.checkMany(n, insideBad, "B: the hit point o + d t lies inside the reported cell", firstInside);
    ctx.checkMany(n, passBad, "B: no ray passes a solid's entry point inside the clipmap without a hit (cone levels)",
        firstPass);
    ctx.checkMany(n, selfBad, "B: hits are at t >= tSelf (origin's own voxel skipped) and >= tStart");
    ctx.checkMany(n, leftBad, "B: 'left' is reported outside the top level's interior");
    ctx.checkMany(n, exhausted, "B: no ray exhausts a 4096-step budget");
    std::ostringstream note;
    note << "B: " << hits << " hits (L0 " << hitLevels[0] << ", L1 " << hitLevels[1] << ", L2 " << hitLevels[2] << ", L3 "
         << hitLevels[3] << "), " << lefts << " left the clipmap";
    ctx.note(note.str());

    // Default budget (VoxelSteps = 96): how often does a ray run out (EXIT in rcTraceRay)?
    std::vector<GpuRay> budget = rays;
    for (auto& r : budget)
        r.steps = s.voxelSteps;
    const auto rb = march(ctx, p, frameCb, voxelCb.Get(), vox, budget);
    uint32_t ex = 0, changed = 0;
    for (size_t i = 0; i < rb.size(); ++i) {
        ex += rb[i].exhausted;
        // Within budget the result must be the same as with the large budget.
        if (!rb[i].exhausted)
            changed += rb[i].hit != res[i].hit || (rb[i].hit && (rb[i].cell != res[i].cell || rb[i].level != res[i].level));
    }
    ctx.checkMany(n, changed, "B: rays that finish within 96 steps give the same result as with 4096");
    std::ostringstream e;
    e << "B: default VoxelSteps " << s.voxelSteps << ": " << ex << " / " << n << " rays exhausted ("
      << 100.0 * ex / n << " %)";
    ctx.note(e.str());

    // Empty grid: rays to tMax 51 m (the contract tMax at c0 = 0.25 m) must reach it or leave, within 96 steps.
    {
        Grid empty(cm);
        auto ev = createVoxelBuffers(gpu, 4, &empty.words);
        std::vector<GpuRay> er;
        Rng r2(0xe3);
        for (int i = 0; i < 4000; ++i)
            er.push_back(makeRay({ r2.range(-10, 10), r2.range(-2, 10), r2.range(-10, 10) }, r2.direction(), 0.1, 51.0,
                0.0, s.coneRatio, s.voxelSteps));
        const auto out = march(ctx, p, frameCb, voxelCb.Get(), ev, er);
        uint32_t eHit = 0, eEx = 0;
        for (const auto& r : out) {
            eHit += r.hit;
            eEx += r.exhausted;
        }
        ctx.checkMany(uint32_t(er.size()), eHit, "empty grid: no hits");
        std::ostringstream m;
        m << "empty grid, tMax 51 m, 96 steps: " << eEx << " / " << er.size() << " rays exhausted (EXIT instead of MISS)";
        ctx.note(m.str());
        ctx.check(eEx == 0, "empty grid: 96 steps (empty-brick jumps) reach tMax 51 m without running out");
    }

    // Negative control: remove the ground slab from the GPU copy at level 0..3; rays that hit it must now miss it,
    // so the pass-through check above would fire.
    {
        Grid holed = g;
        for (uint32_t l = 0; l < 4; ++l)
            for (int32_t z = 0; z < 128; ++z)
                for (int32_t x = 0; x < 128; ++x)
                    for (int32_t y = 0; y < 128; ++y) {

                        const double yLo = double(cm.originRel[l][1]) + double(y) * cm.size(l), yHi = yLo + cm.size(l);
                        if (yLo < -2.6 && yHi > -3.0) // overlaps the ground slab
                            holed.setAbs(l, { cm.origin[l][0] + x, cm.origin[l][1] + y, cm.origin[l][2] + z }, false);
                    }
        auto hv = createVoxelBuffers(gpu, 4, &holed.words);
        std::vector<GpuRay> down;
        for (int i = 0; i < 200; ++i)
            down.push_back(makeRay({ 10.0 + 0.1 * i, 2.0, -10.0 }, { 0.0, -1.0, 0.0 }, 0.0, 40.0, 0.0, s.coneRatio, 4096));
        const auto out = march(ctx, p, frameCb, voxelCb.Get(), hv, down);
        const auto intact = march(ctx, p, frameCb, voxelCb.Get(), vox, down);
        uint32_t groundIntact = 0;
        for (const auto& r : intact)
            groundIntact += r.hit && r.t > 4.0 && r.t < 4.7;
        ctx.check(groundIntact == down.size(), "negative control: with the slab present every downward ray hits it (" +
            std::to_string(groundIntact) + " / 200)");
        uint32_t ground = 0;
        for (const auto& r : out)
            ground += r.hit && r.t > 4.0 && r.t < 4.7;
        ctx.check(ground == 0, "negative control: with the slab removed from the grid no ray reports it");
    }
}

void run(Context& ctx)
{
    if (!rcFileExists(ctx.options, "rc_trace.hlsl")) {
        ctx.skip("shaders/rc/rc_trace.hlsl missing");
        return;
    }
    Passes p;
    std::string error;
    p.march = ctx.gpu->compileCs("rc_trace_test.hlsl", "CSMarch", {}, shaderDirs(ctx.options), error);
    if (!ctx.check(p.march != nullptr, "rc_trace_test.hlsl CSMarch (real rc_trace.hlsl) compiles")) {
        std::cout << error << "\n";
        return;
    }
    FrameConstants f{};
    auto frameCb = ctx.gpu->constantBuffer(sizeof(f), &f);
    exactSingleLevel(ctx, p, frameCb.Get());
    analyticLevels(ctx, p, frameCb.Get());
}

Register reg({ "tracer-march", "rcVoxelMarch vs exact DDA and analytic solids (brick skip, levels, wrap)", true, true,
    run });

} // namespace
} // namespace rch
