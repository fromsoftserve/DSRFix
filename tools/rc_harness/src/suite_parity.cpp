// Suites "selftest-parity" and "parity": run shaders/rc_parity.hlsl and compare with the C++ mirror bit for bit.
//   selftest-parity: against the harness-local PTDE HLSL port (proves compile / dispatch / readback / compare).
//   parity:          against the probe-core shaders/rc/rc_common.hlsl (SKIP until that file exists).
#include "harness.h"
#include "rc_contract.h"
#include "rc_mirror.h"

#include <iostream>
#include <sstream>

namespace rch {
namespace {

using namespace mirror;

enum Section : uint32_t { Bin, Child, Hit, R11, Morton, Hash, BinDir, Keys, SectionCount };
constexpr float HitCell = 0.75f;

struct Layout {
    std::array<uint32_t, SectionCount + 1> start{};
    std::vector<uint32_t> input;
    uint32_t size(Section s) const { return start[s + 1] - start[s]; }
};

// Same vectors as PTDE's d3d9_ptde_rc_test.comp: zero, negative, huge, then half-exact components.
Vec3 r11Vector(uint32_t j)
{
    Vec3 v{};
    if (j == 1)
        v = { -5.0f, -1.0f, -0.5f };
    else if (j == 2)
        v = { 1e9f, 1e9f, 1e9f };
    else if (j > 2) {
        for (uint32_t c = 0; c < 3; ++c) {
            const uint32_t h = hash(j * 3 + c);
            const int e = int((h >> 10) % 29u) - 14;
            v[c] = std::ldexp(float(1024u + (h & 1023u)), e - 10);
        }
    }
    return v;
}

float hitDistance(uint32_t j)
{
    return j < 2000 ? float(j + 1) * 0.05f : (j == 2000 ? 1e6f : (j == 2001 ? 1e20f : 1e-6f));
}

Layout buildLayout(bool withKeys)
{
    Layout l;
    const uint32_t sizes[SectionCount] = { 2720, 2688, 2003, 64 * 4, 2 * 2720, 1024, 3 * 2720,
        withKeys ? contract::KeyParityWords : 0u };
    for (uint32_t s = 0; s < SectionCount; ++s)
        l.start[s + 1] = l.start[s] + sizes[s];
    l.input.assign(l.start[SectionCount], 0u);
    for (uint32_t j = 0; j < 2003; ++j) {
        const float t = hitDistance(j);
        std::memcpy(&l.input[l.start[Hit] + j], &t, 4);
    }
    for (uint32_t j = 0; j < 64; ++j) {
        const Vec3 v = r11Vector(j);
        std::memcpy(&l.input[l.start[R11] + 4 * j], v.data(), 12);
    }
    for (uint32_t j = 0; j < 1024; ++j)
        l.input[l.start[Hash] + j] = j * 0x9e3779b9u + (j >> 3);
    if (withKeys)
        contract::fillKeyParityInput(&l.input[l.start[Keys]]);
    return l;
}

void runParity(Context& ctx, bool selftest)
{
    const bool keys = !selftest && contract::HaveKeyContract;
    Layout l = buildLayout(keys);
    const uint32_t total = l.start[SectionCount];

    std::string error;
    auto shader = ctx.gpu->compileCs("rc_parity.hlsl", "CS", { { "RC_PARITY_SELFTEST", selftest ? "1" : "0" } },
        shaderDirs(ctx.options), error);
    if (!ctx.check(shader != nullptr, "rc_parity.hlsl compiles (cs_5_0, O3, WX as shaders/rc/compile.py)")) {
        std::cout << error << "\n";
        return;
    }
    if (!error.empty() && ctx.options.verbose)
        std::cout << error << "\n";

    auto in = ctx.gpu->rawBuffer(total * 4, l.input.data(), false);
    auto out = ctx.gpu->rawBuffer(total * 4);
    auto inSrv = ctx.gpu->rawSrv(in.Get());
    auto outUav = ctx.gpu->rawUav(out.Get());
    ctx.gpu->clearUav(outUav.Get(), 0xcdcdcdcdu);
    float hitCell = HitCell;
    uint32_t cb[12] = {};
    for (uint32_t s = 0; s < SectionCount; ++s)
        cb[s] = l.start[s];
    cb[8] = total;
    std::memcpy(&cb[9], &hitCell, 4);
    auto cbuf = ctx.gpu->constantBuffer(sizeof(cb), cb);
    ctx.gpu->dispatch(shader.Get(), { cbuf.Get() }, { inSrv.Get() }, { outUav.Get() }, (total + 63) / 64);
    const auto bytes = ctx.gpu->readBuffer(out.Get());
    if (!ctx.check(bytes.size() >= total * 4, "parity readback"))
        return;
    std::vector<uint32_t> gpu(total);
    std::memcpy(gpu.data(), bytes.data(), total * 4);

    auto cmp = [&](Section s, auto expectedFn, const char* what) {
        uint32_t bad = 0;
        std::string first;
        for (uint32_t r = 0; r < l.size(s); ++r) {
            const uint32_t want = expectedFn(r);
            const uint32_t got = gpu[l.start[s] + r];
            if (got != want && !bad++) {
                std::ostringstream m;
                m << "entry " << r << ": gpu " << hex(got) << " cpu " << hex(want);
                first = m.str();
            }
        }
        ctx.checkMany(l.size(s), bad, what, first);
    };
    // (n, b) of a flat index over cascades, `scale` entries per bin.
    auto split = [](uint32_t r, uint32_t scale) {
        uint32_t n = 0;
        while (n < 3 && r >= scale * binCount(n)) {
            r -= scale * binCount(n);
            ++n;
        }
        return std::array<uint32_t, 2>{ n, r };
    };

    cmp(Bin, [&](uint32_t r) { auto [n, b] = split(r, 1); return directionBin(binDirection(b, n), n); },
        "GPU directionBin(binDirection(b)) == mirror for every bin of every cascade");
    cmp(Child, [&](uint32_t r) { auto [n, c] = split(r, 4); return directionBin(binDirection(c, n + 1), n); },
        "GPU child bin directions 4b+d map to the mirror's parent bins");
    cmp(Hit, [&](uint32_t r) { return hitCascade(hitDistance(r), HitCell); },
        "GPU hitCascade == mirror for 2000 swept and 3 extreme distances");
    cmp(Morton, [&](uint32_t r) {
        auto [n, b] = split(r / 2, 1);
        (void)n;
        const auto c = demorton(b);
        return r % 2 == 0 ? (c[0] | (c[1] << 16)) : morton(c[0], c[1]);
    }, "GPU Morton encode/decode == mirror for every bin");
    cmp(Hash, [&](uint32_t r) { return hash(l.input[l.start[Hash] + r]); }, "GPU hash == mirror (1024 inputs)");

    // R11G11B10: bit-exact pack and unpack, except the huge vector which must saturate.
    {
        uint32_t bad = 0;
        std::string first;
        for (uint32_t j = 0; j < 64; ++j) {
            const uint32_t* g = &gpu[l.start[R11] + 4 * j];
            Vec3 gu{};
            std::memcpy(gu.data(), g + 1, 12);
            bool ok;
            if (j == 2)
                ok = gu[0] > 60000.0f && gu[0] <= 65504.0f && gu[0] == gu[1] && gu[1] == gu[2];
            else {
                const uint32_t want = packR11G11B10(r11Vector(j));
                ok = g[0] == want && gu == unpackR11G11B10(want);
            }
            if (!ok && !bad++)
                first = "vector " + std::to_string(j) + " gpu " + hex(g[0]);
        }
        ctx.checkMany(64, bad, "GPU R11G11B10 pack/unpack == mirror bit for bit (zero, negative, saturation, half-exact)",
            first);
    }

    // Bin directions: float results, compared with a tolerance (GPU sin/cos are not correctly rounded).
    {
        uint32_t bad = 0;
        float maxErr = 0.0f;
        std::string first;
        for (uint32_t r = 0; r < 2720; ++r) {
            auto [n, b] = split(r, 1);
            const Vec3 want = binDirection(b, n);
            for (uint32_t c = 0; c < 3; ++c) {
                float got;
                std::memcpy(&got, &gpu[l.start[BinDir] + 3 * r + c], 4);
                const float err = std::abs(got - want[c]);
                maxErr = std::max(maxErr, err);
                if (!(err <= 1e-5f) && !bad++)
                    first = "cascade " + std::to_string(n) + " bin " + std::to_string(b);
            }
        }
        ctx.checkMany(2720, bad, "GPU binDirection within 1e-5 of the mirror for every bin", first);
        if (ctx.options.verbose)
            ctx.note("max binDirection error " + std::to_string(maxErr));
    }

    if (keys)
        contract::checkKeyParity(ctx, &l.input[l.start[Keys]], &gpu[l.start[Keys]]);
    else if (!selftest)
        ctx.note("key pack/unpack parity not run: no key contract yet (rc_contract.h HaveKeyContract = false)");
}

Register selftest({ "selftest-parity", "harness plumbing vs harness-local PTDE HLSL port (not the real shaders)",
    true, true, [](Context& ctx) { runParity(ctx, true); } });

Register real({ "parity", "shaders/rc/rc_common.hlsl vs C++ mirror, bit-exact", true, true, [](Context& ctx) {
    if (!rcFileExists(ctx.options, "rc_common.hlsl")) {
        ctx.skip("shaders/rc/rc_common.hlsl not found (probe-core not landed)");
        return;
    }
    runParity(ctx, false);
} });

} // namespace
} // namespace rch
