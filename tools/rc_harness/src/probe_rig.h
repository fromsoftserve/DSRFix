// Probe-core rig shared by the probe fixture (suite_probes.cpp) and the tracer deposit suite: compiles the six
// rc_probes.hlsl passes, creates the contract §5 buffers, renders the analytic plane + box into the DLL formats and
// runs whole frames in the contract §12 order. Also the CPU mirror of the record cells and read-back helpers.
#pragma once

#include "harness.h"
#include "rc_contract.h"
#include "rc_frame_cb.h"
#include "rc_mirror.h"
#include "scene.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <map>
#include <set>
#include <sstream>

namespace rch::rig {

using namespace contract;
using Key = std::array<int32_t, 4>; // cell xyz, level + 1 (the stored RcProbes key)

constexpr uint32_t Width = 128, Height = 96;
constexpr uint32_t LifetimeFrames = 3;
constexpr float C0Pixels = 4.0f;
constexpr uint32_t AccumPattern = 0x5a5a5a5au;


struct Readback {
    std::array<int32_t, 64> counters{};
    std::vector<uint32_t> probes;  // 8 words per row
    std::vector<uint32_t> table;   // 2 words per slot
    std::vector<uint32_t> records; // 2 words per record
    std::array<std::array<uint32_t, 3>, 16> args{};
    int32_t live(uint32_t n) const { return counters[32 + n] - counters[36 + n]; }
    Key key(uint32_t index) const
    {
        const uint32_t* r = &probes[size_t(index) * 8];
        return { int32_t(r[0]), int32_t(r[1]), int32_t(r[2]), int32_t(r[3]) };
    }
    uint32_t life(uint32_t index) const { return probes[size_t(index) * 8 + 4]; }
};

struct Live {
    std::array<std::set<Key>, 4> cells;
    std::array<uint32_t, 4> count{};
    std::map<Key, uint32_t> indexOf0; // c0 key -> index
    bool unique = true;
};

inline Live analyze(const Readback& rb)
{
    Live l;
    for (uint32_t i = 0; i < TotalCapacity; ++i) {
        const Key k = rb.key(i);
        if (k[3] == 0)
            continue;
        const uint32_t n = cascadeOf(i);
        l.unique &= l.cells[n].insert(k).second;
        l.count[n]++;
        if (n == 0)
            l.indexOf0[k] = i;
    }
    return l;
}

// CPU mirror of rcFind over the read-back table.
inline uint32_t cpuFind(const Readback& rb, const Key& k, uint32_t n)
{
    const auto key = contract::key(k[0], k[1], k[2], k[3] - 1, n);
    const uint32_t slots = tableSlots(n), base = tableBase(n);
    for (uint32_t i = 0; i < TableProbes; ++i) {
        const uint32_t slot = base + (key[0] + i) % slots;
        const uint32_t check = rb.table[2 * slot], published = rb.table[2 * slot + 1];
        if (check == 0)
            return NoProbe;
        if (check != key[1])
            continue;
        if (published != 0 && published != NoProbe && rb.key(published - 1) == k)
            return published - 1;
    }
    return NoProbe;
}

class Rig {
public:
    // boxBelow: the box is moved under the ground plane (out of view and unreachable from above it).
    Rig(Context& ctx, bool d24, bool boxBelow = false) : m_ctx(ctx), m_gpu(*ctx.gpu), m_d24(d24), m_boxBelow(boxBelow) {}

    bool init()
    {
        struct Entry {
            const char* entry;
            const char* define;
            ComPtr<ID3D11ComputeShader>* out;
        } entries[] = { { "CSLifetime", nullptr, &m_lifetime }, { "CSSeed", nullptr, &m_seed },
            { "CSResolve", nullptr, &m_resolve }, { "CSFill", nullptr, &m_fill }, { "CSArgs", "RC_PASS_ARGS", &m_args },
            { "CSClearFreed", "RC_PASS_CLEAR_FREED", &m_clearFreed } };
        bool ok = true;
        for (auto& e : entries) {
            std::string error;
            std::vector<Define> defines;
            if (e.define)
                defines.push_back({ e.define, "1" });
            *e.out = m_gpu.compileCs("rc_probes.hlsl", e.entry, defines, { m_ctx.options.rcShaderDir }, error);
            ok &= m_ctx.check(*e.out != nullptr, std::string("rc_probes.hlsl ") + e.entry + " compiles (cs_5_0, O3, WX)");
            if (!*e.out)
                std::cout << error << "\n";
        }
        if (!ok)
            return false;
        m_ctx.check(m_gpu.maxCsUavs() >= 4, "probe passes need at most 4 UAVs (FL 11_0 limit 8)");

        // Camera far from the origin with negative coordinates (exercises CamCell / CamFrac and negative cells).
        m_camAbs = { 1234.5671, 3.25, -9876.5432 };
        for (int i = 0; i < 3; ++i) {
            const double c = std::floor(m_camAbs[i] / double(BaseCell));
            m_camCell[i] = int32_t(c);
            m_camFrac[i] = float(m_camAbs[i] - c * double(BaseCell));
        }
        // Scene in camera-relative space (camera at the origin): ground 2.95 m below, a box ahead.
        m_camera.position = { 0.0f, 0.0f, 0.0f };
        m_camera.target = { 0.15f, -0.45f, 1.0f };
        m_camera.width = Width;
        m_camera.height = Height;
        m_scene.planeY = -2.95f; // abs y 0.3 (abs 0 would sit exactly on a cell boundary at every level)
        m_scene.box.lo = { -1.6f, -2.95f, 5.0f };
        m_scene.box.hi = { 1.9f, -0.8f, 8.0f };
        if (m_boxBelow) {
            m_scene.box.lo = { -1.6f, -30.0f, 5.0f };
            m_scene.box.hi = { 1.9f, -20.0f, 8.0f };
        }
        m_img = scene::render(m_scene, m_camera);

        m_records = recordsExtent(Width, Height);
        const uint32_t recordCount = m_records[0] * m_records[1];
        m_table = m_gpu.rawBuffer(2 * TotalCapacity * 8);
        m_probes = m_gpu.rawBuffer(TotalCapacity * ProbeStride);
        m_counters = m_gpu.rawBuffer(64 * 4);
        m_argsBuf = m_gpu.rawBuffer(16 * 12, nullptr, true, D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS);
        m_recordProbes = m_gpu.rawBuffer(recordCount * 8);
        for (uint32_t n = 0; n < 4; ++n) {
            m_accum[n] = m_gpu.rawBuffer(capacity(n) * mirror::binCount(n) * 16);
            m_accumUav[n] = m_gpu.rawUav(m_accum[n].Get());
        }
        m_tableUav = m_gpu.rawUav(m_table.Get());
        m_probesUav = m_gpu.rawUav(m_probes.Get());
        m_probesSrv = m_gpu.rawSrv(m_probes.Get());
        m_countersUav = m_gpu.rawUav(m_counters.Get());
        m_frameCountersUav = m_gpu.rawUav(m_counters.Get(), 0, 32);
        m_longCountersUav = m_gpu.rawUav(m_counters.Get(), 48, 2); // counters [48, 50): own per-frame clear (contract §12 step 1)
        m_countersSrv = m_gpu.rawSrv(m_counters.Get());
        m_argsUav = m_gpu.rawUav(m_argsBuf.Get());
        m_recordUav = m_gpu.rawUav(m_recordProbes.Get());
        m_frameCb = m_gpu.constantBuffer(sizeof(FrameConstants), nullptr);
        m_passCb = m_gpu.constantBuffer(16, nullptr);
        if (!m_ctx.check(m_table && m_probes && m_counters && m_argsBuf && m_recordProbes && m_accum[3] && m_argsUav &&
                    m_frameCountersUav,
                "create contract §5 buffers (raw views; args with DRAWINDIRECT_ARGS)"))
            return false;

        // Depth textures: scene, all sky.
        std::vector<float> sky(size_t(Width) * Height, 1.0f);
        if (m_d24) {
            auto pack = [](const std::vector<float>& d) {
                std::vector<uint32_t> w(d.size());
                for (size_t i = 0; i < d.size(); ++i)
                    w[i] = uint32_t(std::lround(double(std::clamp(d[i], 0.0f, 1.0f)) * 16777215.0)) & 0xffffffu;
                return w;
            };
            m_depth = m_gpu.depthTexture24(Width, Height, pack(m_img.depth).data());
            m_skyDepth = m_gpu.depthTexture24(Width, Height, pack(sky).data());
        } else {
            m_depth = m_gpu.depthTexture(Width, Height, m_img.depth.data());
            m_skyDepth = m_gpu.depthTexture(Width, Height, sky.data());
        }
        // Object motion (R16G16_FLOAT): x = 2 (static) except a 'character' band of pixel columns [40, 48) with x = 0.
        std::vector<uint16_t> motion(size_t(Width) * Height * 2, scene::floatToHalf(2.0f));
        for (uint32_t y = 0; y < Height; ++y)
            for (uint32_t x = CharLo; x < CharHi; ++x)
                motion[(size_t(y) * Width + x) * 2] = scene::floatToHalf(0.0f);
        m_motion = m_gpu.texture2d(DXGI_FORMAT_R16G16_FLOAT, Width, Height, Width * 4, motion.data());
        m_normals = m_gpu.texture2d(DXGI_FORMAT_R16G16B16A16_FLOAT, Width, Height, Width * 8, m_img.normals.data());
        if (!m_ctx.check(m_depth.srv && m_skyDepth.srv && m_motion.srv && m_normals.srv,
                std::string("create ") + (m_d24 ? "D24S8 (R24_UNORM_X8 SRV)" : "D32 (R32_FLOAT SRV)") +
                    " depth and R16G16_FLOAT motion textures"))
            return false;

        // Depth exactly as the GPU reads it (D24 unorm conversion included), via rc_texcopy.hlsl.
        std::string error;
        auto copy = m_gpu.compileCs("rc_texcopy.hlsl", "CS", {}, shaderDirs(m_ctx.options), error);
        if (!m_ctx.check(copy != nullptr, "rc_texcopy.hlsl compiles"))
            return false;
        auto out = m_gpu.rawBuffer(Width * Height * 12);
        auto outUav = m_gpu.rawUav(out.Get());
        const uint32_t size[4] = { Width, Height, 0, 0 };
        auto sizeCb = m_gpu.constantBuffer(16, size);
        m_gpu.dispatch(copy.Get(), { sizeCb.Get() }, { m_depth.srv.Get(), m_normals.srv.Get() }, { outUav.Get() },
            (Width + 7) / 8, (Height + 7) / 8);
        const auto bytes = m_gpu.readBuffer(out.Get());
        m_gpuDepth.resize(size_t(Width) * Height);
        uint32_t convBad = 0;
        for (size_t i = 0; i < m_gpuDepth.size(); ++i) {
            std::memcpy(&m_gpuDepth[i], bytes.data() + 12 * i, 4);
            float want = m_img.depth[i];
            if (m_d24)
                want = float(uint32_t(std::lround(double(want) * 16777215.0))) / 16777215.0f;
            convBad += m_gpuDepth[i] != want;
        }
        m_ctx.checkMany(uint32_t(m_gpuDepth.size()), convBad,
            m_d24 ? "GPU reads D24 depth as d24 / (2^24 - 1)" : "GPU reads D32 depth bit for bit");
        buildConstants();
        buildMirror();
        return true;
    }

    // One frame in the contract §12 order (steps 1-5).
    Readback frame(uint32_t index, bool skyOnly, uint32_t flags, bool first)
    {
        beginFrame(index, flags, first);
        endFrame(skyOnly);
        return read();
    }

    // Steps 1-2 (clears, CSLifetime, args, CSClearFreed). read() after it sees the post-lifetime state.
    void beginFrame(uint32_t index, uint32_t flags, bool first)
    {
        m_constants.frameInfo[0] = index;
        m_constants.frameInfo[2] = flags | (first ? 8u : 0u);
        m_gpu.updateConstants(m_frameCb.Get(), &m_constants, sizeof(m_constants));
        if (first) {
            m_gpu.clearUav(m_probesUav.Get(), 0);
            m_gpu.clearUav(m_countersUav.Get(), 0);
            m_gpu.clearUav(m_recordUav.Get(), 0);
            for (auto& u : m_accumUav)
                m_gpu.clearUav(u.Get(), 0);
        }
        m_gpu.clearUav(m_tableUav.Get(), 0);
        m_gpu.clearUav(m_frameCountersUav.Get(), 0);
        m_gpu.clearUav(m_longCountersUav.Get(), 0);

        std::vector<ID3D11Buffer*> cbs = { m_frameCb.Get(), m_passCb.Get() };
        auto pass = [&](uint32_t n) {
            const uint32_t info[4] = { n, 0, 0, 0 };
            m_gpu.updateConstants(m_passCb.Get(), info, 16);
        };
        auto args = [&] {
            m_gpu.dispatch(m_args.Get(), cbs, { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                m_countersSrv.Get() }, { m_argsUav.Get() }, 1);
        };
        pass(0);
        m_gpu.dispatch(m_lifetime.Get(), cbs, {}, { m_tableUav.Get(), m_probesUav.Get(), m_countersUav.Get() },
            (TotalCapacity + 63) / 64);
        args();
        m_gpu.dispatchIndirect(m_clearFreed.Get(), cbs,
            { nullptr, nullptr, nullptr, nullptr, nullptr, m_probesSrv.Get(), nullptr, m_countersSrv.Get() },
            { m_accumUav[0].Get(), m_accumUav[1].Get(), m_accumUav[2].Get(), m_accumUav[3].Get() }, m_argsBuf.Get(), 0);
    }

    // Steps 3-5 (CSSeed, CSResolve, CSFill per cascade, args).
    void endFrame(bool skyOnly)
    {
        auto* depth = (skyOnly ? m_skyDepth : m_depth).srv.Get();
        std::vector<ID3D11Buffer*> cbs = { m_frameCb.Get(), m_passCb.Get() };
        auto pass = [&](uint32_t n) {
            const uint32_t info[4] = { n, 0, 0, 0 };
            m_gpu.updateConstants(m_passCb.Get(), info, 16);
        };
        auto args = [&] {
            m_gpu.dispatch(m_args.Get(), cbs, { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                m_countersSrv.Get() }, { m_argsUav.Get() }, 1);
        };
        const std::vector<ID3D11UnorderedAccessView*> seedUavs = { m_tableUav.Get(), m_probesUav.Get(),
            m_countersUav.Get(), m_recordUav.Get() };
        const std::vector<ID3D11ShaderResourceView*> seedSrvs = { depth, nullptr, m_motion.srv.Get() };
        m_gpu.dispatch(m_seed.Get(), cbs, seedSrvs, seedUavs, (m_records[0] + 7) / 8, (m_records[1] + 7) / 8);
        m_gpu.dispatch(m_resolve.Get(), cbs, seedSrvs, seedUavs, (m_records[0] + 7) / 8, (m_records[1] + 7) / 8);
        args();
        for (uint32_t n = 1; n < 4; ++n) {
            pass(n);
            m_gpu.dispatchIndirect(m_fill.Get(), cbs, {},
                { m_tableUav.Get(), m_probesUav.Get(), m_countersUav.Get() }, m_argsBuf.Get(), 12 * n);
            args();
        }
    }

    Readback read() const
    {
        Readback rb;
        auto words = [&](ID3D11Buffer* b) {
            const auto bytes = m_gpu.readBuffer(b);
            std::vector<uint32_t> w(bytes.size() / 4);
            std::memcpy(w.data(), bytes.data(), w.size() * 4);
            return w;
        };
        const auto counters = words(m_counters.Get());
        std::memcpy(rb.counters.data(), counters.data(), 64 * 4);
        rb.probes = words(m_probes.Get());
        rb.table = words(m_table.Get());
        rb.records = words(m_recordProbes.Get());
        const auto args = words(m_argsBuf.Get());
        for (uint32_t e = 0; e < 16; ++e)
            for (uint32_t k = 0; k < 3; ++k)
                rb.args[e][k] = args[3 * e + k];
        return rb;
    }

    void fillAccum(uint32_t value)
    {
        for (auto& u : m_accumUav)
            m_gpu.clearUav(u.Get(), value);
    }
    std::vector<uint32_t> accum(uint32_t n) const
    {
        const auto bytes = m_gpu.readBuffer(m_accum[n].Get());
        std::vector<uint32_t> w(bytes.size() / 4);
        std::memcpy(w.data(), bytes.data(), w.size() * 4);
        return w;
    }

    // --- CPU mirror of recordCells (rc_probes.hlsl) ---
    struct Record {
        bool valid = false;      // has probes in this frame
        bool ambiguous = false;  // within float error of a cell or LOD boundary: any candidate is accepted
        bool character = false;  // source pixel is in the object-motion band
        std::array<std::set<Key>, 2> candidates; // lower / upper slot
    };
    const std::vector<Record>& mirror() const { return m_mirror; }
    uint32_t recordsX() const { return m_records[0]; }
    static constexpr uint32_t CharLo = 40, CharHi = 48;

    // Moves / turns the camera (churn suite): new absolute camera position and camera-relative look target. The
    // scene keeps its camera-relative layout (the world moves with the camera; absolute cells change), the depth and
    // normals are re-rendered for the new view direction. The CPU record mirror is not rebuilt (mirror() is stale).
    void setView(const std::array<double, 3>& camAbs, const scene::Vec3& target)
    {
        m_camAbs = camAbs;
        for (int i = 0; i < 3; ++i) {
            const double c = std::floor(m_camAbs[i] / double(BaseCell));
            m_camCell[i] = int32_t(c);
            m_camFrac[i] = float(m_camAbs[i] - c * double(BaseCell));
        }
        if (target != m_camera.target) {
            m_camera.target = target;
            m_img = scene::render(m_scene, m_camera);
            if (m_d24) {
                std::vector<uint32_t> w(m_img.depth.size());
                for (size_t i = 0; i < w.size(); ++i)
                    w[i] = uint32_t(std::lround(double(std::clamp(m_img.depth[i], 0.0f, 1.0f)) * 16777215.0)) & 0xffffffu;
                m_depth = m_gpu.depthTexture24(Width, Height, w.data());
            } else {
                m_depth = m_gpu.depthTexture(Width, Height, m_img.depth.data());
            }
            m_normals = m_gpu.texture2d(DXGI_FORMAT_R16G16B16A16_FLOAT, Width, Height, Width * 8, m_img.normals.data());
        }
        uint32_t info[4];
        std::memcpy(info, m_constants.frameInfo, sizeof(info));
        buildConstants();
        std::memcpy(m_constants.frameInfo, info, sizeof(info));
    }

    // --- Access for suites that run passes on top of a seeded frame (tracer deposit) ---
    const scene::Camera& camera() const { return m_camera; }
    const scene::Scene& sceneDesc() const { return m_scene; }
    const scene::Images& images() const { return m_img; }
    const std::vector<float>& gpuDepth() const { return m_gpuDepth; } // depth exactly as the GPU reads it
    const std::array<double, 3>& camAbs() const { return m_camAbs; }
    FrameConstants& constants() { return m_constants; }
    ID3D11Buffer* frameCb() const { return m_frameCb.Get(); }
    ID3D11Buffer* passCb() const { return m_passCb.Get(); }
    ID3D11ShaderResourceView* depthSrv() const { return m_depth.srv.Get(); }
    ID3D11ShaderResourceView* normalsSrv() const { return m_normals.srv.Get(); }
    ID3D11ShaderResourceView* motionSrv() const { return m_motion.srv.Get(); }
    ID3D11UnorderedAccessView* accumUav(uint32_t n) const { return m_accumUav[n].Get(); }
    ID3D11UnorderedAccessView* countersUav() const { return m_countersUav.Get(); }
    ComPtr<ID3D11ShaderResourceView> tableSrv() const { return m_gpu.rawSrv(m_table.Get()); }
    ComPtr<ID3D11ShaderResourceView> probesSrv() const { return m_probesSrv; }
    ComPtr<ID3D11ShaderResourceView> recordProbesSrv() const { return m_gpu.rawSrv(m_recordProbes.Get()); }
    std::array<uint32_t, 2> records() const { return m_records; }

private:
    void buildConstants()
    {
        m_constants = makeFrameConstants(m_camera, m_camAbs, 400.0f, C0Pixels, LifetimeFrames);
    }

    void buildMirror()
    {
        const uint32_t rx = m_records[0], ry = m_records[1];
        m_mirror.assign(size_t(rx) * ry, {});
        const float* m = m_constants.clipToWorld;
        for (uint32_t qy = 0; qy < ry; ++qy) {
            for (uint32_t qx = 0; qx < rx; ++qx) {
                Record& r = m_mirror[size_t(qy) * rx + qx];
                const auto p = recordSource(qx, qy, Width, Height);
                r.character = p[0] >= CharLo && p[0] < CharHi;
                const float d = m_gpuDepth[size_t(p[1]) * Width + p[0]];
                if (!(d > 0.0f) || !(d < 1.0f) || std::abs(d - m_constants.proj[2]) < 1e-7f)
                    continue;
                const float z = viewZ(d, m_constants.proj[2], m_constants.proj[3]);
                if (!(z > 0.0f) || z > m_constants.params[0])
                    continue;
                r.valid = true;
                // rcWorldFromDepth in double from the float matrix.
                const double u = (p[0] + 0.5) / Width, v = (p[1] + 0.5) / Height;
                const double clip[4] = { u * 2.0 - 1.0, 1.0 - v * 2.0, d, 1.0 };
                double w[4] = {};
                for (int c = 0; c < 4; ++c)
                    for (int k = 0; k < 4; ++k)
                        w[c] += clip[k] * m[k * 4 + c];
                double units[3];
                for (int i = 0; i < 3; ++i) {
                    units[i] = (w[i] / w[3] + double(m_camFrac[i])) / double(BaseCell);
                }
                // LOD: wanted = C0Pixels * pixelWorldScale * eye distance (rcLodDistance, review fix E).
                const double dist = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]) / std::abs(w[3]);
                const double wanted = double(m_constants.params[1]) * double(m_constants.params[2]) * dist;
                const double l2 = std::log2(wanted / double(BaseCell));
                std::vector<int32_t> lowers = { std::clamp(int32_t(std::floor(l2)), 0, MaxLevel - 1) };
                if (std::abs(l2 - std::round(l2)) < 1e-3) {
                    r.ambiguous = true;
                    lowers = { std::clamp(int32_t(std::round(l2)) - 1, 0, MaxLevel - 1),
                        std::clamp(int32_t(std::round(l2)), 0, MaxLevel - 1) };
                }
                for (int32_t lower : lowers) {
                    for (int s = 0; s < 2; ++s) {
                        const int32_t level = lower + s;
                        const double period = std::ldexp(1.0, level);
                        std::array<std::vector<int32_t>, 3> axis;
                        for (int i = 0; i < 3; ++i) {
                            const double base = double(m_camCell[i]) + units[i]; // absolute, in base cells
                            const double cell = base / period;
                            const int32_t f = int32_t(std::floor(cell));
                            axis[i].push_back(f);
                            // GPU rel has float error (matrix multiply): accept both cells within 0.02 base cells.
                            const double distance = std::abs(base - std::round(cell) * period);
                            if (distance < 0.02) {
                                r.ambiguous = true;
                                axis[i].push_back(cell - f < 0.5 ? f - 1 : f + 1);
                            }
                        }
                        for (int32_t x : axis[0])
                            for (int32_t y : axis[1])
                                for (int32_t zc : axis[2])
                                    r.candidates[s].insert({ x, y, zc, level + 1 });
                    }
                }
            }
        }
    }

    Context& m_ctx;
    Gpu& m_gpu;
    bool m_d24, m_boxBelow;
    ComPtr<ID3D11ComputeShader> m_lifetime, m_seed, m_resolve, m_fill, m_args, m_clearFreed;
    ComPtr<ID3D11Buffer> m_table, m_probes, m_counters, m_argsBuf, m_recordProbes, m_frameCb, m_passCb;
    std::array<ComPtr<ID3D11Buffer>, 4> m_accum;
    std::array<ComPtr<ID3D11UnorderedAccessView>, 4> m_accumUav;
    ComPtr<ID3D11UnorderedAccessView> m_tableUav, m_probesUav, m_countersUav, m_frameCountersUav, m_longCountersUav, m_argsUav, m_recordUav;
    ComPtr<ID3D11ShaderResourceView> m_probesSrv, m_countersSrv;
    Gpu::Texture m_depth, m_skyDepth, m_motion, m_normals;
    std::vector<float> m_gpuDepth;
    std::array<double, 3> m_camAbs{};
    std::array<int32_t, 3> m_camCell{};
    std::array<float, 3> m_camFrac{};
    scene::Camera m_camera;
    scene::Scene m_scene;
    scene::Images m_img;
    std::array<uint32_t, 2> m_records{};
    FrameConstants m_constants{};
    std::vector<Record> m_mirror;
};

} // namespace rch::rig
