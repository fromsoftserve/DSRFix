// Shared pieces of the tracer suites (docs/rc-tracer.md): clipmap mirror, b2 RcVoxel constants as the host fills them,
// a CPU occupancy grid in the shader layout, analytic solids, an exact (double) voxel traversal, and the GPU side
// (voxel buffers, test shader, Hi-Z built by the real CSHiZCopy / CSHiZReduce).
#pragma once

#include "harness.h"
#include "rc_frame_cb.h"
#include "rc_voxel.h" // dlaa-native/include (tracer-owned, read only): VoxelConstants, Settings defaults, layout constants

#include <array>
#include <cstdint>
#include <vector>

namespace rch::tracer {

using I3 = std::array<int32_t, 3>;
using D3 = std::array<double, 3>;

// ---------------------------------------------------------------------------------------------------------------
// Clipmap: mirror of rcv::BeginFrame (src/rc_voxel.cpp). A copy of the formula, so its checks are doc invariants
// (rc-tracer.md §2) rather than a parity test of the host code.
// ---------------------------------------------------------------------------------------------------------------
struct Clipmap {
    uint32_t levels = 4;
    double voxelSize = 0.25;
    D3 cam{};
    std::array<I3, 4> origin{};
    std::array<std::array<float, 3>, 4> originRel{};
    double size(uint32_t level) const { return voxelSize * double(1u << level); }
};
Clipmap clipmapFor(const D3& camAbs, uint32_t levels = 4, double voxelSize = 0.25);

// b2 RcVoxel as rctrace::RecordTrace fills it from the ini defaults (rcv::Settings{}), for clipmap `now` with
// previous origins `old` (or `now` on a reset).
rcv::VoxelConstants voxelConstants(const Clipmap& now, const Clipmap* old, bool conservative, uint32_t hizMips,
    uint32_t frame, uint32_t flags);
uint32_t defaultFlags(); // RcTrFrame.w as the host sets it with default settings and no game lights

// ---------------------------------------------------------------------------------------------------------------
// Occupancy grid (RcVoxOcc layout, docs/rc-tracer.md §2)
// ---------------------------------------------------------------------------------------------------------------
inline uint32_t texelOf(int32_t a) { return uint32_t(a) & 127u; }
inline uint32_t wordOf(uint32_t level, uint32_t tx, uint32_t ty, uint32_t tz)
{
    return level * rcv::kLevelWords + ((tz >> 1) * 32u + (ty >> 2)) * 32u + (tx >> 2);
}
inline uint32_t bitOf(uint32_t tx, uint32_t ty, uint32_t tz) { return ((tz & 1u) * 4u + (ty & 3u)) * 4u + (tx & 3u); }
inline uint32_t radIndex(uint32_t level, uint32_t tx, uint32_t ty, uint32_t tz)
{
    return level * rcv::kLevelVoxels + (tz * 128u + ty) * 128u + tx;
}

struct Aabb {
    D3 lo, hi; // camera-relative metres
};

struct Grid {
    Clipmap cm;
    std::vector<uint32_t> words; // levels * 65536
    explicit Grid(const Clipmap& c) : cm(c), words(size_t(c.levels) * rcv::kLevelWords, 0u) {}
    bool inside(const I3& local) const
    {
        return local[0] >= 0 && local[1] >= 0 && local[2] >= 0 && local[0] < 128 && local[1] < 128 && local[2] < 128;
    }
    // Absolute voxel coordinate (level L units) → bit.
    bool getAbs(uint32_t level, const I3& a) const;
    void setAbs(uint32_t level, const I3& a, bool on = true);
    bool getLocal(uint32_t level, const I3& local) const;
    // Level-local voxel coordinate (double) of a camera-relative point.
    D3 local(uint32_t level, const D3& rel) const;
    // Marks every voxel whose cube overlaps one of the boxes (positive-volume overlap) in every level.
    void voxelize(const std::vector<Aabb>& solids);
    uint64_t population(uint32_t level) const;
};

// Ray / AABB entry: first t >= t0 at which o + d t is inside `b` (closed); false if none before t1.
bool rayEnter(const D3& o, const D3& d, const Aabb& b, double t0, double t1, double& tEnter);

// Voxels a segment passes through at one level: exact double Amanatides-Woo over level-local coordinates.
struct Span {
    I3 cell;
    double tIn, tOut; // world t along the (unit) ray
};
std::vector<Span> traverse(const Grid& grid, uint32_t level, const D3& o, const D3& d, double t0, double t1);

// ---------------------------------------------------------------------------------------------------------------
// GPU
// ---------------------------------------------------------------------------------------------------------------
struct HiZ {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> all;
    std::vector<ComPtr<ID3D11ShaderResourceView>> mipSrv;
    std::vector<ComPtr<ID3D11UnorderedAccessView>> mipUav;
    std::vector<std::array<uint32_t, 2>> mipSize;
};
// Same shape as rctrace::EnsureHiZ: R32_FLOAT, full mip chain (while max(w, h) >> mips > 0).
HiZ createHiZ(const Gpu& gpu, uint32_t width, uint32_t height);
// Reads mip `m` back as floats.
std::vector<float> readMip(const Gpu& gpu, const HiZ& hiz, uint32_t m);

struct Passes {
    ComPtr<ID3D11ComputeShader> hizCopy, hizReduce, clear, lightList, deposit;
    ComPtr<ID3D11ComputeShader> march, screen, trace, project; // harness rc_trace_test.hlsl
    bool compile(Context& ctx); // records a check per shader
};
// Runs CSHiZCopy + CSHiZReduce exactly as RecordTrace does. b0 RcFrame, b2 RcVoxel.
void buildHiZ(const Gpu& gpu, const Passes& p, ID3D11Buffer* frameCb, ID3D11Buffer* voxelCb,
    ID3D11ShaderResourceView* depth, ID3D11ShaderResourceView* motion, const HiZ& hiz);

// Voxel buffers (t8 / t9) for a grid; radiance all zero unless given.
struct VoxelBuffers {
    ComPtr<ID3D11Buffer> occ, rad;
    ComPtr<ID3D11ShaderResourceView> occSrv, radSrv;
    ComPtr<ID3D11UnorderedAccessView> occUav, radUav;
};
VoxelBuffers createVoxelBuffers(const Gpu& gpu, uint32_t levels, const std::vector<uint32_t>* occ = nullptr,
    const std::vector<uint32_t>* rad = nullptr);

// Test-shader ray record (rc_trace_test.hlsl Ray).
struct GpuRay {
    float o[3], tStart;
    float d[3], tEnd;
    float tSelf, cone;
    uint32_t steps, pad;
};
static_assert(sizeof(GpuRay) == 48);
// Output record: 8 words (see rc_trace_test.hlsl).
struct GpuOut {
    uint32_t w[8];
    float f(int i) const
    {
        float v;
        std::memcpy(&v, &w[i], 4);
        return v;
    }
};
// Dispatches one test entry over `rays`; srvs t3 colour, t8 occ, t9 rad, t12 Hi-Z, t14 lights.
std::vector<GpuOut> runRays(const Gpu& gpu, ID3D11ComputeShader* shader, ID3D11Buffer* frameCb, ID3D11Buffer* voxelCb,
    const std::vector<GpuRay>& rays, ID3D11ShaderResourceView* color, ID3D11ShaderResourceView* occ,
    ID3D11ShaderResourceView* rad, ID3D11ShaderResourceView* hiz, ID3D11ShaderResourceView* lights);

// Small deterministic RNG (splitmix64).
struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed) {}
    uint64_t next()
    {
        uint64_t z = (s += 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }
    double uniform() { return double(next() >> 11) * (1.0 / 9007199254740992.0); }
    double range(double a, double b) { return a + (b - a) * uniform(); }
    D3 direction();
};

inline D3 add(const D3& a, const D3& b) { return { a[0] + b[0], a[1] + b[1], a[2] + b[2] }; }
inline D3 sub(const D3& a, const D3& b) { return { a[0] - b[0], a[1] - b[1], a[2] - b[2] }; }
inline D3 mul(const D3& a, double s) { return { a[0] * s, a[1] * s, a[2] * s }; }
inline double dot(const D3& a, const D3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline D3 normalize(const D3& a) { return mul(a, 1.0 / std::sqrt(dot(a, a))); }
// The ray the GPU sees: float-rounded origin and direction, back in double.
inline D3 asFloat(const D3& a) { return { double(float(a[0])), double(float(a[1])), double(float(a[2])) }; }

} // namespace rch::tracer
