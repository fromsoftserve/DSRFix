// Probe-core lifetime suites (contract v3, probe-core 3b0e8d1 "CSLifetime decide-then-act").
//
// "lifetime": white-box CSLifetime (rc_probes.hlsl) over a prepared table / probe / counter state, one dispatch,
//   every side effect checked: expiry (life 0), re-insert (life - 1, published, active list), pressure eviction and
//   its boundary, chain full (32 foreign slots: table-full[n] + 1, freed with life 0), long chains (counter 48 at
//   >= RcLongChain probe steps, 7-step control), and a duplicate key under two indices (exactly one freed, the
//   published one kept).
//
// "churn": 3000+ whole frames (probe_rig.h, contract §12 order) with a moving camera: walk, stand, sprint, turn and
//   walk + turn phases, and two empty-to-full steps (sky-only frames, then the scene). Every 25 frames (and on each
//   frame right after an empty-to-full step) the state is read back twice:
//   after CSLifetime (table rebuilt from the surviving probes):
//     occupied table slots per cascade == live; every occupied slot published (no pending 0 / failed RcNoProbe);
//     each published index keyed in that cascade with the slot's check word; no duplicate keys;
//   after the whole frame and after CSLifetime:
//     keyed rows == live = high-water - free top; high-water <= capacity; free-stack entries unique, below the
//     high-water mark and disjoint from the keyed rows; every keyed probe found by a CPU rcFind.
#include "probe_rig.h"

#include <iostream>
#include <set>
#include <sstream>

namespace rch {
namespace {

using namespace contract;

// ---------------------------------------------------------------------------------------------------------------
// White-box CSLifetime
// ---------------------------------------------------------------------------------------------------------------
struct State {
    std::vector<uint32_t> table = std::vector<uint32_t>(size_t(2) * TotalCapacity * 2, 0u); // 2 words per slot
    std::vector<uint32_t> probes = std::vector<uint32_t>(size_t(TotalCapacity) * 8, 0u);
    std::vector<uint32_t> counters = std::vector<uint32_t>(64, 0u);
    void setKey(uint32_t index, int32_t x, int32_t y, int32_t z, int32_t level, uint32_t life)
    {
        uint32_t* r = &probes[size_t(index) * 8];
        r[0] = uint32_t(x), r[1] = uint32_t(y), r[2] = uint32_t(z), r[3] = uint32_t(level + 1), r[4] = life;
    }
    uint32_t life(uint32_t index) const { return probes[size_t(index) * 8 + 4]; }
    bool keyed(uint32_t index) const { return probes[size_t(index) * 8 + 3] != 0; }
    uint32_t row(uint32_t index, uint32_t word) const { return probes[size_t(index) * 8 + word]; }
};

class LifetimeRig {
public:
    explicit LifetimeRig(Context& ctx) : m_ctx(ctx), m_gpu(*ctx.gpu) {}
    bool init()
    {
        std::string error;
        m_shader = m_gpu.compileCs("rc_probes.hlsl", "CSLifetime", {}, { m_ctx.options.rcShaderDir }, error);
        if (!m_ctx.check(m_shader != nullptr, "rc_probes.hlsl CSLifetime compiles (cs_5_0, O3, WX)")) {
            std::cout << error << "\n";
            return false;
        }
        return true;
    }
    State run(const State& s, uint32_t frame, uint32_t lifetime)
    {
        auto table = m_gpu.rawBuffer(uint32_t(s.table.size() * 4), s.table.data());
        auto probes = m_gpu.rawBuffer(uint32_t(s.probes.size() * 4), s.probes.data());
        auto counters = m_gpu.rawBuffer(uint32_t(s.counters.size() * 4), s.counters.data());
        uint32_t frameCb[64] = {};
        frameCb[48] = frame;    // RcFrameInfo.x
        frameCb[49] = lifetime; // RcFrameInfo.y
        const uint32_t passCb[4] = {};
        auto cb0 = m_gpu.constantBuffer(256, frameCb);
        auto cb1 = m_gpu.constantBuffer(16, passCb);
        auto u0 = m_gpu.rawUav(table.Get()), u1 = m_gpu.rawUav(probes.Get()), u2 = m_gpu.rawUav(counters.Get());
        m_gpu.dispatch(m_shader.Get(), { cb0.Get(), cb1.Get() }, {}, { u0.Get(), u1.Get(), u2.Get() },
            (TotalCapacity + 63) / 64);
        auto words = [&](ID3D11Buffer* b) {
            const auto bytes = m_gpu.readBuffer(b);
            std::vector<uint32_t> w(bytes.size() / 4);
            std::memcpy(w.data(), bytes.data(), w.size() * 4);
            return w;
        };
        State r;
        r.table = words(table.Get());
        r.probes = words(probes.Get());
        r.counters = words(counters.Get());
        return r;
    }

private:
    Context& m_ctx;
    Gpu& m_gpu;
    ComPtr<ID3D11ComputeShader> m_shader;
};

uint32_t homeSlot(int32_t x, int32_t y, int32_t z, int32_t level, uint32_t n, uint32_t i = 0)
{
    return tableBase(n) + (key(x, y, z, level, n)[0] + i) % tableSlots(n);
}

bool countersOnly(const State& before, const State& after, std::initializer_list<std::pair<uint32_t, int32_t>> deltas,
    std::string* diff = nullptr)
{
    bool ok = true;
    for (uint32_t i = 0; i < 64; ++i) {
        int32_t want = int32_t(before.counters[i]);
        for (const auto& d : deltas)
            if (d.first == i)
                want += d.second;
        if (int32_t(after.counters[i]) != want) {
            ok = false;
            if (diff)
                *diff += " [" + std::to_string(i) + "] " + std::to_string(int32_t(after.counters[i])) + " want " +
                    std::to_string(want);
        }
    }
    return ok;
}

// Table entries other than `except` unchanged.
bool tableOnly(const State& before, const State& after, std::initializer_list<uint32_t> exceptSlots)
{
    for (size_t s = 0; s < before.table.size() / 2; ++s) {
        bool skip = false;
        for (uint32_t e : exceptSlots)
            skip |= e == s;
        if (!skip && (before.table[2 * s] != after.table[2 * s] || before.table[2 * s + 1] != after.table[2 * s + 1]))
            return false;
    }
    return true;
}

// Expect `index` (cascade n) freed by this run: key zero, life 0, on the freed list at row `freedRow` and on the
// free stack at row `freeRow`.
bool freedAs(const State& after, uint32_t n, uint32_t index, uint32_t freedPos, uint32_t freePos)
{
    return !after.keyed(index) && after.row(index, 0) == 0 && after.row(index, 1) == 0 && after.row(index, 2) == 0 &&
        after.life(index) == 0 && after.row(dataBase(n) + freedPos, 7) == index &&
        after.row(dataBase(n) + freePos, 5) == index;
}

void runLifetime(Context& ctx)
{
    if (!rcFileExists(ctx.options, "rc_probes.hlsl")) {
        ctx.skip("shaders/rc/rc_probes.hlsl not found");
        return;
    }
    LifetimeRig rig(ctx);
    if (!rig.init())
        return;
    const int32_t X = -4321, Y = 17, Z = 98765, L = 4;
    const uint32_t Frame = 10, LifeFrames = 10;
    std::string diff;

    // 1. Expiry: life 0 -> freed, nothing inserted. Re-insert: life 2 -> published at home, life 1, active list.
    for (uint32_t n = 0; n < 4; ++n) {
        const std::string tag = "c" + std::to_string(n) + " ";
        {
            State s;
            const uint32_t idx = dataBase(n) + 5;
            s.setKey(idx, X, Y, Z, L, 0);
            s.counters[32 + n] = 6;
            const State a = rig.run(s, Frame, LifeFrames);
            diff.clear();
            ctx.check(freedAs(a, n, idx, 0, 0), tag + "expiry (life 0): key cleared, life 0, freed list[0] and free stack[0] = index");
            ctx.check(countersOnly(s, a, { { 14 + n, 1 }, { 36 + n, 1 } }, &diff) && tableOnly(s, a, {}),
                tag + "expiry: freed[n] + 1, free top[n] + 1, table untouched; nothing else" + diff);
        }
        {
            State s;
            const uint32_t idx = dataBase(n) + 5;
            s.setKey(idx, X, Y, Z, L, 2);
            s.counters[32 + n] = 6;
            const State a = rig.run(s, Frame, LifeFrames);
            const uint32_t slot = homeSlot(X, Y, Z, L, n);
            diff.clear();
            ctx.check(a.table[2 * slot] == key(X, Y, Z, L, n)[1] && a.table[2 * slot + 1] == idx + 1 && a.life(idx) == 1 &&
                    a.keyed(idx) && a.row(dataBase(n), 6) == idx,
                tag + "re-insert (life 2): home slot check word, published index + 1, life 1, active list[0] = index");
            ctx.check(countersOnly(s, a, { { 0 + n, 1 } }, &diff) && tableOnly(s, a, { slot }),
                tag + "re-insert: active[n] + 1; nothing else" + diff);
        }
    }

    // 2. Pressure eviction (last frame's pressure slot > 0): life + RcPressureFrames < RcFrameInfo.y frees.
    for (const bool pressure : { true, false })
        for (const uint32_t life : { 5u, 6u }) {
            State s;
            const uint32_t n = 2, idx = dataBase(n) + 3;
            s.setKey(idx, X, Y, Z, L, life);
            s.counters[32 + n] = 4;
            if (pressure)
                s.counters[40 + 4 * ((Frame + 1) & 1) + n] = 3; // pressureSlot(n, frame + 1)
            const State a = rig.run(s, Frame, LifeFrames);
            const bool evict = pressure && life + PressureFrames < LifeFrames;
            const std::string tag = std::string("pressure ") + (pressure ? "on" : "off") + ", life " + std::to_string(life) +
                " (lifetime " + std::to_string(LifeFrames) + "): ";
            if (evict)
                ctx.check(freedAs(a, n, idx, 0, 0) && countersOnly(s, a, { { 14 + n, 1 }, { 36 + n, 1 } }),
                    tag + "evicted (freed, life 0), only freed / free top count");
            else
                ctx.check(a.keyed(idx) && a.life(idx) == life - 1 && countersOnly(s, a, { { 0 + n, 1 } }),
                    tag + "kept (life - 1, re-inserted), only active counts");
        }

    // 2b. Early eviction (CSSeed, RcFlagEarlyEvict = 16, review fix B): at seed time a cascade above 80 % of its
    // capacity sets this frame's pressure slot (read by the next lifetime pass); last frame's slot is cleared as before.
    // No records (RcScreen = 0): only thread 0's counter work runs.
    {
        std::string error;
        auto seed = ctx.gpu->compileCs("rc_probes.hlsl", "CSSeed", {}, { ctx.options.rcShaderDir }, error);
        if (ctx.check(seed != nullptr, "rc_probes.hlsl CSSeed compiles (cs_5_0, O3, WX)")) {
            const uint32_t cap0 = 49152u; // RcCapacities[0]
            for (const bool flag : { true, false })
                for (const uint32_t live : { cap0 * 9 / 10, cap0 * 4 / 5, cap0 / 2 }) {
                    State st;
                    st.counters[32 + 0] = live + 100; // high-water
                    st.counters[36 + 0] = 100;        // free top: live = high - free top
                    st.counters[32 + 1] = 10;
                    st.counters[40 + 4 * ((Frame + 1) & 1) + 0] = 7; // last frame's slot: must be cleared
                    auto table = ctx.gpu->rawBuffer(uint32_t(st.table.size() * 4), st.table.data());
                    auto probes = ctx.gpu->rawBuffer(uint32_t(st.probes.size() * 4), st.probes.data());
                    auto counters = ctx.gpu->rawBuffer(uint32_t(st.counters.size() * 4), st.counters.data());
                    auto records = ctx.gpu->rawBuffer(64);
                    uint32_t frameCb[64] = {};
                    frameCb[48] = Frame;
                    frameCb[49] = LifeFrames;
                    frameCb[50] = flag ? 16u : 0u; // RcFrameInfo.z
                    const uint32_t passCb[4] = {};
                    auto cb0 = ctx.gpu->constantBuffer(256, frameCb);
                    auto cb1 = ctx.gpu->constantBuffer(16, passCb);
                    auto u0 = ctx.gpu->rawUav(table.Get()), u1 = ctx.gpu->rawUav(probes.Get()),
                         u2 = ctx.gpu->rawUav(counters.Get()), u3 = ctx.gpu->rawUav(records.Get());
                    ctx.gpu->dispatch(seed.Get(), { cb0.Get(), cb1.Get() }, {}, { u0.Get(), u1.Get(), u2.Get(), u3.Get() }, 1);
                    const auto bytes = ctx.gpu->readBuffer(counters.Get());
                    std::vector<uint32_t> c(bytes.size() / 4);
                    std::memcpy(c.data(), bytes.data(), c.size() * 4);
                    const bool want = flag && live * 5 > cap0 * 4;
                    const uint32_t cur = c[40 + 4 * (Frame & 1) + 0], prev = c[40 + 4 * ((Frame + 1) & 1) + 0];
                    ctx.check(cur == (want ? 1u : 0u) && prev == 0 && c[40 + 4 * (Frame & 1) + 1] == 0,
                        std::string("early evict ") + (flag ? "on" : "off") + ", c0 live " + std::to_string(live) + "/" +
                            std::to_string(cap0) + ": this frame's pressure " + std::to_string(cur) + " (want " +
                            (want ? "1" : "0") + "), last frame's cleared (" + std::to_string(prev) + "), c1 untouched");
                }
        } else
            std::cout << error << '\n';
    }

    // 3. Chain full: 32 occupied foreign slots on the probe's chain -> table-full[n] + 1, freed with life 0.
    {
        State s;
        const uint32_t n = 1, idx = dataBase(n) + 9;
        std::vector<uint32_t> slots;
        for (uint32_t i = 0; i < TableProbes; ++i) {
            const uint32_t slot = homeSlot(X, Y, Z, L, n, i);
            s.table[2 * slot] = 0x51510000u + i;
            s.table[2 * slot + 1] = dataBase(n) + 500 + i + 1; // unkeyed indices: never run, never match
        }
        s.setKey(idx, X, Y, Z, L, 7);
        s.counters[32 + n] = 10;
        const State a = rig.run(s, Frame, LifeFrames);
        diff.clear();
        ctx.check(freedAs(a, n, idx, 0, 0), "chain full: probe freed (key cleared, life 0, freed / free lists)");
        ctx.check(countersOnly(s, a, { { 8 + n, 1 }, { 14 + n, 1 }, { 36 + n, 1 } }, &diff) && tableOnly(s, a, {}),
            "chain full: table-full[n] + 1 exactly once, freed + 1, free top + 1, table unchanged" + diff);
    }

    // 4. Long chain (counter 48): `skip` foreign slots then an empty one; 48 counts iff the insert step >= 8.
    for (const uint32_t skip : { 7u, 8u, 31u }) {
        State s;
        const uint32_t n = 0, idx = dataBase(n) + 2;
        for (uint32_t i = 0; i < skip; ++i) {
            const uint32_t slot = homeSlot(X, Y, Z, L, n, i);
            s.table[2 * slot] = 0x62620000u + i;
            s.table[2 * slot + 1] = dataBase(n) + 900 + i + 1;
        }
        s.setKey(idx, X, Y, Z, L, 4);
        s.counters[32 + n] = 3;
        const State a = rig.run(s, Frame, LifeFrames);
        const uint32_t at = homeSlot(X, Y, Z, L, n, skip);
        const std::string tag = "long chain (" + std::to_string(skip) + " steps): ";
        diff.clear();
        ctx.check(a.table[2 * at] == key(X, Y, Z, L, n)[1] && a.table[2 * at + 1] == idx + 1 && a.life(idx) == 3,
            tag + "re-inserted at probe step " + std::to_string(skip));
        if (skip >= 8)
            ctx.check(countersOnly(s, a, { { 0, 1 }, { 48, 1 } }, &diff), tag + "counter 48 + 1, active + 1, nothing else" + diff);
        else
            ctx.check(countersOnly(s, a, { { 0, 1 } }, &diff), tag + "below RcLongChain: counter 48 unchanged" + diff);
    }

    // 5. Duplicate key under two indices (an earlier race). A in thread group 0, B 600 groups later: the published
    //    one is kept, the other freed with life 0 (exactly one). Same-group pairs are reported (both may race to the
    //    CAS before either publishes).
    for (const bool sameGroup : { false, true }) {
        const uint32_t n = 0, pairs = 16;
        State s;
        std::vector<std::pair<uint32_t, uint32_t>> ab;
        for (uint32_t p = 0; p < pairs; ++p) {
            const uint32_t a = dataBase(n) + p * 64 + 1, b = sameGroup ? a + 1 : dataBase(n) + 38400 + p * 64;
            s.setKey(a, X + int32_t(p) * 7, Y, Z, L, 5);
            s.setKey(b, X + int32_t(p) * 7, Y, Z, L, 5);
            ab.push_back({ a, b });
        }
        s.counters[32 + n] = 38400 + pairs * 64 + 1;
        const State r = rig.run(s, Frame, LifeFrames);
        uint32_t exactlyOne = 0, publishedKept = 0, aKept = 0, bothKept = 0;
        for (uint32_t p = 0; p < pairs; ++p) {
            const auto [a, b] = ab[p];
            const bool ka = r.keyed(a), kb = r.keyed(b);
            bothKept += ka && kb;
            if (ka == kb)
                continue;
            ++exactlyOne;
            aKept += ka;
            const uint32_t kept = ka ? a : b, gone = ka ? b : a;
            // The kept index is the one the key's chain publishes; the freed one has life 0 and no table entry.
            bool published = false, goneInTable = false;
            for (uint32_t i = 0; i < TableProbes; ++i) {
                const uint32_t slot = homeSlot(X + int32_t(p) * 7, Y, Z, L, n, i);
                published |= r.table[2 * slot + 1] == kept + 1;
                goneInTable |= r.table[2 * slot + 1] == gone + 1;
            }
            publishedKept += published && !goneInTable && r.life(gone) == 0 && r.life(kept) == 4;
        }
        const std::string tag = sameGroup ? "duplicate key, same thread group: " : "duplicate key, groups 600 apart: ";
        std::ostringstream note;
        note << tag << exactlyOne << "/" << pairs << " pairs resolved to one probe (" << aKept << " kept the lower index), "
             << bothKept << " kept both";
        ctx.note(note.str());
        // Always: no pair loses both probes, a resolved pair keeps the published index, counters agree.
        ctx.checkMany(pairs, pairs - exactlyOne - bothKept, tag + "never frees both indices of a duplicate pair");
        ctx.checkMany(exactlyOne, exactlyOne - publishedKept,
            tag + "a resolved pair keeps the published index (life - 1); the other is freed with life 0, unpublished");
        ctx.check(int32_t(r.counters[14]) == int32_t(exactlyOne) && int32_t(r.counters[0]) == int32_t(2 * pairs - exactlyOne),
            tag + "freed[0] = resolved pairs, active[0] = surviving probes (freed " + std::to_string(r.counters[14]) +
                ", active " + std::to_string(r.counters[0]) + ")");
        // Same thread group: deterministic on NVIDIA and WARP. Across groups the outcome depends on scheduling (reported).
        if (sameGroup)
            ctx.checkMany(pairs, pairs - exactlyOne, tag + "exactly one of the two indices survives (contract: duplicate "
                "keys from an earlier race are freed by lifetime)");
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Churn
// ---------------------------------------------------------------------------------------------------------------
struct Invariants {
    uint32_t checks = 0, failures = 0;
    std::string first;
    void expect(bool ok, const std::string& what)
    {
        ++checks;
        if (!ok && ++failures == 1)
            first = what;
    }
};

void checkState(const rig::Readback& rb, bool afterLifetime, uint32_t frame, Invariants& inv, uint32_t& endPending,
    uint32_t& endFailed, uint32_t& endDuplicates)
{
    const std::string at = (afterLifetime ? "after lifetime, frame " : "end of frame ") + std::to_string(frame) + ": ";
    for (uint32_t n = 0; n < 4; ++n) {
        const std::string c = at + "c" + std::to_string(n) + " ";
        const int32_t high = rb.counters[32 + n], top = rb.counters[36 + n];
        inv.expect(high >= 0 && uint32_t(high) <= capacity(n), c + "high-water <= capacity (" + std::to_string(high) + ")");
        inv.expect(top >= 0 && top <= high, c + "0 <= free top <= high-water (" + std::to_string(top) + ")");
        const uint32_t base = dataBase(n);
        std::set<uint32_t> keyed;
        std::set<rig::Key> keys;
        uint32_t duplicates = 0, keyedAbove = 0;
        for (uint32_t i = 0; i < capacity(n); ++i) {
            const rig::Key k = rb.key(base + i);
            if (k[3] == 0)
                continue;
            keyed.insert(base + i);
            keyedAbove += int32_t(i) >= high;
            duplicates += !keys.insert(k).second;
        }
        inv.expect(int32_t(keyed.size()) == high - top, c + "keyed rows (" + std::to_string(keyed.size()) +
            ") == live = high-water - free top (" + std::to_string(high - top) + ")");
        inv.expect(keyedAbove == 0, c + "no keyed row at or above the high-water mark");
        if (afterLifetime)
            inv.expect(duplicates == 0, c + "no duplicate keys (" + std::to_string(duplicates) + ")");
        else
            endDuplicates += duplicates;
        std::set<uint32_t> free;
        bool freeOk = true;
        for (int32_t i = 0; i < top && i < int32_t(capacity(n)); ++i) {
            const uint32_t e = rb.probes[size_t(base + uint32_t(i)) * 8 + 5];
            freeOk &= e >= base && e < base + uint32_t(high) && free.insert(e).second && !keyed.count(e);
        }
        inv.expect(freeOk, c + "free-stack entries unique, below the high-water mark, disjoint from the keyed rows");
        // Table.
        uint32_t occupied = 0, pending = 0, failed = 0, bad = 0;
        std::set<uint32_t> publishedSet;
        for (uint32_t s = tableBase(n); s < tableBase(n) + tableSlots(n); ++s) {
            const uint32_t check = rb.table[2 * s], pub = rb.table[2 * s + 1];
            if (check == 0)
                continue;
            ++occupied;
            if (pub == 0) {
                ++pending;
                continue;
            }
            if (pub == NoProbe) {
                ++failed;
                continue;
            }
            const uint32_t idx = pub - 1;
            const rig::Key k = rb.key(idx);
            bool ok = keyed.count(idx) && publishedSet.insert(idx).second;
            if (ok)
                ok = key(k[0], k[1], k[2], k[3] - 1, n)[1] == check;
            bad += !ok;
        }
        inv.expect(bad == 0, c + "every published index is keyed in its cascade, once, under its check word (" +
            std::to_string(bad) + " bad)");
        if (afterLifetime) {
            inv.expect(occupied == keyed.size(), c + "occupied table slots (" + std::to_string(occupied) + ") == live (" +
                std::to_string(keyed.size()) + ")");
            inv.expect(pending == 0 && failed == 0, c + "no pending / failed slots after lifetime (" +
                std::to_string(pending) + " / " + std::to_string(failed) + ")");
        } else {
            endPending += pending;
            endFailed += failed;
        }
        uint32_t notFound = 0;
        for (uint32_t idx : keyed)
            notFound += rig::cpuFind(rb, rb.key(idx), n) != idx;
        inv.expect(notFound == 0 || (!afterLifetime && endDuplicates > 0),
            c + "every keyed probe is found by rcFind (" + std::to_string(notFound) + " not found)");
    }
}

void runChurn(Context& ctx)
{
    for (const char* f : { "rc_probes.hlsl", "rc_frame.hlsl", "rc_table.hlsl" })
        if (!rcFileExists(ctx.options, f)) {
            ctx.skip(std::string("shaders/rc/") + f + " missing");
            return;
        }
    rig::Rig rig(ctx, true);
    if (!rig.init())
        return;
    const uint32_t Frames = 3000, Every = 25, PhaseLen = 300;
    std::array<double, 3> cam = rig.camAbs();
    double yaw = 0.0;
    const scene::Vec3 target0 = rig.camera().target;
    Invariants inv;
    uint32_t endPending = 0, endFailed = 0, endDuplicates = 0, readbacks = 0;
    std::array<int32_t, 4> peak{}, emptyLive{};
    bool emptiedOk = true;
    int64_t long48 = 0, long49 = 0, tableFull = 0, allocFail = 0;
    const char* names[5] = { "walk", "stand", "sprint", "turn", "walk + turn" };
    std::array<uint32_t, 5> phaseFrames{};
    for (uint32_t f = 1; f <= Frames; ++f) {
        const bool empty = (f <= 100) || (f > 1500 && f <= 1600);
        const uint32_t phase = ((f - 1) / PhaseLen) % 5;
        phaseFrames[phase]++;
        const double speed = phase == 0 || phase == 4 ? 0.04 : (phase == 2 ? 0.15 : 0.0);
        if (phase == 3 || phase == 4)
            yaw += (phase == 3 ? 1.2 : 0.5) * 3.14159265358979 / 180.0;
        const double cy = std::cos(yaw), sy = std::sin(yaw);
        const scene::Vec3 target = { float(cy * target0[0] + sy * target0[2]), target0[1],
            float(-sy * target0[0] + cy * target0[2]) };
        cam[0] += speed * double(target[0]);
        cam[2] += speed * double(target[2]);
        cam[1] = rig.camAbs()[1] + 0.002 * std::sin(f * 0.37); // head bob: small vertical churn
        rig.setView(cam, target);
        const bool check = f % Every == 0 || (f > 100 && f <= 105) || (f > 1600 && f <= 1605);
        rig.beginFrame(f, 0, f == 1);
        if (check) {
            const auto rb = rig.read();
            checkState(rb, true, f, inv, endPending, endFailed, endDuplicates);
            ++readbacks;
        }
        rig.endFrame(empty);
        if (check || f == 100 || f == 1600) {
            const auto rb = rig.read();
            if (check)
                checkState(rb, false, f, inv, endPending, endFailed, endDuplicates);
            for (uint32_t n = 0; n < 4; ++n)
                peak[n] = std::max(peak[n], rb.live(n));
            long48 += rb.counters[48];
            long49 += rb.counters[49];
            for (uint32_t n = 0; n < 4; ++n) {
                tableFull += rb.counters[8 + n];
                allocFail += rb.counters[4 + n];
            }
            if (f == 100 || f == 1600)
                for (uint32_t n = 0; n < 4; ++n) {
                    emptyLive[n] = rb.live(n);
                    emptiedOk &= rb.live(n) == 0;
                }
            ++readbacks;
        }
    }
    ctx.checkMany(inv.checks, inv.failures, "churn: probe-core invariants over " + std::to_string(Frames) +
        " frames (" + std::to_string(readbacks) + " readbacks)", inv.first);
    ctx.check(emptiedOk, "churn: after 100 empty (sky) frames every cascade has expired to 0 live (" +
        std::to_string(emptyLive[0]) + " " + std::to_string(emptyLive[1]) + " " + std::to_string(emptyLive[2]) + " " +
        std::to_string(emptyLive[3]) + " at frame 1600)");
    ctx.check(peak[0] > 100 && peak[3] > 0, "churn: (setup) probes were live (peak c0 " + std::to_string(peak[0]) + ")");
    std::ostringstream note;
    note << "churn: peak live " << peak[0] << " / " << peak[1] << " / " << peak[2] << " / " << peak[3]
         << "; phases";
    for (int i = 0; i < 5; ++i)
        note << " " << names[i] << " " << phaseFrames[i];
    note << "; end-of-frame pending " << endPending << ", failed " << endFailed << ", duplicate keys " << endDuplicates
         << "; sampled counters: long lifetime (48) " << long48 << ", long touch (49) " << long49 << ", table full "
         << tableFull << ", alloc fail " << allocFail;
    ctx.note(note.str());
}

Register lifetimeSuite({ "lifetime", "white-box CSLifetime: expiry, re-insert, pressure, chain full, long chain, duplicates",
    true, true, runLifetime });
Register churnSuite({ "churn", "3000 frames of walk/stand/sprint/turn + empty-to-full: table / free-stack invariants", true,
    true, runChurn });

} // namespace
} // namespace rch
