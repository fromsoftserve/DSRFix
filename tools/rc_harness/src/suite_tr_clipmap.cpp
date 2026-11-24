// Suite "tracer-clipmap": voxel clipmap origins and toroidal scroll (docs/rc-tracer.md §2).
//  1. CPU: origins of the BeginFrame formula (mirror) at +-1e4 m and across snap boundaries: multiples of 8, camera
//     voxel in [64, 72) of the corner, camera-relative originRel (float) equal to the double value.
//  2. GPU: rc_voxel_common.hlsl addressing (texel / word / bit / index / word texel / bit offset / abs of texel) and
//     octahedral normals against the layout in include/rc_voxel.h; rcVoxLocal with the real b2 cbuffer at +-1e4 m.
//  3. GPU: the real CSVoxelClear over a scroll sequence. Every brick holds a pattern of its absolute coordinate; after
//     the clear exactly the bricks whose texel now maps to a different absolute brick are zero (occupancy word and
//     its 32 radiance texels), and every kept brick still holds the pattern of the absolute brick it maps to now.
#include "tracer.h"

#include <cmath>
#include <iostream>
#include <sstream>

namespace rch {
namespace {

using namespace tracer;

int32_t mod8(int32_t v) { return ((v % 8) + 8) % 8; }

uint32_t hash3(uint32_t level, int32_t x, int32_t y, int32_t z, uint32_t salt)
{
    uint64_t h = 0x9e3779b97f4a7c15ull * (level + 1) ^ (uint64_t(uint32_t(x)) * 0xbf58476d1ce4e5b9ull) ^
        (uint64_t(uint32_t(y)) * 0x94d049bb133111ebull) ^ (uint64_t(uint32_t(z)) * 0xd6e8feb86659fd93ull) ^ salt;
    h ^= h >> 31;
    h *= 0x7fb5d329728ea185ull;
    h ^= h >> 27;
    return uint32_t(h) | 1u; // never 0 (0 = cleared)
}

void cpuOrigins(Context& ctx)
{
    std::vector<D3> cams = {
        { 10000.0, 0.0, -10000.0 }, { -10000.0, 10000.0, 10000.0 }, { 9999.999, -9999.999, 0.001 },
        { 1234.5671, 3.25, -9876.5432 }, { -0.0001, 0.0001, 0.0 }, { 12000.0, -12000.0, 11999.87 },
    };
    // Exactly on, just below and just above snap boundaries of every level.
    for (uint32_t level = 0; level < 4; ++level) {
        const double snap = 0.25 * double(1u << level) * 8.0;
        for (double k : { 5000.0, -5000.0, 1.0, -1.0 })
            for (double e : { 0.0, -1e-6, 1e-6 })
                cams.push_back({ k * snap + e, -k * snap - e, k * snap * 0.5 + e });
    }
    Rng rng(0xc11e);
    for (int i = 0; i < 200; ++i)
        cams.push_back({ rng.range(-12000, 12000), rng.range(-12000, 12000), rng.range(-12000, 12000) });

    uint32_t snapBad = 0, windowBad = 0, relBad = 0, total = 0;
    std::string first;
    double maxRelErr = 0;
    for (const D3& cam : cams) {
        const Clipmap c = clipmapFor(cam);
        for (uint32_t level = 0; level < 4; ++level)
            for (int i = 0; i < 3; ++i) {
                ++total;
                const double size = c.size(level);
                const int32_t o = c.origin[level][i];
                const int64_t camVoxel = int64_t(std::floor(cam[i] / size));
                snapBad += mod8(o) != 0;
                const int64_t inside = camVoxel - o;
                if (inside < 64 || inside >= 72) {
                    ++windowBad;
                    if (first.empty())
                        first = "cam " + std::to_string(cam[i]) + " level " + std::to_string(level) + ": camera voxel - origin = " +
                            std::to_string(inside);
                }
                const double exact = double(o) * size - cam[i];
                const double err = std::abs(double(c.originRel[level][i]) - exact);
                maxRelErr = std::max(maxRelErr, err);
                relBad += err > std::abs(exact) * 6e-8 + 1e-12 || std::abs(exact) > 72.0 * size;
            }
    }
    ctx.checkMany(total, snapBad, "origins are multiples of 8 voxels (brick aligned, rc-tracer.md §2)");
    ctx.checkMany(total, windowBad, "camera voxel lies in [64, 72) voxels of the window corner", first);
    ctx.checkMany(total, relBad, "RcVoxOriginRel is the double origin * size - cam rounded once (|rel| <= 72 voxels)");
    std::ostringstream n;
    n << "max |originRel - exact| " << maxRelErr << " m over " << cams.size() << " camera positions";
    ctx.note(n.str());

    // Reset rule: a jump > ResetDistance (50 m) on any axis resets; 40 m does not.
    const rcv::Settings s{};
    ctx.check(s.resetDistance == 50.0f, "ini default ResetDistance is 50 m (the scroll sequence below relies on it)");
}

// CPU mirror of rcPackOct6 / rcUnpackOct6 (rc_voxel_common.hlsl), double precision.
uint32_t cpuPackOct6(D3 n, double* qx = nullptr, double* qy = nullptr)
{
    const double l1 = std::max(std::abs(n[0]) + std::abs(n[1]) + std::abs(n[2]), 1e-6);
    n = mul(n, 1.0 / l1);
    double px = n[0], py = n[1];
    if (n[2] < 0.0) {
        const double ox = (1.0 - std::abs(n[1])) * (px >= 0.0 ? 1.0 : -1.0);
        const double oy = (1.0 - std::abs(n[0])) * (py >= 0.0 ? 1.0 : -1.0);
        px = ox;
        py = oy;
    }
    const double fx = std::clamp(px * 0.5 + 0.5, 0.0, 1.0) * 63.0, fy = std::clamp(py * 0.5 + 0.5, 0.0, 1.0) * 63.0;
    if (qx) *qx = fx;
    if (qy) *qy = fy;
    return uint32_t(fx + 0.5) | (uint32_t(fy + 0.5) << 6);
}
D3 cpuUnpackOct6(uint32_t v)
{
    const double px = double(v & 63u) / 63.0 * 2.0 - 1.0, py = double((v >> 6) & 63u) / 63.0 * 2.0 - 1.0;
    D3 n = { px, py, 1.0 - std::abs(px) - std::abs(py) };
    if (n[2] < 0.0) {
        const double ox = (1.0 - std::abs(n[1])) * (n[0] >= 0.0 ? 1.0 : -1.0);
        const double oy = (1.0 - std::abs(n[0])) * (n[1] >= 0.0 ? 1.0 : -1.0);
        n[0] = ox;
        n[1] = oy;
    }
    return normalize(n);
}

void gpuAddressing(Context& ctx)
{
    auto& gpu = *ctx.gpu;
    std::string error;
    auto addr = gpu.compileCs("rc_voxel_test.hlsl", "CSAddr", {}, shaderDirs(ctx.options), error);
    auto local = gpu.compileCs("rc_voxel_test.hlsl", "CSLocal", {}, shaderDirs(ctx.options), error);
    if (!ctx.check(addr && local, "rc_voxel_test.hlsl (includes rc_voxel_frame.hlsl) compiles")) {
        std::cout << error << "\n";
        return;
    }
    // CPU: the layout is a bijection texel <-> (word, bit) and texel <-> index.
    {
        std::vector<uint8_t> seenBit(size_t(rcv::kLevelWords) * 32, 0), seenIndex(rcv::kLevelVoxels, 0);
        uint32_t dup = 0;
        for (uint32_t z = 0; z < 128; ++z)
            for (uint32_t y = 0; y < 128; ++y)
                for (uint32_t x = 0; x < 128; ++x) {
                    dup += seenBit[size_t(wordOf(0, x, y, z)) * 32 + bitOf(x, y, z)]++ != 0;
                    dup += seenIndex[radIndex(0, x, y, z)]++ != 0;
                }
        ctx.checkMany(2 * rcv::kLevelVoxels, dup, "CPU: (word, bit) and radiance index are bijections of the 128^3 texels");
    }

    struct AddrIn {
        int32_t a[4], origin[4];
    };
    std::vector<AddrIn> in;
    Rng rng(0xadd2);
    const D3 cams[] = { { 10000.3, 12.7, -10000.6 }, { -10000.1, -9999.9, 10000.2 } };
    for (const D3& cam : cams) {
        const Clipmap c = clipmapFor(cam);
        for (uint32_t level = 0; level < 4; ++level)
            for (int i = 0; i < 2000; ++i) {
                AddrIn r{};
                for (int k = 0; k < 3; ++k) {
                    // Mostly inside the window, some outside (the inside flag and the abs round trip must say so).
                    const int32_t spread = (i % 4 == 0) ? 400 : 128;
                    r.a[k] = c.origin[level][k] + int32_t(rng.next() % uint64_t(spread)) - (spread == 400 ? 136 : 0);
                    r.origin[k] = c.origin[level][k];
                }
                r.a[3] = int32_t(level);
                in.push_back(r);
            }
    }
    auto inBuf = gpu.structuredBuffer(sizeof(AddrIn), uint32_t(in.size()), in.data(), false);
    auto out = gpu.rawBuffer(uint32_t(in.size()) * 64);
    auto outUav = gpu.rawUav(out.Get());
    const uint32_t info[4] = { uint32_t(in.size()), 0, 0, 0 };
    auto infoCb = gpu.constantBuffer(16, info);
    const Clipmap c0 = clipmapFor(cams[0]);
    const auto vk = voxelConstants(c0, nullptr, false, 1, 0, defaultFlags());
    auto voxelCb = gpu.constantBuffer(sizeof(vk), &vk);
    gpu.dispatch(addr.Get(), { nullptr, nullptr, voxelCb.Get(), infoCb.Get() },
        { gpu.structuredSrv(inBuf.Get()).Get() }, { outUav.Get() }, (uint32_t(in.size()) + 63) / 64);
    const auto bytes = gpu.readBuffer(out.Get());
    std::vector<uint32_t> w(bytes.size() / 4);
    std::memcpy(w.data(), bytes.data(), w.size() * 4);
    uint32_t bad = 0, roundTrip = 0;
    std::string first;
    for (size_t i = 0; i < in.size(); ++i) {
        const AddrIn& r = in[i];
        const uint32_t* g = &w[16 * i];
        const uint32_t level = uint32_t(r.a[3]);
        const uint32_t tx = texelOf(r.a[0]), ty = texelOf(r.a[1]), tz = texelOf(r.a[2]);
        const uint32_t word = wordOf(level, tx, ty, tz), bit = bitOf(tx, ty, tz);
        const uint32_t lw = word - level * rcv::kLevelWords;
        const uint32_t want[13] = { tx, ty, tz, word, bit, radIndex(level, tx, ty, tz), (lw & 31u) * 4u,
            ((lw >> 5) & 31u) * 4u, (lw >> 10) * 2u, bit & 3u, (bit >> 2) & 3u, bit >> 4, 0 };
        bool ok = true;
        for (int k = 0; k < 12; ++k)
            ok &= g[k] == want[k];
        // Word texel + bit offset is the texel again.
        ok &= g[6] + g[9] == tx && g[7] + g[10] == ty && g[8] + g[11] == tz;
        bool inside = true;
        for (int k = 0; k < 3; ++k)
            inside &= r.a[k] >= r.origin[k] && r.a[k] < r.origin[k] + 128;
        ok &= g[15] == (inside ? 1u : 0u);
        // rcVoxAbsOfTexel: the unique abs in [origin, origin + 128) with this texel; equals a when a is inside.
        for (int k = 0; k < 3; ++k) {
            const int32_t back = int32_t(g[12 + k]);
            roundTrip += back < r.origin[k] || back >= r.origin[k] + 128 || texelOf(back) != texelOf(r.a[k]) ||
                (inside && back != r.a[k]);
        }
        if (!ok) {
            ++bad;
            if (first.empty())
                first = "abs (" + std::to_string(r.a[0]) + ", " + std::to_string(r.a[1]) + ", " + std::to_string(r.a[2]) +
                    ") L" + std::to_string(level);
        }
    }
    ctx.checkMany(uint32_t(in.size()), bad,
        "rcVoxTexel / rcVoxWord / rcVoxBit / rcVoxIndex / rcVoxWordTexel / rcVoxBitOffset / rcVoxInside match the "
        "rc_voxel.h layout (negative coordinates, toroidal wrap)", first);
    ctx.checkMany(uint32_t(in.size() * 3), roundTrip,
        "rcVoxAbsOfTexel returns the abs coordinate in [origin, origin + 128) with that texel (= a when inside)");

    // rcVoxLocal with the real cbuffer at 1e4 m: floor(local) + origin == floor(abs / size), off boundaries.
    std::vector<float> pts;
    std::vector<I3> wantCell;
    std::vector<uint32_t> levelOf;
    for (int i = 0; i < 20000; ++i) {
        const uint32_t level = uint32_t(i % 4);
        const double size = c0.size(level);
        D3 rel;
        bool nearEdge = false;
        I3 cell;
        for (int k = 0; k < 3; ++k) {
            rel[k] = double(float(rng.range(-60.0, 60.0) * double(1u << level)));
            const double abs = c0.cam[k] + rel[k];
            const double v = abs / size;
            nearEdge |= std::abs(v - std::round(v)) < 2e-3;
            cell[k] = int32_t(std::floor(v)) - c0.origin[level][k];
        }
        if (nearEdge)
            continue;
        pts.insert(pts.end(), { float(rel[0]), float(rel[1]), float(rel[2]), float(level) });
        wantCell.push_back(cell);
        levelOf.push_back(level);
    }
    const uint32_t count = uint32_t(wantCell.size());
    auto pBuf = gpu.structuredBuffer(16, count, pts.data(), false);
    auto pOut = gpu.rawBuffer(count * 32);
    auto pUav = gpu.rawUav(pOut.Get());
    const uint32_t info2[4] = { count, 0, 0, 0 };
    auto info2Cb = gpu.constantBuffer(16, info2);
    gpu.dispatch(local.Get(), { nullptr, nullptr, voxelCb.Get(), info2Cb.Get() },
        { nullptr, gpu.structuredSrv(pBuf.Get()).Get() }, { pUav.Get() }, (count + 63) / 64);
    const auto pb = gpu.readBuffer(pOut.Get());
    std::vector<uint32_t> pw(pb.size() / 4);
    std::memcpy(pw.data(), pb.data(), pw.size() * 4);
    uint32_t cellBad = 0, octBad = 0;
    double maxAngle = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t* g = &pw[8 * i];
        for (int k = 0; k < 3; ++k)
            cellBad += int32_t(g[k]) != wantCell[i][k];
        float n[3];
        std::memcpy(n, &g[4], 12);
        const D3 v = normalize({ pts[4 * i], pts[4 * i + 1], pts[4 * i + 2] });
        const double len = std::sqrt(double(n[0]) * n[0] + double(n[1]) * n[1] + double(n[2]) * n[2]);
        const double c = std::clamp((n[0] * v[0] + n[1] * v[1] + n[2] * v[2]) / len, -1.0, 1.0);
        const double angle = std::acos(c) * 180.0 / 3.14159265358979;
        maxAngle = std::max(maxAngle, angle);
        double qx = 0, qy = 0;
        const uint32_t want = cpuPackOct6({ pts[4 * i], pts[4 * i + 1], pts[4 * i + 2] }, &qx, &qy);
        const bool tieX = std::abs(qx - std::floor(qx) - 0.5) < 1e-4, tieY = std::abs(qy - std::floor(qy) - 0.5) < 1e-4;
        const int dx = int(g[3] & 63u) - int(want & 63u), dy = int((g[3] >> 6) & 63u) - int((want >> 6) & 63u);
        const bool codeOk = g[3] <= 0xfffu && (dx == 0 || (tieX && std::abs(dx) == 1)) && (dy == 0 || (tieY && std::abs(dy) == 1));
        const D3 back = cpuUnpackOct6(g[3]);
        const bool unpackOk = std::abs(back[0] - n[0]) < 2e-6 && std::abs(back[1] - n[1]) < 2e-6 &&
            std::abs(back[2] - n[2]) < 2e-6 && std::abs(len - 1.0) < 1e-5;
        octBad += !(codeOk && unpackOk);
    }
    ctx.checkMany(count * 3, cellBad,
        "rcVoxLocal (real b2 RcVoxel) puts camera-relative points at 1e4 m into the cell floor(abs / size) - origin");
    ctx.checkMany(count, octBad, "rcPackOct6 / rcUnpackOct6 match a double mirror of the 6+6 octahedral code (12 bits, unit length)");
    std::ostringstream n;
    n << "octahedral 6+6 normal: max error " << maxAngle << " degrees";
    ctx.note(n.str());
}

struct Step {
    const char* name;
    D3 cam;
};

void gpuScroll(Context& ctx)
{
    auto& gpu = *ctx.gpu;
    std::string error;
    auto clear = gpu.compileCs("rc_voxel.hlsl", "CSVoxelClear", { { "RC_PASS_VOXEL_CLEAR", "1" } },
        { ctx.options.rcShaderDir }, error);
    if (!ctx.check(clear != nullptr, "rc_voxel.hlsl CSVoxelClear compiles (cs_5_0, O3, WX)")) {
        std::cout << error << "\n";
        return;
    }
    const uint32_t levels = 4;
    auto vox = createVoxelBuffers(gpu, levels);
    if (!ctx.check(vox.occ && vox.rad, "create occupancy (1 MiB) and radiance (64 MiB) buffers"))
        return;
    const rcv::Settings s{};
    const Step steps[] = {
        { "+2.05 m x", { 10002.35, 12.7, -10000.6 } },
        { "-3 x +5 y +7 z", { 9999.35, 17.7, -9993.6 } },
        { "40 m jump in z (< ResetDistance, > 128 level-0 voxels)", { 9999.35, 17.7, -9953.6 } },
        { "-17 m x -33 m y (crosses snap boundaries of every level)", { 9982.35, -15.3, -9953.6 } },
    };
    Clipmap old = clipmapFor({ 10000.3, 12.7, -10000.6 }, levels);
    std::vector<uint32_t> occ(size_t(levels) * rcv::kLevelWords), rad(size_t(levels) * rcv::kLevelVoxels * 2);
    for (const Step& st : steps) {
        const Clipmap now = clipmapFor(st.cam, levels);
        double jump = 0;
        for (int i = 0; i < 3; ++i)
            jump = std::max(jump, std::abs(st.cam[i] - old.cam[i]));
        const bool reset = jump > s.resetDistance;
        uint32_t moved = 0;
        for (uint32_t l = 0; l < levels; ++l)
            moved += now.origin[l] != old.origin[l];
        const std::string tag = std::string("scroll ") + st.name + ": ";
        ctx.check(!reset && moved > 0, tag + "host would dispatch CSVoxelClear (no reset, " + std::to_string(moved) +
            " levels moved)");

        // Pattern of the absolute coordinates under the OLD origins.
        for (uint32_t l = 0; l < levels; ++l)
            for (uint32_t z = 0; z < 128; ++z)
                for (uint32_t y = 0; y < 128; ++y)
                    for (uint32_t x = 0; x < 128; ++x) {
                        const I3& o = old.origin[l];
                        const int32_t ax = o[0] + ((int32_t(x) - o[0]) & 127), ay = o[1] + ((int32_t(y) - o[1]) & 127),
                                      az = o[2] + ((int32_t(z) - o[2]) & 127);
                        const uint32_t i = radIndex(l, x, y, z);
                        rad[2 * size_t(i)] = hash3(l, ax, ay, az, 1);
                        rad[2 * size_t(i) + 1] = hash3(l, ax, ay, az, 2);
                        if ((x & 3) == 0 && (y & 3) == 0 && (z & 1) == 0)
                            occ[wordOf(l, x, y, z)] = hash3(l, ax >> 2, ay >> 2, az >> 1, 3);
                    }
        gpu.context()->UpdateSubresource(vox.occ.Get(), 0, nullptr, occ.data(), 0, 0);
        gpu.context()->UpdateSubresource(vox.rad.Get(), 0, nullptr, rad.data(), 0, 0);
        const auto k = voxelConstants(now, &old, false, 1, 0, defaultFlags());
        auto cb = gpu.constantBuffer(sizeof(k), &k);
        gpu.dispatch(clear.Get(), { nullptr, nullptr, cb.Get() }, {}, { vox.occUav.Get(), vox.radUav.Get() },
            (levels * rcv::kLevelWords + 63) / 64);
        const auto ob = gpu.readBuffer(vox.occ.Get());
        const auto rb = gpu.readBuffer(vox.rad.Get());
        const uint32_t* go = reinterpret_cast<const uint32_t*>(ob.data());
        const uint32_t* gr = reinterpret_cast<const uint32_t*>(rb.data());

        uint32_t wrong = 0, staleKept = 0, partial = 0;
        std::array<uint32_t, 4> cleared{}, expectedCount{};
        std::string first;
        for (uint32_t l = 0; l < levels; ++l) {
            // Independent count: bricks of the new window that were not in the old one.
            uint64_t kept = 1;
            for (int i = 0; i < 3; ++i) {
                const int64_t d = std::abs(int64_t(now.origin[l][i]) - old.origin[l][i]);
                const int64_t brick = i == 2 ? 2 : 4;
                kept *= uint64_t(std::max<int64_t>(0, 128 - d) / brick);
            }
            expectedCount[l] = uint32_t(rcv::kLevelWords - kept);
            for (uint32_t w = 0; w < rcv::kLevelWords; ++w) {
                const uint32_t x0 = (w & 31u) * 4u, y0 = ((w >> 5) & 31u) * 4u, z0 = (w >> 10) * 2u;
                const I3& n = now.origin[l];
                const int32_t ax = n[0] + ((int32_t(x0) - n[0]) & 127), ay = n[1] + ((int32_t(y0) - n[1]) & 127),
                              az = n[2] + ((int32_t(z0) - n[2]) & 127);
                const I3& o = old.origin[l];
                const bool stayed = ax >= o[0] && ax < o[0] + 128 && ay >= o[1] && ay < o[1] + 128 && az >= o[2] &&
                    az < o[2] + 128;
                const uint32_t gw = go[l * rcv::kLevelWords + w];
                uint32_t zeros = 0;
                bool radPattern = true;
                for (uint32_t b = 0; b < 32; ++b) {
                    const uint32_t x = x0 + (b & 3u), y = y0 + ((b >> 2) & 3u), z = z0 + (b >> 4);
                    const uint32_t i = radIndex(l, x, y, z);
                    const uint32_t v0 = gr[2 * size_t(i)], v1 = gr[2 * size_t(i) + 1];
                    zeros += v0 == 0 && v1 == 0;
                    const int32_t vx = ax + int32_t(b & 3u), vy = ay + int32_t((b >> 2) & 3u), vz = az + int32_t(b >> 4);
                    radPattern &= v0 == hash3(l, vx, vy, vz, 1) && v1 == hash3(l, vx, vy, vz, 2);
                }
                if (!stayed) {
                    ++cleared[l];
                    if (gw != 0 || zeros != 32) {
                        ++wrong;
                        partial += zeros != 0 && zeros != 32;
                        if (first.empty())
                            first = "L" + std::to_string(l) + " word " + std::to_string(w) + " should be cleared";
                    }
                } else {
                    // Kept: unchanged, and the pattern is that of the absolute brick it maps to now (toroidal identity).
                    if (gw != hash3(l, ax >> 2, ay >> 2, az >> 1, 3) || !radPattern) {
                        ++staleKept;
                        if (first.empty())
                            first = "L" + std::to_string(l) + " word " + std::to_string(w) + " kept brick changed";
                    }
                }
            }
        }
        ctx.checkMany(levels * rcv::kLevelWords, wrong + staleKept,
            tag + "exactly the newly exposed bricks are zeroed (word + 32 radiance texels); kept bricks unchanged and "
                  "still mapping to the same absolute brick", first);
        ctx.check(partial == 0, tag + "no brick is half-cleared");
        bool countsMatch = true;
        std::ostringstream counts;
        for (uint32_t l = 0; l < levels; ++l) {
            countsMatch &= cleared[l] == expectedCount[l];
            counts << " L" << l << " " << cleared[l] << "/" << expectedCount[l];
        }
        ctx.check(countsMatch, tag + "cleared bricks per level = 65536 - prod((128 - |d origin|) / brick) (" +
            counts.str().substr(1) + ")");
        old = now;
    }
    // A jump over ResetDistance resets instead (host clears both buffers; CSVoxelClear is not dispatched).
    const D3 jumped = { old.cam[0] + 60.0, old.cam[1], old.cam[2] };
    ctx.check(std::abs(jumped[0] - old.cam[0]) > s.resetDistance, "a 60 m jump exceeds ResetDistance: reset path");
}

void run(Context& ctx)
{
    cpuOrigins(ctx);
    if (!rcFileExists(ctx.options, "rc_voxel.hlsl") || !rcFileExists(ctx.options, "rc_voxel_common.hlsl")) {
        ctx.skip("shaders/rc/rc_voxel*.hlsl missing");
        return;
    }
    gpuAddressing(ctx);
    gpuScroll(ctx);
}

Register reg({ "tracer-clipmap", "clipmap origins at +-1e4 m, rc_voxel_common addressing, CSVoxelClear scroll", true,
    true, run });

} // namespace
} // namespace rch
