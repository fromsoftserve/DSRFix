// Suites "fixture-d24" and "fixture-d32": the probe passes of shaders/rc/rc_probes.hlsl (CSLifetime, CSArgs,
// CSClearFreed, CSSeed, CSResolve, CSFill) run in the contract's frame order (docs/rc-contract.md §12) over the
// analytic plane+box scene, compared with a CPU mirror of the record cells (port of PTDE's rcGpuTests fixture).
// d24 binds depth as the contract says (R24_UNORM_X8); d32 as D32_FLOAT / R32_FLOAT.
#include "probe_rig.h"
#include "rc_contract.h"
#include "rc_mirror.h"
#include "scene.h"

#include <iostream>
#include <map>
#include <set>
#include <sstream>

namespace rch {
namespace {

using namespace contract;
using namespace rig;


std::string keyText(const Key& k)
{
    std::ostringstream s;
    s << "(" << k[0] << ", " << k[1] << ", " << k[2] << ", L" << k[3] - 1 << ")";
    return s.str();
}

// Per-frame structural checks shared by all frames: counters vs data, parents, reachability, args.
void checkStructure(Context& ctx, const Readback& rb, const Live& live, const std::string& tag, uint32_t expectLife)
{
    bool countsMatch = true, activeMatch = true, clean = true;
    for (uint32_t n = 0; n < 4; ++n) {
        countsMatch &= int32_t(live.count[n]) == rb.live(n);
        activeMatch &= rb.counters[n] == rb.live(n);
        clean &= rb.counters[4 + n] == 0 && rb.counters[8 + n] == 0;
    }
    ctx.check(live.unique, tag + ": live probe keys are unique within each cascade");
    ctx.check(countsMatch, tag + ": live counters (high - free top) equal the keys present in RcProbes");
    ctx.check(activeMatch, tag + ": active-list lengths equal the live counts");
    ctx.check(clean, tag + ": no allocation failures or full table chains");

    bool parents = true, sizes = true;
    std::string firstParent;
    for (uint32_t n = 1; n < 4; ++n) {
        std::set<Key> expected;
        for (const auto& k : live.cells[n - 1])
            expected.insert({ k[0] >> 1, k[1] >> 1, k[2] >> 1, k[3] });
        if (live.cells[n] != expected && parents) {
            parents = false;
            firstParent = "cascade " + std::to_string(n) + ": " + std::to_string(live.cells[n].size()) + " keys, " +
                std::to_string(expected.size()) + " expected parents";
        }
        sizes &= live.count[n] <= live.count[n - 1];
    }
    ctx.check(parents, tag + ": cascade n keys are exactly the (c >> 1, same level) parents of cascade n-1" +
            (firstParent.empty() ? "" : " [" + firstParent + "]"));
    ctx.check(sizes, tag + ": coarser cascades never hold more probes than finer ones");

    // Every live probe is reachable through the table under its own index, in its own cascade's slot range;
    // every published slot points at a live probe with that check word.
    uint32_t reachBad = 0, total = 0, lifeBad = 0;
    for (uint32_t i = 0; i < TotalCapacity; ++i) {
        const Key k = rb.key(i);
        if (k[3] == 0)
            continue;
        ++total;
        reachBad += cpuFind(rb, k, cascadeOf(i)) != i;
        if (expectLife)
            lifeBad += rb.life(i) != expectLife;
    }
    ctx.checkMany(total, reachBad, tag + ": every live probe is found by rcFind (CPU mirror over the table) at its index");
    if (expectLife)
        ctx.checkMany(total, lifeBad, tag + ": every live probe (all cascades) holds lifetime " + std::to_string(expectLife));
    uint32_t slotBad = 0, published = 0;
    for (uint32_t n = 0; n < 4; ++n) {
        for (uint32_t s = tableBase(n); s < tableBase(n) + tableSlots(n); ++s) {
            const uint32_t check = rb.table[2 * s], pub = rb.table[2 * s + 1];
            if (!check)
                continue;
            ++published;
            if (pub == 0 || pub == NoProbe || pub - 1 < dataBase(n) || pub - 1 >= dataBase(n + 1)) {
                ++slotBad;
                continue;
            }
            const Key k = rb.key(pub - 1);
            slotBad += k[3] == 0 || contract::key(k[0], k[1], k[2], k[3] - 1, n)[1] != check;
        }
    }
    ctx.checkMany(published, slotBad, tag + ": every claimed table slot publishes a live index of its cascade with a matching check word");

    // CSArgs (contract §6), last run after fill 3.
    bool argsOk = true;
    uint32_t freed = 0;
    for (uint32_t n = 0; n < 4; ++n)
        freed += uint32_t(std::max(rb.counters[14 + n], 0));
    // Entry 0 (contract §6): (min(Σ freed, 32768), max(ceil(Σ freed / 32768), 1), 1).
    argsOk &= rb.args[0] == std::array<uint32_t, 3>{ std::min(freed, 32768u), std::max((freed + 32767u) / 32768u, 1u), 1 };
    for (uint32_t n = 1; n < 4; ++n) {
        const uint32_t a = std::min(uint32_t(std::max(rb.counters[n - 1], 0)), capacity(n - 1));
        argsOk &= rb.args[n] == std::array<uint32_t, 3>{ (a + 63) / 64, 1, 1 };
    }
    for (uint32_t n = 0; n < 4; ++n) {
        const uint32_t a = std::min(uint32_t(std::max(rb.counters[n], 0)), capacity(n));
        argsOk &= rb.args[4 + n] == std::array<uint32_t, 3>{ a, 1, 1 } &&
            rb.args[8 + n] == std::array<uint32_t, 3>{ (a + 63) / 64, 1, 1 };
    }
    for (uint32_t e = 12; e < 16; ++e)
        argsOk &= rb.args[e] == std::array<uint32_t, 3>{ 0, 1, 1 };
    if (!argsOk) {
        std::ostringstream s;
        s << "args";
        for (const auto& a : rb.args)
            s << " (" << a[0] << "," << a[1] << "," << a[2] << ")";
        s << " | counters";
        for (int i = 0; i < 18; ++i)
            s << " " << rb.counters[i];
        ctx.note(s.str());
    }
    ctx.check(argsOk, tag + ": CSArgs entries match the counters (contract §6 table)");
}

void runProbes(Context& ctx, bool d24)
{
    if (!rcFileExists(ctx.options, "rc_probes.hlsl") || !rcFileExists(ctx.options, "rc_frame.hlsl") ||
        !rcFileExists(ctx.options, "rc_table.hlsl")) {
        ctx.skip("shaders/rc/rc_probes.hlsl / rc_frame.hlsl / rc_table.hlsl not found (probe-core not landed)");
        return;
    }
    Rig rig(ctx, d24);
    if (!rig.init())
        return;
    const auto& mirror = rig.mirror();
    const uint32_t rx = rig.recordsX();

    // Expected c0 sets: required (unambiguous records) and allowed (any candidate).
    auto expected = [&](bool includeCharacters, std::set<Key>& required, std::set<Key>& allowed) {
        uint32_t valid = 0, ambiguous = 0;
        for (const auto& r : mirror) {
            if (!r.valid || (r.character && !includeCharacters))
                continue;
            ++valid;
            ambiguous += r.ambiguous;
            for (int s = 0; s < 2; ++s) {
                allowed.insert(r.candidates[s].begin(), r.candidates[s].end());
                if (!r.ambiguous)
                    required.insert(*r.candidates[s].begin());
            }
        }
        return std::array<uint32_t, 2>{ valid, ambiguous };
    };
    std::set<Key> required, allowed;
    const auto [valid, ambiguous] = expected(true, required, allowed);
    ctx.check(valid > mirror.size() / 2 && ambiguous * 50 < valid,
        "fixture mirror: " + std::to_string(valid) + " valid records, " + std::to_string(ambiguous) +
            " near a cell / LOD boundary (< 2%), " + std::to_string(required.size()) + " required c0 cells");

    auto c0Matches = [&](const Live& live, const std::set<Key>& req, const std::set<Key>& allow, const std::string& tag) {
        uint32_t missing = 0, extra = 0;
        std::string first;
        for (const auto& k : req)
            if (!live.cells[0].count(k) && !missing++)
                first = "missing " + keyText(k);
        for (const auto& k : live.cells[0])
            if (!allow.count(k) && !extra++ && first.empty())
                first = "unexpected " + keyText(k);
        ctx.check(missing == 0 && extra == 0,
            tag + ": c0 keys equal the CPU-mirrored record cells (" + std::to_string(live.cells[0].size()) + " probes, " +
                std::to_string(missing) + " missing, " + std::to_string(extra) + " unexpected)" +
                (first.empty() ? "" : " [first " + first + "]"));
    };
    auto recordsMatch = [&](const Readback& rb, bool includeCharacters, const std::string& tag) {
        uint32_t bad = 0, skipped = 0, count = 0, emptyBad = 0;
        std::string first;
        for (size_t q = 0; q < mirror.size(); ++q) {
            const auto& r = mirror[q];
            const bool seeded = r.valid && (includeCharacters || !r.character);
            for (int s = 0; s < 2; ++s) {
                const uint32_t index = rb.records[2 * q + s];
                if (!seeded) {
                    emptyBad += index != NoProbe;
                    continue;
                }
                ++count;
                if (index == NoProbe || index == Pending) {
                    ++skipped;
                    continue;
                }
                const bool ok = index < capacity(0) && r.candidates[s].count(rb.key(index));
                if (!ok && !bad++)
                    first = "record (" + std::to_string(q % rx) + ", " + std::to_string(q / rx) + ") slot " +
                        std::to_string(s) + " -> " + keyText(rb.key(index));
            }
        }
        ctx.checkMany(count, bad + skipped,
            tag + ": every seeded record's lower/upper RcRecordProbes index holds its expected cell (pending races resolved)",
            first);
        ctx.check(emptyBad == 0, tag + ": records without probes (sky / masked) store RcNoProbe");
    };

    // a. First frame: everything seeds.
    const auto f1 = rig.frame(1, false, 0, true);
    const auto live1 = analyze(f1);
    ctx.note("frame 1: seeded " + std::to_string(f1.counters[12]) + ", pending " + std::to_string(f1.counters[13]) +
        ", live " + std::to_string(f1.live(0)) + " / " + std::to_string(f1.live(1)) + " / " + std::to_string(f1.live(2)) +
        " / " + std::to_string(f1.live(3)));
    ctx.check(f1.counters[12] == int32_t(valid), "frame 1: seeded counter equals the valid records");
    c0Matches(live1, required, allowed, "frame 1");
    checkStructure(ctx, f1, live1, "frame 1", LifetimeFrames);
    recordsMatch(f1, true, "frame 1");
    ctx.check(f1.live(3) > 0 && f1.live(0) > f1.live(3), "frame 1: all four cascades hold probes");

    // b. Same input: nothing new is allocated, same probe set and indices.
    rig.fillAccum(AccumPattern); // CSClearFreed must zero only freed probes' bins from here on
    const auto f2 = rig.frame(2, false, 0, false);
    const auto live2 = analyze(f2);
    bool stable = f2.counters[13] == 0;
    for (uint32_t n = 0; n < 4; ++n)
        stable &= f2.live(n) == f1.live(n) && f2.counters[32 + n] == f1.counters[32 + n] &&
            f2.counters[36 + n] == f1.counters[36 + n] && f2.counters[14 + n] == 0;
    ctx.check(stable, "frame 2 (same input): no allocation, no frees, no pending, high-water marks unchanged");
    ctx.check(live2.cells == live1.cells && live2.indexOf0 == live1.indexOf0, "frame 2: same probes under the same indices");
    checkStructure(ctx, f2, live2, "frame 2", LifetimeFrames);
    recordsMatch(f2, true, "frame 2");
    {
        bool same = true;
        for (size_t i = 0; i < f1.records.size(); ++i)
            same &= f1.records[i] == f2.records[i];
        ctx.check(same, "frame 2: every record maps to the same probe indices as frame 1");
    }

    // c. Object-motion flag: the character band gets no probes; with the seed-characters flag it does.
    const auto f3 = rig.frame(3, false, 4u, false);
    {
        std::set<Key> req, allow;
        const auto [v3, a3] = expected(false, req, allow);
        (void)a3;
        ctx.check(f3.counters[12] == int32_t(v3), "frame 3 (object motion): seeded counter excludes the character band");
        recordsMatch(f3, false, "frame 3");
        checkStructure(ctx, f3, analyze(f3), "frame 3", 0);
    }
    const auto f4 = rig.frame(4, false, 4u | 1u, false);
    ctx.check(f4.counters[12] == int32_t(valid), "frame 4 (seed characters): every valid record seeds again");
    recordsMatch(f4, true, "frame 4");
    const auto live4 = analyze(f4);
    checkStructure(ctx, f4, live4, "frame 4", LifetimeFrames);
    ctx.check(live4.cells == live1.cells, "frame 4: probe set back to the frame-1 set");

    // d. Stop seeding (sky): every cascade expires together exactly lifetime + 1 frames after the last seed.
    const uint32_t lastSeed = 4;
    std::array<uint32_t, 4> zeroFrame{};
    Readback last, expiry;
    bool noSeeds = true;
    for (uint32_t frame = lastSeed + 1; frame <= lastSeed + LifetimeFrames + 3; ++frame) {
        last = rig.frame(frame, true, 0, false);
        for (uint32_t n = 0; n < 4; ++n)
            if (!zeroFrame[n] && last.live(n) == 0)
                zeroFrame[n] = frame;
        if (frame == lastSeed + LifetimeFrames + 1)
            expiry = last;
        noSeeds &= last.counters[12] == 0;
        if (frame == lastSeed + LifetimeFrames) {
            bool alive = true;
            for (uint32_t n = 0; n < 4; ++n)
                alive &= last.live(n) == f1.live(n);
            ctx.check(alive, "frame " + std::to_string(frame) + " (lifetime frames after the last seed): nothing freed yet");
        }
    }
    ctx.check(noSeeds, "all-sky frames seed nothing");
    bool together = true;
    for (uint32_t n = 0; n < 4; ++n)
        together &= zeroFrame[n] == lastSeed + LifetimeFrames + 1;
    ctx.check(together, "probes of all cascades expire together exactly lifetime + 1 frames after the last seed (frames " +
            std::to_string(zeroFrame[0]) + " " + std::to_string(zeroFrame[1]) + " " + std::to_string(zeroFrame[2]) +
            " " + std::to_string(zeroFrame[3]) + ")");
    bool freedOk = true;
    for (uint32_t n = 0; n < 4; ++n)
        freedOk &= expiry.counters[14 + n] == f1.live(n) && last.live(n) == 0 &&
            last.counters[36 + n] == last.counters[32 + n] && last.counters[32 + n] == f1.counters[32 + n];
    ctx.check(freedOk, "expiry frame frees every probe once (freed counters = live counts); free stacks refill to the high-water mark");
    const auto liveEnd = analyze(last);
    ctx.check(liveEnd.count == std::array<uint32_t, 4>{}, "RcProbes holds no live key after expiry");

    // CSClearFreed: bins of every freed probe are zero, bins of never-allocated indices keep the pattern.
    {
        uint32_t zeroBad = 0, keptBad = 0, zeroCount = 0, keptCount = 0;
        for (uint32_t n = 0; n < 4; ++n) {
            const auto acc = rig.accum(n);
            const uint32_t used = uint32_t(f1.counters[32 + n]), bins = mirror::binCount(n);
            for (uint32_t local = 0; local < capacity(n); ++local) {
                const bool wasUsed = local < used;
                for (uint32_t b = 0; b < bins; b += 7) { // sampled: every 7th bin
                    const size_t w = size_t(binSlot(n, dataBase(n) + local, b)) * 4;
                    for (uint32_t k = 0; k < 4; ++k) {
                        if (wasUsed) {
                            ++zeroCount;
                            zeroBad += acc[w + k] != 0;
                        } else if (local < used + 64) {
                            ++keptCount;
                            keptBad += acc[w + k] != AccumPattern;
                        }
                    }
                }
            }
        }
        ctx.checkMany(zeroCount, zeroBad, "CSClearFreed zeroed every bin word of every freed probe (all cascades)");
        ctx.checkMany(keptCount, keptBad, "CSClearFreed leaves bins of never-allocated indices untouched");
    }

    // e. Reseed: indices are reused (high-water marks do not grow), same cells.
    const auto f9 = rig.frame(lastSeed + LifetimeFrames + 4, false, 0, false);
    bool reused = true;
    for (uint32_t n = 0; n < 4; ++n)
        reused &= f9.live(n) == f1.live(n) && f9.counters[32 + n] == f1.counters[32 + n];
    ctx.check(reused, "reseed reuses freed indices: live counts return, high-water marks unchanged");
    const auto live9 = analyze(f9);
    ctx.check(live9.cells == live1.cells, "reseeded probes match the original cell sets");
    checkStructure(ctx, f9, live9, "reseed", LifetimeFrames);
    recordsMatch(f9, true, "reseed");
}

Register d24({ "fixture-d24", "rc_probes.hlsl seed/fill/lifetime/clear-freed vs CPU mirror, D24 depth (contract t0)",
    true, true, [](Context& ctx) { runProbes(ctx, true); } });
Register d32({ "fixture-d32", "same fixture with D32_FLOAT depth", true, true,
    [](Context& ctx) { runProbes(ctx, false); } });

} // namespace
} // namespace rch
