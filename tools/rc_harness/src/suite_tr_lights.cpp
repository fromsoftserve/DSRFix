// Suite "tracer-lights": CSLightList (shaders/rc/rc_voxel.hlsl, RC_PASS_LIGHT_LIST) over synthetic copies of the game's
// clustered-light buffers (docs/rc-tracer.md §7): t16 numLightsBuffer (count A bits 0-5, count B 6-11, offset 12+),
// t17 lightIDBuffer (index A bits 0-8, B 9-17), t18 lightParamBuffer (48 B rows). Unreferenced t18 slots hold garbage
// (and sane-looking lights); the list must hold exactly the referenced, sane lights, each once.
#include "probe_rig.h"
#include "tracer.h"

#include <iostream>
#include <map>
#include <set>
#include <sstream>

namespace rch {
namespace {

using namespace tracer;

struct Light {
    uint32_t w[12];
};

constexpr uint32_t Clusters = 3072;

struct Case {
    std::string name;
    std::vector<uint32_t> clusters, ids;
    std::vector<Light> lights;
    std::set<uint32_t> expected; // referenced, in range, sane
    bool complete = true;        // every reference fit into the clusters
    uint32_t saneDecoys = 0;     // unused A/B fields that point at sane-looking unreferenced lights
};

float bitsToFloat(uint32_t v)
{
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}
uint32_t floatBits(float f)
{
    uint32_t v;
    std::memcpy(&v, &f, 4);
    return v;
}

Light saneLight(Rng& rng, bool tagged)
{
    Light l{};
    const float row[8] = { float(rng.range(-60, 60)), float(rng.range(-5, 20)), float(rng.range(-60, 60)),
        float(rng.range(0.05, 2.0)), float(rng.range(0, 3)), float(rng.range(0, 2)), float(rng.range(0, 1)),
        float(rng.range(0.5, 30)) };
    for (int i = 0; i < 8; ++i)
        l.w[i] = floatBits(row[i]);
    l.w[8] = uint32_t(rng.next());
    l.w[9] = uint32_t(rng.next());
    if (tagged) {
        l.w[10] = (uint32_t(rng.next()) & ~3u) | uint32_t(rng.next() % 4); // channel in the low 2 bits
        l.w[11] = rcv::kLightTagMagic;
    } else {
        l.w[10] = uint32_t(rng.next());
        l.w[11] = uint32_t(rng.next()); // anything but the magic
        if (l.w[11] == rcv::kLightTagMagic)
            l.w[11] ^= 0x100u;
    }
    return l;
}

Light garbage(Rng& rng)
{
    Light l{};
    for (auto& w : l.w)
        w = uint32_t(rng.next());
    return l;
}

// Insane variants that a referenced slot may still hold: each must be filtered out.
Light insane(Rng& rng, int kind)
{
    Light l = saneLight(rng, false);
    switch (kind % 7) {
    case 0: l.w[0] = 0x7fc00000u; break;            // NaN position
    case 1: l.w[5] = 0x7f800000u; break;            // +Inf colour
    case 2: l.w[7] = floatBits(0.0f); break;        // radius 0
    case 3: l.w[7] = floatBits(5000.0f); break;     // radius >= 1000
    case 4: l.w[4] = floatBits(-0.5f); break;       // negative colour
    case 5: l.w[3] = floatBits(0.0f); break;        // attenuation scale <= 0
    default: l.w[2] = floatBits(3.0e6f); break;     // position out of range
    }
    return l;
}

// Builds clusters / ids referencing exactly `refs` (light slots, may repeat). The A/B fields beyond each cluster's
// counts are garbage that points at decoys: in-range, unreferenced slots (many hold sane-looking lights).
void buildClusters(Rng& rng, const std::vector<uint32_t>& refs, Case& c, uint32_t lightCount, bool truncateTail)
{
    std::set<uint32_t> referenced(refs.begin(), refs.end());
    std::vector<uint32_t> decoys;
    for (uint32_t s = 0; s < lightCount; ++s)
        if (!referenced.count(s))
            decoys.push_back(s);
    auto decoy = [&] {
        const uint32_t s = decoys[rng.next() % decoys.size()];
        c.saneDecoys += s % 3 == 0; // base(): every third slot holds a sane-looking (but unreferenced) light
        return s;
    };
    c.clusters.assign(Clusters, 0u);
    c.ids.clear();
    size_t next = 0;
    for (uint32_t k = 0; k < Clusters - 1 && next < refs.size(); k += 1 + uint32_t(rng.next() % 30)) {
        const size_t left = refs.size() - next;
        uint32_t ca = 1 + uint32_t(rng.next() % 6), cb = uint32_t(rng.next() % 5);
        ca = uint32_t(std::min<size_t>(ca, left));
        cb = uint32_t(std::min<size_t>(cb, left - ca));
        const uint32_t n = std::max(ca, cb) + uint32_t(rng.next() % 3), off = uint32_t(c.ids.size());
        std::vector<uint32_t> a(n), b(n);
        for (uint32_t i = 0; i < n; ++i)
            a[i] = i < ca ? refs[next++] : decoy();
        for (uint32_t i = 0; i < n; ++i)
            b[i] = i < cb ? refs[next++] : decoy();
        for (uint32_t i = 0; i < n; ++i)
            c.ids.push_back((a[i] & 511u) | ((b[i] & 511u) << 9) | (uint32_t(rng.next()) << 18));
        c.clusters[k] = ca | (cb << 6) | (off << 12);
    }
    c.complete = next == refs.size();
    if (truncateTail && !refs.empty()) {
        // The last cluster claims 5 A ids but only one is left in the id buffer: reads past the end are skipped.
        const uint32_t off = uint32_t(c.ids.size());
        c.ids.push_back((refs[0] & 511u) | (refs[0] << 9));
        c.clusters[Clusters - 1] = 5u | (1u << 6) | (off << 12);
    }
}

void runCase(Context& ctx, const Passes& p, const Case& c)
{
    auto& gpu = *ctx.gpu;
    std::vector<uint32_t> ids = c.ids;
    if (ids.empty())
        ids.push_back(0);
    auto clusters = gpu.structuredBuffer(4, uint32_t(c.clusters.size()), c.clusters.data(), false);
    auto idBuf = gpu.structuredBuffer(4, uint32_t(ids.size()), ids.data(), false);
    auto lights = gpu.structuredBuffer(48, uint32_t(c.lights.size()), c.lights.data(), false);
    auto list = gpu.rawBuffer(rcv::kLightListBytes);
    auto listUav = gpu.rawUav(list.Get());
    gpu.clearUav(listUav.Get(), 0xcdcdcdcdu);
    gpu.dispatch(p.lightList.Get(), {}, { gpu.structuredSrv(clusters.Get()).Get(), gpu.structuredSrv(idBuf.Get()).Get(),
        gpu.structuredSrv(lights.Get()).Get() }, { listUav.Get() }, 1);
    const auto bytes = gpu.readBuffer(list.Get());
    std::vector<uint32_t> w(bytes.size() / 4);
    std::memcpy(w.data(), bytes.data(), w.size() * 4);

    ctx.check(c.complete, c.name + ": (setup) every reference fits into the 3072 clusters");
    if (!c.ids.empty() && c.clusters[0] != 0)
        ctx.check(c.saneDecoys > 0, c.name + ": (setup) " + std::to_string(c.saneDecoys) +
            " unused id fields point at sane-looking unreferenced lights (so a count bug would show)");
    const uint32_t n = uint32_t(c.expected.size());
    const uint32_t stored = std::min(n, rcv::kLightListMax);
    const std::string tag = c.name + ": ";
    ctx.check(w[0] == stored && w[1] == n && w[2] == 0 && w[3] == 0,
        tag + "header = (min(referenced, 64), referenced, 0, 0) = (" + std::to_string(stored) + ", " +
            std::to_string(n) + ") [got " + std::to_string(w[0]) + ", " + std::to_string(w[1]) + "]");
    std::set<uint32_t> seen;
    uint32_t bad = 0, dup = 0, foreign = 0;
    std::string first;
    for (uint32_t e = 0; e < std::min(w[0], rcv::kLightListMax); ++e) {
        const uint32_t* r = &w[(16 + e * 48) / 4];
        const uint32_t slot = r[8];
        if (!c.expected.count(slot)) {
            ++foreign;
            if (first.empty())
                first = "entry " + std::to_string(e) + " holds slot " + std::to_string(slot) + " (not referenced / sane)";
            continue;
        }
        dup += !seen.insert(slot).second;
        const Light& l = c.lights[slot];
        bool same = std::memcmp(r, l.w, 32) == 0;
        const uint32_t channel = l.w[11] == rcv::kLightTagMagic ? (l.w[10] & 3u) : 0xffffffffu;
        same &= r[9] == channel && r[10] == 0 && r[11] == 0;
        if (!same) {
            ++bad;
            if (first.empty())
                first = "slot " + std::to_string(slot) + " rows differ from t18 / tag channel " + hex(r[9]);
        }
    }
    ctx.check(foreign == 0, tag + "no entry holds an unreferenced, out-of-range or insane slot" +
        (foreign ? " (" + std::to_string(foreign) + "; " + first + ")" : ""));
    ctx.check(dup == 0, tag + "every slot is listed at most once (lights referenced by several clusters / A and B)");
    ctx.check(bad == 0, tag + "entries copy t18 rows 0-1 bit for bit, row 2 = (slot, tag channel or ~0, 0, 0)" +
        (bad ? " (" + first + ")" : ""));
    if (n <= rcv::kLightListMax)
        ctx.check(seen.size() == n, tag + "every referenced sane light is listed (" + std::to_string(seen.size()) + " / " +
            std::to_string(n) + ")");
    else
        ctx.check(seen.size() == rcv::kLightListMax, tag + "overflow: 64 distinct referenced lights are listed");
}

void run(Context& ctx)
{
    if (!rcFileExists(ctx.options, "rc_voxel.hlsl")) {
        ctx.skip("shaders/rc/rc_voxel.hlsl missing");
        return;
    }
    Passes p;
    std::string error;
    p.lightList = ctx.gpu->compileCs("rc_voxel.hlsl", "CSLightList", { { "RC_PASS_LIGHT_LIST", "1" } },
        { ctx.options.rcShaderDir }, error);
    if (!ctx.check(p.lightList != nullptr, "rc_voxel.hlsl CSLightList compiles (cs_5_0, O3, WX)")) {
        std::cout << error << "\n";
        return;
    }

    Rng rng(0x11647);
    const uint32_t lightCount = 400;
    auto base = [&](Case& c) {
        c.lights.resize(lightCount);
        for (uint32_t i = 0; i < lightCount; ++i)
            c.lights[i] = (i % 3 == 0) ? saneLight(rng, i % 2 == 0) : garbage(rng); // sane-looking but unreferenced too
    };

    {
        // 40 referenced sane lights (some referenced twice, by A and by B), 7 referenced insane ones, 2 references to
        // slots >= the light count, a truncated last cluster.
        Case c;
        c.name = "referenced set";
        base(c);
        std::vector<uint32_t> refs;
        std::set<uint32_t> used;
        while (used.size() < 40) {
            const uint32_t s = uint32_t(rng.next() % 300);
            if (used.insert(s).second) {
                c.lights[s] = saneLight(rng, used.size() % 3 == 0);
                c.expected.insert(s);
                refs.push_back(s);
                if (used.size() % 5 == 0)
                    refs.push_back(s); // referenced again by another cluster
            }
        }
        for (int k = 0; k < 7; ++k) {
            uint32_t s;
            do
                s = uint32_t(rng.next() % 300);
            while (used.count(s));
            used.insert(s);
            c.lights[s] = insane(rng, k);
            refs.push_back(s);
        }
        refs.push_back(lightCount + 10); // beyond t18: ignored
        refs.push_back(lightCount + 60);
        // Shuffle.
        for (size_t i = refs.size(); i > 1; --i)
            std::swap(refs[i - 1], refs[rng.next() % i]);
        buildClusters(rng, refs, c, lightCount, true);
        runCase(ctx, p, c);
    }
    {
        Case c;
        c.name = "overflow (100 referenced)";
        base(c);
        std::vector<uint32_t> refs;
        for (uint32_t s = 0; s < 100; ++s) {
            const uint32_t slot = 3 * s + 1;
            c.lights[slot] = saneLight(rng, false);
            c.expected.insert(slot);
            refs.push_back(slot);
        }
        buildClusters(rng, refs, c, lightCount, false);
        runCase(ctx, p, c);
    }
    {
        Case c;
        c.name = "no references";
        base(c);
        c.clusters.assign(Clusters, 0u);
        c.ids = { 0x3ffffu };
        runCase(ctx, p, c);
    }
}

Register reg({ "tracer-lights", "CSLightList keeps exactly the referenced, sane clustered lights (garbage elsewhere)",
    true, true, run });

// ---------------------------------------------------------------------------------------------------------------
// Suite "tracer-litshadow": the real CSLitShadow (rc_trace_passes.hlsl, RC_PASS_LIT_SHADOW) on the probe rig's
// plane + box frame. One tagged light (channel 0) above a voxel slab that hides the whole ground from it.
//  - ground texels outside the character band: channel 0 shadowed (< 0.5);
//  - texels in the rig's character band (object motion x < 1, RcFlagObjectMotion set): every channel exactly 1.
//    The mask is read one frame late without reprojection (docs/rc-tracer.md, lit-shadow mask), so a value
//    computed on a character pixel would land on the ground that pixel uncovers next frame: the ghost trail;
//  - untagged channels 1..3 are exactly 1 everywhere;
//  - with RcFlagObjectMotion clear the band is ordinary ground again (the mask only acts under the flag);
//  - without the slab the ground is lit (setup sanity).
// ---------------------------------------------------------------------------------------------------------------
namespace litshadow {

struct Result {
    std::vector<uint8_t> texels; // RGBA8, (W/2) x (H/2)
    uint32_t w = 0, h = 0;
};

void runLit(Context& ctx)
{
    auto& gpu = *ctx.gpu;
    rig::Rig rig(ctx, true, false);
    if (!rig.init())
        return;
    rig.frame(1, false, 0, true);
    std::string error;
    auto lit = gpu.compileCs("rc_trace_passes.hlsl", "CSLitShadow", { { "RC_PASS_LIT_SHADOW", "1" } },
        { ctx.options.rcShaderDir }, error);
    if (!ctx.check(lit != nullptr, "rc_trace_passes.hlsl CSLitShadow compiles (cs_5_0, O3, WX)")) {
        std::cout << error << "\n";
        return;
    }
    const auto& cam = rig.camera();
    const auto& img = rig.images();
    const Clipmap cm = clipmapFor({ rig.camAbs()[0], rig.camAbs()[1], rig.camAbs()[2] });
    const double planeY = double(rig.sceneDesc().planeY);
    const float maxDistance = rig.constants().params[0];

    // Light list (rc_trace.hlsl rcLightLoad): header word 0 = count; entry = pos.xyz, w | colour.rgb, radius |
    // (_, channel, _, _). Camera-relative, above the box and the slab, radius covering the whole frame.
    std::vector<uint32_t> list(rcv::kLightListBytes / 4, 0u);
    list[0] = 1u;
    const float entry[8] = { 0.0f, 1.0f, 8.0f, 1.0f / 1000.0f, 1.0f, 1.0f, 1.0f, 1000.0f };
    std::memcpy(&list[4], entry, sizeof(entry));
    list[4 + 9] = 0u; // channel 0
    auto lights = gpu.rawBuffer(rcv::kLightListBytes, list.data(), false);
    auto lightsSrv = gpu.rawSrv(lights.Get());

    const uint32_t hw = (cam.width + 1) / 2, hh = (cam.height + 1) / 2;
    auto run = [&](bool slab, bool motionFlag) {
        Grid grid(cm);
        std::vector<Aabb> solids = { { { -40, planeY - 0.5, -40 }, { 40, planeY, 40 } } };
        if (slab)
            solids.push_back({ { -40, -1.6, -40 }, { 40, -1.4, 40 } });
        grid.voxelize(solids);
        auto vox = createVoxelBuffers(gpu, 4, &grid.words);
        auto k = voxelConstants(cm, nullptr, false, 1, 1, defaultFlags() | rcv::kFlagLights | rcv::kFlagPoint);
        auto voxelCb = gpu.constantBuffer(sizeof(k), &k);
        auto& f = rig.constants();
        f.frameInfo[2] = 2u | (motionFlag ? 4u : 0u); // G-buffer normals | object motion
        gpu.updateConstants(rig.frameCb(), &f, sizeof(f));
        auto out = gpu.texture2d(DXGI_FORMAT_R8G8B8A8_UNORM, hw, hh, hw * 4, nullptr, true);
        std::vector<ID3D11ShaderResourceView*> srvs(15, nullptr);
        srvs[0] = rig.depthSrv();
        srvs[1] = rig.normalsSrv();
        srvs[2] = rig.motionSrv();
        srvs[8] = vox.occSrv.Get();
        srvs[9] = vox.radSrv.Get();
        srvs[14] = lightsSrv.Get();
        gpu.dispatch(lit.Get(), { rig.frameCb(), rig.passCb(), voxelCb.Get() }, srvs, { out.uav.Get() },
            (hw + 7) / 8, (hh + 7) / 8);
        Result r;
        r.texels = gpu.readTexture(out.texture.Get(), 4);
        r.w = hw;
        r.h = hh;
        return r;
    };
    auto classify = [&](uint32_t qx, uint32_t qy, bool& ground, bool& character) {
        const uint32_t px = std::min(qx * 2u, cam.width - 1u), py = std::min(qy * 2u, cam.height - 1u);
        const size_t i = size_t(py) * cam.width + px;
        // Level-0 origins only (view z < 12 m, inside the 16 m half extent): the shadow ray starts NormalOffset voxels of the origin level above the ground, and at level 2+ (1 m+) that already clears the 1.35 m-high slab.
        ground = img.surface[i] == 1 && img.viewZ[i] > 0.0f && img.viewZ[i] < std::min(maxDistance, 12.0f);
        character = px >= rig::Rig::CharLo && px < rig::Rig::CharHi;
    };
    auto at = [](uint32_t qx, uint32_t qy, uint32_t v) {
        return "texel " + std::to_string(qx) + "," + std::to_string(qy) + " = " + std::to_string(v);
    };

    for (int pass = 0; pass < 3; ++pass) {
        const bool slab = pass != 0, flag = pass != 2;
        const std::string tag =
            std::string(slab ? "slab" : "no slab") + (flag ? ", object motion on: " : ", object motion off: ");
        const Result r = run(slab, flag);
        uint32_t groundOut = 0, groundShadowedOut = 0, groundLitOut = 0;
        uint32_t charTexels = 0, charGround = 0, charBad = 0, charShadowed = 0, untaggedBad = 0;
        std::string firstChar, firstUntagged, firstGround;
        for (uint32_t qy = 0; qy < r.h; ++qy)
            for (uint32_t qx = 0; qx < r.w; ++qx) {
                const uint8_t* t = &r.texels[(size_t(qy) * r.w + qx) * 4];
                bool ground, character;
                classify(qx, qy, ground, character);
                if (t[1] != 255 || t[2] != 255 || t[3] != 255) {
                    if (firstUntagged.empty())
                        firstUntagged = at(qx, qy, t[1]);
                    ++untaggedBad;
                }
                if (character && flag) {
                    ++charTexels;
                    charGround += ground ? 1u : 0u;
                    if (t[0] != 255) {
                        if (firstChar.empty())
                            firstChar = at(qx, qy, t[0]);
                        ++charBad;
                    }
                    continue;
                }
                if (!ground)
                    continue;
                if (character) {
                    ++charGround;
                    charShadowed += t[0] < 128 ? 1u : 0u;
                    continue;
                }
                ++groundOut;
                groundShadowedOut += t[0] < 128 ? 1u : 0u;
                groundLitOut += t[0] >= 128 ? 1u : 0u;
                if (slab && t[0] >= 128 && firstGround.empty())
                    firstGround = at(qx, qy, t[0]);
            }
        ctx.checkMany(r.w * r.h, untaggedBad, tag + "untagged channels 1..3 are exactly 1 everywhere", firstUntagged);
        ctx.check(groundOut > 100,
            tag + "(setup) " + std::to_string(groundOut) + " ground texels outside the character band");
        if (!slab)
            ctx.check(groundLitOut * 100 >= groundOut * 95, tag + "(setup) ground lit without the slab: " +
                std::to_string(groundLitOut) + " / " + std::to_string(groundOut));
        else
            ctx.checkMany(groundOut, groundOut - groundShadowedOut,
                tag + "ground outside the character band is shadowed by the slab", firstGround);
        if (flag) {
            ctx.check(charTexels > 50 && charGround > 20, tag + "(setup) " + std::to_string(charTexels) +
                " character texels, " + std::to_string(charGround) + " of them over ground");
            ctx.checkMany(charTexels, charBad, tag + "character texels are exactly lit in every channel (no stale "
                "value for the ground they uncover next frame)", firstChar);
        } else {
            ctx.check(charGround > 20 && charShadowed == charGround,
                tag + "character-band ground is shadowed like the rest when the object-motion mask is absent (" +
                    std::to_string(charShadowed) + " / " + std::to_string(charGround) + ")");
        }
    }
}

Register regLit({ "tracer-litshadow", "CSLitShadow: tagged-light voxel visibility; character pixels stay lit",
    true, true, runLit });

} // namespace litshadow

} // namespace
} // namespace rch
