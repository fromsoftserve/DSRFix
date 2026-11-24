// Suite 2, fog part: CSInject's sun visibility per froxel and the GATE-0 view (shaders/vol/vol_gate0.hlsl) against
// the CPU mirror of docs/vol-fog.md section 4 after the F2/F3 fixes (fog_rig.cpp MirrorSunVis):
//   - selected cascade, else the next coarser one whose rect (inset by 1 texel; 2.5 for GATE-0) covers the point;
//   - the last cascade fades toward UncoveredSun (Range.w) over EdgeFade (Mode.z); outside every cascade = UncoveredSun.
// Plus targeted tests for the fixes: no quadrant bleed with the inset (mask atlases), and continuity of the
// uncovered fade (uniformly shadowed atlas).
#include "fog_rig.h"
#include "mirror.h"
#include "shadow_fixture.h"

#include <algorithm>

namespace vh
{
namespace
{
V3 LightAxis(const Fixture& f)
{
    V3 n = UvNullDir(f.c[0]);
    const V3 d{ f.dir[0], f.dir[1], f.dir[2] };
    return Dot(n, d) < 0 ? n * -1.0 : n;
}

constexpr UINT kGx = 160, kGy = 90, kGz = 64;

FogCB SunCB(const Fixture& f)
{
    FogCB cb = MakeCB(f, 2560, 1440, kGx, kGy, kGz);
    cb.sunDir[3] = 1.0f;   // sun on
    cb.sunColor[3] = 0.0f; // g = 0 -> phase 1, so in-scatter / sigma = visibility
    return cb;
}

std::vector<FroxelVis> RunVis(const FogCB& cb, ID3D11ShaderResourceView* atlas, const CmpFn& cmp, bool probe)
{
    const UINT gx = static_cast<UINT>(cb.grid[0]), gy = static_cast<UINT>(cb.grid[1]), gz = static_cast<UINT>(cb.grid[2]);
    Vol3D out = MakeVol(gx, gy, gz), hist = MakeVol(gx, gy, gz);
    RunInject(cb, out, hist.srv.Get(), atlas);
    return InjectVis(cb, ReadVol(out), cmp, 0.0, probe);
}

// A point the mirror calls uncovered that a float-rounding nudge of the inset would cover: not a fair test point.
bool UncoveredTie(const FogCB& cb, V3 p, double inset)
{
    return MirrorCascade(cb, p, inset - 2e-6).used >= 0;
}

// ---------------------------------------------------------------------------- real synthetic atlas
void FogVisibility(const Fixture& f, ShadowRig& rig)
{
    const FogCB cb = SunCB(f);
    const CmpFn cmp = [&rig](double u, double v, double ref) { return SampleCmp(rig.atlas, u, v, ref, 0, 0); };
    const auto fv = RunVis(cb, rig.atlasTex.srv.Get(), cmp, true);
    if (fv.empty())
        return;
    const V3 eye{ cb.eye[0], cb.eye[1], cb.eye[2] };
    const V3 axis = LightAxis(f);
    const double U = cb.range[3];
    int n = 0, finiteBad = 0, uncovered = 0, uncoveredBad = 0, fallback = 0, fade3 = 0, stable = 0, bad = 0, edgeBad = 0;
    int analytic = 0, analyticBad = 0;
    double worst = 0;
    std::string first;
    for (size_t i = 0; i < fv.size(); ++i)
    {
        const FroxelVis& v = fv[i];
        if (!v.finite)
        {
            ++finiteBad;
            continue;
        }
        ++n;
        const SunLookup& l = v.l;
        if (l.c0 >= 0 && l.used < 0)
        {
            ++uncovered;
            if (!UncoveredTie(cb, v.p, cb.shadowFade[3]))
                uncoveredBad += std::fabs(v.gpu - U) > 2e-3 ? 1 : 0;
            continue;
        }
        fallback += l.used > l.c0 ? 1 : 0;
        fade3 += l.FadeWeight(cb.mode[2]) < 1.0 ? 1 : 0;
        if (v.stable)
        {
            ++stable;
            const double d = std::fabs(v.gpu - v.mirror);
            worst = std::max(worst, d);
            if (d > 1.0 / 64 + 2e-3 && bad++ == 0)
                first = Fmt("froxel %zu gpu %.4f mirror %.4f c0 %d used %d", i, v.gpu, v.mirror, l.c0, l.used);
        }
        else
        {
            const double rr = 0.005 + 2e-4 * std::fabs(l.viewZ);
            double lo = v.mirror, hi = v.mirror;
            for (const V3& o : { V3{ rr, 0, 0 }, V3{ -rr, 0, 0 }, V3{ 0, rr, 0 }, V3{ 0, -rr, 0 }, V3{ 0, 0, rr }, V3{ 0, 0, -rr } })
            {
                const double q = MirrorSunVis(cb, v.p + o, cmp);
                lo = std::min(lo, q);
                hi = std::max(hi, q);
            }
            edgeBad += (v.gpu < lo - 1.0 / 32 || v.gpu > hi + 1.0 / 32) ? 1 : 0;
        }
        // mirror vs the analytic plate shadow: fully covered (no edge fade), full shadow strength, away from cell edges
        if (l.c0 < 0 || l.FadeWeight(cb.mode[2]) < 1.0)
            continue;
        const V3 p = v.p;
        const SunLookup lx = MirrorCascade(cb, p + V3{ 0.05, 0, 0 }, cb.shadowFade[3]);
        const SunLookup lz = MirrorCascade(cb, p + V3{ 0, 0, 0.05 }, cb.shadowFade[3]);
        if (lx.used != l.used || lz.used != l.used)
            continue; // finite difference crosses a split / rect edge
        const double texel = 0.05 / (std::min(std::hypot(lx.u - l.u, lx.v - l.v), std::hypot(lz.u - l.u, lz.v - l.v)) * 4096.0);
        if (rig.scene.EdgeDistance(p, axis) < 2.0 * texel + 0.02)
            continue;
        const double fade = std::clamp((f.param[1] - Len(p - eye)) * f.param[2], 0.0, 1.0);
        // within half a metre of the plate plane the stored plate depth (texel centre's light ray) and the
        // receiver's own ray differ by more than the depth gap: acne, not a lookup property
        if (fade < 1.0 || std::fabs(p.y - rig.scene.plateY) < 0.5)
            continue;
        ++analytic;
        if (std::fabs(v.mirror - rig.scene.Visibility(p, axis)) > 1e-6 && analyticBad++ < 2)
            Info(Fmt("%s analytic miss: y-plate %.3f m, edge %.3f m, texel %.4f m, mirror %.3f, viewZ %.1f, cascade %d",
                f.name, p.y - rig.scene.plateY, rig.scene.EdgeDistance(p, axis), texel, v.mirror, l.viewZ, l.used));
    }
    Info(Fmt("%s fog: %d froxels, %d (%.1f%%) outside every cascade, %d on a coarser fallback cascade, %d in an "
             "edge fade (no coarser cascade behind), %d stable, %d analytic",
        f.name, n, uncovered, 100.0 * uncovered / std::max(n, 1), fallback, fade3, stable, analytic));
    Check(finiteBad == 0, "fog shadow: inject output finite with sigma > 0", Fmt("%s %d bad", f.name, finiteBad));
    Check(uncoveredBad == 0, "fog shadow: froxels outside every (inset) cascade rect = UncoveredSun (Range.w)",
        Fmt("%s %d of %d off", f.name, uncoveredBad, uncovered));
    Check(bad == 0, "fog shadow: CSInject visibility == mirror (inset, coarser fallback, last-cascade fade), stable froxels",
        Fmt("%s %d of %d, max %.4f %s", f.name, bad, stable, worst, first.c_str()));
    Check(edgeBad == 0, "fog shadow: CSInject inside the mirror's range at shadow / cascade edges", Fmt("%s %d bad", f.name, edgeBad));
    Check(analyticBad == 0, "fog shadow: mirror == analytic plate shadow (covered, away from edges)",
        Fmt("%s %d of %d", f.name, analyticBad, analytic));
    Check(n == static_cast<int>(kGx * kGy * kGz), "fog shadow: every froxel written", Fmt("%s %d", f.name, n));
}

// ---------------------------------------------------------------------------- F3: quadrant bleed
// Mask atlas for cascade k: texels whose centre lies inside Clamp[k] hold depth 1.0 (nothing closer: lit), every other
// texel 0 (any ref > 0 reads shadowed). A tap that stays inside the quadrant then compares exactly like an ideal
// lookup (shadowed only when ref > 1); any read of the neighbouring quadrant or the border shows up as shadow.
std::vector<uint32_t> MaskAtlas(const Fixture& f, int k)
{
    const int n = 4096;
    std::vector<uint32_t> t(static_cast<size_t>(n) * n, 0u);
    const auto& cl = f.c[k].clamp;
    for (int y = 0; y < n; ++y)
    {
        const double cy = (y + 0.5) / n;
        if (cy < cl[1] || cy > cl[3])
            continue;
        for (int x = 0; x < n; ++x)
        {
            const double cx = (x + 0.5) / n;
            if (cx >= cl[0] && cx <= cl[2])
                t[static_cast<size_t>(y) * n + x] = 0xffffffu;
        }
    }
    return t;
}

// Weight the hardware filter gives to texels whose centre lies outside the rect, for a tap at (u, v) with integer
// texel offsets -o..o (GATE-0: o = 1, averaged over the 9 taps like its PCF). Double precision; the hardware's 8-bit
// filter weights differ by up to ~1/256 per tap.
double FootprintLeak(double u, double v, const float* cl, int o)
{
    const int n = 4096;
    auto axis = [&](double t, double lo, double hi, int off) {
        const double x = t * n - 0.5, i0 = std::floor(x), fr = x - i0;
        double w = 0;
        for (int k = 0; k < 2; ++k)
        {
            const double c = (i0 + k + off + 0.5) / n;
            if (c < lo || c > hi)
                w += k ? fr : 1.0 - fr;
        }
        return w;
    };
    double s = 0;
    int taps = 0;
    for (int oy = -o; oy <= o; ++oy)
        for (int ox = -o; ox <= o; ++ox)
        {
            const double wx = axis(u, cl[0], cl[2], ox), wy = axis(v, cl[1], cl[3], oy);
            s += 1.0 - (1.0 - wx) * (1.0 - wy);
            ++taps;
        }
    return s / taps;
}

struct BleedStats
{
    int tested = 0, bleed = 0;     // bleed: GPU reads shadow the in-quadrant answer does not have (> 1/128)
    int leaking = 0;               // points whose footprint (double) leaks > 1/256 of its weight outside the rect
    int modelBad = 0;              // |GPU - (in-quadrant answer - leak)| above the filter-weight precision
    double maxLeak = 0;
    std::string first, firstModel;
};

constexpr double kGateTie = 0.25 / 4096; // GATE-0 reconstructs from the depth buffer: allow 1/4 texel of position error

void BleedFog(const Fixture& f, int k, ID3D11ShaderResourceView* atlas, float insetUv, BleedStats& st)
{
    FogCB cb = SunCB(f);
    cb.shadowFade[0] = 2e5f; // fade = 1 everywhere in range
    cb.shadowFade[1] = 1e-5f;
    cb.shadowFade[3] = insetUv;
    const CmpFn ideal = [](double, double, double ref) { return ref > 1.0 ? 1.0 : 0.0; };
    const auto fv = RunVis(cb, atlas, ideal, false);
    const auto& cl = f.c[k].clamp;
    for (size_t i = 0; i < fv.size(); ++i)
    {
        const FroxelVis& v = fv[i];
        const SunLookup& l = v.l;
        if (l.used != k || l.margin < 2e-6 || l.z < 1e-3 || l.z > 0.999)
            continue; // other cascades / float-rounding ties on the rect edge / refs the mask cannot discriminate
        ++st.tested;
        const double raw = std::min({ l.u - cl[0], cl[2] - l.u, l.v - cl[1], cl[3] - l.v }) * 4096.0;
        const double leak = FootprintLeak(l.u, l.v, cl.data(), 0);
        // the leaked weight reads shadowed (texel 0 < ref); in an edge fade (no coarser cascade behind) it is weighted by
        // edge / EdgeFade like the measured term
        const double t = l.FadeWeight(cb.mode[2]);
        const double model = v.mirror - leak * t;
        st.leaking += leak > 1.0 / 256 ? 1 : 0;
        st.maxLeak = std::max(st.maxLeak, leak);
        if (std::fabs(v.gpu - model) > 2.5 / 256 + 2e-3 && st.modelBad++ == 0)
            st.firstModel = Fmt("froxel %zu cascade %d %.2f texel in: gpu %.4f, model %.4f (leak %.4f)", i, k, raw, v.gpu, model, leak);
        if (std::fabs(v.gpu - v.mirror) > 1.0 / 128 && st.bleed++ == 0)
            st.first = Fmt("froxel %zu cascade %d, %.2f texel from the rect edge: gpu %.4f, in-quadrant answer %.4f", i, k, raw,
                v.gpu, v.mirror);
    }
}

void BleedGate0(const Fixture& f, ShadowRig& rig, int k, ID3D11ShaderResourceView* atlas, float texelUv, BleedStats& st)
{
    FogCB cb = MakeCB(f, rig.width, rig.height);
    cb.mode[0] = 2.0f;
    cb.shadowFade[0] = 2e5f;
    cb.shadowFade[1] = 1e-5f;
    cb.shadowFade[3] = texelUv;
    Tex2D out = MakeTex2D(rig.width, rig.height, DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_UNKNOWN,
        DXGI_FORMAT_R32G32B32A32_FLOAT, nullptr, 0);
    RunGate0(cb, rig.depthTex.srv.Get(), atlas, out.rtv.Get(), rig.width, rig.height);
    const std::vector<float> px = ReadbackFloat4(out.tex.Get());
    const auto& cl = f.c[k].clamp;
    for (UINT y = 0; y < rig.height; ++y)
        for (UINT x = 0; x < rig.width; ++x)
        {
            const size_t i = static_cast<size_t>(y) * rig.width + x;
            if (rig.depth[i] >= 1.0f)
                continue;
            const SunLookup l = MirrorCascade(cb, rig.Receiver(x, y), 2.5 * texelUv); // the doc's GATE-0 inset
            if (l.used != k || l.margin < kGateTie || l.z < 1e-3 || l.z > 0.999)
                continue;
            ++st.tested;
            const double raw = std::min({ l.u - cl[0], cl[2] - l.u, l.v - cl[1], cl[3] - l.v }) * 4096.0;
            const double want = l.z > 1.0 ? 0.0 : 1.0; // rate = 1 - fade * s with the in-quadrant s
            // the depth-reconstructed position differs slightly from the mirror's: take the leak over +-0.3 texel
            double leakLo = 1, leakHi = 0;
            for (double du : { -0.3, 0.0, 0.3 })
                for (double dv : { -0.3, 0.0, 0.3 })
                {
                    const double lk = FootprintLeak(l.u + du / 4096, l.v + dv / 4096, cl.data(), 1);
                    leakLo = std::min(leakLo, lk);
                    leakHi = std::max(leakHi, lk);
                }
            st.leaking += leakHi > 1.0 / 256 ? 1 : 0;
            st.maxLeak = std::max(st.maxLeak, leakHi);
            const double got = want - px[i * 4]; // shadow the GPU added
            if ((got < leakLo - 1.5 / 256 - 2e-3 || got > leakHi + 1.5 / 256 + 2e-3) && st.modelBad++ == 0)
                st.firstModel = Fmt("px (%u,%u) cascade %d %.2f texel in: extra shadow %.4f, model leak %.4f..%.4f", x, y, k, raw, got,
                    leakLo, leakHi);
            if (std::fabs(px[i * 4] - want) > 1.0 / 128 && st.bleed++ == 0)
                st.first = Fmt("px (%u,%u) cascade %d, %.2f texel from the rect edge: rate %.4f, in-quadrant answer %.1f", x, y, k,
                    raw, px[i * 4], want);
        }
}

void QuadrantBleed(const Fixture& f, ShadowRig& rig)
{
    BleedStats fog, fog0, gate, gate1;
    for (int k = 0; k < 4; ++k)
    {
        const auto mask = MaskAtlas(f, k);
        Tex2D a = MakeTex2D(4096, 4096, DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_R24_UNORM_X8_TYPELESS, DXGI_FORMAT_UNKNOWN,
            mask.data(), 4096 * 4);
        BleedFog(f, k, a.srv.Get(), 1.0f / 4096.0f, fog);
        BleedFog(f, k, a.srv.Get(), 0.0f, fog0);                  // v1: no inset (control)
        BleedGate0(f, rig, k, a.srv.Get(), 1.0f / 4096.0f, gate); // 2.5-texel inset
        BleedGate0(f, rig, k, a.srv.Get(), 0.4f / 4096.0f, gate1); // 1-texel inset: too small for 3x3 + 2x2 (control)
    }
    Info(Fmt("%s bleed: fog %d froxels tested, %d leaking; inset-0 control %d of %d leak (max %.3f), %d bleed; GATE-0 %d px "
             "tested, %d leaking; 1-texel control %d of %d leak (max %.3f), %d bleed",
        f.name, fog.tested, fog.leaking, fog0.leaking, fog0.tested, fog0.maxLeak, fog0.bleed, gate.tested, gate.leaking,
        gate1.leaking, gate1.tested, gate1.maxLeak, gate1.bleed));
    Check(fog.bleed == 0 && fog.leaking == 0, "fog shadow (F3): 2x2 tap never reads the neighbouring quadrant / border (1-texel inset)",
        Fmt("%s %d of %d bleed, %d footprints leak %s", f.name, fog.bleed, fog.tested, fog.leaking, fog.first.c_str()));
    Check(fog0.modelBad == 0 && fog.modelBad == 0,
        "fog shadow (F3): mask test model: GPU = in-quadrant answer - leaked footprint weight (inset 0 control and 1 texel)",
        Fmt("%s control %d bad, inset %d bad %s%s", f.name, fog0.modelBad, fog.modelBad, fog0.firstModel.c_str(),
            fog.firstModel.c_str()));
    Check(gate.bleed == 0 && gate.leaking == 0,
        "gate0 (F3): 3x3 offsets + 2x2 PCF never read the neighbouring quadrant / border (2.5-texel inset)",
        Fmt("%s %d of %d bleed, %d footprints leak %s", f.name, gate.bleed, gate.tested, gate.leaking, gate.first.c_str()));
    Check(gate1.modelBad == 0 && gate.modelBad == 0,
        "gate0 (F3): mask test model: rate = 1 - leaked footprint weight (1-texel control and 2.5 texels)",
        Fmt("%s control %d bad, inset %d bad %s%s", f.name, gate1.modelBad, gate.modelBad, gate1.firstModel.c_str(),
            gate.firstModel.c_str()));
}


// ---------------------------------------------------------------------------- F2 / R1: uncovered fade continuity
// Every texel 0: every covered point reads fully shadowed (ref > 0), so the visibility field is the coverage rule
// alone: 0 inside the cascades, lerp(U, 0, edge / EdgeFade) near a cascade edge with no coarser cascade behind (any
// cascade, R1), U outside every cascade.
struct Steps
{
    double maxStep[12]{}; // per cascade of the covered froxel (+4: a coarser cascade covers it, "behind"; +8: the pair straddles a split, c0 differs): max |dvis| to an uncovered neighbour (any axis)
    double maxXY[12]{};   // the same, x/y neighbours only
    int pairs[12]{};
    std::string worst[12];
};

// Lean pass over the inject volume (category per froxel from the mirror, GPU visibility), for big grids.
Steps BoundarySteps(const FogCB& cb, ID3D11ShaderResourceView* atlas)
{
    const UINT gx = static_cast<UINT>(cb.grid[0]), gy = static_cast<UINT>(cb.grid[1]), gz = static_cast<UINT>(cb.grid[2]);
    Vol3D out = MakeVol(gx, gy, gz), hist = MakeVol(gx, gy, gz);
    RunInject(cb, out, hist.srv.Get(), atlas);
    const auto vol = ReadVol(out);
    Steps st;
    if (vol.empty())
        return st;
    const size_t n = static_cast<size_t>(gx) * gy * gz;
    std::vector<float> vis(n), vz(n);
    std::vector<signed char> cat(n), c0v(n);
    for (UINT z = 0; z < gz; ++z)
        for (UINT y = 0; y < gy; ++y)
            for (UINT x = 0; x < gx; ++x)
            {
                const size_t i = (static_cast<size_t>(z) * gy + y) * gx + x;
                const SunLookup l = MirrorCascade(cb, FroxelCentreCpu(cb, x, y, z), cb.shadowFade[3]);
                cat[i] = static_cast<signed char>(l.c0 < 0 ? -2 : (l.used >= 0 && l.behind ? l.used + 4 : l.used));
                c0v[i] = static_cast<signed char>(l.c0);
                vis[i] = vol[i * 4] / vol[i * 4 + 3];
                vz[i] = static_cast<float>(l.viewZ);
            }
    for (UINT z = 0; z < gz; ++z)
        for (UINT y = 0; y < gy; ++y)
            for (UINT x = 0; x < gx; ++x)
            {
                const size_t i = (static_cast<size_t>(z) * gy + y) * gx + x;
                const size_t nb[3] = { x + 1 < gx ? i + 1 : i, y + 1 < gy ? i + gx : i, z + 1 < gz ? i + static_cast<size_t>(gx) * gy : i };
                for (int ax = 0; ax < 3; ++ax)
                {
                    const size_t j = nb[ax];
                    if (j == i || cat[i] == -2 || cat[j] == -2 || (cat[i] == -1) == (cat[j] == -1))
                        continue; // only pairs across the coverage boundary (covered <-> uncovered)
                    const double d = std::fabs(vis[i] - vis[j]);
                    const int k = cat[i] == -1 ? cat[j] : cat[i];
                    const int c = (c0v[i] != c0v[j] && k < 4) ? 8 + k : k; // behind pairs stay in 4..7
                    ++st.pairs[c];
                    if (ax < 2)
                        st.maxXY[c] = std::max(st.maxXY[c], d);
                    if (d > st.maxStep[c])
                    {
                        st.maxStep[c] = d;
                        st.worst[c] = Fmt("axis %c at (%u,%u,%u), viewZ %.1f / %.1f m, vis %.3f / %.3f", "xyz"[ax], x, y, z, vz[i],
                            vz[j], vis[i], vis[j]);
                    }
                }
            }
    return st;
}

void UncoveredContinuity(const Fixture& f)
{
    std::vector<uint32_t> zeros(64 * 64, 0u);
    Tex2D a = MakeTex2D(64, 64, DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_R24_UNORM_X8_TYPELESS, DXGI_FORMAT_UNKNOWN, zeros.data(),
        64 * 4);
    const CmpFn dark = [](double, double, double ref) { return ref > 0.0 ? 1.0 : 0.0; };
    FogCB cb = SunCB(f);
    cb.shadowFade[0] = 2e5f;
    cb.shadowFade[1] = 1e-5f;
    const double U = cb.range[3];
    const auto fv = RunVis(cb, a.srv.Get(), dark, false);
    if (fv.empty())
        return;
    int bad = 0, n = 0, behindBand = 0, behindBad = 0, openBand = 0;
    std::string first;
    for (size_t i = 0; i < fv.size(); ++i)
    {
        const FroxelVis& v = fv[i];
        if (v.l.c0 < 0 || (v.l.used >= 0 && v.l.margin < 2e-6) || (v.l.used < 0 && UncoveredTie(cb, v.p, cb.shadowFade[3])))
            continue;
        ++n;
        if (std::fabs(v.gpu - v.mirror) > 2e-3 && bad++ == 0)
            first = Fmt("froxel %zu gpu %.4f mirror %.4f used %d behind %d edge %.4f", i, v.gpu, v.mirror, v.l.used, v.l.behind,
                v.l.edge);
        if (v.l.used >= 0 && v.l.edge < cb.mode[2])
        {
            if (v.l.behind)
            {
                // edge band of a cascade with a coarser cascade behind: unchanged, the measured value (0 here), no fade.
                // Skip points where the coarser cover is a float tie.
                if (MirrorCascade(cb, v.p, cb.shadowFade[3] + 2e-6).behind)
                {
                    ++behindBand;
                    behindBad += std::fabs(v.gpu) > 2e-3 ? 1 : 0;
                }
            }
            else
                openBand += v.l.used < 3 ? 1 : 0;
        }
    }
    Check(bad == 0, "fog shadow (F2/R1): shadowed atlas: visibility == coverage rule (0 / edge fade without a coarser "
                    "cascade behind / UncoveredSun)",
        Fmt("%s %d of %d %s", f.name, bad, n, first.c_str()));
    Check(behindBad == 0, "fog shadow (R1): edge band of a cascade with a coarser cascade behind it is not faded (measured value)",
        Fmt("%s %d of %d froxels faded", f.name, behindBad, behindBand));
    Info(Fmt("%s R1: %d froxels in a cascade 0-2 edge band with uncovered air beyond (faded), %d in edge bands with a "
             "coarser cascade behind (not faded)",
        f.name, openBand, behindBand));
    // Neighbour steps across the coverage boundary, per cascade of the covered froxel. The fade must remove the hard
    // step (v1: 1.0; inset without fade: U) wherever the froxels resolve the fade: its width is EdgeFade of the rect in
    // atlas uv, so along a view ray it can be narrower than one slice (R2). Checked on x/y at the default grid and on
    // all axes with 512 slices.
    const Steps base = BoundarySteps(cb, a.srv.Get());
    FogCB fine = cb;
    SetGrid(fine, kGx, kGy, 512); // 8x the slices: ~0.7 m at 65 m
    const Steps st512 = BoundarySteps(fine, a.srv.Get());
    // Covered froxels whose used cascade has a coarser cascade behind are not faded (the doc's rule), so where the
    // coarser rect ends within one froxel of the finer one the step stays hard: reported, not checked.
    for (int c = 4; c < 8; ++c)
        if (st512.pairs[c] > 0)
            Info(Fmt("%s coverage boundary at cascade %d with a coarser cascade behind (no fade by rule): 160x90x64 max step %.3f "
                     "(%d pairs); 512 slices max step %.3f (%d pairs; worst %s)",
                f.name, c - 4, base.maxStep[c], base.pairs[c], st512.maxStep[c], st512.pairs[c], st512.worst[c].c_str()));
    // Pairs straddling a split (the far froxel selects the next cascade, which does not cover it; the near one has no
    // coarser cascade behind): R4 fades over the last EdgeFade of the depth range, so with 512 slices the shell step
    // must be small. At 64 slices one slice can exceed the fade band (reported).
    for (int c = 8; c < 12; ++c)
        if (base.pairs[c] + st512.pairs[c] > 0)
        {
            Info(Fmt("%s split boundary: cascade %d covered / next cascade uncovered across a split: 160x90x64 max step %.3f "
                     "(%d pairs); 512 slices max step %.3f (%d pairs; worst %s)",
                f.name, c - 8, base.maxStep[c], base.pairs[c], st512.maxStep[c], st512.pairs[c], st512.worst[c].c_str()));
            // bound: the fade slope U / (EdgeFade * depth range) times the slice spacing at the split; cascade 2 of
            // s4_b12 (31.4-62.6 m, 0.7 m slices at 62 m) gives 0.5 * 0.7 / 3.1 = 0.11
            Check(st512.pairs[c] == 0 || st512.maxStep[c] <= 0.12,
                "fog shadow (R4): split-shell step small where the next cascade does not cover (512 slices, <= 0.12 = fade slope x slice)",
                Fmt("%s cascade %d max step %.3f %s", f.name, c - 8, st512.maxStep[c], st512.worst[c].c_str()));
        }
    for (int c = 0; c < 4; ++c)
    {
        if (base.pairs[c] == 0 && st512.pairs[c] == 0)
            continue;
        Info(Fmt("%s coverage boundary at cascade %d: 160x90x64 max step x/y %.3f, all %.3f (%d pairs); 160x90x512 max step %.3f "
                 "(%d pairs; worst %s); inset without fade would be %.2f",
            f.name, c, base.maxXY[c], base.maxStep[c], base.pairs[c], st512.maxStep[c], st512.pairs[c], st512.worst[c].c_str(), U));
        Check(base.pairs[c] == 0 || base.maxXY[c] < 0.5 * U,
            "fog shadow (F2/R1): no hard x/y step where a cascade meets uncovered air (default grid)",
            Fmt("%s cascade %d max x/y step %.3f (limit %.2f) %s", f.name, c, base.maxXY[c], 0.5 * U, base.worst[c].c_str()));
        Check(st512.pairs[c] == 0 || st512.maxStep[c] < 0.5 * U,
            "fog shadow (F2/R1): no hard step in x/y/z where a cascade meets uncovered air (512 slices resolve the fade)",
            Fmt("%s cascade %d max step %.3f (limit %.2f) %s", f.name, c, st512.maxStep[c], 0.5 * U, st512.worst[c].c_str()));
    }
    // UncoveredSun really is the constant: U = 0 and U = 1 move uncovered froxels with it
    for (const float u2 : { 0.0f, 1.0f })
    {
        FogCB c2 = cb;
        c2.range[3] = u2;
        const auto f2 = RunVis(c2, a.srv.Get(), dark, false);
        int unc = 0, off = 0;
        for (const FroxelVis& v : f2)
            if (v.l.c0 >= 0 && v.l.used < 0 && !UncoveredTie(c2, v.p, c2.shadowFade[3]))
            {
                ++unc;
                off += std::fabs(v.gpu - u2) > 2e-3 ? 1 : 0;
            }
        Check(off == 0, "fog shadow (F2): uncovered froxels follow Range.w (UncoveredSun)",
            Fmt("%s U=%.0f: %d of %d off", f.name, u2, off, unc));
    }
}

// ---------------------------------------------------------------------------- GATE-0 vs mirror (real atlas)
void NewGate0(const Fixture& f, ShadowRig& rig)
{
    FogCB cb = MakeCB(f, rig.width, rig.height);
    cb.mode[0] = 2.0f;
    cb.gateParam[0] = 1.0f;
    cb.gateColor[0] = cb.gateColor[1] = cb.gateColor[2] = 1.0f;
    cb.shadowFade[0] = 2e5f;
    cb.shadowFade[1] = 1e-5f;
    const double inset = 2.5 * cb.shadowFade[3];
    Tex2D out = MakeTex2D(rig.width, rig.height, DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_UNKNOWN,
        DXGI_FORMAT_R32G32B32A32_FLOAT, nullptr, 0);
    RunGate0(cb, rig.depthTex.srv.Get(), rig.atlasTex.srv.Get(), out.rtv.Get(), rig.width, rig.height);
    const std::vector<float> px = ReadbackFloat4(out.tex.Get());
    auto pcf = [&](V3 p, SunLookup* lo) {
        const SunLookup l = MirrorCascade(cb, p, inset);
        if (lo)
            *lo = l;
        if (l.used < 0)
            return -1.0;
        double s = 0;
        for (int j = -1; j <= 1; ++j)
            for (int i = -1; i <= 1; ++i)
                s += SampleCmp(rig.atlas, l.u, l.v, l.z, i, j);
        return std::min(s / 9.0, 1.0);
    };
    int unc = 0, uncBad = 0, stable = 0, bad = 0, fallback = 0;
    double worst = 0;
    for (UINT y = 0; y < rig.height; ++y)
        for (UINT x = 0; x < rig.width; ++x)
        {
            const size_t i = static_cast<size_t>(y) * rig.width + x;
            if (rig.depth[i] >= 1.0f)
                continue;
            const V3 p = rig.Receiver(x, y);
            SunLookup l;
            const double m = pcf(p, &l);
            if (l.c0 < 0)
                continue;
            if (l.used < 0)
            {
                if (MirrorCascade(cb, p, inset - kGateTie).used >= 0)
                    continue; // within the depth-reconstruction error of a rect edge
                ++unc;
                uncBad += (px[i * 4] != 0.6f || px[i * 4 + 1] != 0.8f || px[i * 4 + 2] != 1.0f) ? 1 : 0;
                continue;
            }
            fallback += l.used > l.c0 ? 1 : 0;
            const double r = 0.01 + 6e-4 * l.viewZ;
            double lo = m, hi = m;
            bool sameCascade = true;
            for (const V3& o : { V3{ r, 0, 0 }, V3{ -r, 0, 0 }, V3{ 0, 0, r }, V3{ 0, 0, -r } })
            {
                SunLookup lq;
                const double q = pcf(p + o, &lq);
                sameCascade = sameCascade && lq.used == l.used;
                lo = std::min(lo, q);
                hi = std::max(hi, q);
            }
            if (!sameCascade || hi - lo >= 1e-3)
                continue;
            ++stable;
            const double d = std::fabs((1.0 - px[i * 4]) - m);
            worst = std::max(worst, d);
            bad += d > 1.0 / 64 ? 1 : 0;
        }
    Info(Fmt("%s gate0: %d uncovered px, %d on a coarser fallback cascade, %d stable", f.name, unc, fallback, stable));
    Check(uncBad == 0, "gate0 (vol_gate0.hlsl): px outside every (2.5-texel inset) cascade drawn 'uncovered' (light blue)",
        Fmt("%s %d of %d", f.name, uncBad, unc));
    Check(bad == 0, "gate0 (vol_gate0.hlsl): 3x3 PCF with inset + fallback == mirror on covered stable pixels",
        Fmt("%s %d of %d, max %.4f", f.name, bad, stable, worst));
}
}

void FogShadowSuite(ShadowRig& rig)
{
    if (!FogPresent() || !Passes().ok)
    {
        Pending("fog shadow: CSInject sun visibility", "vol_fog.hlsl not present or did not build");
        return;
    }
    FogVisibility(*rig.f, rig);
    NewGate0(*rig.f, rig);
    QuadrantBleed(*rig.f, rig);
    UncoveredContinuity(*rig.f);
}
}
