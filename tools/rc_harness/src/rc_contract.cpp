// Contract parity vectors (keys, cells, LOD, parents, slots) and CPU-only geometric checks of the contract formulas.
#include "rc_contract.h"

#include <iostream>
#include <set>
#include <sstream>

namespace rch::contract {

namespace {

struct Rng {
    uint32_t s;
    uint32_t next() { return s = mirror::hash(s + 0x9e3779b9u); }
    float unit() { return float(next() >> 8) * (1.0f / 16777216.0f); }        // [0, 1)
    int32_t range(int32_t lo, int32_t hi) { return lo + int32_t(next() % uint32_t(hi - lo + 1)); }
};

uint32_t bits(float f)
{
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}
float fl(uint32_t u)
{
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

// Distance of the float base-cell coordinate (and of the cell-coord u) from an integer boundary, in cells.
bool nearBoundary(float rel, float camFrac, int32_t camCell, int32_t level, float offset)
{
    const float u = baseUnits(rel, camFrac);
    const double margin = 0.01;
    if (std::abs(double(u) - std::round(double(u))) < margin)
        return true;
    const double scale = std::ldexp(1.0, level);
    const double v = (double(camCell) + double(u)) / scale - offset;
    return std::abs(v - std::round(v)) * scale < margin;
}

} // namespace

void fillKeyParityInput(uint32_t* in)
{
    Rng rng{ 12345u };
    uint32_t* p = in;
    for (uint32_t v = 0; v < KeyCellVectors; ++v, p += KeyStride) {
        p[0] = KindCell;
        for (int i = 0; i < 3; ++i) {
            int32_t c;
            switch (v % 4) {
            case 0: c = rng.range(-8, 8); break;
            case 1: c = rng.range(-70000, 70000); break;
            case 2: c = int32_t(rng.next()); break; // full int range
            default: c = (v & 8) ? INT32_MIN + rng.range(0, 3) : INT32_MAX - rng.range(0, 3); break;
            }
            p[1 + i] = uint32_t(c);
        }
        p[4] = uint32_t(rng.range(0, MaxLevel));
        p[5] = v % Cascades;
    }
    for (uint32_t v = 0; v < KeyAbsVectors; ++v, p += KeyStride) {
        Float3 rel;
        Int3 camCell;
        Float3 camFrac;
        int32_t level;
        float offset;
        do {
            const float range = (v % 3 == 0) ? 2.0f : 400.0f;
            for (int i = 0; i < 3; ++i) {
                rel[i] = (rng.unit() * 2.0f - 1.0f) * range;
                camCell[i] = (v % 2) ? rng.range(-(1 << 24), 1 << 24) : rng.range(-200, 200);
                camFrac[i] = rng.unit() * BaseCell;
            }
            level = rng.range(0, MaxLevel);
            offset = (v % 4 < 2) ? 0.5f : 0.0f;
        } while (nearBoundary(rel[0], camFrac[0], camCell[0], level, offset) ||
            nearBoundary(rel[1], camFrac[1], camCell[1], level, offset) ||
            nearBoundary(rel[2], camFrac[2], camCell[2], level, offset));
        p[0] = KindAbs;
        for (int i = 0; i < 3; ++i) {
            p[1 + i] = bits(rel[i]);
            p[4 + i] = uint32_t(camCell[i]);
            p[7 + i] = bits(camFrac[i]);
        }
        p[10] = uint32_t(level);
        p[11] = bits(offset);
    }
    for (uint32_t v = 0; v < KeyScalarVectors; ++v, p += KeyStride) {
        p[0] = KindScalar;
        float wanted;
        switch (v % 16) {
        case 0: wanted = 0.0f; break;
        case 1: wanted = -1.0f; break;
        case 2: wanted = 1e-12f; break;
        case 3: wanted = 1e30f; break;
        default: {
            // Away from powers of two: log2(wanted / BaseCell) = L + f, f in [0.05, 0.95].
            const float l = float(rng.range(-3, 24)) + 0.05f + 0.9f * rng.unit();
            wanted = BaseCell * std::exp2(l);
        }
        }
        const uint32_t n = v % Cascades;
        p[1] = bits(wanted);
        p[2] = uint32_t(rng.range(0, MaxLevel));
        p[3] = n;
        p[4] = dataBase(n) + rng.next() % capacity(n);
        p[5] = rng.next() % mirror::binCount(n);
        // Depth / projection: m22 = f / (f - n), m32 = -f n / (f - n), depth in (m22, 1].
        const float zn = 0.05f + rng.unit(), zf = 500.0f + 2000.0f * rng.unit();
        const float m22 = zf / (zf - zn), m32 = -zf * zn / (zf - zn);
        const float z = zn * 1.01f + rng.unit() * 400.0f;
        p[6] = bits(m22 + m32 / z);
        p[7] = bits(m22);
        p[8] = bits(m32);
        const uint32_t w = 1 + rng.next() % 4096, h = 1 + rng.next() % 2304;
        const auto ext = recordsExtent(w, h);
        p[9] = rng.next() % (ext[0] + 1); // may be one past the grid (clamp test)
        p[10] = rng.next() % (ext[1] + 1);
        p[11] = w;
        p[12] = h;
    }
}

void checkKeyParity(Context& ctx, const uint32_t* in, const uint32_t* gpu)
{
    // Exact words, float words with a tolerance; one counter per property.
    struct Tally {
        uint32_t count = 0, bad = 0;
        std::string first;
        void add(bool ok, const std::string& what)
        {
            ++count;
            if (!ok && !bad++)
                first = what;
        }
    };
    Tally keyT, parentT, mergeBaseT, weightT, baseT, absT, coordBaseT, coordFracT, levelT, cellT, cellExactT, endT,
        slotT, reducedT, layoutT, viewZT, recordT;
    const uint32_t* p = in;
    const uint32_t* g = gpu;
    auto at = [](uint32_t v, uint32_t w, uint32_t got, uint32_t want) {
        std::ostringstream s;
        s << "vector " << v << " word " << w << ": gpu " << hex(got) << " cpu " << hex(want);
        return s.str();
    };
    for (uint32_t v = 0; v < KeyCellVectors; ++v, p += KeyStride, g += KeyStride) {
        const Int3 c = { int32_t(p[1]), int32_t(p[2]), int32_t(p[3]) };
        const auto k = key(c[0], c[1], c[2], int32_t(p[4]), p[5]);
        keyT.add(g[0] == k[0] && g[1] == k[1], at(v, 0, g[0], k[0]));
        for (int i = 0; i < 3; ++i) {
            parentT.add(int32_t(g[2 + i]) == parentCell(c[i]), at(v, 2 + i, g[2 + i], uint32_t(parentCell(c[i]))));
            mergeBaseT.add(int32_t(g[5 + i]) == mergeParentBase(c[i]),
                at(v, 5 + i, g[5 + i], uint32_t(mergeParentBase(c[i]))));
        }
        for (int32_t o = 0; o < 8; ++o) {
            const float w = mergeParentWeight(c, { o & 1, (o >> 1) & 1, o >> 2 });
            weightT.add(g[8 + o] == bits(w), at(v, 8 + o, g[8 + o], bits(w)));
        }
    }
    for (uint32_t v = 0; v < KeyAbsVectors; ++v, p += KeyStride, g += KeyStride) {
        const Float3 rel = { fl(p[1]), fl(p[2]), fl(p[3]) };
        const Int3 camCell = { int32_t(p[4]), int32_t(p[5]), int32_t(p[6]) };
        const Float3 camFrac = { fl(p[7]), fl(p[8]), fl(p[9]) };
        const int32_t level = int32_t(p[10]);
        const float offset = fl(p[11]);
        const Int3 b = baseCell(rel, camCell, camFrac), a = absCell(rel, camCell, camFrac, level);
        Int3 cb;
        std::array<double, 3> frac;
        cellCoordExact(rel, camCell, camFrac, level, offset, cb, frac);
        for (int i = 0; i < 3; ++i) {
            baseT.add(int32_t(g[i]) == b[i], at(v, i, g[i], uint32_t(b[i])));
            absT.add(int32_t(g[3 + i]) == a[i], at(v, 3 + i, g[3 + i], uint32_t(a[i])));
            coordBaseT.add(int32_t(g[6 + i]) == cb[i], at(v, 6 + i, g[6 + i], uint32_t(cb[i])));
            // Tolerance: a few ulp of u (up to 400 m / (1/64 m) = 25600 cells) scaled to the level.
            const double tol = 8.0 * std::ldexp(1.0, -23) * 32768.0 / std::ldexp(1.0, level) + 1e-6;
            const float got = fl(g[9 + i]);
            coordFracT.add(std::abs(double(got) - frac[i]) <= tol && got >= 0.0f && got < 1.0f,
                at(v, 9 + i, g[9 + i], bits(float(frac[i]))));
        }
        // Absolute cell agrees with the exact (double) floor(abs / cellSize) definition of §1.
        for (int i = 0; i < 3; ++i) {
            const double absPos = double(camCell[i]) + double(baseUnits(rel[i], camFrac[i]));
            const int32_t want = int32_t(std::floor(absPos / std::ldexp(1.0, level)));
            absT.add(a[i] == want, "cpu absCell vs floor(abs / size), vector " + std::to_string(v));
        }
    }
    for (uint32_t v = 0; v < KeyScalarVectors; ++v, p += KeyStride, g += KeyStride) {
        const float wanted = fl(p[1]);
        const int32_t level = int32_t(p[2]);
        const uint32_t n = p[3], index = p[4], bin = p[5];
        levelT.add(int32_t(g[0]) == levelForCell(wanted), at(v, 0, g[0], uint32_t(levelForCell(wanted))));
        const float cell = cellSize(level);
        cellExactT.add(g[1] == bits(cell), at(v, 1, g[1], bits(cell)));
        cellT.add(std::abs(fl(g[1]) - cell) <= cell * 1e-6f, at(v, 1, g[1], bits(cell)));
        const float end = intervalEnd(n, fl(g[1]));
        endT.add(std::abs(fl(g[2]) - end) <= end * 2e-6f, at(v, 2, g[2], bits(end)));
        slotT.add(g[3] == binSlot(n, index, bin), at(v, 3, g[3], binSlot(n, index, bin)));
        const uint32_t red = n >= 1 ? reducedSlot(n, index, bin / 4) : 0u;
        reducedT.add(g[4] == red, at(v, 4, g[4], red));
        layoutT.add(g[5] == cascadeOf(index) && g[6] == dataBase(n) && g[7] == tableBase(n) && g[8] == tableSlots(n) &&
                g[14] == capacity(n) && g[15] == mirror::binCount(n),
            at(v, 5, g[5], cascadeOf(index)));
        const float z = viewZ(fl(p[6]), fl(p[7]), fl(p[8]));
        viewZT.add(std::abs(fl(g[9]) - z) <= std::abs(z) * 1e-5f, at(v, 9, g[9], bits(z)));
        const auto src = recordSource(p[9], p[10], p[11], p[12]);
        const auto ext = recordsExtent(p[11], p[12]);
        recordT.add(g[10] == src[0] && g[11] == src[1] && g[12] == ext[0] && g[13] == ext[1],
            at(v, 10, g[10], src[0]));
    }
    ctx.checkMany(keyT.count, keyT.bad, "GPU rcKey == mirror (negative, huge and INT_MIN/MAX cells, levels 0..20)",
        keyT.first);
    ctx.checkMany(parentT.count, parentT.bad, "GPU rcParentCell == c >> 1 (arithmetic shift)", parentT.first);
    ctx.checkMany(mergeBaseT.count, mergeBaseT.bad, "GPU rcMergeParentBase == (c - 1) >> 1", mergeBaseT.first);
    ctx.checkMany(weightT.count, weightT.bad, "GPU rcMergeParentWeight == contract 0.75/0.25 product", weightT.first);
    ctx.checkMany(baseT.count, baseT.bad, "GPU rcBaseCell == CamCell + floor((rel + CamFrac) / RcBaseCell)", baseT.first);
    ctx.checkMany(absT.count, absT.bad, "GPU rcAbsCell == base >> level == floor(abs / cellSize(level))", absT.first);
    ctx.checkMany(coordBaseT.count, coordBaseT.bad, "GPU rcCellCoord base == floor(abs / size - offset)", coordBaseT.first);
    ctx.checkMany(coordFracT.count, coordFracT.bad, "GPU rcCellCoord fraction == exact fraction (few-ulp tolerance)",
        coordFracT.first);
    ctx.checkMany(levelT.count, levelT.bad, "GPU rcLevelForCell == clamp(floor(log2(wanted / base)), 0, 19)",
        levelT.first);
    ctx.checkMany(cellT.count, cellT.bad, "GPU rcCellSize within 1e-6 of RcBaseCell * 2^level", cellT.first);
    if (cellExactT.bad)
        ctx.note("rcCellSize is not bit-exact on this device (" + std::to_string(cellExactT.bad) + " of " +
            std::to_string(cellExactT.count) + "): exp2 is approximate; harmless unless cells are keyed from it");
    ctx.checkMany(endT.count, endT.bad, "GPU rcIntervalEnd within 2e-6 of RcC0Length * c0Cell * 4^n", endT.first);
    ctx.checkMany(slotT.count, slotT.bad, "GPU rcBinSlot == (index - base) * bins + bin (cascade-local)", slotT.first);
    ctx.checkMany(reducedT.count, reducedT.bad, "GPU rcReducedSlot == mirror (n = 1..3)", reducedT.first);
    ctx.checkMany(layoutT.count, layoutT.bad, "GPU rcCascadeOf / rcDataBase / rcTableBase / rcTableSlots / capacity",
        layoutT.first);
    ctx.checkMany(viewZT.count, viewZT.bad, "GPU rcViewZ within 1e-5 of m32 / (depth - m22)", viewZT.first);
    ctx.checkMany(recordT.count, recordT.bad, "GPU rcRecordSource / rcRecordsExtent == mirror", recordT.first);
}

void checkContractCpu(Context& ctx)
{
    // Merge parents: the two nearest parent centres per axis, weights 1 - distance (child centre in parent units).
    {
        uint32_t count = 0, bad = 0;
        for (int32_t c = -64; c <= 64; ++c) {
            const double child = (c + 0.5) / 2.0;
            const int32_t base = mergeParentBase(c);
            double sum = 0.0;
            for (int32_t o = 0; o < 2; ++o) {
                const double d = std::abs(child - (base + o + 0.5));
                const float want = float(1.0 - d);
                // x-axis weight alone (y = z = 0 with c.y = c.z = 1 makes their factors 0.75 each).
                const float axis = mergeParentWeight({ c, 1, 1 }, { o, 0, 0 }) / (0.75f * 0.75f);
                ++count;
                bad += axis != want || d >= 1.0;
                sum += 1.0 - d;
            }
            ++count;
            bad += std::abs(sum - 1.0) > 1e-12;
        }
        ctx.checkMany(count, bad, "contract merge parents (c-1)>>1 + o are the two nearest parent centres, weights 1-d");
    }
    // Fill parent c >> 1 contains the child cell (same level, double size).
    {
        uint32_t count = 0, bad = 0;
        for (int32_t c = -64; c <= 64; ++c) {
            const double lo = c / 2.0, hi = (c + 1) / 2.0;
            const int32_t p = parentCell(c);
            ++count;
            bad += !(lo >= p && hi <= p + 1);
        }
        ctx.checkMany(count, bad, "contract fill parent c >> 1 contains the child cell");
    }
    // Absolute-cell identity floor(floor(x) / 2^L) == floor(x / 2^L) over a sweep.
    {
        uint32_t count = 0, bad = 0;
        for (int32_t level = 0; level <= MaxLevel; ++level) {
            for (double x = -3000.37; x < 3000.0; x += 7.31) {
                ++count;
                const int32_t viaBase = int32_t(std::floor(x)) >> level;
                bad += viaBase != int32_t(std::floor(x / std::ldexp(1.0, level)));
            }
        }
        ctx.checkMany(count, bad, "floor(floor(x) / 2^L) == floor(x / 2^L) (contract §1 identity)");
    }
    // Check words are never zero; distinct 64-bit keys in a dense neighbourhood (collisions are legal, just rare).
    {
        uint32_t zero = 0, total = 0;
        std::set<uint64_t> seen;
        uint32_t collisions = 0;
        for (int32_t level = 0; level < 4; ++level)
            for (uint32_t n = 0; n < Cascades; ++n)
                for (int32_t z = -8; z < 8; ++z)
                    for (int32_t y = -8; y < 8; ++y)
                        for (int32_t x = -8; x < 8; ++x) {
                            const auto k = key(x, y, z, level, n);
                            ++total;
                            zero += k[1] == 0;
                            collisions += !seen.insert((uint64_t(k[0]) << 32) | k[1]).second;
                        }
        ctx.checkMany(total, zero, "rcKey check word is never 0 (0 marks an empty slot)");
        if (collisions || ctx.options.verbose)
            ctx.note(std::to_string(collisions) + " full 64-bit key collisions among " + std::to_string(total) +
                " dense keys (legal: stored-key compare disambiguates)");
    }
    // Layout arithmetic from §2 / §5.
    ctx.check(dataBase(4) == TotalCapacity && reducedBase(1) == 0 && reducedBase(2) == 16384u * 32 &&
            reducedBase(3) == 16384u * 32 + 5120u * 128 &&
            reducedBase(3) + capacity(3) * mirror::binCount(2) == 1966080u,
        "contract §5 layout: data bases, reduced bases and total");
    ctx.check(capacity(0) * mirror::binCount(0) * 16 == 24u << 20 && capacity(1) * mirror::binCount(1) * 16 == 32u << 20 &&
            capacity(2) * mirror::binCount(2) * 16 == 40u << 20 && capacity(3) * mirror::binCount(3) * 16 == 48u << 20,
        "contract §5 accumulator sizes 24 / 32 / 40 / 48 MiB (each under the 128 MiB resource limit)");
    ctx.check(2u * TotalCapacity * 8 == 1155072u && TotalCapacity * ProbeStride == 2310144u,
        "contract §5 RcTable 1.10 MiB and RcProbes 2.20 MiB");
}

} // namespace rch::contract

namespace rch {
namespace {
Register contractSuite({ "contract", "CPU checks of rc-contract.md formulas (parents, cells, keys, layout)", true, false,
    [](Context& ctx) { contract::checkContractCpu(ctx); } });
} // namespace
} // namespace rch
