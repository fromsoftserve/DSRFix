// voxel-update: the work-balanced CSVoxelUpdate (rc_voxel.hlsl, 2026-11-21) against the one-thread-per-word reference
// CSVoxelUpdateSerial on the same occupancy and radiance.
//  - carve off, sun on: both kernels write only their own voxel's aux word and read occupancy, so the results must be
//    bit-identical (occupancy and both radiance words of every voxel), for a full update and for a frame's window
//    that wraps around the end of the buffer;
//  - carve on (camera with a depth plane): the carve decision depends on the depth only, so occupancy must match
//    exactly; radiance of voxels next to a carved one can differ (the gradient reads occupancy while other lanes
//    carve, a race both kernels have), so radiance is only noted.
#include "rc_frame_cb.h"
#include "tracer.h"

#include <cmath>
#include <iostream>
#include <sstream>

namespace rch {
namespace {

using namespace tracer;

struct Data {
    std::vector<uint32_t> occ, rad;
};

Data makeData(const Clipmap& cm, uint64_t seed)
{
    Grid grid(cm);
    std::vector<Aabb> solids = {
        { { -30.0, -2.0, -30.0 }, { 30.0, -1.0, 30.0 } }, // floor
        { { 4.0, -1.0, 6.0 }, { 5.0, 6.0, 40.0 } },       // wall
        { { -8.0, -1.0, 10.0 }, { -5.0, 2.0, 13.0 } },    // block
        { { -2.0, 3.0, 20.0 }, { 2.0, 3.4, 24.0 } },      // slab
    };
    grid.voxelize(solids);
    Data d;
    d.occ = grid.words;
    Rng rng(seed);
    for (auto& w : d.occ) // sparse noise: words with every popcount
        if ((rng.next() & 7u) == 0)
            w |= uint32_t(rng.next()) & uint32_t(rng.next());
    d.rad.resize(size_t(cm.levels) * rcv::kLevelVoxels * 2);
    for (auto& v : d.rad)
        v = uint32_t(rng.next());
    return d;
}

struct Result {
    std::vector<uint8_t> occ, rad;
};

Result runUpdate(const Gpu& gpu, ID3D11ComputeShader* shader, const Data& d, uint32_t levels, ID3D11Buffer* frameCb,
    ID3D11Buffer* voxelCb, ID3D11ShaderResourceView* depth, uint32_t threads)
{
    auto vox = createVoxelBuffers(gpu, levels, &d.occ, &d.rad);
    gpu.dispatch(shader, { frameCb, nullptr, voxelCb }, { depth }, { vox.occUav.Get(), vox.radUav.Get() }, (threads + 63) / 64);
    return { gpu.readBuffer(vox.occ.Get()), gpu.readBuffer(vox.rad.Get()) };
}

uint32_t differences(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, uint32_t& words)
{
    const auto* x = reinterpret_cast<const uint32_t*>(a.data());
    const auto* y = reinterpret_cast<const uint32_t*>(b.data());
    words = uint32_t(std::min(a.size(), b.size()) / 4);
    uint32_t n = a.size() == b.size() ? 0u : 1u;
    for (uint32_t i = 0; i < words; ++i)
        n += x[i] != y[i];
    return n;
}

uint32_t changed(const Data& d, const Result& r)
{
    const auto* y = reinterpret_cast<const uint32_t*>(r.rad.data());
    uint32_t n = 0;
    for (size_t i = 0; i < d.rad.size(); ++i)
        n += d.rad[i] != y[i];
    return n;
}

// Mean GPU ms of `repeats` dispatches (timestamp queries; indicative, the synthetic occupancy is not a game scene).
double timeUpdate(const Gpu& gpu, ID3D11ComputeShader* shader, const Data& d, uint32_t levels, ID3D11Buffer* frameCb,
    ID3D11Buffer* voxelCb, ID3D11ShaderResourceView* depth, uint32_t threads, int repeats)
{
    auto vox = createVoxelBuffers(gpu, levels, &d.occ, &d.rad);
    ID3D11Device* dev = gpu.device();
    ID3D11DeviceContext* c = gpu.context();
    D3D11_QUERY_DESC dq{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 }, tq{ D3D11_QUERY_TIMESTAMP, 0 };
    ComPtr<ID3D11Query> disjoint, t0, t1;
    if (FAILED(dev->CreateQuery(&dq, &disjoint)) || FAILED(dev->CreateQuery(&tq, &t0)) || FAILED(dev->CreateQuery(&tq, &t1)))
        return -1.0;
    gpu.dispatch(shader, { frameCb, nullptr, voxelCb }, { depth }, { vox.occUav.Get(), vox.radUav.Get() }, (threads + 63) / 64);
    gpu.finish();
    c->Begin(disjoint.Get());
    c->End(t0.Get());
    for (int i = 0; i < repeats; ++i)
        gpu.dispatch(shader, { frameCb, nullptr, voxelCb }, { depth }, { vox.occUav.Get(), vox.radUav.Get() },
            (threads + 63) / 64);
    c->End(t1.Get());
    c->End(disjoint.Get());
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
    while (c->GetData(disjoint.Get(), &dj, sizeof(dj), 0) != S_OK) {}
    UINT64 a = 0, b = 0;
    while (c->GetData(t0.Get(), &a, sizeof(a), 0) != S_OK) {}
    while (c->GetData(t1.Get(), &b, sizeof(b), 0) != S_OK) {}
    if (dj.Disjoint || !dj.Frequency)
        return -1.0;
    return double(b - a) * 1000.0 / double(dj.Frequency) / repeats;
}

void run(Context& ctx)
{
    if (!rcFileExists(ctx.options, "rc_voxel.hlsl")) {
        ctx.skip("shaders/rc/rc_voxel.hlsl missing");
        return;
    }
    auto& gpu = *ctx.gpu;
    std::string error;
    auto balanced = gpu.compileCs("rc_voxel.hlsl", "CSVoxelUpdate", { { "RC_PASS_VOXEL_UPDATE", "1" } },
        { ctx.options.rcShaderDir }, error);
    if (!ctx.check(balanced != nullptr, "rc_voxel.hlsl CSVoxelUpdate compiles (cs_5_0, O3, WX)")) {
        std::cout << error << "\n";
        return;
    }
    auto serial = gpu.compileCs("rc_voxel.hlsl", "CSVoxelUpdateSerial", { { "RC_PASS_VOXEL_UPDATE", "1" } },
        { ctx.options.rcShaderDir }, error);
    if (!ctx.check(serial != nullptr, "rc_voxel.hlsl CSVoxelUpdateSerial compiles (cs_5_0, O3, WX)")) {
        std::cout << error << "\n";
        return;
    }

    const uint32_t levels = 4, total = levels * rcv::kLevelWords;
    const D3 camAbs = { 10000.3, 12.7, -10000.6 };
    const Clipmap cm = clipmapFor(camAbs, levels);
    const Data data = makeData(cm, 0x5eed1121ull);
    uint64_t bits = 0;
    for (uint32_t w : data.occ)
        bits += uint32_t(__popcnt(w));
    ctx.note("voxel-update input: " + std::to_string(bits) + " occupied voxels in " + std::to_string(total) + " words");

    // Camera at the clipmap centre looking +z; depth plane at view z = 20 m (carve case).
    scene::Camera camera;
    camera.position = { 0.0f, 0.0f, 0.0f };
    camera.target = { 0.0f, 0.0f, 1.0f };
    const auto fk = makeFrameConstants(camera, camAbs, 400.0f, 24.0f, 32);
    auto frameCb = gpu.constantBuffer(sizeof(fk), &fk);
    std::vector<float> depth(size_t(camera.width) * camera.height, camera.deviceDepth(20.0f));
    auto depthTex = gpu.depthTexture(camera.width, camera.height, depth.data());

    const auto constants = [&](uint32_t first, uint32_t count, bool carve) {
        uint32_t flags = defaultFlags() & ~rcv::kFlagCarve;
        flags |= rcv::kFlagSun | (carve ? rcv::kFlagCarve : 0u);
        auto k = voxelConstants(cm, nullptr, false, 1, 0, flags);
        k.frame[1] = first;
        k.frame[2] = count;
        const double len = std::sqrt(0.3 * 0.3 + 0.8 * 0.8 + 0.5 * 0.5);
        k.sunDir[0] = float(0.3 / len);
        k.sunDir[1] = float(0.8 / len);
        k.sunDir[2] = float(0.5 / len);
        k.sunDir[3] = 1.0f;
        return k;
    };

    struct Case {
        const char* name;
        uint32_t first, count;
    } cases[] = {
        { "full update (all 262144 words)", 0, total },
        { "one frame's window wrapping the end (8192 words from 258048 + 4000)", total - 4096 - 96, 8192 },
        { "window of 1000 words (partial last group)", 70000, 1000 },
    };
    for (const Case& c : cases) {
        const auto k = constants(c.first, c.count, false);
        auto voxelCb = gpu.constantBuffer(sizeof(k), &k);
        const Result a = runUpdate(gpu, serial.Get(), data, levels, frameCb.Get(), voxelCb.Get(), depthTex.srv.Get(), c.count);
        const Result b = runUpdate(gpu, balanced.Get(), data, levels, frameCb.Get(), voxelCb.Get(), depthTex.srv.Get(), c.count);
        uint32_t occWords = 0, radWords = 0;
        const uint32_t occDiff = differences(a.occ, b.occ, occWords), radDiff = differences(a.rad, b.rad, radWords);
        const uint32_t touched = changed(data, a);
        ctx.check(touched > 0, std::string("carve off, ") + c.name + ": the reference changed radiance (" +
            std::to_string(touched) + " words)");
        ctx.checkMany(occWords, occDiff, std::string("carve off, ") + c.name + ": occupancy bit-identical to the serial kernel");
        ctx.checkMany(radWords, radDiff, std::string("carve off, ") + c.name +
            ": radiance (rgb, aux: normal, sun visibility) bit-identical to the serial kernel");
    }
    {
        // The game's per-frame window (UpdateFrames 32: 8192 words), sun on, carve on as by default.
        const auto k = constants(123456, total / 32, true);
        auto voxelCb = gpu.constantBuffer(sizeof(k), &k);
        const double ms0 = timeUpdate(gpu, serial.Get(), data, levels, frameCb.Get(), voxelCb.Get(), depthTex.srv.Get(), total / 32, 50);
        const double ms1 = timeUpdate(gpu, balanced.Get(), data, levels, frameCb.Get(), voxelCb.Get(), depthTex.srv.Get(), total / 32, 50);
        std::ostringstream t;
        t.setf(std::ios::fixed);
        t.precision(3);
        t << "timing (8192-word window, mean of 50, synthetic scene): serial " << ms0 << " ms, balanced " << ms1 << " ms";
        ctx.note(t.str());
    }
    {
        const auto k = constants(0, total, true);
        auto voxelCb = gpu.constantBuffer(sizeof(k), &k);
        const Result a = runUpdate(gpu, serial.Get(), data, levels, frameCb.Get(), voxelCb.Get(), depthTex.srv.Get(), total);
        const Result b = runUpdate(gpu, balanced.Get(), data, levels, frameCb.Get(), voxelCb.Get(), depthTex.srv.Get(), total);
        uint32_t occWords = 0, radWords = 0;
        const uint32_t occDiff = differences(a.occ, b.occ, occWords), radDiff = differences(a.rad, b.rad, radWords);
        uint64_t after = 0;
        for (size_t i = 0; i < occWords; ++i)
            after += __popcnt(reinterpret_cast<const uint32_t*>(a.occ.data())[i]);
        ctx.check(after < bits, "carve on: the depth plane carves voxels in front of it (" + std::to_string(bits - after) +
            " carved)");
        ctx.checkMany(occWords, occDiff, "carve on, full update: occupancy (carved set) identical to the serial kernel");
        const Result a2 = runUpdate(gpu, serial.Get(), data, levels, frameCb.Get(), voxelCb.Get(), depthTex.srv.Get(), total);
        uint32_t w2 = 0;
        const uint32_t selfDiff = differences(a.rad, a2.rad, w2);
        ctx.note("carve on: " + std::to_string(radDiff) + " of " + std::to_string(radWords) +
            " radiance words differ from the serial kernel; serial against itself: " + std::to_string(selfDiff));
    }
}

Register reg({ "voxel-update", "work-balanced CSVoxelUpdate against the serial reference kernel", true, true, run });

} // namespace
} // namespace rch
