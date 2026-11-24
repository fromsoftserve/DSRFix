// Suite "tracer-deposit": the real CSDeposit (shaders/rc/rc_trace_passes.hlsl, contract §10) on top of a seeded probe
// frame (probe_rig.h), all four record phases.
//  - Counters: rays (18) = screen hits (19) + exits (20) + misses (21) + voxel hits (22), each equal to the per-ray
//    kinds of a harness copy of the deposit's ray set-up (rc_deposit_rays.hlsl, real rcTraceRayN); no other counter
//    changes.
//  - Accumulators: predicted bit for bit from those rays with the §10 rule (HIT: pass-through below k, radiance at k;
//    MISS: pass-through everywhere, sky radiance in cascade 3; EXIT: pass-through while the interval ends before t),
//    fixed-point radiance, count units, the CPU rcFind of the parent probes and the bins.
//  - k is the interval the formula predicts (CPU rcHitCascade mirror).
//  Scenario "sky": box under the ground, empty voxel grid, constant sky: every ray is a MISS, sky lands in cascade 3.
//  Scenario "scene": plane + box on screen and in the voxels: screen hits, voxel hits and misses together.
//  Two-LOD deposit (d60fbe9, RcVoxReserved[2] = {DepositUpper, LodOverlap}): each ray also goes into the upper chain
//  (record probes +4, cell rcCellSize(lower + 1)) with round(16 wUpper) count units and the lower gets the rest;
//  weight-0 chains are skipped; with a third of the records' upper probes knocked out (RcNoProbe at t6) the whole ray
//  goes to the lower chain. Accumulators (sums, ray and pass units, so T) are predicted bit for bit per chain.
#include "probe_rig.h"
#include "tracer.h"

#include <iostream>
#include <sstream>

namespace rch {
namespace {

using namespace tracer;

struct RayOut {
    uint32_t w[32];
    float f(int i) const
    {
        float v;
        std::memcpy(&v, &w[i], 4);
        return v;
    }
};

struct Cfg {
    bool sky = false, voxels = true;
    bool twoChain = false; // RcVoxReserved[2].x (DepositUpper)
    float overlap = 1.0f;  // RcVoxReserved[2].y (LodOverlap)
    bool knockOut = false; // every 3rd record loses its upper probe (missing-upper fallback)
};

void scenario(Context& ctx, const Cfg& cfg)
{
    auto& gpu = *ctx.gpu;
    const bool sky = cfg.sky, voxels = cfg.voxels;
    std::ostringstream tagS;
    tagS << (sky ? "sky" : "scene") << (voxels ? "" : " (Voxels=0)");
    if (cfg.twoChain)
        tagS << " [two-chain, overlap " << cfg.overlap << (cfg.knockOut ? ", 1/3 uppers missing" : "") << "]";
    else
        tagS << " [lower chain only]";
    tagS << ": ";
    const std::string tag = tagS.str();
    rig::Rig rig(ctx, true, sky);
    if (!rig.init())
        return;
    const rig::Readback rb = rig.frame(1, false, 0, true);

    Passes p;
    std::string error;
    p.hizCopy = gpu.compileCs("rc_trace_passes.hlsl", "CSHiZCopy", { { "RC_PASS_HIZ", "1" } }, { ctx.options.rcShaderDir }, error);
    p.hizReduce = gpu.compileCs("rc_trace_passes.hlsl", "CSHiZReduce", { { "RC_PASS_HIZ", "1" } }, { ctx.options.rcShaderDir }, error);
    p.deposit = gpu.compileCs("rc_trace_passes.hlsl", "CSDeposit", {}, { ctx.options.rcShaderDir }, error);
    auto rays = gpu.compileCs("rc_deposit_rays.hlsl", "CSDepositRays", {}, shaderDirs(ctx.options), error);
    if (!ctx.check(p.hizCopy && p.hizReduce && p.deposit && rays,
            tag + "CSDeposit, Hi-Z passes and rc_deposit_rays.hlsl compile (cs_5_0, O3, WX)")) {
        std::cout << error << "\n";
        return;
    }

    const auto& cam = rig.camera();
    const auto& scn = rig.sceneDesc();
    const Clipmap cm = clipmapFor({ rig.camAbs()[0], rig.camAbs()[1], rig.camAbs()[2] });
    Grid grid(cm);
    if (!sky)
        grid.voxelize({ { { -40, double(scn.planeY) - 0.5, -40 }, { 40, double(scn.planeY), 40 } },
            { { scn.box.lo[0], scn.box.lo[1], scn.box.lo[2] }, { scn.box.hi[0], scn.box.hi[1], scn.box.hi[2] } } });
    auto vox = createVoxelBuffers(gpu, 4, &grid.words);
    const HiZ hiz = createHiZ(gpu, cam.width, cam.height);
    auto k = voxelConstants(cm, nullptr, false, uint32_t(hiz.mipSize.size()), 1, defaultFlags());
    k.sky[0] = 0.5f;
    k.sky[1] = 0.25f;
    k.sky[2] = 0.125f;
    if (!voxels)
        k.frame[3] &= ~uint32_t(rcv::kFlagVoxels); // screen tracer only: hand-offs become EXIT
    k.reserved[2][0] = cfg.twoChain ? 1.0f : 0.0f;
    k.reserved[2][1] = cfg.overlap;
    auto voxelCb = gpu.constantBuffer(sizeof(k), &k);
    buildHiZ(gpu, p, rig.frameCb(), voxelCb.Get(), rig.depthSrv(), rig.motionSrv(), hiz);
    std::vector<float> color(size_t(cam.width) * cam.height * 4);
    for (uint32_t y = 0; y < cam.height; ++y)
        for (uint32_t x = 0; x < cam.width; ++x) {
            float* c = &color[(size_t(y) * cam.width + x) * 4];
            c[0] = 0.25f + float(x) / 64.0f;
            c[1] = float(y) / 48.0f;
            c[2] = 0.3f;
            c[3] = 1.0f;
        }
    auto colorTex = gpu.texture2d(DXGI_FORMAT_R32G32B32A32_FLOAT, cam.width, cam.height, cam.width * 16, color.data());
    auto lights = gpu.rawBuffer(rcv::kLightListBytes);
    auto lightsSrv = gpu.rawSrv(lights.Get());
    gpu.clearUav(gpu.rawUav(lights.Get()).Get(), 0);
    auto stats = gpu.rawBuffer(64 * 4);
    auto statsUav = gpu.rawUav(stats.Get());
    gpu.clearUav(statsUav.Get(), 0);
    const auto records = rig.records();
    auto out = gpu.rawBuffer(records[0] * records[1] * 128);
    auto outUav = gpu.rawUav(out.Get());

    // Baselines.
    std::array<std::vector<uint32_t>, 4> accum;
    for (uint32_t n = 0; n < 4; ++n)
        accum[n] = rig.accum(n);
    const auto countersBefore = rig.read().counters;

    auto tableSrv = rig.tableSrv();
    auto probesSrv = rig.probesSrv();
    // Record probes (lower, upper per record); with knockOut every 3rd record's upper is RcNoProbe.
    std::vector<uint32_t> recordWords = rb.records;
    std::vector<bool> knocked(recordWords.size() / 2, false);
    if (cfg.knockOut)
        for (size_t i = 0; i < knocked.size(); i += 3) {
            knocked[i] = true;
            recordWords[2 * i + 1] = contract::NoProbe;
        }
    auto recordBuf = gpu.rawBuffer(uint32_t(recordWords.size() * 4), recordWords.data(), false);
    auto recordSrv = gpu.rawSrv(recordBuf.Get());
    std::vector<ID3D11ShaderResourceView*> srvs(15, nullptr);
    srvs[0] = rig.depthSrv();
    srvs[1] = rig.normalsSrv();
    srvs[2] = rig.motionSrv();
    srvs[3] = colorTex.srv.Get();
    srvs[4] = tableSrv.Get();
    srvs[5] = probesSrv.Get();
    srvs[6] = recordSrv.Get();
    srvs[8] = vox.occSrv.Get();
    srvs[9] = vox.radSrv.Get();
    srvs[12] = hiz.all.Get();
    srvs[14] = lightsSrv.Get();
    const std::vector<ID3D11Buffer*> cbs = { rig.frameCb(), rig.passCb(), voxelCb.Get() };
    const uint32_t gx = ((records[0] + 1) / 2 + 7) / 8, gy = ((records[1] + 1) / 2 + 7) / 8;

    std::array<int64_t, 6> kinds{}; // rays, screen, exit, miss, voxel, direct
    uint32_t traced = 0, levelSkips = 0, kBad = 0, kNear = 0, skyBad = 0, missOnly = 0, cellBad = 0;
    uint32_t unitsBad = 0, fallbacks = 0, fallbackBad = 0, upperRays = 0, upperZero = 0, lowerZero = 0, kUpperBad = 0;
    std::array<uint32_t, 4> kindCount{};
    for (uint32_t phase = 1; phase <= 4; ++phase) {
        auto& f = rig.constants();
        f.frameInfo[0] = phase;
        f.frameInfo[2] = 2u; // G-buffer normals
        gpu.updateConstants(rig.frameCb(), &f, sizeof(f));
        gpu.clearUav(outUav.Get(), 0);
        gpu.dispatch(rays.Get(), cbs, srvs, { outUav.Get() }, gx, gy);
        gpu.dispatch(p.deposit.Get(), cbs, srvs,
            { rig.accumUav(0), rig.accumUav(1), rig.accumUav(2), rig.accumUav(3), rig.countersUav(), statsUav.Get() },
            gx, gy);
        const auto bytes = gpu.readBuffer(out.Get());
        std::vector<RayOut> ro(bytes.size() / 128);
        std::memcpy(ro.data(), bytes.data(), ro.size() * 128);
        for (size_t ri = 0; ri < ro.size(); ++ri) {
            const RayOut& r = ro[ri];
            if (r.w[0] == 2)
                ++levelSkips;
            if (r.w[0] != 1)
                continue;
            ++traced;
            const uint32_t c0 = r.w[1], kind = r.w[2], kk = r.w[4], flags = r.w[5];
            const float t = r.f(3), c0Cell = r.f(15), cellWanted = r.f(16);
            const int32_t level = int32_t(r.w[14]);
            const float L[3] = { r.f(6), r.f(7), r.f(8) };
            const bool skyRay = r.w[13] != 0;
            cellBad += c0Cell != contract::cellSize(level);
            kindCount[std::min(kind, 3u)]++;
            kinds[0]++;
            const bool hit = kind == 0 || kind == 1;
            if (kind == 0) kinds[1]++;
            else if (kind == 1) kinds[4]++;
            else if (kind == 2) kinds[3]++;
            else kinds[2]++;
            if (hit && (flags & 2u))
                kinds[5]++;
            if (hit) {
                // Interval formula (CPU mirror); within 1e-5 of an interval end either side is fine.
                const uint32_t want = mirror::hitCascade(t, c0Cell);
                bool nearEnd = false;
                for (uint32_t n = 0; n < 4; ++n)
                    nearEnd |= std::abs(t / contract::intervalEnd(n, c0Cell) - 1.0f) < 1e-5f;
                kNear += nearEnd;
                kBad += kk != want && !nearEnd;
            }
            if (kind == 2)
                skyBad += !(L[0] == 0.5f && L[1] == 0.25f && L[2] == 0.125f && skyRay);
            if (sky)
                missOnly += kind != 2;

            // Two-LOD split (d60fbe9): units of the upper chain = round(16 wUpper), wUpper = rcLodUpperWeight; a
            // chain with 0 units is skipped; a missing upper probe sends the whole ray to the lower chain.
            uint32_t unitsUpper = 0, c0Upper = contract::NoProbe;
            if (cfg.twoChain) {
                const double fl = std::clamp(std::log2(double(cellWanted) * 64.0) - double(level), 0.0, 1.0);
                const double o = cfg.overlap;
                const double w = o > 0 ? std::clamp((fl - (1.0 - o)) / o, 0.0, 1.0) : 0.0;
                const double u16 = w * 16.0;
                const uint32_t want = uint32_t(std::floor(u16 + 0.5));
                const bool nearHalf = std::abs(u16 - std::floor(u16) - 0.5) < 1e-3;
                const uint32_t gpuUnits = r.w[18];
                const uint32_t upperRec = rb.records[2 * ri + 1];
                const bool upperValid = !knocked[ri] && upperRec != contract::NoProbe && upperRec != contract::Pending &&
                    upperRec < contract::TotalCapacity && int32_t(rb.key(upperRec)[3]) - 1 == level + 1;
                const uint32_t expect = want != 0 && upperValid ? want : 0;
                // On a rounding edge (16 w within 1e-3 of .5) the GPU log2 may land on either side.
                const bool edgeOk = nearHalf && upperValid && (gpuUnits + 1 == want || gpuUnits == want + 1);
                unitsBad += gpuUnits != expect && !edgeOk;
                fallbacks += want != 0 && knocked[ri];
                upperZero += want == 0;
                unitsBad += gpuUnits != 0 && r.w[17] != upperRec;
                unitsBad += gpuUnits == 0 && r.w[17] != contract::NoProbe;
                unitsUpper = gpuUnits;
                c0Upper = r.w[17];
                if (unitsUpper != 0) {
                    fallbackBad += knocked[ri]; // a knocked-out upper never receives the ray
                    upperRays++;
                    lowerZero += unitsUpper == 16;
                }
                kUpperBad += unitsUpper != 0 && hit &&
                    r.w[19] != mirror::hitCascade(t, contract::cellSize(level + 1)) &&
                    std::abs(t / contract::intervalEnd(r.w[19], contract::cellSize(level + 1)) - 1.0f) > 1e-5f;
            }
            const uint32_t unitsLower = 16 - unitsUpper;

            // Predicted deposit, per chain (contract §10 rule, weighted count units).
            auto chain = [&](uint32_t base, float cell, uint32_t kChain, uint32_t units) {
                const rig::Key key = rb.key(base);
                const float w = float(units) / 16.0f;
                for (uint32_t c = 0; c < 4; ++c) {
                    uint32_t index = base;
                    if (c > 0)
                        index = rig::cpuFind(rb, { key[0] >> c, key[1] >> c, key[2] >> c, key[3] }, c);
                    if (index == contract::NoProbe || index == contract::Pending)
                        continue;
                    const uint32_t bin = r.w[9 + c];
                    uint32_t* slot = &accum[c][size_t(contract::binSlot(c, index, bin)) * 4];
                    auto deposit = [&](const float* rad, bool transmit) {
                        if (!transmit)
                            for (int ch = 0; ch < 3; ++ch) {
                                const uint32_t q = uint32_t(std::min(rad[ch], 64.0f) * (1024.0f * w) + 0.5f);
                                slot[ch] += q;
                            }
                        slot[3] += units | (transmit ? (units << 16) : 0u);
                    };
                    const float zero[3] = { 0, 0, 0 };
                    if (hit) {
                        if (c > kChain)
                            break;
                        deposit(L, c < kChain);
                    } else if (kind == 2) {
                        const bool last = c == 3 && skyRay;
                        deposit(last ? L : zero, !last);
                    } else {
                        if (contract::intervalEnd(c, cell) > t)
                            break;
                        deposit(zero, true);
                    }
                }
            };
            if (unitsLower != 0)
                chain(c0, c0Cell, kk, unitsLower);
            if (unitsUpper != 0)
                chain(c0Upper, contract::cellSize(level + 1), r.w[19], unitsUpper);
        }
    }
    const auto after = rig.read().counters;
    bool countersOk = true, othersOk = true;
    std::ostringstream cs;
    const char* names[6] = { "rays", "screen", "exits", "misses", "voxel", "direct" };
    for (int i = 0; i < 6; ++i) {
        const int64_t d = int64_t(after[18 + i]) - countersBefore[18 + i];
        countersOk &= d == kinds[i];
        cs << (i ? ", " : "") << names[i] << " " << d << "/" << kinds[i];
    }
    for (int i = 0; i < 64; ++i)
        if (i < 18 || i > 23)
            othersOk &= after[i] == countersBefore[i];
    const int64_t d18 = int64_t(after[18]) - countersBefore[18];
    const int64_t dSum = int64_t(after[19]) + after[20] + after[21] + after[22] - countersBefore[19] - countersBefore[20] -
        countersBefore[21] - countersBefore[22];
    ctx.check(d18 == dSum, tag + "counter 18 (rays) = 19 + 20 + 21 + 22 (screen + exit + miss + voxel): " +
        std::to_string(d18) + " = " + std::to_string(dSum));
    ctx.check(countersOk, tag + "counters 18-23 equal the per-ray kinds of the deposit's own rays (" + cs.str() + ")");
    ctx.check(othersOk, tag + "CSDeposit changes no counter outside 18-23");
    ctx.check(traced > 500, tag + "(setup) " + std::to_string(traced) + " records traced over the 4 phases (" +
        std::to_string(levelSkips) + " skipped by the LOD level check)");
    ctx.checkMany(traced, cellBad, tag + "c0Cell = rcCellSize(level) (contract mirror)");
    ctx.checkMany(traced, kBad, tag + "hit cascade k = the interval formula (CPU rcHitCascade mirror)");
    ctx.checkMany(traced, skyBad, tag + "MISS rays carry RcTrSky as radiance (sky flag set)");
    if (sky)
        ctx.checkMany(traced, missOnly, tag + "every ray from the ground into the empty grid is a MISS");
    else
        ctx.check(kindCount[0] > 0 && (voxels ? kindCount[1] > 0 && kindCount[2] > 0 : kindCount[3] > 0),
            tag + (voxels ? "(setup) screen hits, voxel hits and misses all occur" : "(setup) screen hits and exits occur"));

    uint32_t accBad = 0, total = 0;
    std::string first;
    for (uint32_t n = 0; n < 4; ++n) {
        const auto g = rig.accum(n);
        for (size_t i = 0; i < g.size(); ++i) {
            total += g[i] != 0 || accum[n][i] != 0; // count the words that carry data
            if (g[i] != accum[n][i]) {
                ++accBad;
                if (first.empty())
                    first = "cascade " + std::to_string(n) + " word " + std::to_string(i) + ": gpu " + std::to_string(g[i]) +
                        " predicted " + std::to_string(accum[n][i]);
            }
        }
    }
    ctx.checkMany(std::max(total, accBad), accBad, tag + "RcAccum[0..3] equal the §10 prediction bit for bit (bins, fixed point, counts, "
        "pass-through, parents via rcFind; every other word stays 0)", first);
    std::ostringstream note;
    note << tag << traced << " rays: SCREEN " << kindCount[0] << ", VOXEL " << kindCount[1] << ", MISS " << kindCount[2]
         << ", EXIT " << kindCount[3] << "; " << kNear << " hits within 1e-5 of an interval end";
    ctx.note(note.str());
    if (cfg.twoChain) {
        ctx.checkMany(traced, unitsBad, tag + "upper-chain units = round(16 rcLodUpperWeight) where the upper probe exists, else 0 "
            "(and the replay's upper index is the record's)");
        ctx.checkMany(traced, fallbackBad, tag + "a record without its upper probe deposits the whole ray (16 units) into the lower chain");
        ctx.checkMany(upperRays, kUpperBad, tag + "upper-chain hit cascade = rcHitCascade(t, rcCellSize(lower + 1))");
        ctx.check(upperRays > 0 && upperZero > 0, tag + "(setup) both chains used (" + std::to_string(upperRays) +
            " rays split, " + std::to_string(upperZero) + " with weight 0 skip the upper, " + std::to_string(lowerZero) +
            " with weight 1 skip the lower)");
        if (cfg.knockOut)
            ctx.check(fallbacks > 0, tag + "(setup) " + std::to_string(fallbacks) + " rays hit the missing-upper fallback");
    }
}

void run(Context& ctx)
{
    for (const char* f : { "rc_trace_passes.hlsl", "rc_trace.hlsl", "rc_probes.hlsl" })
        if (!rcFileExists(ctx.options, f)) {
            ctx.skip(std::string("shaders/rc/") + f + " missing");
            return;
        }
    // Lower chain only (the d60fbe9 rule with DepositUpper=0), then the host default (two chains, overlap 1) and a
    // narrower band, with a third of the upper probes missing.
    scenario(ctx, { true, true, false });
    scenario(ctx, { false, true, false });
    scenario(ctx, { false, false, false });
    scenario(ctx, { true, true, true, 1.0f, true });
    scenario(ctx, { false, true, true, 1.0f, false });
    scenario(ctx, { false, true, true, 1.0f, true });
    scenario(ctx, { false, true, true, 0.5f, true });
    scenario(ctx, { false, false, true, 1.0f, true });
}

Register reg({ "tracer-deposit", "CSDeposit counters and accumulators vs the §10 rule over the deposit's own rays", true,
    true, run });

} // namespace
} // namespace rch
