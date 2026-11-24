// Suite "deposit-merge" (docs/rc-merge-integration.md §3): the real CSMerge (shaders/rc/rc_merge.hlsl, one
// permutation per cascade, RC_MERGE_CASCADE = n, run n = 3..0 with the bindings of tools/rc_merge_test RunMerge:
// u0 RcAccum[n], u1 RcMerged, u2 RcReduced, u3 RcMergedAux, u4 RcReducedAux; t4 table, t5 probes, t7 counters;
// b0 RcFrame, b1 RcPass = {n, flags}).
//
// White-box parts on a CPU-built probe set (table, keys, active lists), accumulators written directly:
//   3. trilinear parent weights: c1 parents at x = k, k+1 (same y, z) with uniform radiance a / b, c0 children
//      2k+1 / 2k+2 all pass-through: merged c0 = 0.75 a + 0.25 b / 0.25 a + 0.75 b; with CountWeight the ray-count
//      weighted mean; with one parent missing the remaining parent exactly (renormalisation).
//   4. decay: N merges without new deposits: rays_N = uint(rays * 0.9f) iterated, sums and pass units scaled by the
//      kept ratio (rcDecayBin mirror, bit for bit), merged mean unchanged.
// End-to-end parts (real CSDeposit through the voxel tracer, then CSMerge) are in runEndToEnd below.
#include "probe_rig.h"
#include "tracer.h"

#include <iostream>
#include <sstream>

namespace rch {
namespace {

using namespace contract;
using V3 = std::array<float, 3>;

constexpr uint32_t MergedWords = 49152u * 32u;
constexpr uint32_t ReducedWords = 1966080u;

struct MergeShaders {
    std::array<ComPtr<ID3D11ComputeShader>, 4> merge;
    bool compile(Context& ctx)
    {
        bool ok = true;
        for (uint32_t n = 0; n < 4; ++n) {
            std::string error;
            merge[n] = ctx.gpu->compileCs("rc_merge.hlsl", "CSMerge", { { "RC_MERGE_CASCADE", std::to_string(n) } },
                { ctx.options.rcShaderDir }, error);
            ok &= ctx.check(merge[n] != nullptr, "rc_merge.hlsl CSMerge RC_MERGE_CASCADE=" + std::to_string(n) +
                " compiles (cs_5_0, O3, WX)");
            if (!merge[n])
                std::cout << error << "\n";
        }
        return ok;
    }
};

// Merge outputs + accumulators as GPU buffers.
struct MergeBuffers {
    std::array<ComPtr<ID3D11Buffer>, 4> accum;
    std::array<ComPtr<ID3D11UnorderedAccessView>, 4> accumUav;
    ComPtr<ID3D11Buffer> merged, mergedAux, reduced, reducedAux;
    ComPtr<ID3D11UnorderedAccessView> mergedUav, mergedAuxUav, reducedUav, reducedAuxUav;
    bool create(const Gpu& gpu, const std::array<std::vector<uint32_t>, 4>* init)
    {
        for (uint32_t n = 0; n < 4; ++n) {
            accum[n] = gpu.rawBuffer(capacity(n) * mirror::binCount(n) * 16, init ? (*init)[n].data() : nullptr);
            if (!accum[n])
                return false;
            accumUav[n] = gpu.rawUav(accum[n].Get());
            if (!init)
                gpu.clearUav(accumUav[n].Get(), 0);
        }
        merged = gpu.rawBuffer(MergedWords * 4);
        mergedAux = gpu.rawBuffer(MergedWords * 4);
        reduced = gpu.rawBuffer(ReducedWords * 4);
        reducedAux = gpu.rawBuffer(ReducedWords * 4);
        if (!merged || !mergedAux || !reduced || !reducedAux)
            return false;
        mergedUav = gpu.rawUav(merged.Get());
        mergedAuxUav = gpu.rawUav(mergedAux.Get());
        reducedUav = gpu.rawUav(reduced.Get());
        reducedAuxUav = gpu.rawUav(reducedAux.Get());
        // Stale-data sentinels: every live bin must be rewritten by the merge.
        gpu.clearUav(mergedUav.Get(), 0xdeadbeefu);
        gpu.clearUav(mergedAuxUav.Get(), 0xdeadbeefu);
        gpu.clearUav(reducedUav.Get(), 0xdeadbeefu);
        gpu.clearUav(reducedAuxUav.Get(), 0xdeadbeefu);
        return true;
    }
};

std::vector<uint32_t> words(const Gpu& gpu, ID3D11Buffer* b)
{
    const auto bytes = gpu.readBuffer(b);
    std::vector<uint32_t> w(bytes.size() / 4);
    std::memcpy(w.data(), bytes.data(), w.size() * 4);
    return w;
}

// RunMerge: n = 3..0, one 64-thread group per active probe (direct dispatch of the CSArgs group count).
void runMerge(const Gpu& gpu, const MergeShaders& s, MergeBuffers& b, ID3D11ShaderResourceView* table,
    ID3D11ShaderResourceView* probes, ID3D11ShaderResourceView* counters, const std::array<uint32_t, 4>& active,
    uint32_t flags)
{
    uint32_t frame[64] = {};
    auto frameCb = gpu.constantBuffer(256, frame);
    for (int n = 3; n >= 0; --n) {
        const uint32_t pass[4] = { uint32_t(n), flags, 0, 0 };
        auto passCb = gpu.constantBuffer(16, pass);
        std::vector<ID3D11ShaderResourceView*> srvs(8, nullptr);
        srvs[4] = table;
        srvs[5] = probes;
        srvs[7] = counters;
        gpu.dispatch(s.merge[n].Get(), { frameCb.Get(), passCb.Get() }, srvs,
            { b.accumUav[n].Get(), b.mergedUav.Get(), b.reducedUav.Get(), b.mergedAuxUav.Get(), b.reducedAuxUav.Get() },
            std::max(active[n], 1u));
    }
}

// CPU-built probe set.
struct ProbeSet {
    std::vector<uint32_t> table = std::vector<uint32_t>(size_t(2) * TotalCapacity * 2, 0u);
    std::vector<uint32_t> probes = std::vector<uint32_t>(size_t(TotalCapacity) * 8, 0u);
    std::vector<uint32_t> counters = std::vector<uint32_t>(64, 0u);
    std::array<uint32_t, 4> active{};
    uint32_t add(uint32_t n, int32_t x, int32_t y, int32_t z, int32_t level)
    {
        const uint32_t index = dataBase(n) + counters[32 + n]++;
        uint32_t* r = &probes[size_t(index) * 8];
        r[0] = uint32_t(x), r[1] = uint32_t(y), r[2] = uint32_t(z), r[3] = uint32_t(level + 1), r[4] = 5;
        const auto k = key(x, y, z, level, n);
        for (uint32_t i = 0; i < TableProbes; ++i) {
            const uint32_t slot = tableBase(n) + (k[0] + i) % tableSlots(n);
            if (table[2 * slot] == 0) {
                table[2 * slot] = k[1];
                table[2 * slot + 1] = index + 1;
                break;
            }
        }
        probes[size_t(dataBase(n) + active[n]) * 8 + 6] = index; // RcProbeActive row
        counters[0 + n] = ++active[n];
        return index;
    }
};

struct Gpus {
    ComPtr<ID3D11Buffer> table, probes, counters;
    ComPtr<ID3D11ShaderResourceView> tableSrv, probesSrv, countersSrv;
    void upload(const Gpu& gpu, const ProbeSet& ps)
    {
        table = gpu.rawBuffer(uint32_t(ps.table.size() * 4), ps.table.data(), false);
        probes = gpu.rawBuffer(uint32_t(ps.probes.size() * 4), ps.probes.data(), false);
        counters = gpu.rawBuffer(uint32_t(ps.counters.size() * 4), ps.counters.data(), false);
        tableSrv = gpu.rawSrv(table.Get());
        probesSrv = gpu.rawSrv(probes.Get());
        countersSrv = gpu.rawSrv(counters.Get());
    }
};

// Bin accumulator values: `rays` full rays of radiance L (all hits) or pass-through.
void fillBins(std::vector<uint32_t>& accum, uint32_t n, uint32_t index, const V3& L, uint32_t rays, bool pass)
{
    for (uint32_t bin = 0; bin < mirror::binCount(n); ++bin) {
        uint32_t* w = &accum[size_t(binSlot(n, index, bin)) * 4];
        for (int c = 0; c < 3; ++c)
            w[c] = pass ? 0u : uint32_t(L[c] * 1024.0f) * rays;
        const uint32_t units = 16u * rays;
        w[3] = units | (pass ? units << 16 : 0u);
    }
}

// One R11G11B10 step of channel c at value v (R, G: 6-bit mantissa; B: 5-bit).
float ulp(float v, int c)
{
    const int e = std::ilogb(std::max(v, 1e-6f));
    return std::ldexp(1.0f, e - (c == 2 ? 5 : 6));
}
bool nearPacked(uint32_t packed, const V3& want, std::string& got)
{
    const auto q = mirror::unpackR11G11B10(packed);
    bool ok = true;
    for (int c = 0; c < 3; ++c)
        ok &= std::abs(q[c] - want[c]) <= ulp(want[c], c);
    std::ostringstream s;
    s << "(" << q[0] << ", " << q[1] << ", " << q[2] << ") want (" << want[0] << ", " << want[1] << ", " << want[2] << ")";
    got = s.str();
    return ok;
}

// mirror of rcDecayBin (float ops as the shader).
std::array<uint32_t, 4> decayBin(const uint32_t* w, float keep)
{
    const uint32_t rays = w[3] & 0xffffu, pass = std::min(w[3] >> 16, rays);
    const uint32_t kept = uint32_t(float(rays) * keep);
    const float ratio = float(kept) / float(rays);
    const uint32_t keptPass = std::min(uint32_t(float(pass) * ratio + 0.5f), kept);
    std::array<uint32_t, 4> r{};
    for (int c = 0; c < 3; ++c)
        r[c] = kept ? uint32_t(float(w[c]) * ratio + 0.5f) : 0u;
    r[3] = kept | (keptPass << 16);
    return r;
}

void runWeights(Context& ctx, const MergeShaders& sh)
{
    const Gpu& gpu = *ctx.gpu;
    const int32_t K = 10, J = 3, M = -7, Level = 3; // c1 parents at (K, J, M), (K+1, J, M); children y, z odd
    const V3 a = { 1.0f, 0.5f, 0.25f }, b = { 0.5f, 0.25f, 1.0f };
    struct Case {
        std::string name;
        bool haveQ;
        uint32_t flags;
        uint32_t ra, rb;
    };
    const Case cases[] = { { "trilinear", true, 0u, 1, 1 }, { "CountWeight", true, 1u, 1, 3 },
        { "parent k+1 missing", false, 0u, 1, 1 }, { "parent k+1 missing, CountWeight", false, 1u, 1, 3 } };
    for (const Case& cs : cases) {
        ProbeSet ps;
        const uint32_t A = ps.add(0, 2 * K + 1, 2 * J + 1, 2 * M + 1, Level);
        const uint32_t B = ps.add(0, 2 * K + 2, 2 * J + 1, 2 * M + 1, Level);
        const uint32_t P = ps.add(1, K, J, M, Level);
        const uint32_t Q = cs.haveQ ? ps.add(1, K + 1, J, M, Level) : NoProbe;
        std::array<std::vector<uint32_t>, 4> accum;
        for (uint32_t n = 0; n < 4; ++n)
            accum[n].assign(size_t(capacity(n)) * mirror::binCount(n) * 4, 0u);
        fillBins(accum[0], 0, A, { 0, 0, 0 }, 1, true);
        fillBins(accum[0], 0, B, { 0, 0, 0 }, 1, true);
        fillBins(accum[1], 1, P, a, cs.ra, false);
        if (Q != NoProbe)
            fillBins(accum[1], 1, Q, b, cs.rb, false);
        Gpus g;
        g.upload(gpu, ps);
        MergeBuffers mb;
        if (!ctx.check(mb.create(gpu, &accum), cs.name + ": merge buffers created"))
            return;
        runMerge(gpu, sh, mb, g.tableSrv.Get(), g.probesSrv.Get(), g.countersSrv.Get(), ps.active, cs.flags | 2u);
        const auto merged = words(gpu, mb.merged.Get()), aux = words(gpu, mb.mergedAux.Get());
        // Expected (doc §3.3): odd child 2k+1 weighs the near parent k by 0.75; even child 2k+2 weighs k+1 by 0.75.
        auto expect = [&](bool odd) {
            if (Q == NoProbe)
                return a;
            const float wa = (odd ? 0.75f : 0.25f) * (cs.flags & 1u ? float(cs.ra) : 1.0f);
            const float wb = (odd ? 0.25f : 0.75f) * (cs.flags & 1u ? float(cs.rb) : 1.0f);
            V3 r;
            for (int c = 0; c < 3; ++c)
                r[c] = (wa * a[c] + wb * b[c]) / (wa + wb);
            return r;
        };
        uint32_t bad = 0, auxBad = 0;
        std::string first, got;
        for (const bool odd : { true, false }) {
            const uint32_t child = odd ? A : B;
            const V3 want = expect(odd);
            for (uint32_t bin = 0; bin < 32; ++bin) {
                const uint32_t slot = binSlot(0, child, bin);
                if (!nearPacked(merged[slot], want, got) && ++bad == 1)
                    first = std::string(odd ? "child 2k+1" : "child 2k+2") + " bin " + std::to_string(bin) + ": " + got;
                // V = T * V(parent) = 1 * 0 (parents are all hits); ray units 16.
                auxBad += aux[slot] != (0u | (16u << 16));
            }
        }
        std::ostringstream w;
        const V3 wo = expect(true), we = expect(false);
        w << " (2k+1 -> " << wo[0] << " " << wo[1] << " " << wo[2] << ", 2k+2 -> " << we[0] << " " << we[1] << " " << we[2]
          << ")";
        ctx.checkMany(64, bad, "merge " + cs.name + ": merged c0 = the weighted parent mean within one R11G11B10 step" +
            w.str(), first);
        ctx.checkMany(64, auxBad, "merge " + cs.name + ": c0 aux = V 0 (parents opaque) | 16 ray units");
    }
}

void runDecay(Context& ctx, const MergeShaders& sh)
{
    const Gpu& gpu = *ctx.gpu;
    const int32_t K = -20, J = 5, M = 9, Level = 2;
    const V3 a = { 2.0f, 0.75f, 0.125f };
    ProbeSet ps;
    const uint32_t A = ps.add(0, 2 * K + 1, 2 * J + 1, 2 * M + 1, Level);
    const uint32_t P = ps.add(1, K, J, M, Level);
    std::array<std::vector<uint32_t>, 4> accum;
    for (uint32_t n = 0; n < 4; ++n)
        accum[n].assign(size_t(capacity(n)) * mirror::binCount(n) * 4, 0u);
    fillBins(accum[0], 0, A, { 0, 0, 0 }, 7, true);
    // Parent: 250 rays, mixed: radiance in some, pass-through in part (T between 0 and 1 is not used by the child
    // here since parent's own parent is absent; it exercises the pass scaling of the decay).
    for (uint32_t bin = 0; bin < mirror::binCount(1); ++bin) {
        uint32_t* w = &accum[1][size_t(binSlot(1, P, bin)) * 4];
        const uint32_t rays = 250, pass = 37 + bin % 50;
        for (int c = 0; c < 3; ++c)
            w[c] = uint32_t(a[c] * 1024.0f) * (rays - pass);
        w[3] = (rays * 16u) | ((pass * 16u) << 16);
    }
    Gpus g;
    g.upload(gpu, ps);
    MergeBuffers mb;
    if (!ctx.check(mb.create(gpu, &accum), "decay: merge buffers created"))
        return;
    auto cpu = accum;
    const uint32_t Frames = 8;
    uint32_t accBad = 0, meanBad = 0, accChecked = 0;
    std::string first;
    std::vector<uint32_t> raysSeen;
    std::vector<uint32_t> first0;
    for (uint32_t f = 0; f < Frames; ++f) {
        runMerge(gpu, sh, mb, g.tableSrv.Get(), g.probesSrv.Get(), g.countersSrv.Get(), ps.active, 0u);
        for (const auto [n, index] : { std::pair<uint32_t, uint32_t>{ 0u, A }, std::pair<uint32_t, uint32_t>{ 1u, P } })
                    for (uint32_t bin = 0; bin < mirror::binCount(n); ++bin) {
                        uint32_t* w = &cpu[n][size_t(binSlot(n, index, bin)) * 4];
                        if ((w[3] & 0xffffu) == 0)
                            continue;
                        const auto d = decayBin(w, 0.9f);
                        std::memcpy(w, d.data(), 16);
                    }
        for (uint32_t n = 0; n < 2; ++n) {
            const auto gw = words(gpu, mb.accum[n].Get());
            const uint32_t index = n == 0 ? A : P;
            for (uint32_t bin = 0; bin < mirror::binCount(n); ++bin)
                for (int c = 0; c < 4; ++c) {
                    const size_t i = size_t(binSlot(n, index, bin)) * 4 + c;
                    ++accChecked;
                    if (gw[i] != cpu[n][i] && ++accBad == 1)
                        first = "frame " + std::to_string(f) + " c" + std::to_string(n) + " bin " + std::to_string(bin) +
                            " word " + std::to_string(c) + ": gpu " + std::to_string(gw[i]) + " mirror " +
                            std::to_string(cpu[n][i]);
                }
        }
        raysSeen.push_back(cpu[1][size_t(binSlot(1, P, 0)) * 4 + 3] & 0xffffu);
        // Mean radiance of the parent's hit rays is unchanged: merged c0 (pass-through child) = parent mean.
        const auto merged = words(gpu, mb.merged.Get());
        std::string got;
        // Reduced parent j = mean of bins 4j..4j+3 of R (hit fraction (rays - pass) / rays times a): compare with
        // the frame-0 merged value instead of an analytic value.
        if (f == 0)
            first0.assign(merged.begin() + binSlot(0, A, 0), merged.begin() + binSlot(0, A, 0) + 32);
        for (uint32_t bin = 0; bin < 32; ++bin) {
            const V3 want = mirror::unpackR11G11B10(first0[bin]);
            meanBad += !nearPacked(merged[binSlot(0, A, bin)], want, got);
        }
    }
    std::ostringstream rs;
    for (uint32_t r : raysSeen)
        rs << " " << r;
    ctx.checkMany(accChecked, accBad, "decay over " + std::to_string(Frames) + " merges: RcAccum = rcDecayBin mirror bit for "
        "bit (rays = uint(rays * 0.9f), sums and pass units by the kept ratio); parent ray units" + rs.str(), first);
    ctx.checkMany(Frames * 32, meanBad, "decay: merged c0 (the parents' mean radiance) unchanged within one R11G11B10 step");
}

// ---------------------------------------------------------------------------------------------------------------
// End to end (doc §3.1, §3.2): real CSDeposit (voxel tracer) on the fixture probe set, then CSMerge. Ground plane
// only (box below), a single record left in the record buffer (all others RcNoProbe), lower chain only, sky 0.
// RcWorldToClip = 0 in the trace frames: the shells are not in the depth buffer, so every ray hands off to the voxel
// march at tMin. SelfSkip = LeadSkip = 0.
// Emitters / occluders are voxel shells centred on that record's voxel march origin, marked at every level and "seen"
// (aux confidence 15, normal toward the origin), so a hit returns the voxel's stored radiance exactly.
// ---------------------------------------------------------------------------------------------------------------
struct RayRec {
    uint32_t w[32]; // rc_deposit_rays.hlsl record; w[31] = record index (set on the CPU)
    float f(int i) const
    {
        float v;
        std::memcpy(&v, &w[i], 4);
        return v;
    }
};

uint32_t packOct6(const tracer::D3& n)
{
    const double l1 = std::max(std::abs(n[0]) + std::abs(n[1]) + std::abs(n[2]), 1e-6);
    double px = n[0] / l1, py = n[1] / l1;
    if (n[2] < 0.0) {
        const double ox = (1.0 - std::abs(py)) * (px >= 0.0 ? 1.0 : -1.0);
        const double oy = (1.0 - std::abs(px)) * (py >= 0.0 ? 1.0 : -1.0);
        px = ox;
        py = oy;
    }
    return uint32_t(std::clamp(px * 0.5 + 0.5, 0.0, 1.0) * 63.0 + 0.5) |
        (uint32_t(std::clamp(py * 0.5 + 0.5, 0.0, 1.0) * 63.0 + 0.5) << 6);
}

struct Shell {
    double radius;
    V3 colour;
};

// Marks every voxel whose cube can meet the sphere |p - o| = r (centre distance within r +- half diagonal).
void addShell(tracer::Grid& g, std::vector<uint32_t>& rad, const tracer::D3& o, const Shell& s)
{
    using namespace tracer;
    const uint32_t packed = mirror::packR11G11B10(s.colour);
    for (uint32_t level = 0; level < g.cm.levels; ++level) {
        const double size = g.cm.size(level), h = size * std::sqrt(3.0) / 2.0, e = s.radius + size;
        const D3 lo = g.local(level, sub(o, { e, e, e })), hi = g.local(level, add(o, { e, e, e }));
        for (int32_t z = std::max(int32_t(std::floor(lo[2])), 0); z <= std::min(int32_t(hi[2]), 127); ++z)
            for (int32_t y = std::max(int32_t(std::floor(lo[1])), 0); y <= std::min(int32_t(hi[1]), 127); ++y)
                for (int32_t x = std::max(int32_t(std::floor(lo[0])), 0); x <= std::min(int32_t(hi[0]), 127); ++x) {
                    const I3 a = { g.cm.origin[level][0] + x, g.cm.origin[level][1] + y, g.cm.origin[level][2] + z };
                    const D3 c = { (a[0] + 0.5) * size - g.cm.cam[0], (a[1] + 0.5) * size - g.cm.cam[1],
                        (a[2] + 0.5) * size - g.cm.cam[2] };
                    const D3 d = sub(c, o);
                    if (std::abs(std::sqrt(dot(d, d)) - s.radius) > h)
                        continue;
                    g.setAbs(level, a);
                    const size_t t = radIndex(level, texelOf(a[0]), texelOf(a[1]), texelOf(a[2]));
                    rad[2 * t] = packed;
                    rad[2 * t + 1] = packOct6(mul(d, -1.0)) | (15u << 12);
                }
    }
}

class E2E {
public:
    E2E(Context& c, const MergeShaders& s) : m_ctx(c), m_sh(s), m_rig(c, true, true) {}

    bool init()
    {
        auto& gpu = *m_ctx.gpu;
        if (!m_rig.init())
            return false;
        m_rb = m_rig.frame(1, false, 0, true);
        std::string error;
        const std::vector<fs::path> rc = { m_ctx.options.rcShaderDir };
        m_p.hizCopy = gpu.compileCs("rc_trace_passes.hlsl", "CSHiZCopy", { { "RC_PASS_HIZ", "1" } }, rc, error);
        m_p.hizReduce = gpu.compileCs("rc_trace_passes.hlsl", "CSHiZReduce", { { "RC_PASS_HIZ", "1" } }, rc, error);
        m_p.deposit = gpu.compileCs("rc_trace_passes.hlsl", "CSDeposit", {}, rc, error);
        m_rays = gpu.compileCs("rc_deposit_rays.hlsl", "CSDepositRays", {}, shaderDirs(m_ctx.options), error);
        m_p.march = gpu.compileCs("rc_trace_test.hlsl", "CSMarch", {}, shaderDirs(m_ctx.options), error);
        if (!m_ctx.check(m_p.hizCopy && m_p.hizReduce && m_p.deposit && m_rays, "e2e: CSDeposit, Hi-Z and the ray replay compile")) {
            std::cout << error << "\n";
            return false;
        }
        const auto& cam = m_rig.camera();
        m_hiz = tracer::createHiZ(gpu, cam.width, cam.height);
        std::vector<float> c(size_t(cam.width) * cam.height * 4, 0.2f);
        m_color = gpu.texture2d(DXGI_FORMAT_R32G32B32A32_FLOAT, cam.width, cam.height, cam.width * 16, c.data());
        m_lights = gpu.rawBuffer(rcv::kLightListBytes);
        m_lightsSrv = gpu.rawSrv(m_lights.Get());
        gpu.clearUav(gpu.rawUav(m_lights.Get()).Get(), 0);
        m_cm = tracer::clipmapFor({ m_rig.camAbs()[0], m_rig.camAbs()[1], m_rig.camAbs()[2] });
        return true;
    }

    const tracer::Clipmap& clipmap() const { return m_cm; }
    const rig::Readback& readback() const { return m_rb; }

    // Replay + CSDeposit for `frames` frames; returns the traced rays (accumulators cleared first).
    std::vector<RayRec> trace(const tracer::Grid& grid, const std::vector<uint32_t>& rad,
        const std::vector<uint32_t>& recordWords, uint32_t frames, uint32_t firstFrame)
    {
        auto& gpu = *m_ctx.gpu;
        m_rig.fillAccum(0);
        auto vox = tracer::createVoxelBuffers(gpu, 4, &grid.words, &rad);
        auto k = tracer::voxelConstants(m_cm, nullptr, false, uint32_t(m_hiz.mipSize.size()), 1, tracer::defaultFlags());
        k.sky[0] = k.sky[1] = k.sky[2] = 0.0f; // misses carry no radiance
        k.reserved[2][0] = 0.0f;              // lower chain only
        // The shells exist only in the voxels, not in the depth buffer, so the screen march must not vouch for any
        // stretch of the ray (the game draws its emitters, so there the screen march sees them). Even with 0 Hi-Z
        // iterations it advances one pixel and hands off at that t minus the backoff, which for rays near the view
        // axis is past a near shell. The trace frames therefore use RcWorldToClip = 0: c0.w = 0 <= nearW, so
        // rcScreenMarch returns HANDOFF at tMin and the voxel march starts at tMin (z0 clamps to 0.05 m for tMin).
        // SelfSkip and LeadSkip 0: this suite tests cascade assignment and merge, not the self-shadowing guards (with
        // them, geometry within ~0.8 m of the origin is unreachable by design and interval 0 has no testable shell).
        k.voxel[1] = 0.0f;
        k.reserved[1][2] = 0.0f;
        auto voxelCb = gpu.constantBuffer(sizeof(k), &k);
        tracer::buildHiZ(gpu, m_p, m_rig.frameCb(), voxelCb.Get(), m_rig.depthSrv(), m_rig.motionSrv(), m_hiz);
        auto recordBuf = gpu.rawBuffer(uint32_t(recordWords.size() * 4), recordWords.data(), false);
        auto recordSrv = gpu.rawSrv(recordBuf.Get());
        auto tableSrv = m_rig.tableSrv();
        auto probesSrv = m_rig.probesSrv();
        std::vector<ID3D11ShaderResourceView*> srvs(15, nullptr);
        srvs[0] = m_rig.depthSrv();
        srvs[1] = m_rig.normalsSrv();
        srvs[2] = m_rig.motionSrv();
        srvs[3] = m_color.srv.Get();
        srvs[4] = tableSrv.Get();
        srvs[5] = probesSrv.Get();
        srvs[6] = recordSrv.Get();
        srvs[8] = vox.occSrv.Get();
        srvs[9] = vox.radSrv.Get();
        srvs[12] = m_hiz.all.Get();
        srvs[14] = m_lightsSrv.Get();
        const auto records = m_rig.records();
        auto out = gpu.rawBuffer(records[0] * records[1] * 128);
        auto outUav = gpu.rawUav(out.Get());
        auto stats = gpu.rawBuffer(64 * 4);
        auto statsUav = gpu.rawUav(stats.Get());
        const std::vector<ID3D11Buffer*> cbs = { m_rig.frameCb(), m_rig.passCb(), voxelCb.Get() };
        const uint32_t gx = ((records[0] + 1) / 2 + 7) / 8, gy = ((records[1] + 1) / 2 + 7) / 8;
        std::vector<RayRec> traced;
        for (uint32_t f = firstFrame; f < firstFrame + frames; ++f) {
            auto fc = m_rig.constants();
            fc.frameInfo[0] = f;
            fc.frameInfo[2] = 2u;
            std::fill(std::begin(fc.worldToClip), std::end(fc.worldToClip), 0.0f);
            gpu.updateConstants(m_rig.frameCb(), &fc, sizeof(fc));
            gpu.clearUav(outUav.Get(), 0);
            gpu.dispatch(m_rays.Get(), cbs, srvs, { outUav.Get() }, gx, gy);
            gpu.dispatch(m_p.deposit.Get(), cbs, srvs,
                { m_rig.accumUav(0), m_rig.accumUav(1), m_rig.accumUav(2), m_rig.accumUav(3), m_rig.countersUav(),
                    statsUav.Get() },
                gx, gy);
            const auto bytes = gpu.readBuffer(out.Get());
            for (size_t i = 0; i < bytes.size() / 128; ++i) {
                RayRec r;
                std::memcpy(&r, bytes.data() + 128 * i, 128);
                r.w[31] = uint32_t(i);
                if (r.w[0] == 1)
                    traced.push_back(r);
            }
        }
        gpu.updateConstants(m_rig.frameCb(), &m_rig.constants(), sizeof(m_rig.constants()));
        return traced;
    }

    // CSMerge over the whole live probe set on a copy of the current accumulators (NoDecay).
    bool canMarch() const { return m_p.march != nullptr; }
    // Diagnostic: rcVoxelMarch of explicit rays against a grid with the trace constants.
    std::vector<tracer::GpuOut> march(const tracer::Grid& grid, const std::vector<tracer::GpuRay>& rays)
    {
        auto& gpu = *m_ctx.gpu;
        auto vox = tracer::createVoxelBuffers(gpu, 4, &grid.words, nullptr);
        auto k = tracer::voxelConstants(m_cm, nullptr, false, uint32_t(m_hiz.mipSize.size()), 1, tracer::defaultFlags());
        auto voxelCb = gpu.constantBuffer(sizeof(k), &k);
        return tracer::runRays(gpu, m_p.march.Get(), m_rig.frameCb(), voxelCb.Get(), rays, nullptr, vox.occSrv.Get(),
            vox.radSrv.Get(), nullptr, nullptr);
    }

    // parentL: overwrite every c1 slot with one hit ray of that radiance first (a parent the c0 T must block).
    void merge(MergeBuffers& mb, const V3* parentL = nullptr)
    {
        std::array<std::vector<uint32_t>, 4> accum;
        for (uint32_t n = 0; n < 4; ++n)
            accum[n] = m_rig.accum(n);
        if (parentL)
            for (uint32_t i = 0; i < capacity(1); ++i)
                fillBins(accum[1], 1, dataBase(1) + i, *parentL, 1, false);
        mb.create(*m_ctx.gpu, &accum);
        const auto rb = m_rig.read();
        auto counters = m_ctx.gpu->rawBuffer(64 * 4, rb.counters.data(), false);
        auto countersSrv = m_ctx.gpu->rawSrv(counters.Get());
        std::array<uint32_t, 4> active{};
        for (uint32_t n = 0; n < 4; ++n)
            active[n] = uint32_t(std::max(rb.counters[n], 0));
        runMerge(*m_ctx.gpu, m_sh, mb, m_rig.tableSrv().Get(), m_rig.probesSrv().Get(), countersSrv.Get(), active, 2u);
    }

    std::vector<uint32_t> accum(uint32_t n) const { return m_rig.accum(n); }

private:
    Context& m_ctx;
    const MergeShaders& m_sh;
    rig::Rig m_rig;
    rig::Readback m_rb;
    tracer::Passes m_p;
    ComPtr<ID3D11ComputeShader> m_rays;
    tracer::HiZ m_hiz;
    Gpu::Texture m_color;
    ComPtr<ID3D11Buffer> m_lights;
    ComPtr<ID3D11ShaderResourceView> m_lightsSrv;
    tracer::Clipmap m_cm;
};

struct E2ECase {
    std::string name;
    uint32_t record;
    std::vector<Shell> shells;
    uint32_t wantK;   // interval of the first shell along every ray
    V3 wantL;         // radiance that must reach merged c0
    bool injectParent = false; // merge with every c1 bin = one hit ray of radiance parentL
    V3 parentL{};
};

void runCase(Context& ctx, E2E& e, const E2ECase& cs, uint32_t firstFrame)
{
    using namespace tracer;
    const rig::Readback& rb = e.readback();
    tracer::Grid grid(e.clipmap());
    std::vector<uint32_t> rad(size_t(4) * rcv::kLevelVoxels * 2, 0u);
    std::vector<uint32_t> recordWords(rb.records.size(), NoProbe);
    recordWords[2 * size_t(cs.record)] = rb.records[2 * size_t(cs.record)];
    // Origin from a first replay frame of this record is the same every frame (the ray set-up is deterministic).
    const std::string tag = "e2e " + cs.name + ": ";
    {
        tracer::Grid empty(e.clipmap());
        std::vector<uint32_t> none(size_t(4) * rcv::kLevelVoxels * 2, 0u);
        const auto probe = e.trace(empty, none, recordWords, 4, firstFrame);
        if (!ctx.check(!probe.empty(), tag + "(setup) the record traces"))
            return;
        // Shells are centred on the voxel march origin (the ray origin moved NormalOffset start voxels along n), so
        // every ray meets a shell at t = radius. SelfSkip / LeadSkip are 0 (see trace).
        const D3 o = { probe[0].f(28), probe[0].f(29), probe[0].f(30) };
        for (const Shell& s : cs.shells)
            addShell(grid, rad, o, s);
    }
    const auto rays = e.trace(grid, rad, recordWords, 256, firstFrame);
    uint32_t voxel = 0, kOk = 0;
    for (const RayRec& r : rays) {
        voxel += r.w[2] == 1;
        kOk += r.w[2] == 1 && r.w[4] == cs.wantK;
    }
    const uint32_t n = uint32_t(rays.size());
    {
        std::array<uint32_t, 4> kinds{};
        std::ostringstream s;
        for (const RayRec& r : rays)
            kinds[std::min(r.w[2], 3u)]++;
        s << tag << "kinds SCREEN " << kinds[0] << " VOXEL " << kinds[1] << " MISS " << kinds[2] << " EXIT " << kinds[3];
        for (const RayRec& r : rays)
            if (r.w[2] != 1) {
                s << "; first non-voxel: t " << r.f(3) << " origin (" << r.f(20) << ", " << r.f(21) << ", " << r.f(22)
                  << ") level " << r.w[14];
                const D3 o = { r.f(28), r.f(29), r.f(30) }, d = { r.f(24), r.f(25), r.f(26) };
                s << " dir (" << d[0] << ", " << d[1] << ", " << d[2] << "); CPU first occupied t per level:";
                for (uint32_t L = 0; L < 4; ++L) {
                    double tHit = -1;
                    double tOut = -1;
                    uint32_t runs = 0;
                    bool inRun = false;
                    for (const Span& sp : traverse(grid, L, o, d, 0.0, 60.0)) {
                        const bool occ = grid.getLocal(L, sp.cell);
                        if (occ && tHit < 0)
                            tHit = sp.tIn;
                        if (occ && tOut < 0 && tHit >= 0)
                            ;
                        if (!occ && tHit >= 0 && tOut < 0)
                            tOut = sp.tIn;
                        runs += occ && !inRun;
                        inRun = occ;
                    }
                    s << " L" << L << " [" << tHit << ", " << tOut << ") runs " << runs;
                }
                for (const double t0 : { 0.0, 0.02, 0.1 }) {
                    if (!e.canMarch())
                        break;
                    const double cone = 0.08;
                    tracer::GpuRay g{};
                    for (int i = 0; i < 3; ++i)
                        g.o[i] = float(o[i]), g.d[i] = float(d[i]);
                    g.tStart = float(t0);
                    g.tEnd = r.f(3);
                    g.cone = float(cone);
                    g.steps = 96;
                    const auto m = e.march(grid, { g });
                    s << "; GPU march t0 " << t0 << ": flags " << m[0].w[0] << " t " << m[0].f(1) << " level " << m[0].w[2];
                }
                break;
            }
        ctx.note(s.str());
    }
    ctx.check(n >= 48, tag + "(setup) " + std::to_string(n) + " rays traced");
    ctx.checkMany(n, n - voxel, tag + "every ray hits the voxel shell (RC_HIT_VOXEL)");
    ctx.checkMany(n, n - kOk, tag + "every hit lands in interval k = " + std::to_string(cs.wantK) + " (rcHitCascade)");

    // Accumulators along the record's chain: cascades < k pass-through only, k hit units only, > k untouched.
    const uint32_t c0 = rb.records[2 * size_t(cs.record)];
    const rig::Key key = rb.key(c0);
    uint32_t binsBad = 0, binsWithData = 0;
    std::string first;
    for (uint32_t c = 0; c < 4; ++c) {
        const uint32_t index = c == 0 ? c0 : rig::cpuFind(rb, { key[0] >> c, key[1] >> c, key[2] >> c, key[3] }, c);
        if (index == NoProbe)
            continue;
        const auto acc = e.accum(c);
        for (uint32_t bin = 0; bin < mirror::binCount(c); ++bin) {
            const uint32_t* w = &acc[size_t(binSlot(c, index, bin)) * 4];
            const uint32_t units = w[3] & 0xffffu, pass = w[3] >> 16;
            if (!units && !w[0] && !w[1] && !w[2])
                continue;
            binsWithData += c == cs.wantK;
            bool ok;
            if (c < cs.wantK)
                ok = pass == units && !w[0] && !w[1] && !w[2];
            else if (c == cs.wantK)
                ok = pass == 0 && units > 0 && (w[0] || w[1] || w[2]);
            else
                ok = false;
            if (!ok && ++binsBad == 1)
                first = "c" + std::to_string(c) + " bin " + std::to_string(bin) + ": units " + std::to_string(units) +
                    ", pass " + std::to_string(pass);
        }
    }
    ctx.checkMany(std::max(binsWithData, 1u), binsBad, tag + "chain accumulators: cascades below k pass-through only, "
        "cascade k hit units only, above k nothing", first);
    ctx.check(binsWithData > 0, tag + "(setup) cascade k bins received hits");

    // Merge: merged c0 bins with data = the radiance of the first shell x prod T (1), aux V = 0.
    MergeBuffers mb;
    e.merge(mb, cs.injectParent ? &cs.parentL : nullptr);
    const auto merged = words(*ctx.gpu, mb.merged.Get()), aux = words(*ctx.gpu, mb.mergedAux.Get());
    uint32_t mBad = 0, vBad = 0, mBins = 0;
    std::string got, firstM;
    for (uint32_t bin = 0; bin < 32; ++bin) {
        const uint32_t slot = binSlot(0, c0, bin);
        if ((aux[slot] >> 16) == 0)
            continue;
        ++mBins;
        if (!nearPacked(merged[slot], cs.wantL, got) && ++mBad == 1)
            firstM = "bin " + std::to_string(bin) + ": " + got;
        vBad += (aux[slot] & 0xffffu) != 0;
    }
    ctx.check(mBins > 0, tag + "(setup) " + std::to_string(mBins) + " merged c0 bins carry rays");
    std::ostringstream w;
    w << " (" << cs.wantL[0] << ", " << cs.wantL[1] << ", " << cs.wantL[2] << ")";
    ctx.checkMany(mBins, mBad, tag + "merged c0 = that shell's radiance" + w.str() + " through T = 1 below k", firstM);
    ctx.checkMany(mBins, vBad, tag + "merged c0 aux V = 0 (every ray blocked)");
}

void runEndToEnd(Context& ctx, const MergeShaders& sh)
{
    for (const char* f : { "rc_trace_passes.hlsl", "rc_trace.hlsl", "rc_probes.hlsl" })
        if (!rcFileExists(ctx.options, f)) {
            ctx.note(std::string("e2e skipped: shaders/rc/") + f + " missing");
            return;
        }
    E2E e(ctx, sh);
    if (!e.init())
        return;
    // Record choice from an empty-grid replay: near = smallest c0 cell >= 1/4 m, far = largest c0 cell.
    const auto& rb = e.readback();
    tracer::Grid empty(e.clipmap());
    std::vector<uint32_t> none(size_t(4) * rcv::kLevelVoxels * 2, 0u);
    const auto all = e.trace(empty, none, rb.records, 4, 1);
    uint32_t nearRec = NoProbe, farRec = NoProbe;
    float nearCell = 1e9f, farCell = 0.0f;
    for (const RayRec& r : all) {
        const float cell = r.f(15);
        if (cell >= 0.25f && cell < nearCell)
            nearCell = cell, nearRec = r.w[31];
        const bool inL0 = std::abs(r.f(20)) < 12.0f && std::abs(r.f(22)) < 12.0f; // level-0 window (+-16 m)
        if (cell > farCell && inL0)
            farCell = cell, farRec = r.w[31];
    }
    if (!ctx.check(nearRec != NoProbe && farRec != NoProbe && farCell >= 0.5f, "e2e: (setup) near record (c0 " +
            std::to_string(nearCell) + " m) and far record (c0 " + std::to_string(farCell) + " m) found"))
        return;
    const V3 E = { 2.0f, 1.0f, 0.5f }, O = { 0.25f, 0.5f, 1.0f };
    auto distance = [](uint32_t k, float cell, double f) {
        const double lo = k == 0 ? 0.0 : contract::intervalEnd(k - 1, cell), hi = contract::intervalEnd(k, cell);
        return lo + f * (hi - lo);
    };
    uint32_t frame = 1000;
    // 3.1: single emitter in interval k (0.5 and 0.9 of the span); k = 0 from the far record (its interval 0 is
    // long enough for 0.25 m voxels), k = 1..3 from the near record. Every case must run (no skips).
    for (uint32_t k = 0; k < 4; ++k)
        for (const double f : { 0.5, 0.9 }) {
            const bool useFar = k == 0;
            const float cell = useFar ? farCell : nearCell;
            std::ostringstream name;
            name << "emitter k=" << k << " at " << f << " of the span (" << distance(k, cell, f) << " m, c0 " << cell << " m)";
            runCase(ctx, e, { name.str(), useFar ? farRec : nearRec, { { distance(k, cell, f), E } }, k, E }, frame);
            frame += 1000;
        }
    // 3.2: T blocks the parent (far record): occluder in c0's interval, emitter in interval 2. The traced emitter never
    // reaches the chain above the occluder, so the T check is made non-vacuous by also merging with every c1 bin
    // overwritten by a parent of radiance P: with the occluder, merged c0 must still be O (c0 T = 0); without it, P
    // (c0 T = 1), which shows the injected parent does reach c0 when it is not blocked.
    const V3 P = { 1.0f, 0.25f, 2.0f };
    const double dOcc = distance(0, farCell, 0.5), dEm = distance(2, farCell, 0.5);
    const std::vector<Shell> both = { { dOcc, O }, { dEm, E } }, emOnly = { { dEm, E } };
    runCase(ctx, e, { "occluder in interval 0 + emitter in interval 2", farRec, both, 0, O }, frame);
    frame += 1000;
    runCase(ctx, e, { "occluder in interval 0 + emitter in interval 2, parent c1 = P", farRec, both, 0, O, true, P }, frame);
    frame += 1000;
    runCase(ctx, e, { "occluder removed, emitter in interval 2", farRec, emOnly, 2, E }, frame);
    frame += 1000;
    runCase(ctx, e, { "occluder removed, parent c1 = P", farRec, emOnly, 2, P, true, P }, frame);
}

void run(Context& ctx)
{
    if (!rcFileExists(ctx.options, "rc_merge.hlsl")) {
        ctx.skip("shaders/rc/rc_merge.hlsl missing");
        return;
    }
    MergeShaders sh;
    if (!sh.compile(ctx))
        return;
    runWeights(ctx, sh);
    runDecay(ctx, sh);
    runEndToEnd(ctx, sh);
}

Register reg({ "deposit-merge", "CSMerge: trilinear / count-weighted parents, renormalisation, decay; deposit + merge "
    "end to end", true, true, run });

} // namespace
} // namespace rch
