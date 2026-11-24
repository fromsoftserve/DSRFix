// Suite "touch": deterministic single-thread white-box cases of touch() (rc_probes.hlsl) via shaders/rc_touch_test.hlsl.
// Each case prepares a table / probe / counter state on the CPU, runs one touch(), and checks the result and every
// side effect the contract (§3, §6) and the PTDE reference require: published index, stored key and lifetime, active
// list, high-water / free stack, and the pending / allocation-failure / pressure / chain-full counters.
#include "harness.h"
#include "rc_contract.h"

#include <iostream>
#include <sstream>

namespace rch {
namespace {

using namespace contract;

struct State {
    std::vector<uint32_t> table = std::vector<uint32_t>(2 * TotalCapacity * 2, 0u); // 2 words per slot
    std::vector<uint32_t> probes = std::vector<uint32_t>(TotalCapacity * 8, 0u);
    std::vector<uint32_t> counters = std::vector<uint32_t>(64, 0u);
    void setKey(uint32_t index, int32_t x, int32_t y, int32_t z, int32_t level, uint32_t life)
    {
        uint32_t* r = &probes[size_t(index) * 8];
        r[0] = uint32_t(x), r[1] = uint32_t(y), r[2] = uint32_t(z), r[3] = uint32_t(level + 1), r[4] = life;
    }
};

struct Result {
    uint32_t value = 0;
    State after;
};

class TouchRig {
public:
    explicit TouchRig(Context& ctx) : m_ctx(ctx), m_gpu(*ctx.gpu) {}
    bool init()
    {
        std::string error;
        m_shader = m_gpu.compileCs("rc_touch_test.hlsl", "CSTouchTest", {}, shaderDirs(m_ctx.options), error);
        if (!m_ctx.check(m_shader != nullptr, "rc_touch_test.hlsl (includes rc_probes.hlsl) compiles (cs_5_0, O3, WX)")) {
            std::cout << error << "\n";
            return false;
        }
        return true;
    }
    Result run(const State& s, int32_t x, int32_t y, int32_t z, int32_t level, uint32_t n, uint32_t life,
        uint32_t frame = 0)
    {
        auto table = m_gpu.rawBuffer(uint32_t(s.table.size() * 4), s.table.data());
        auto probes = m_gpu.rawBuffer(uint32_t(s.probes.size() * 4), s.probes.data());
        auto counters = m_gpu.rawBuffer(uint32_t(s.counters.size() * 4), s.counters.data());
        const uint32_t init[2] = { 0xcdcdcdcdu, 0xcdcdcdcdu };
        auto out = m_gpu.rawBuffer(8, init);
        uint32_t frameCb[64] = {};
        frameCb[48] = frame;              // RcFrameInfo.x (byte 192)
        frameCb[60] = uint32_t(x);        // RcReserved.xyz (byte 240)
        frameCb[61] = uint32_t(y);
        frameCb[62] = uint32_t(z);
        const uint32_t passCb[4] = { n, uint32_t(level), life, 0 };
        auto cb0 = m_gpu.constantBuffer(256, frameCb);
        auto cb1 = m_gpu.constantBuffer(16, passCb);
        auto u0 = m_gpu.rawUav(table.Get()), u1 = m_gpu.rawUav(probes.Get()), u2 = m_gpu.rawUav(counters.Get()),
             u3 = m_gpu.rawUav(out.Get());
        m_gpu.dispatch(m_shader.Get(), { cb0.Get(), cb1.Get() }, {}, { u0.Get(), u1.Get(), u2.Get(), u3.Get() }, 1);
        Result r;
        auto words = [&](ID3D11Buffer* b) {
            const auto bytes = m_gpu.readBuffer(b);
            std::vector<uint32_t> w(bytes.size() / 4);
            std::memcpy(w.data(), bytes.data(), w.size() * 4);
            return w;
        };
        r.after.table = words(table.Get());
        r.after.probes = words(probes.Get());
        r.after.counters = words(counters.Get());
        r.value = words(out.Get())[0];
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

// Counters other than the listed ones must be unchanged.
bool countersOnly(const State& before, const State& after, std::initializer_list<std::pair<uint32_t, int32_t>> deltas)
{
    for (uint32_t i = 0; i < 64; ++i) {
        int32_t want = int32_t(before.counters[i]);
        for (const auto& d : deltas)
            if (d.first == i)
                want += d.second;
        if (int32_t(after.counters[i]) != want)
            return false;
    }
    return true;
}

std::string str(uint32_t v) { return hex(v); }

void runTouch(Context& ctx)
{
    if (!rcFileExists(ctx.options, "rc_probes.hlsl")) {
        ctx.skip("shaders/rc/rc_probes.hlsl not found (probe-core not landed)");
        return;
    }
    TouchRig rig(ctx);
    if (!rig.init())
        return;
    const int32_t X = -1234, Y = 56, Z = -789012, L = 5;
    const uint32_t Life = 7;

    // 1. Fresh insert, every cascade: first high-water index, published, key, life, active list, counters.
    for (uint32_t n = 0; n < 4; ++n) {
        State s;
        const auto r = rig.run(s, X, Y, Z, L, n, Life);
        const uint32_t idx = dataBase(n), slot = homeSlot(X, Y, Z, L, n);
        const std::string tag = "insert c" + std::to_string(n) + ": ";
        ctx.check(r.value == idx, tag + "returns the first index of the cascade (got " + str(r.value) + ")");
        ctx.check(r.after.table[2 * slot] == key(X, Y, Z, L, n)[1] && r.after.table[2 * slot + 1] == idx + 1,
            tag + "home slot holds the check word and publishes index + 1 (published " + str(r.after.table[2 * slot + 1]) + ")");
        const uint32_t* p = &r.after.probes[size_t(idx) * 8];
        ctx.check(int32_t(p[0]) == X && int32_t(p[1]) == Y && int32_t(p[2]) == Z && p[3] == uint32_t(L + 1) && p[4] == Life,
            tag + "RcProbes row holds (cell, level + 1) and the lifetime");
        ctx.check(r.after.probes[size_t(dataBase(n)) * 8 + 6] == idx, tag + "active list entry 0 is the new index");
        ctx.check(countersOnly(s, r.after, { { 0 + n, 1 }, { 32 + n, 1 } }),
            tag + "counters: active[n] + 1, high-water[n] + 1, nothing else");
    }

    // 2. Found: lifetime raised to max(stored, life), no counter changes.
    for (const uint32_t newLife : { 9u, 2u }) {
        State s;
        const uint32_t idx = dataBase(1) + 17, slot = homeSlot(X, Y, Z, L, 1);
        s.table[2 * slot] = key(X, Y, Z, L, 1)[1];
        s.table[2 * slot + 1] = idx + 1;
        s.setKey(idx, X, Y, Z, L, 5);
        const auto r = rig.run(s, X, Y, Z, L, 1, newLife);
        const std::string tag = "found (life " + std::to_string(newLife) + " vs 5): ";
        ctx.check(r.value == idx, tag + "returns the published index (got " + str(r.value) + ")");
        ctx.check(r.after.probes[size_t(idx) * 8 + 4] == std::max(newLife, 5u), tag + "lifetime = max(stored, life)");
        ctx.check(countersOnly(s, r.after, {}) && r.after.table == s.table, tag + "no counter or table change");
    }

    // 3. Pending: check word matches, index not yet published -> RcPending and the pending counter (contract §6 #13).
    {
        State s;
        const uint32_t slot = homeSlot(X, Y, Z, L, 0);
        s.table[2 * slot] = key(X, Y, Z, L, 0)[1];
        const auto r = rig.run(s, X, Y, Z, L, 0, Life);
        ctx.check(r.value == Pending, "pending: returns RcPending (got " + str(r.value) + ")");
        ctx.check(countersOnly(s, r.after, { { 13, 1 } }),
            "pending: counts one pending skip (counter 13 = " + std::to_string(int32_t(r.after.counters[13])) + ")");
    }

    // 4. Failed publish (RcNoProbe): returns RcNoProbe, nothing counted.
    {
        State s;
        const uint32_t slot = homeSlot(X, Y, Z, L, 0);
        s.table[2 * slot] = key(X, Y, Z, L, 0)[1];
        s.table[2 * slot + 1] = NoProbe;
        const auto r = rig.run(s, X, Y, Z, L, 0, Life);
        ctx.check(r.value == NoProbe && countersOnly(s, r.after, {}), "failed publish: returns RcNoProbe, no counters");
    }

    // 5. Check-word collision (same check, different stored key) and a foreign check word: probe the next slot.
    for (const bool sameCheck : { true, false }) {
        State s;
        const uint32_t slot = homeSlot(X, Y, Z, L, 0), next = homeSlot(X, Y, Z, L, 0, 1);
        const uint32_t other = 123;
        s.table[2 * slot] = sameCheck ? key(X, Y, Z, L, 0)[1] : key(X, Y, Z, L, 0)[1] ^ 0x5555u;
        s.table[2 * slot + 1] = other + 1;
        s.setKey(other, X + 1, Y, Z, L, 3);
        s.counters[32] = 200; // high-water: next index is 200
        const auto r = rig.run(s, X, Y, Z, L, 0, Life);
        const std::string tag = sameCheck ? "check-word collision: " : "foreign check word: ";
        ctx.check(r.value == 200 && r.after.table[2 * next] == key(X, Y, Z, L, 0)[1] && r.after.table[2 * next + 1] == 201,
            tag + "inserts into the next slot with index 200 (got " + str(r.value) + ")");
        ctx.check(r.after.table[2 * slot] == s.table[2 * slot] && r.after.table[2 * slot + 1] == other + 1,
            tag + "leaves the occupied home slot untouched");
    }

    // 6. Chain full: 32 occupied foreign slots -> RcNoProbe, chain-full counter, no allocation.
    {
        State s;
        for (uint32_t i = 0; i < TableProbes; ++i) {
            const uint32_t slot = homeSlot(X, Y, Z, L, 2, i);
            s.table[2 * slot] = 0xabcd0000u + i;
            s.table[2 * slot + 1] = dataBase(2) + i + 1;
        }
        const auto r = rig.run(s, X, Y, Z, L, 2, Life);
        ctx.check(r.value == NoProbe && countersOnly(s, r.after, { { 8 + 2, 1 } }) && r.after.table == s.table,
            "chain full: returns RcNoProbe, counts table-full[2], allocates nothing");
    }

    // 7. Cascade full before claiming (fail fast): RcNoProbe, allocation failure + pressure, slot stays empty.
    for (const uint32_t frame : { 6u, 7u }) {
        State s;
        s.counters[32 + 3] = capacity(3); // high-water at capacity
        s.counters[36 + 3] = 0;           // free stack empty
        const auto r = rig.run(s, X, Y, Z, L, 3, Life, frame);
        const uint32_t slot = homeSlot(X, Y, Z, L, 3);
        ctx.check(r.value == NoProbe && r.after.table[2 * slot] == 0, "cascade full (frame " + std::to_string(frame) +
                "): returns RcNoProbe without claiming the slot");
        ctx.check(countersOnly(s, r.after, { { 4 + 3, 1 }, { 40 + 4 * (frame & 1) + 3, 1 } }),
            "cascade full (frame " + std::to_string(frame) + "): counts allocation failure[3] and pressure slot " +
                std::to_string(40 + 4 * (frame & 1) + 3));
    }

    // 8. Free-stack pop: the top entry is reused, the stack shrinks, the high-water mark does not move.
    {
        State s;
        s.counters[36 + 0] = 2;
        s.counters[32 + 0] = 500;
        s.probes[size_t(dataBase(0) + 0) * 8 + 5] = 41;
        s.probes[size_t(dataBase(0) + 1) * 8 + 5] = 42;
        const auto r = rig.run(s, X, Y, Z, L, 0, Life);
        ctx.check(r.value == 42 && countersOnly(s, r.after, { { 36, -1 }, { 0, 1 } }),
            "free-stack pop: reuses the top entry (42), free top - 1, high-water unchanged (got " + str(r.value) + ")");
    }

    // 9. Wrap-around: a chain starting at the last slot of the cascade continues at its first slot.
    {
        const uint32_t n = 3;
        int32_t wx = 0;
        while (homeSlot(wx, Y, Z, L, n) != tableBase(n) + tableSlots(n) - 1)
            ++wx;
        State s;
        const uint32_t last = tableBase(n) + tableSlots(n) - 1, first = tableBase(n);
        s.table[2 * last] = 0x77777777u;
        s.table[2 * last + 1] = dataBase(n) + 1;
        const auto r = rig.run(s, wx, Y, Z, L, n, Life);
        ctx.check(r.value == dataBase(n) && r.after.table[2 * first] == key(wx, Y, Z, L, n)[1] &&
                r.after.table[2 * first + 1] == dataBase(n) + 1,
            "wrap-around: chain continues from the cascade's last slot to its first, never into the next cascade");
    }

    // 10. Long chain (contract v3 counter 49, RcLongChain = 8): `skip` occupied foreign slots, then an empty one. The
    //     insert lands at probe step `skip`; counter 49 counts it iff skip >= 8 (7 is the boundary control). Chain
    //     full (case 6) never counts 49, which the exact countersOnly there already asserts.
    for (const uint32_t skip : { 7u, 8u, 20u }) {
        State s;
        const uint32_t n = 1;
        for (uint32_t i = 0; i < skip; ++i) {
            const uint32_t slot = homeSlot(X, Y, Z, L, n, i);
            s.table[2 * slot] = 0x3c3c0000u + i;
            s.table[2 * slot + 1] = dataBase(n) + 100 + i + 1;
        }
        const auto r = rig.run(s, X, Y, Z, L, n, Life);
        const uint32_t at = homeSlot(X, Y, Z, L, n, skip);
        const std::string tag = "long chain (" + std::to_string(skip) + " steps): ";
        ctx.check(r.value == dataBase(n) && r.after.table[2 * at] == key(X, Y, Z, L, n)[1] &&
                r.after.table[2 * at + 1] == dataBase(n) + 1,
            tag + "inserts at probe step " + std::to_string(skip) + " (got " + str(r.value) + ")");
        if (skip >= 8)
            ctx.check(countersOnly(s, r.after, { { 0 + n, 1 }, { 32 + n, 1 }, { 49, 1 } }),
                tag + "counter 49 (long touch) + 1, plus active / high-water; nothing else (49 = " +
                    std::to_string(int32_t(r.after.counters[49])) + ")");
        else
            ctx.check(countersOnly(s, r.after, { { 0 + n, 1 }, { 32 + n, 1 } }),
                tag + "below RcLongChain: counter 49 unchanged");
    }
}

Register touchSuite({ "touch", "white-box touch() cases: insert, found, pending, collision, chain/cascade full, wrap",
    true, true, runTouch });

} // namespace
} // namespace rch
