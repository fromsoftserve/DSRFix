// Suite "mirror": CPU-only port of PTDE's rcMirrorTests (bins, parent/child bins, intervals, R11G11B10, cell parents).
// Validates the C++ mirror itself, so the GPU parity suites compare against something known to be right.
#include "harness.h"
#include "rc_mirror.h"

#include <limits>
#include <sstream>
#include <utility>

namespace rch {
namespace {

using namespace mirror;

void runMirror(Context& ctx)
{
    // Bin grid, Morton, round trip, children: one check per bin per property.
    uint32_t total = 0, grids = 0, mortonBad = 0, spreadBad = 0, bins = 0, children = 0, childTotal = 0;
    std::string firstBin, firstChild;
    bool counts = true;
    for (uint32_t n = 0; n < Cascades; ++n) {
        counts &= binCount(n) == (32u << (2 * n)) && binGridX(n) == 2 * binGridY(n);
        for (uint32_t b = 0; b < binCount(n); ++b) {
            ++total;
            const auto cell = demorton(b);
            grids += !(cell[0] < binGridX(n) && cell[1] < binGridY(n));
            mortonBad += morton(cell[0], cell[1]) != b;
            spreadBad += compact(spread(b & 0xffffu)) != (b & 0xffffu);
            if (directionBin(binDirection(b, n), n) != b) {
                if (!bins++)
                    firstBin = "cascade " + std::to_string(n) + " bin " + std::to_string(b);
            }
            if (n + 1 < Cascades) {
                for (uint32_t d = 0; d < 4; ++d) {
                    ++childTotal;
                    if (directionBin(binDirection(4 * b + d, n + 1), n) != b && !children++)
                        firstChild = "cascade " + std::to_string(n) + " bin " + std::to_string(b) + " child " +
                            std::to_string(d);
                }
            }
        }
    }
    ctx.check(counts && total == 2720, "cascade n has 32 << 2n direction bins on a (2N, N) grid (2720 bins total)");
    ctx.checkMany(total, grids, "Morton decode stays inside the bin grid of its cascade");
    ctx.checkMany(total, mortonBad + spreadBad, "Morton encode inverts decode for every bin of every cascade");
    ctx.checkMany(total, bins, "bin centre directions map back to their own bin in every cascade", firstBin);
    ctx.checkMany(childTotal, children, "child bins 4b..4b+3 of cascade n+1 point into parent bin b of cascade n",
        firstChild);

    // Interval mapping at boundaries.
    uint32_t intervalCount = 0, intervalBad = 0;
    std::string firstInterval;
    for (const float cell : { 1.0f, 0.5f, 3.0f }) {
        const float length = C0Length * cell;
        const std::array<std::pair<float, uint32_t>, 15> cases = { {
            { 1e-6f, 0 }, { 0.01f * length, 0 }, { length * 0.999f, 0 }, { length, 0 }, { length * 1.001f, 1 },
            { length * 4 * 0.999f, 1 }, { length * 4, 1 }, { length * 4 * 1.001f, 2 }, { length * 16 * 0.999f, 2 },
            { length * 16, 2 }, { length * 16 * 1.001f, 3 }, { length * 64, 3 }, { length * 1000, 3 }, { 1e30f, 3 },
            { 1e38f, 3 } } };
        for (const auto& c : cases) {
            ++intervalCount;
            const uint32_t got = hitCascade(c.first, cell);
            if (got != c.second && !intervalBad++) {
                std::ostringstream s;
                s << "t " << c.first << " cell " << cell << " -> " << got << " (want " << c.second << ")";
                firstInterval = s.str();
            }
        }
    }
    ctx.checkMany(intervalCount, intervalBad,
        "hit distance maps to interval 0 up to the C0 length, then 1, 2, 3 at 4x steps, 3 beyond", firstInterval);

    {
        bool inside = true, monotonic = true, bounded = true;
        uint32_t samples = 0;
        for (const float cell : { (1.0f / 64.0f) * 128.0f, 0.5f, 0.75f, 2.0f, 8.0f }) {
            const float length = C0Length * cell;
            uint32_t previous = 0;
            for (float t = length * 0.02f; t < length * 400.0f; t *= 1.01f) {
                const uint32_t k = hitCascade(t, cell);
                bounded &= k < Cascades;
                monotonic &= k >= previous;
                previous = k;
                const float lower = k == 0 ? 0.0f : length * std::exp2(2.0f * float(k - 1));
                const float upper = length * std::exp2(2.0f * float(k));
                if (k + 1 < Cascades && t > upper * (1.0f + 1e-4f))
                    inside = false;
                if (k > 0 && t < lower * (1.0f - 1e-4f))
                    inside = false;
                ++samples;
            }
            monotonic &= previous == Cascades - 1;
        }
        ctx.check(samples > 1000 && inside && monotonic && bounded,
            "swept hit cascade lies inside its interval, is monotonic and ends at the last cascade");
    }

    // R11G11B10.
    {
        const uint32_t one = packR11G11B10({ 1.0f, 1.0f, 1.0f });
        ctx.check(one == (0x3c0u | (0x3c0u << 11) | (0x1e0u << 22)) && packR11G11B10({ 0.0f, 0.0f, 0.0f }) == 0,
            "R11G11B10 packs 1.0 as 5 exponent + top 6/6/5 half mantissa bits and 0 as zero");
        bool exact = true, boundedR = true, monotonicR = true, order = true;
        float lastR = -1.0f;
        for (uint32_t i = 0; i < 4096; ++i) {
            const float e = std::ldexp(1.0f, int(i % 29) - 14);
            const Vec3 v = { e * (1.0f + float(i % 64) / 64.0f), e * (1.0f + float((i / 7) % 64) / 64.0f),
                e * (1.0f + float((i / 13) % 32) / 32.0f) };
            const auto back = unpackR11G11B10(packR11G11B10(v));
            exact &= back == v;
            const float w = 0.0007f * float(i + 1) * 1.37f;
            const auto approx = unpackR11G11B10(packR11G11B10({ w, w, w }));
            boundedR &= approx[0] <= w * 1.001f && approx[0] >= w * (1.0f - 1.0f / 32.0f) && approx[2] <= w * 1.001f &&
                approx[2] >= w * (1.0f - 1.0f / 16.0f);
            order &= approx[0] >= approx[2] && approx[0] == approx[1];
            monotonicR &= approx[0] >= lastR;
            lastR = approx[0];
        }
        ctx.check(exact, "R11G11B10 round-trips values with 6/5 mantissa bits exactly over 29 exponents");
        ctx.check(boundedR && order && monotonicR, "R11G11B10 error below 1/32 (r, g) and 1/16 (b), monotonic");
        const auto high = unpackR11G11B10(packR11G11B10({ 1e9f, 65000.0f, 70000.0f }));
        const auto low = unpackR11G11B10(packR11G11B10({ -3.0f, -0.0f, std::numeric_limits<float>::quiet_NaN() }));
        ctx.check(high[0] == high[1] && high[1] == high[2] && high[0] > 60000.0f && high[0] <= 65504.0f &&
                low[0] == 0.0f && low[1] == 0.0f && low[2] == 0.0f,
            "R11G11B10 clamps to 65000 above and to 0 for negative and NaN input");
    }

    // Cell parents: >> 1 is floor division by 2, including negative coordinates.
    {
        uint32_t bad = 0, count = 0;
        auto test = [&](int32_t c) {
            ++count;
            bad += parentCoord(c) != floorDiv2(c) || parentCoord(c) != int32_t(std::floor(double(c) / 2.0));
        };
        for (int32_t c = -4096; c <= 4096; ++c)
            test(c);
        for (int32_t c : { INT32_MIN, INT32_MIN + 1, -(1 << 17), (1 << 17) - 1, INT32_MAX - 1, INT32_MAX })
            test(c);
        ctx.checkMany(count, bad, "cell parent c >> 1 equals floor(c / 2) for negative and positive coordinates");
    }

    // PTDE layout reference values (sanity of the ported constants).
    ctx.check(ptde::dataBase(1) == 49152 && ptde::dataBase(4) == 72192 && ptde::binBase(1) == 49152u * 32,
        "PTDE reference layout offsets (capacities 49152/16384/5120/1536)");
}

Register reg({ "mirror", "CPU mirror self-consistency (port of PTDE rcMirrorTests)", true, false, runMirror });

} // namespace
} // namespace rch
